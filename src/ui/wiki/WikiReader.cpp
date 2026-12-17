#include "ui/wiki/WikiReader.h"

#include "Shared.h"
#include "api/core/Connection.h"
#include "app/App.h"
#include "app/ItemCatalog.h"
#include "app/TpEligibility.h"
#include "app/TpPrices.h"
#include "app/wiki/WikiService.h"
#include "render/glyphs/Glyphs.h"
#include "ui/GuideViewer.h"
#include "ui/Gw2Ui.h"
#include "ui/gw2ui/TabLayout.h"
#include "ui/wiki/WikiContainer.h"
#include "ui/wiki/WikiHtmlSanitizer.h"
#include "ui/wiki/WikiImages.h"
#include "ui/wiki/WikiNativeRail.h"
#include "ui/wiki/WikiNavigation.h"
#include "ui/wiki/WikiStyleAdapter.h"
#include "util/ChatLink.h"
#include "util/Trading.h"

#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
    // Open-state lives in app.state.showWiki; window size + rail width live in app.config (persisted).
    // Only transient per-frame UI state stays file-static here (matches Dashboard/OptionsTab convention).
    bool s_wasOpen = false;
    int s_activeTab = 0;
    float s_prevWinW = 0.f; // last-seen window size, to persist a user resize via settingsDirty
    float s_prevWinH = 0.f;
    constexpr float kRailMinW = 250.f;
    std::string s_externalUrl;
    bool s_externalPromptRequested = false;
    bool s_libraryOpen = false;
    std::string s_pendingOpen; // a deferred App-free RequestOpen() target, applied next RenderReader frame
    std::string s_lightboxUrl;
    ImVec2 s_libraryAnchorMin = ImVec2(0.f, 0.f);
    ImVec2 s_libraryAnchorMax = ImVec2(0.f, 0.f);
    bool s_libraryAnchorValid = false;
    struct PageRenderState
    {
        Wiki::NativeRail nativeRail;
        Wiki::ArticleRenderer article;
        std::string pendingAnchor;
        bool newPage = true, newRail = true;
        std::set<std::string> expanded;
    };

    // A tab owns both its render state and its outstanding requests. Moving the
    // tab preserves the handles and closing it drops pending deliveries.
    struct WikiTab
    {
        Wiki::Page page;
        PageRenderState render;
        Wiki::NavigationState nav;
        uint32_t uid = 0;
    };
    std::vector<WikiTab> s_tabs;
    int s_artTab = 0; // active ARTICLE tab index
    uint32_t s_nextUid = 1;
    bool s_tabsRestored = false; // one-time restore of last session's open tabs
    bool s_tabsDirty = false;    // open-tab set / active changed -> persist (debounced, once per frame)
    WikiTab &Active()
    {
        if (s_tabs.empty())
        {
            s_tabs.push_back(WikiTab{});
            s_tabs.back().uid = s_nextUid++;
        }
        s_artTab = std::clamp(s_artTab, 0, (int)s_tabs.size() - 1);
        return s_tabs[s_artTab];
    }

    const Gw2Ui::Tab kWikiTabs[] = {
        {0, "Wiki", -1, "data\\textures\\ui\\gw2.png"},
        {0, "Bookmarks", (int)Render::Glyph::Star},
        {0, "History", (int)Render::Glyph::Clock},
    };
    constexpr int kWikiTabCount = (int)(sizeof(kWikiTabs) / sizeof(kWikiTabs[0]));

    std::string Trim(std::string s)
    {
        while (!s.empty() && std::isspace((unsigned char)s.front()))
            s.erase(s.begin());
        while (!s.empty() && std::isspace((unsigned char)s.back()))
            s.pop_back();
        return s;
    }

    void OpenBrowser(const std::string &url)
    {
        if (url.empty())
            return;
        ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void QueueExternalPrompt(const std::string &url)
    {
        if (url.empty())
            return;
        s_externalUrl = url;
        s_externalPromptRequested = true;
    }

    void OpenLightbox(const std::string &url, bool catalog = false)
    {
        if (!Wiki::Images::Allowed(url, catalog)) return;
        s_lightboxUrl = Wiki::Images::Original(url);
        Wiki::Images::Prefetch(s_lightboxUrl, catalog);
    }

    std::string WithFragment(const std::string &base, const std::string &fragment)
    {
        return fragment.empty() ? base : base + "#" + Api::UrlEncode(fragment);
    }

    void JumpToSection(WikiTab &tab, const std::string &fragment)
    {
        tab.nav.Jump(fragment);
        tab.render.pendingAnchor = fragment;
        s_tabsDirty = true;
    }

    void OpenTitle(App &app, const std::string &input)
    {
        auto &tab = Active();
        auto dest = Wiki::ParseDestination(input);
        if (!dest.fragment.empty() && (dest.title.empty() || dest.title == tab.page.title) && !tab.page.html.empty())
        {
            JumpToSection(tab, dest.fragment);
            return;
        }
        tab.nav.Start(app.wiki, std::move(dest), Wiki::Navigation::Open);
        s_tabsDirty = true;
    }

    void SubmitSearchOrOpen(App &app)
    {
        auto &nav = Active().nav;
        const std::string q = Trim(nav.query);
        if (Wiki::IsArticleUrl(q) || q.find('#') != std::string::npos)
            OpenTitle(app, q);
        else if (q.size() >= 2)
            nav.Search(app.wiki, q, true);
    }

    void HandleClickedUrl(App &app, const std::string &url)
    {
        if (url.empty())
            return;
        constexpr const char *kChatLinkPrefix = "#tc-chatlink:";
        constexpr size_t kChatLinkPrefixLen = 13;
        if (url.compare(0, kChatLinkPrefixLen, kChatLinkPrefix) == 0)
        {
            SetClipboard(url.substr(kChatLinkPrefixLen));
            ViewerAlert("Copied chat link.");
            return;
        }
        if (url[0] == '#' || Wiki::IsArticleUrl(url))
        {
            OpenTitle(app, url);
            return;
        }
        if (app.config.wikiConfirmExternal)
            QueueExternalPrompt(url); // leaving = explicit intent (default)
        else
            OpenBrowser(url);
    }

    void DrawLiteDocument(PageRenderState &page, ImVec2 viewport, float zoom, bool resizing, App &app)
    {
        using Update = Wiki::ArticleRenderer::Update;
        auto &article = page.article;
        const ImVec2 scroll(ImGui::GetScrollX(), ImGui::GetScrollY());
        float targetY = scroll.y;
        const auto update = article.UpdateLayout(viewport, zoom, resizing, targetY);
        if (update == Update::Unavailable)
            return;
        if (update == Update::Failed)
        {
            Gw2Ui::Label("Could not lay out this article.", Gw2Ui::kTextDim);
            return;
        }

        const auto &layout = article.Layout();
        if (update != Update::Unchanged)
        {
            if (page.newPage)
            {
                ImGui::SetScrollX(0.f);
                targetY = 0.f;
                page.newPage = false;
            }
            ImGui::SetScrollY(targetY);
        }
        if (!page.pendingAnchor.empty() && !resizing)
        {
            float y = layout.AnchorY(page.pendingAnchor);
            if (y < 0)
            {
                std::replace(page.pendingAnchor.begin(), page.pendingAnchor.end(), ' ', '_');
                y = layout.AnchorY(page.pendingAnchor);
            }
            if (y >= 0.f)
                ImGui::SetScrollY(std::max(0.f, y - article.Bridge().Pixels(8.f)));
            page.pendingAnchor.clear();
        }

        // ImGui clamps both scroll offsets against this extent on the next frame.
        // Hit testing and drawing use the same current origin until that happens.
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##wikiArticleDoc", {std::max(viewport.x, layout.width),
                                                    std::max(viewport.y, layout.height)});
        const bool hovered = ImGui::IsItemHovered();
        if (!article.Draw(origin, scroll, hovered))
        {
            Gw2Ui::Label("Could not display this article.", Gw2Ui::kTextDim);
            return;
        }

        auto &bridge = article.Bridge();
        if (hovered && !bridge.Tooltip().empty())
            Gw2Ui::Tooltip(bridge.Tooltip().c_str());
        if (const auto image = bridge.TakeClickedImageUrl(); !image.empty())
            OpenLightbox(image);
        else if (const auto link = bridge.TakeClickedUrl(); !link.empty())
            HandleClickedUrl(app, link);
    }

    int FindRailRow(std::vector<Wiki::NativeRailRow> &rows, const char *label)
    {
        const std::string want = Wiki::RailLabelKey(label ? label : "");
        for (int i = 0; i < (int)rows.size(); ++i)
            if (Wiki::RailLabelKey(rows[i].label) == want)
                return i;
        return -1;
    }

    void SetRailRow(std::vector<Wiki::NativeRailRow> &rows, const char *label,
                    const std::vector<std::string> &values)
    {
        int idx = FindRailRow(rows, label);
        if (idx < 0)
        {
            Wiki::NativeRailRow row;
            row.label = label ? label : "";
            rows.push_back(std::move(row));
            idx = (int)rows.size() - 1;
        }

        // Keep the original links, quantities and currencies when the wiki supplies them.
        if (!rows[idx].values.empty()) return;
        for (const std::string &v : values)
            if (!v.empty())
                rows[idx].values.push_back({v, {}});
    }

    constexpr float kRailTitleFs = 18.f;
    constexpr float kRailLabelFs = 18.f;
    constexpr float kRailValueFs = 18.f;
    constexpr float kRailStatFs = 15.5f; // the compact completion-stats row stays small (count next to its icon)

    bool IsChatLinkText(const std::string &text)
    {
        return text.size() >= 4 && text.rfind("[&", 0) == 0 && text.back() == ']';
    }

    struct RailRowLayout
    {
        float height = 0, labelHeight = 0, toggleHeight = 0;
        std::string toggle;
        std::vector<Gw2Ui::WrappedLabel> labels;
    };

    RailRowLayout MeasureRailRow(const Wiki::NativeRailRow &row, float labelW, float valueW,
                                 bool stacked, bool expanded)
    {
        RailRowLayout layout;
        const float sc = Gw2Ui::TextScale();
        layout.labelHeight = Gw2Ui::MeasureWrappedHeight(row.label.c_str(), kRailLabelFs, labelW);
        float height = 0.f;
        if (!row.disclosure.empty())
        {
            layout.toggle = (expanded ? "Hide (" : "Show (") + std::to_string(row.values.size()) + ")";
            height = layout.toggleHeight = std::max(26.f * sc, Gw2Ui::MeasureWrappedHeight(
                layout.toggle.c_str(), 16.f, std::max(1.f, valueW - 8.f * sc)) + 6.f * sc);
        }
        if (row.disclosure.empty() || expanded)
        {
            layout.labels.reserve(row.values.size());
            for (const auto &item : row.values)
            {
                layout.labels.push_back(Gw2Ui::MeasureWrappedLabel(item.DisplayText(), valueW, kRailValueFs,
                                                                  !item.iconUrl.empty()));
                if (height > 0) height += 2.f * sc;
                height += layout.labels.back().height;
            }
        }
        const float content = stacked ? height + layout.labelHeight + 3.f * sc : std::max(height, layout.labelHeight);
        layout.height = std::ceil(std::max(30.f * sc, content + 9.f * sc));
        return layout;
    }

    void EnrichRailRows(std::vector<Wiki::NativeRailRow> &rows, int itemId)
    {
        if (itemId <= 0)
            return;

        const ItemCatalog::Item &item = ItemCatalog::ById(itemId);
        const std::string chat = !item.chatLink.empty() ? item.chatLink : ChatLink::Item(itemId);
        if (!chat.empty())
            SetRailRow(rows, "Game link", {chat});
        SetRailRow(rows, "API", {std::to_string(itemId)});

        if (item.id > 0 && item.vendorValue > 0)
            SetRailRow(rows, "Value", {Trading::Coins(item.vendorValue)});

        const int tpRow = FindRailRow(rows, "Trading post");
        if (tpRow >= 0 && !rows[tpRow].values.empty()) return;
        TpEligibility::Warm();
        if (!TpEligibility::IsReady())
        {
            SetRailRow(rows, "Trading post", {"Loading Trading Post item data..."});
        }
        else if (!TpEligibility::IsTradeable(itemId))
        {
            SetRailRow(rows, "Trading post", {"Not sellable"});
        }
        else
        {
            TpPrices::Want(itemId);
            TpPrices::Price tp;
            if (!TpPrices::Get(itemId, tp))
            {
                SetRailRow(rows, "Trading post", {"Loading prices..."});
            }
            else if (!tp.tradeable)
            {
                SetRailRow(rows, "Trading post", {"Not sellable"});
            }
            else
            {
                std::vector<std::string> priceLines;
                if (tp.sellUnit > 0)
                    priceLines.push_back("Sell: " + Trading::Coins(tp.sellUnit));
                if (tp.buyUnit > 0)
                    priceLines.push_back("Buy: " + Trading::Coins(tp.buyUnit));
                if (priceLines.empty())
                    priceLines.push_back("No active orders");

                SetRailRow(rows, "Trading post", priceLines);
            }
        }
    }

    void DrawRailValues(App &app, const Wiki::NativeRailRow &row, const RailRowLayout &layout, ImVec2 pos,
                        float width, std::set<std::string> &expanded)
    {
        const float ui = Gw2Ui::TextScale();
        if (layout.toggleHeight > 0.f)
        {
            ImGui::SetCursorScreenPos(pos);
            const auto button = Gw2Ui::ActionButtonFramePx("##disclose", {width, layout.toggleHeight});
            Gw2Ui::LabelIn(button.min, button.max, layout.toggle.c_str(), Gw2Ui::HAlign::Center, Gw2Ui::VAlign::Middle,
                           Gw2Ui::kTextSelected, false, nullptr, 16.f, std::max(1.f, width - 8.f * ui));
            if (button.clicked && !expanded.erase(row.disclosure))
                expanded.insert(row.disclosure);
            pos.y += layout.toggleHeight + 2.f * ui;
        }
        for (int i = 0; i < (int)layout.labels.size(); ++i)
        {
            const auto &value = row.values[i];
            const auto &label = layout.labels[i];
            const bool chat = IsChatLinkText(value.text);
            ImGui::PushID(i);
            const bool clicked = Gw2Ui::DrawWrappedLabel("##value", pos, label, Wiki::Images::Get(value.iconUrl),
                                                        chat || !value.href.empty(), chat ? "Click to copy chat link" : nullptr);
            ImGui::PopID();
            if (clicked && chat)
            {
                SetClipboard(value.text);
                ViewerAlert("Copied chat link.");
            }
            else if (clicked)
                HandleClickedUrl(app, value.href);
            pos.y += label.height + 2.f * ui;
        }
    }

    void DrawNativeRail(App &app, PageRenderState &page, float width)
    {
        const auto &rail = page.nativeRail;
        const float ui = Gw2Ui::TextScale();
        const float w = width;
        std::vector<Wiki::NativeRailRow> rows = rail.rows;
        const int itemId = rail.isItem ? rail.apiId : 0; // only an ITEM infobox's API id is an item; area/zone/strike use a MAP id
        const ItemCatalog::Item &item = itemId > 0 ? ItemCatalog::ById(itemId) : ItemCatalog::ById(0);
        EnrichRailRows(rows, itemId);

        const std::string title = !rail.title.empty() ? rail.title : (!item.name.empty() ? item.name : "Wiki");

        const bool catalog = item.id > 0 && !item.icon.empty() && Wiki::Images::Allowed(item.icon, true);
        const auto &imageUrl = catalog ? item.icon : rail.imageUrl;
        const bool bannerOnly = rows.empty() && rail.images.empty() && rail.stats.empty() && !imageUrl.empty();
        const auto *railImageTex = Wiki::Images::Get(imageUrl, catalog);
        const float pad = 8.f * ui;
        const bool stacked = w < 220.f * ui;
        const float labelW = stacked ? w - 2.f * pad : std::clamp(w * 0.38f, 92.f * ui, 180.f * ui);
        const float sepLocalX = pad + labelW + 6.f * ui;
        const float valueLocalX = stacked ? pad : sepLocalX + 9.f * ui;
        const float valueW = std::max(1.f, w - valueLocalX - pad);
        const float iconSize = (imageUrl.empty() || bannerOnly) ? 0.f : 42.f * ui;
        const float titleW = std::max(40.f * ui, w - (iconSize > 0.f ? iconSize + 28.f * ui : 20.f * ui));
        const float titleH = Gw2Ui::MeasureWrappedHeight(title.c_str(), kRailTitleFs, titleW);
        const float headerH = std::ceil(std::max(64.f * ui, titleH + 22.f * ui));

        std::vector<RailRowLayout> layouts;
        layouts.reserve(rows.size());
        const float bannerW = std::max(1.f, w - pad * 2.f);
        float bannerH = 0.f;
        if (bannerOnly)
        {
            if (railImageTex && railImageTex->Width > 0 && railImageTex->Height > 0)
                bannerH = bannerW * (float)railImageTex->Height / (float)railImageTex->Width;
            else
                bannerH = 126.f * ui;
            bannerH = std::clamp(bannerH, 82.f * ui, 180.f * ui);
        }

        // ---- region/area sections (stats + map/screenshot images), only when NOT the simple banner-only case ----
        const float statsIcon = 18.f * ui, statsTextGap = 4.f * ui, statsGap = 14.f * ui, statsLineH = 24.f * ui;
        std::vector<ImVec2> statPos; // per-stat (dx, dy) within the stats block
        float statsBlockH = 0.f;
        if (!bannerOnly && !rail.stats.empty())
        {
            float x = 0.f, lineY = 0.f;
            for (const Wiki::NativeRailStat &st : rail.stats)
            {
                const float tw = Gw2Ui::MeasureWidth(st.count.c_str(), kRailStatFs);
                const float sw = tw + statsTextGap + statsIcon;
                if (x > 0.f && x + sw > bannerW)
                {
                    x = 0.f;
                    lineY += statsLineH;
                }
                statPos.push_back(ImVec2(x, lineY));
                x += sw + statsGap;
            }
            statsBlockH = lineY + statsLineH;
        }

        std::vector<ImVec2> imageHeights; // image, wrapped caption
        imageHeights.reserve(rail.images.size());
        float imagesBlockH = 0.f;
        if (!bannerOnly)
        {
            for (const Wiki::NativeRailImage &im : rail.images)
            {
                const Texture_t *tex = Wiki::Images::Get(im.url);
                float ih = (tex && tex->Width > 0 && tex->Height > 0)
                               ? bannerW * (float)tex->Height / (float)tex->Width
                               : 120.f * ui;
                ih = std::clamp(ih, 60.f * ui, 240.f * ui);
                const float captionH = im.caption.empty() ? 0.f
                    : Gw2Ui::MeasureWrappedHeight(im.caption.c_str(), 14.f, bannerW) + 4.f * ui;
                imageHeights.emplace_back(ih, captionH);
                imagesBlockH += ih + captionH + 8.f * ui;
            }
        }

        float rowsH = 0.f;
        for (const Wiki::NativeRailRow &row : rows)
        {
            layouts.push_back(MeasureRailRow(row, labelW, valueW, stacked, page.expanded.count(row.disclosure) != 0));
            rowsH += layouts.back().height;
        }

        // bodyH must be summed with the SAME increments the draw pass applies to `y` below.
        float bodyH;
        if (bannerOnly)
        {
            bodyH = bannerH + pad * 2.f;
        }
        else
        {
            bodyH = 0.f;
            if (!rail.stats.empty())
                bodyH += pad + statsBlockH;
            if (!rail.images.empty())
                bodyH += pad + imagesBlockH;
            if (!rows.empty())
                bodyH += 12.f * ui + rowsH + 8.f * ui;
        }
        const float panelH = headerH + bodyH;

        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 b(p.x + w, p.y + panelH);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        // Rounded corners (3px) to match the Contents card below it. The header fill rounds only its TOP corners
        // (ImDrawCornerFlags_Top) so its bottom edge stays flush with the body; the 1px shadow line beneath it is
        // an internal divider and stays square.
        dl->AddRectFilled(p, b, IM_COL32(24, 22, 21, 214), 3.f * ui);
        dl->AddRect(p, b, IM_COL32(156, 128, 82, 128), 3.f * ui, 0, ui);

        const ImVec2 headerB(p.x + w, p.y + headerH);
        dl->AddRectFilled(p, headerB, IM_COL32(127, 50, 28, 222), 3.f * ui, ImDrawCornerFlags_Top);
        dl->AddRectFilled(ImVec2(p.x, headerB.y - ui), headerB, IM_COL32(0, 0, 0, 95));

        ImVec2 titleA(p.x + 10.f * ui, p.y + 7.f * ui);
        ImVec2 titleB(p.x + w - 10.f * ui - (iconSize > 0.f ? iconSize + 8.f * ui : 0.f), p.y + headerH - 7.f * ui);
        Gw2Ui::LabelDL(dl, titleA, titleB, title.c_str(), Gw2Ui::HAlign::Center, Gw2Ui::VAlign::Middle,
                       IM_COL32(255, 244, 221, 255), true, nullptr, kRailTitleFs, titleW, 1.35f);

        if (!imageUrl.empty() && !bannerOnly)
        {
            const ImVec2 ia(std::floor(p.x + w - iconSize - 9.f * ui), std::floor(p.y + (headerH - iconSize) * 0.5f));
            const ImVec2 ib(ia.x + iconSize, ia.y + iconSize);
            ImGui::SetCursorScreenPos(ia);
            ImGui::InvisibleButton("##railImage", ImVec2(iconSize, iconSize));
            const bool imageHovered = ImGui::IsItemHovered();
            if (imageHovered)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (railImageTex)
                dl->AddImage((ImTextureID)railImageTex->Resource, ia, ib);
            else
                dl->AddRectFilled(ia, ib, IM_COL32(42, 34, 24, 210));
            dl->AddRect(ia, ib, IM_COL32(0, 0, 0, 210), 0.f, 0, 2.f * ui);
            if (imageHovered)
            {
                Gw2Ui::Tooltip("Open image");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    OpenLightbox(imageUrl, catalog);
            }
        }

        if (bannerOnly)
        {
            const ImVec2 ia(std::floor(p.x + pad), std::floor(p.y + headerH + pad));
            const ImVec2 ib(std::floor(p.x + w - pad), std::floor(ia.y + bannerH));
            ImGui::SetCursorScreenPos(ia);
            ImGui::InvisibleButton("##railBanner", ImVec2(std::max(1.f, ib.x - ia.x), std::max(1.f, ib.y - ia.y)));
            const bool imageHovered = ImGui::IsItemHovered();
            if (imageHovered)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (railImageTex)
            {
                dl->AddRectFilled(ImVec2(ia.x - ui, ia.y - ui), ImVec2(ib.x + ui, ib.y + ui), IM_COL32(0, 0, 0, 120));
                dl->AddImage((ImTextureID)railImageTex->Resource, ia, ib);
            }
            else
            {
                dl->AddRectFilled(ia, ib, IM_COL32(42, 34, 24, 210));
            }
            dl->AddRect(ia, ib, IM_COL32(156, 128, 82, 120), 0.f, 0, ui);
            if (imageHovered)
            {
                Gw2Ui::Tooltip("Open image");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    OpenLightbox(imageUrl, catalog);
            }
        }

        // Stats + images + rows all flow from a single running y under the header (the banner-only case drew its
        // own body above). The increments here MUST match the bodyH summation so panelH bounds the content.
        if (!bannerOnly)
        {
            float y = p.y + headerH;

            // Completion stats: a flowing row of [count][icon] pairs (86 [heart] 119 [waypoint] ...).
            if (!rail.stats.empty())
            {
                y += pad;
                const float ox = p.x + pad;
                for (size_t i = 0; i < rail.stats.size(); ++i)
                {
                    const Wiki::NativeRailStat &st = rail.stats[i];
                    const ImVec2 sp(ox + statPos[i].x, y + statPos[i].y);
                    const float tw = Gw2Ui::MeasureWidth(st.count.c_str(), kRailStatFs);
                    Gw2Ui::LabelDL(dl, ImVec2(sp.x, sp.y), ImVec2(sp.x + tw + 2.f * ui, sp.y + statsLineH),
                                   st.count.c_str(), Gw2Ui::HAlign::Left, Gw2Ui::VAlign::Middle,
                                   IM_COL32(245, 236, 214, 255), true, nullptr, kRailStatFs);
                    const ImVec2 ic(sp.x + tw + statsTextGap, sp.y + (statsLineH - statsIcon) * 0.5f);
                    if (const Texture_t *itex = Wiki::Images::Get(st.iconUrl))
                        dl->AddImage((ImTextureID)itex->Resource, ic, ImVec2(ic.x + statsIcon, ic.y + statsIcon));
                    if (!st.label.empty() &&
                        ImGui::IsMouseHoveringRect(sp, ImVec2(sp.x + tw + statsTextGap + statsIcon, sp.y + statsLineH)))
                        Gw2Ui::Tooltip(st.label.c_str());
                }
                y += statsBlockH;
            }

            // Area map + screenshot(s): each a centered banner with an optional caption; click opens the lightbox.
            if (!rail.images.empty())
            {
                y += pad;
                for (size_t i = 0; i < rail.images.size(); ++i)
                {
                    const Wiki::NativeRailImage &im = rail.images[i];
                    const auto [ih, captionH] = imageHeights[i];
                    const ImVec2 ia(std::floor(p.x + pad), std::floor(y));
                    const ImVec2 ib(std::floor(p.x + w - pad), std::floor(y + ih));
                    ImGui::PushID((int)i);
                    ImGui::SetCursorScreenPos(ia);
                    ImGui::InvisibleButton("##railAreaImg", ImVec2(std::max(1.f, ib.x - ia.x), std::max(1.f, ib.y - ia.y)));
                    const bool imageHovered = ImGui::IsItemHovered();
                    ImGui::PopID();
                    if (imageHovered)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (const Texture_t *tex = Wiki::Images::Get(im.url))
                    {
                        dl->AddRectFilled(ImVec2(ia.x - ui, ia.y - ui), ImVec2(ib.x + ui, ib.y + ui), IM_COL32(0, 0, 0, 120));
                        dl->AddImage((ImTextureID)tex->Resource, ia, ib);
                    }
                    else
                    {
                        dl->AddRectFilled(ia, ib, IM_COL32(42, 34, 24, 210));
                    }
                    dl->AddRect(ia, ib, IM_COL32(156, 128, 82, 120), 0.f, 0, ui);
                    if (imageHovered)
                    {
                        Gw2Ui::Tooltip("Open image");
                        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                            OpenLightbox(im.url);
                    }
                    y += ih;
                    if (!im.caption.empty())
                    {
                        Gw2Ui::LabelDL(dl, ImVec2(p.x + pad, y + 2.f * ui), ImVec2(p.x + w - pad, y + captionH),
                                       im.caption.c_str(), Gw2Ui::HAlign::Center, Gw2Ui::VAlign::Middle,
                                       IM_COL32(206, 198, 178, 255), true, nullptr, 14.f, bannerW);
                        y += captionH;
                    }
                    y += 8.f * ui;
                }
            }

            // Label rows (Levels / Type / Within / ...).
            if (!rows.empty())
            {
                y += 12.f * ui;
                const float rowsTop = y;
                const float sepX = std::floor(p.x + sepLocalX);
                if (!stacked)
                    dl->AddRectFilled(ImVec2(sepX - ui, rowsTop + 2.f * ui), ImVec2(sepX + ui, rowsTop + rowsH - 2.f * ui),
                                  IM_COL32(196, 72, 24, 235));
                for (int ri = 0; ri < (int)rows.size(); ++ri)
                {
                    const Wiki::NativeRailRow &row = rows[ri];
                    const auto &layout = layouts[ri];
                    const float rowH = layout.height;
                    const ImVec2 ra(p.x + ui, y);
                    const ImVec2 rb(p.x + w - ui, y + rowH);
                    if (ri & 1)
                        dl->AddRectFilled(ra, rb, IM_COL32(0, 0, 0, 22));

                    const float labelH = stacked ? layout.labelHeight : rowH - 6.f * ui;
                    const ImVec2 labelPos(p.x + pad, y + 3.f * ui);
                    Gw2Ui::LabelDL(dl, labelPos, ImVec2(labelPos.x + labelW, labelPos.y + labelH),
                                   row.label.c_str(), stacked ? Gw2Ui::HAlign::Left : Gw2Ui::HAlign::Right, Gw2Ui::VAlign::Middle,
                                   Gw2Ui::kTextSelected, true, nullptr, kRailLabelFs, labelW, 1.1f);

                    const float vy = y + 4.f * ui + (stacked ? labelH + 3.f * ui : 0.f);
                    ImGui::PushID(ri);
                    DrawRailValues(app, row, layout, {p.x + valueLocalX, vy}, valueW, page.expanded);
                    ImGui::PopID();
                    y += rowH;
                }
            }
        }

        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(w, panelH));
    }

    PageRenderState PreparePage(const Wiki::Page &page)
    {
        PageRenderState s_page;
        if (page.html.empty())
            return s_page;
        const auto &title = page.displayTitle.empty() ? page.title : page.displayTitle;
        auto sanitized = Wiki::SanitizeArticleHtml(page.html, title);
        s_page.nativeRail = Wiki::BuildNativeRail(sanitized.railHtml, title);
        s_page.article = Wiki::ArticleRenderer(std::move(sanitized.articleHtml), Wiki::BuildTyrianWikiCss(page.css));

        // Warm every image this page will draw NOW, in parallel on the ImageCache worker pool,
        // so they download BEFORE litehtml's first layout asks per-<img> -- removes the first-paint blank.
        for (const std::string &u : sanitized.imageUrls)
            Wiki::Images::Prefetch(u);
        Wiki::Images::Prefetch(s_page.nativeRail.imageUrl);
        for (const Wiki::NativeRailImage &im : s_page.nativeRail.images)
            Wiki::Images::Prefetch(im.url);
        for (const Wiki::NativeRailStat &st : s_page.nativeRail.stats)
            Wiki::Images::Prefetch(st.iconUrl);
        return s_page;
    }

    void DeliverRequests(App &app)
    {
        for (auto &tab : s_tabs)
        {
            auto &nav = tab.nav;
            nav.ResolveSearch(app.wiki);
            if (nav.Deliver([&](Wiki::Page &&page) {
                    auto render = PreparePage(page);
                    render.pendingAnchor = nav.target.fragment;
                    if (nav.action == Wiki::Navigation::Refresh)
                        render.expanded = tab.render.expanded;
                    tab.render = std::move(render);
                    tab.page = std::move(page);
                }))
                s_tabsDirty = true;
        }
    }

    float ClampFloat(float v, float lo, float hi)
    {
        if (hi < lo)
            return lo;
        return std::clamp(v, lo, hi);
    }

    float LibraryListHeight(const std::vector<std::string> &values)
    {
        const float ui = Gw2Ui::GlobalScale();
        const size_t rows = values.empty() ? 1u : std::min<size_t>(values.size(), 12u);
        return 20.f * ui + (values.empty() ? 18.f * ui : rows * 26.f * ui);
    }

    void AddLibraryWidth(float &width, const std::vector<std::string> &values)
    {
        for (size_t i = 0; i < values.size() && i < 12; ++i)
            width = std::max(width, Gw2Ui::MeasureWidth(values[i].c_str(), 16.f) + 38.f * Gw2Ui::GlobalScale());
    }

    float LibraryPopupWidth(App &app, float maxW)
    {
        const float ui = Gw2Ui::GlobalScale();
        float width = 360.f * ui;
        AddLibraryWidth(width, app.wiki.Bookmarks());
        AddLibraryWidth(width, app.wiki.History());
        return ClampFloat(width, std::min(360.f * ui, maxW), maxW);
    }

    float LibraryPopupHeight(App &app)
    {
        const float ui = Gw2Ui::GlobalScale();
        return 22.f * ui +
               LibraryListHeight(app.wiki.Bookmarks()) + 6.f * ui +
               LibraryListHeight(app.wiki.History()) + 10.f * ui;
    }

    void DrawLibraryList(App &app, const char *title, const std::vector<std::string> &values)
    {
        ImGui::PushID(title);
        Gw2Ui::Label(title, Gw2Ui::kTextSelected, true, nullptr, 16.f, 1.4f);
        if (values.empty())
        {
            Gw2Ui::Label("None yet.", Gw2Ui::kTextDim, false, nullptr, 14.f);
            ImGui::PopID();
            return;
        }
        for (size_t i = 0; i < values.size() && i < 12; ++i)
        {
            ImGui::PushID((int)i);
            if (Gw2Ui::MenuItem(values[i].c_str(), false, 26.f * Gw2Ui::GlobalScale(), (int)i))
            {
                OpenTitle(app, values[i]);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }

    void DrawLibraryPopup(App &app)
    {
        if (s_libraryOpen)
        {
            ImGui::OpenPopup("##wikiLibrary");
            s_libraryOpen = false;
        }
        if (s_libraryAnchorValid)
        {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            const float ui = Gw2Ui::GlobalScale();
            const ImVec2 boundsMin(8.f * ui, 8.f * ui);
            const ImVec2 boundsMax(std::max(8.f * ui, display.x - 8.f * ui), std::max(8.f * ui, display.y - 8.f * ui));
            const float boundsW = std::max(260.f * ui, boundsMax.x - boundsMin.x);
            const float boundsH = std::max(180.f * ui, boundsMax.y - boundsMin.y);
            const float popupW = LibraryPopupWidth(app, std::min(560.f * ui, boundsW));
            const float desiredH = LibraryPopupHeight(app);
            const float maxPopupH = std::min(620.f * ui, boundsH);
            const float belowH = std::max(0.f, boundsMax.y - s_libraryAnchorMax.y - 4.f * ui);
            const float aboveH = std::max(0.f, s_libraryAnchorMin.y - boundsMin.y - 4.f * ui);
            const bool placeAbove = belowH < std::min(desiredH, 260.f * ui) && aboveH > belowH;
            const float availableH = std::max(140.f * ui, placeAbove ? aboveH : belowH);
            const float popupH = ClampFloat(std::min(desiredH, std::min(maxPopupH, availableH)), 140.f * ui, maxPopupH);

            const float x = ClampFloat(s_libraryAnchorMax.x - popupW, boundsMin.x, boundsMax.x - popupW);
            float y = placeAbove ? s_libraryAnchorMin.y - popupH - 4.f * ui : s_libraryAnchorMax.y + 4.f * ui;
            y = ClampFloat(y, boundsMin.y, boundsMax.y - popupH);

            ImGui::SetNextWindowPos(ImVec2(std::floor(x), std::floor(y)), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(std::floor(popupW), std::floor(popupH)), ImGuiCond_Always);
        }
        if (ImGui::BeginPopup("##wikiLibrary"))
        {
            DrawLibraryList(app, "Bookmarks", app.wiki.Bookmarks());
            ImGui::Dummy(ImVec2(1.f, 6.f));
            DrawLibraryList(app, "History", app.wiki.History());
            ImGui::EndPopup();
        }
    }

    void DrawExternalPrompt()
    {
        if (s_externalPromptRequested)
        {
            ImGui::OpenPopup("Open external wiki link?");
            s_externalPromptRequested = false;
        }
        if (ImGui::BeginPopupModal("Open external wiki link?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            const ImVec2 hp = ImGui::GetCursorScreenPos();
            Render::DrawGlyph(ImGui::GetWindowDrawList(), ImVec2(hp.x + 9.f, hp.y + 11.f), 18.f,
                              Render::Glyph::ExternalLink, Gw2Ui::kTextSelected);
            ImGui::Indent(24.f);
            Gw2Ui::Label("External link", Gw2Ui::kTextSelected, true, nullptr, 18.f, 1.6f);
            ImGui::Unindent(24.f);
            const float scale = Gw2Ui::GlobalScale();
            const auto display = ImGui::GetIO().DisplaySize;
            const float width = std::min(520.f * scale, std::max(1.f, display.x - 60.f * scale));
            Gw2Ui::LabelWrapped("This link opens outside the reader.", Gw2Ui::kTextSub, false, nullptr, 16.f, width);
            const float height = Gw2Ui::MeasureWrappedHeight(s_externalUrl.c_str(), 14.f, width);
            const float maxHeight = display.y * .35f;
            if (height > maxHeight)
            {
                ImGui::BeginChild("##linkPreview", {width, maxHeight}, false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
                Gw2Ui::LabelWrapped(s_externalUrl.c_str(), IM_COL32(135, 190, 255, 255), false, nullptr, 14.f);
                ImGui::EndChild();
            }
            else
                Gw2Ui::LabelWrapped(s_externalUrl.c_str(), IM_COL32(135, 190, 255, 255), false, nullptr, 14.f, width);
            ImGui::Dummy(ImVec2(1.f, 8.f * scale));
            if (Gw2Ui::ActionButton("Open browser", 130.f, 28.f, Gw2Ui::ActionButtonVariant::Primary))
            {
                OpenBrowser(s_externalUrl);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0.f, 8.f);
            if (Gw2Ui::ActionButton("Copy link", 110.f, 28.f))
            {
                SetClipboard(s_externalUrl);
                ViewerAlert("Copied wiki link.");
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0.f, 8.f);
            if (Gw2Ui::ActionButton("Cancel", 90.f, 28.f))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    bool DrawTextActionAt(const char *label, float x, float y, float w, float h,
                          Gw2Ui::ActionButtonVariant variant = Gw2Ui::ActionButtonVariant::Normal,
                          const char *tooltip = nullptr, bool disabled = false)
    {
        ImGui::SetCursorScreenPos(ImVec2(std::floor(x), std::floor(y)));
        return Gw2Ui::ActionButtonPx(label, w, h, variant, tooltip, disabled);
    }

    bool DrawIconActionAt(const char *id, float x, float y, float w, float h,
                          const char *tooltip, bool disabled,
                          Render::Glyph glyph, Render::GlyphStyle style = {},
                          Gw2Ui::ActionButtonVariant variant = Gw2Ui::ActionButtonVariant::Normal)
    {
        ImGui::SetCursorScreenPos(ImVec2(std::floor(x), std::floor(y)));
        const Gw2Ui::ActionButtonResult r = Gw2Ui::ActionButtonFramePx(id, ImVec2(w, h), variant, disabled, tooltip);
        const ImU32 col = disabled                ? IM_COL32(120, 110, 90, 150)
                          : (r.hovered || r.held) ? Gw2Ui::kTextSelected
                                                  : Gw2Ui::kGold;
        style.disabled = disabled;
        const float glyphSize = std::min(w, h) * 0.68f;
        Render::DrawGlyph(ImGui::GetWindowDrawList(),
                          ImVec2((r.min.x + r.max.x) * 0.5f, (r.min.y + r.max.y) * 0.5f),
                          glyphSize, glyph, col, style);
        return r.clicked;
    }

    // Bookmarks / History tab body: a full-window list; clicking a row opens it and jumps to the Wiki tab.
    void DrawListTab(App &app, const char *title, const std::vector<std::string> &values, const char *emptyMsg)
    {
        ImGui::Dummy(ImVec2(1.f, 6.f));
        Gw2Ui::SectionHeader(title, nullptr, 18.f, Gw2Ui::kTextSelected, false);
        ImGui::Dummy(ImVec2(1.f, 6.f));
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::BeginChild("##wikiListTab", ImVec2(avail.x, std::max(60.f, avail.y)), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        if (values.empty())
            Gw2Ui::EmptyState(title, emptyMsg);
        else
            for (size_t i = 0; i < values.size(); ++i)
            {
                ImGui::PushID((int)i);
                if (Gw2Ui::MenuItem(values[i].c_str(), false, 30.f, (int)i))
                {
                    OpenTitle(app, values[i]);
                    s_activeTab = 0;
                }
                ImGui::PopID();
            }
        ImGui::EndChild();
    }

    std::string TabLabel(const WikiTab &tb)
    {
        if (!tb.nav.target.title.empty() && tb.page.html.empty())
            return tb.nav.target.title;
        if (!tb.page.displayTitle.empty())
            return tb.page.displayTitle;
        if (!tb.page.title.empty())
            return tb.page.title;
        return "New tab";
    }
    void SwitchTab(App &app, int i)
    {
        if (i < 0 || i >= (int)s_tabs.size())
            return;
        s_artTab = i;
        s_tabsDirty = true;
        WikiTab &tb = s_tabs[i];
        if (tb.page.html.empty() && !tb.nav.request && tb.nav.error.empty() && !tb.nav.target.title.empty())
            tb.nav.Start(app.wiki, tb.nav.target, Wiki::Navigation::Restore);
    }
    void NewTab(App &)
    {
        s_tabs.push_back(WikiTab{});
        s_tabs.back().uid = s_nextUid++;
        s_artTab = (int)s_tabs.size() - 1;
        s_tabsDirty = true;
        Active().nav.searchOpen = true;
    }
    void CloseTab(App &app, int i)
    {
        if (i < 0 || i >= (int)s_tabs.size())
            return;
        const bool wasActive = (i == s_artTab);
        s_tabs.erase(s_tabs.begin() + i);
        s_tabsDirty = true;
        if (s_tabs.empty())
        {
            s_tabs.push_back(WikiTab{});
            s_tabs.back().uid = s_nextUid++;
        }
        if (i < s_artTab)
            s_artTab--;
        s_artTab = std::clamp(s_artTab, 0, (int)s_tabs.size() - 1);
        if (wasActive)
            SwitchTab(app, s_artTab);
    }
    // Open an article from OUTSIDE the reader (item/fish right-click, OpenWiki). If the active tab already has
    // content, open in a NEW tab so it does not replace what the user is reading; otherwise reuse the blank tab.
    void OpenExternal(App &app, const std::string &titleOrUrl)
    {
        WikiTab &a = Active();
        if (!a.nav.SavedDestination().title.empty() || !Trim(a.nav.query).empty())
            NewTab(app);
        s_activeTab = 0;
        OpenTitle(app, titleOrUrl);
    }
    // The article TAB STRIP. Each tab is the SAME frame primitive as the reader's chrome buttons
    // (Gw2Ui::ActionButtonFrame) so it matches them 1:1 -- square 3px corners, same fill/border/sheen/hover.
    // The active tab uses the Primary variant (the "selected/on" look, exactly like the bookmarked star), plus a
    // kGold underline. Click to switch; the x / middle-click closes; "+" reuses the chrome icon-button helper.
    void DrawTabStrip(App &app)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float ui = Gw2Ui::GlobalScale();
        const float h = 28.f * ui, gap = 6.f * ui, padL = 10.f * ui, closeW = 22.f * ui;
        const float fs = 15.f, maxW = 215.f * ui;
        ImGui::Dummy(ImVec2(1.f, 2.f * ui));
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float x = start.x;
        int switchTo = -1, closeIdx = -1;
        Active(); // Ensure the initial blank tab exists before measuring the strip.
        std::vector<float> widths;
        widths.reserve(s_tabs.size());
        for (const auto &tab : s_tabs)
            widths.push_back(std::min(maxW, padL + Gw2Ui::MeasureWidth(TabLabel(tab).c_str(), fs) + closeW + 4.f * ui));
        const float available = ImGui::GetContentRegionAvail().x;
        const auto range = Gw2Ui::VisibleTabs(widths, s_artTab, available - h - gap, gap, h);
        if (range.overflow)
        {
            Render::GlyphStyle left;
            left.mirrorX = true;
            if (DrawIconActionAt("##wtPrev", x, start.y, h, h, "Previous tab", s_artTab == 0, Render::Glyph::CaretRight, left))
                switchTo = s_artTab - 1;
            x += h + gap;
        }
        for (int i = range.first; i < range.end; ++i)
        {
            const float tw = std::min(range.maxWidth, widths[i]);
            const auto title = TabLabel(s_tabs[i]);
            const auto lbl = Gw2Ui::Ellipsize(title, fs, tw - padL - closeW);
            const bool active = (i == s_artTab);
            ImGui::PushID(int(s_tabs[i].uid));
            ImGui::SetCursorScreenPos(ImVec2(std::floor(x), std::floor(start.y)));
            const Gw2Ui::ActionButtonResult r = Gw2Ui::ActionButtonFramePx(
                "##wt", ImVec2(tw, h),
                active ? Gw2Ui::ActionButtonVariant::Primary : Gw2Ui::ActionButtonVariant::Normal, false, nullptr);
            const bool hot = r.hovered || r.held;
            const ImU32 txt = (active || hot) ? Gw2Ui::kTextSelected : IM_COL32(214, 196, 150, 255);
            Gw2Ui::LabelDL(dl, ImVec2(r.min.x + padL, r.min.y), ImVec2(r.max.x - closeW, r.max.y), lbl.c_str(),
                           Gw2Ui::HAlign::Left, Gw2Ui::VAlign::Middle, txt, true, nullptr, fs);
            if (active) // active underline (kGold), square -- the selected-tab cue on top of the Primary frame
                dl->AddRectFilled(ImVec2(r.min.x + 2.f * ui, r.max.y - 2.f * ui), ImVec2(r.max.x - 2.f * ui, r.max.y), Gw2Ui::kGold, 0.f);
            // close x inside the frame (right). One button (the frame); the x is a region check, not a 2nd item.
            const bool overX = r.hovered && ImGui::IsMouseHoveringRect(ImVec2(r.max.x - closeW, r.min.y), ImVec2(r.max.x, r.max.y));
            Render::DrawGlyph(dl, ImVec2(r.max.x - closeW * 0.5f, (r.min.y + r.max.y) * 0.5f), 11.f * ui, Render::Glyph::Cross,
                              overX ? Gw2Ui::kTextSelected : IM_COL32(168, 150, 110, 220), {});
            if (r.hovered && !overX && lbl != title) Gw2Ui::Tooltip(title.c_str());
            const bool midClose = r.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
            if (midClose || (r.clicked && overX))
                closeIdx = i;
            else if (r.clicked)
                switchTo = i;
            ImGui::PopID();
            x += tw + gap;
        }
        if (range.overflow)
        {
            x = start.x + available - 2.f * h - gap;
            if (DrawIconActionAt("##wtNext", x, start.y, h, h, "Next tab", s_artTab + 1 == int(s_tabs.size()), Render::Glyph::CaretRight))
                switchTo = s_artTab + 1;
            x += h + gap;
        }
        const bool addTab = DrawIconActionAt("##wtAdd", x, start.y, h, h, "New tab", false, Render::Glyph::Plus);
        if (closeIdx >= 0)
            CloseTab(app, closeIdx);
        else if (switchTo >= 0)
            SwitchTab(app, switchTo);
        if (addTab)
            NewTab(app);
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + h + 6.f * ui));
    }

    void DrawTopBar(App &app)
    {
        WikiTab &t = Active(); // the active article tab (its cached page + back/forward)
        const float ui = Gw2Ui::GlobalScale();
        const float yPad = 2.f * ui;
        ImGui::Dummy(ImVec2(1.f, yPad));
        const ImVec2 rowStart = ImGui::GetCursorScreenPos();
        const float rowAvailW = ImGui::GetContentRegionAvail().x;
        const float buttonH = 28.f * ui;
        const float searchH = Gw2Ui::InputBoxHeight();
        const float rowH = std::max(buttonH, searchH);
        const float gap = 6.f * ui;
        const float majorGap = 10.f * ui;
        const float navW = 36.f * ui;
        const float goW = 54.f * ui;
        const float iconW = 32.f * ui;
        const float rightEdge = rowStart.x + rowAvailW;
        const float navClusterW = navW + gap + navW + majorGap;
        const float actionClusterW = iconW + gap + iconW + majorGap + iconW + gap + iconW;
        const float minSearchW = 220.f * ui;
        const float pctW = std::max(64.f * ui, Gw2Ui::ActionButtonSize("200%").x);
        const float zoomW = 3.f * iconW + pctW + 3.f * gap;
        const float controlsW = navClusterW + actionClusterW + majorGap + zoomW;
        const bool stacked = rowAvailW < controlsW + minSearchW + gap + goW + gap;
        const bool zoomRow = rowAvailW < controlsW;
        const bool actionsRow = rowAvailW < navClusterW + actionClusterW;

        auto drawNav = [&](float x, float y)
        {
            Render::GlyphStyle backStyle;
            backStyle.mirrorX = true; // CaretRight mirrored -> points left
            if (DrawIconActionAt("##wikiBack", x, y, navW, buttonH, "Back", t.nav.back.empty(),
                                 Render::Glyph::CaretRight, backStyle))
                t.nav.Start(app.wiki, t.nav.back.back(), Wiki::Navigation::Back);
            x += navW + gap;
            if (DrawIconActionAt("##wikiFwd", x, y, navW, buttonH, "Forward", t.nav.forward.empty(),
                                 Render::Glyph::CaretRight))
                t.nav.Start(app.wiki, t.nav.forward.back(), Wiki::Navigation::Forward);
        };

        auto drawActions = [&](float x, float y)
        {
            const bool hasPage = !t.page.html.empty();
            if (DrawIconActionAt("##wikiRefresh", x, y, iconW, buttonH, "Refresh this article", !hasPage,
                                 Render::Glyph::Refresh))
            {
                t.nav.Start(app.wiki, t.nav.current, Wiki::Navigation::Refresh);
            }
            x += iconW + gap;

            const bool bookmarked = app.wiki.IsBookmarked(t.page.title);
            Render::GlyphStyle starStyle;
            starStyle.filled = bookmarked;
            if (DrawIconActionAt("##wikiBookmark", x, y, iconW, buttonH, bookmarked ? "Remove bookmark" : "Bookmark this article",
                                 !hasPage, Render::Glyph::Star, starStyle,
                                 bookmarked ? Gw2Ui::ActionButtonVariant::Primary : Gw2Ui::ActionButtonVariant::Normal))
                app.wiki.ToggleBookmark(t.page.title);
            x += iconW + majorGap;

            if (DrawIconActionAt("##wikiBrowser", x, y, iconW, buttonH, "Open current page in your browser",
                                 t.page.canonicalUrl.empty(), Render::Glyph::Globe))
                OpenBrowser(WithFragment(t.page.canonicalUrl, t.nav.current.fragment));
            x += iconW + gap;

            if (DrawIconActionAt("##wikiLibrary", x, y, iconW, buttonH, "Bookmarks / Recent / History", false, Render::Glyph::Book))
            {
                s_libraryOpen = true;
                s_libraryAnchorMin = ImGui::GetItemRectMin();
                s_libraryAnchorMax = ImGui::GetItemRectMax();
                s_libraryAnchorValid = true;
            }
        };

        auto drawZoom = [&](float x, float y)
        {
            namespace Scale = Gw2Ui::Scale;
            auto &zoom = app.config.wikiZoom;
            const int index = Scale::Index(zoom.Effective(app.config.uiScale));
            auto set = [&](float scale)
            {
                zoom.Set(scale);
                app.settingsDirty = true;
            };
            if (DrawIconActionAt("##zoomOut", x, y, iconW, buttonH, "Zoom out", index == 0, Render::Glyph::Minus))
                set(Scale::Value(index - 1));
            x += iconW + gap;
            if (DrawTextActionAt(Scale::Labels()[index], x, y, pctW, buttonH, Gw2Ui::ActionButtonVariant::Normal,
                                 "Reset wiki content to 100%"))
                set(1.f);
            x += pctW + gap;
            if (DrawIconActionAt("##zoomIn", x, y, iconW, buttonH, "Zoom in", index == Scale::Count - 1, Render::Glyph::Plus))
                set(Scale::Value(index + 1));
            x += iconW + gap;
            const char *tip = zoom.follow ? "Following global UI scale. Click to use independent wiki zoom."
                                          : "Independent wiki zoom. Click to follow global UI scale.";
            ImGui::SetCursorScreenPos({std::floor(x), std::floor(y)});
            if (Gw2Ui::SelectableChip("##wikiFollow", zoom.follow, {iconW, buttonH}, nullptr, 14.f, tip,
                                      [&](ImDrawList *dl, ImVec2 center, float size)
                                      { Render::DrawGlyph(dl, center, size, Render::Glyph::Sync,
                                                          zoom.follow ? Gw2Ui::kGold : Gw2Ui::kTextSub); }))
            {
                zoom.Follow(!zoom.follow, app.config.uiScale);
                app.settingsDirty = true;
            }
        };

        // Place each cluster once. Narrow windows move whole clusters to the next row.
        const float pitch = rowH + 4.f * ui;
        const float btnY = rowStart.y + (rowH - buttonH) * 0.5f;
        const float actionsX = rightEdge - actionClusterW - (zoomRow ? 0.f : majorGap + zoomW);
        drawNav(rowStart.x, btnY);
        drawActions(actionsX, btnY + (actionsRow ? pitch : 0.f));
        DrawLibraryPopup(app);
        drawZoom(rightEdge - zoomW, btnY + (int(actionsRow) + int(zoomRow)) * pitch);

        const float searchX = rowStart.x + (stacked ? 0.f : navClusterW);
        const float searchY = rowStart.y + (int(stacked) + int(actionsRow) + int(zoomRow)) * pitch;
        const float goX = (stacked ? rightEdge : actionsX - gap) - goW;
        ImGui::SetCursorScreenPos({std::floor(searchX), std::floor(searchY + (rowH - searchH) * 0.5f)});
        if (Gw2Ui::SearchBox("##wikiSearch", t.nav.query, sizeof(t.nav.query), std::max(1.f, goX - gap - searchX),
                             "Search the Guild Wars 2 Wiki..."))
        {
            t.nav.editedAt = ImGui::GetTime();
            t.nav.CloseSearch();
            t.nav.searchOpen = true;
        }
        if (DrawTextActionAt("Go", goX, searchY + (rowH - buttonH) * 0.5f, goW, buttonH, Gw2Ui::ActionButtonVariant::Primary))
            SubmitSearchOrOpen(app);
        const std::string q = Trim(t.nav.query);
        if (t.nav.searchOpen && !t.nav.search && q.size() >= 2 && !Wiki::IsArticleUrl(q) &&
            ImGui::GetTime() - t.nav.editedAt > 0.35)
            t.nav.Search(app.wiki, q, false);
        ImGui::SetCursorScreenPos(ImVec2(rowStart.x, searchY + rowH));
    }

    void DrawSearchPanel(App &app)
    {
        auto &nav = Active().nav;
        const std::string q = Trim(nav.query);
        if (!nav.searchOpen || q.size() < 2)
            return;

        const auto search = nav.search;
        const float ui = Gw2Ui::GlobalScale();
        const float panelH = 170.f * ui;
        ImGui::BeginChild("##wikiSearchResults", ImVec2(ImGui::GetContentRegionAvail().x, panelH), true,
                          ImGuiWindowFlags_AlwaysVerticalScrollbar);
        Gw2Ui::SectionHeader("Search results", nullptr, 16.f, Gw2Ui::kTextSelected, false);

        if (search && search->Loading())
        {
            Gw2Ui::Label("Searching...", Gw2Ui::kTextSub, false, nullptr, 16.f);
        }
        else if (!search)
        {
            Gw2Ui::Label("Type to search or press Go.", Gw2Ui::kTextSub, false, nullptr, 16.f);
        }
        else if (search->status != Wiki::RequestStatus::Success)
        {
            Gw2Ui::LabelWrapped(search->error.empty() ? "Search cancelled." : search->error.c_str(), Gw2Ui::kTextSub, false, nullptr, 16.f);
            if (Gw2Ui::ActionButton("Retry")) nav.Search(app.wiki, q, nav.submit, true);
        }
        else if (search->value.empty())
        {
            Gw2Ui::Label("No matching wiki articles.", Gw2Ui::kTextDim, false, nullptr, 16.f);
        }
        else
        {
            const auto &results = search->value;
            for (size_t i = 0; i < results.size(); ++i)
            {
                ImGui::PushID((int)i);
                if (Gw2Ui::MenuItem(results[i].title.c_str(), false, 28.f * ui, (int)i))
                    OpenTitle(app, results[i].title);
                if (!results[i].snippet.empty())
                {
                    ImGui::Indent(12.f * ui);
                    Gw2Ui::LabelWrapped(results[i].snippet.c_str(), Gw2Ui::kTextSub, false, nullptr, 14.f);
                    ImGui::Unindent(12.f * ui);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::Dummy(ImVec2(1.f, 6.f));
    }

    void DrawRail(App &app, float railW, float height)
    {
        WikiTab &t = Active();
        const float ui = app.config.wikiZoom.Effective(app.config.uiScale);
        Gw2Ui::PushTextScale(ui / Gw2Ui::GlobalScale());
        ImGui::PushID(int(t.uid));
        ImGui::BeginChild("##wikiRail", ImVec2(railW, height), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        if (t.render.newRail)
        {
            ImGui::SetScrollY(0);
            t.render.newRail = false;
        }
        const ImVec2 railCursor = ImGui::GetCursorScreenPos();
        const float railAvailW = ImGui::GetContentRegionAvail().x;
        const float laneW = std::max(1.f, railAvailW - 4.f * ui);
        if (!t.page.html.empty())
        {
            DrawNativeRail(app, t.render, laneW);
            ImGui::SetCursorScreenPos(ImVec2(railCursor.x, ImGui::GetCursorScreenPos().y));
            ImGui::Dummy(ImVec2(1.f, 8.f * ui));
        }
        ImGui::SetCursorScreenPos(ImVec2(railCursor.x, ImGui::GetCursorScreenPos().y));
        if (Gw2Ui::BeginCard("##wikiTocCard", laneW, IM_COL32(0, 0, 0, 62), IM_COL32(155, 128, 82, 105)))
        {
            Gw2Ui::SectionHeader("Contents", nullptr, 16.f, Gw2Ui::kTextSelected, false);
            ImGui::Dummy(ImVec2(1.f, 3.f * ui));

            const float cardLeft = ImGui::GetCursorScreenPos().x;
            const float cardRight = cardLeft + Gw2Ui::CardInnerWidth();
            const Wiki::Page &page = t.page;
            if (page.sections.empty())
            {
                Gw2Ui::Label("No sections.", Gw2Ui::kTextDim, false, nullptr, 14.f);
            }
            else
            {
                for (size_t i = 0; i < page.sections.size(); ++i)
                {
                    const Wiki::Section &sec = page.sections[i];
                    const float indent = (float)std::max(0, sec.level - 2) * 14.f * ui;
                    const float rowLeft = cardLeft + std::min(indent, (cardRight - cardLeft) * 0.35f);
                    const float rowRight = cardRight;
                    // Wrap long entries (e.g. "Ascalon Explorer achievement") to the card's inner width instead of
                    // bleeding past the border. fontSize 0 == the same default size LabelDL uses, so MeasureWrappedHeight
                    // matches the draw exactly; the row grows to fit the wrapped text.
                    const float textW = std::max(1.f, rowRight - rowLeft);
                    const float textH = Gw2Ui::MeasureWrappedHeight(sec.line.c_str(), 0.f, textW);
                    const float rowH = std::max(24.f * ui, std::ceil(textH) + 6.f * ui);
                    const float y = ImGui::GetCursorScreenPos().y;
                    ImGui::PushID((int)i);
                    ImGui::SetCursorScreenPos(ImVec2(rowLeft, y));
                    const bool clicked = ImGui::InvisibleButton("##wikiTocItem", ImVec2(textW, rowH));
                    const bool hovered = ImGui::IsItemHovered();
                    Gw2Ui::RowBackground(ImVec2(rowLeft, y), ImVec2(rowRight, y + rowH), hovered, false, ImGui::GetID("##wikiTocItem"), (int)i);
                    Gw2Ui::LabelDL(ImGui::GetWindowDrawList(), ImVec2(rowLeft, y), ImVec2(rowRight, y + rowH),
                                   sec.line.c_str(), Gw2Ui::HAlign::Left, Gw2Ui::VAlign::Middle,
                                   IM_COL32(255, 255, 255, 255), true, nullptr, 0.f, textW);
                    ImGui::PopID();
                    if (clicked)
                        JumpToSection(t, sec.anchor);
                }
            }
            Gw2Ui::EndCard();
        }
        ImGui::EndChild();
        ImGui::PopID();
        Gw2Ui::PopTextScale();
    }

    void DrawArticle(App &app, float width, float height, float zoom, bool resizing)
    {
        WikiTab &t = Active();
        char childId[24];
        std::snprintf(childId, sizeof(childId), "##wikiArt%u", t.uid); // per-tab scroll memory
        // Paint the surface used when compositing translucent article and table backgrounds.
        const auto bg = Wiki::ArticleBackground;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(bg.red, bg.green, bg.blue, bg.alpha));
        const bool visible = ImGui::BeginChild(childId, ImVec2(width, height), false,
                                               ImGuiWindowFlags_AlwaysVerticalScrollbar | ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        struct ChildScope { ~ChildScope() { ImGui::EndChild(); } } child;
        if (!visible)
            return;
        const Wiki::Page &page = t.page;
        if (t.nav.request && page.html.empty())
        {
            Gw2Ui::EmptyState("Loading wiki article", t.nav.target.title.c_str());
        }
        else if (!t.nav.error.empty() && page.html.empty())
        {
            Gw2Ui::EmptyState("Could not load article", t.nav.target.title.c_str());
        }
        else if (t.render.article.HasContent())
        {
            // Measure inside the child after the rail, divider and scrollbars have taken their space.
            ImVec2 viewport = ImGui::GetContentRegionAvail();
            viewport.x -= 2.f * Gw2Ui::GlobalScale();
            DrawLiteDocument(t.render, viewport, zoom, resizing, app);
            if (t.nav.request)
            {
                const ImVec2 p = ImGui::GetWindowPos();
                const ImVec2 s = ImGui::GetWindowSize();
                Gw2Ui::LabelDL(ImGui::GetWindowDrawList(), ImVec2(p.x, p.y + 8.f), ImVec2(p.x + s.x - 18.f, p.y + 36.f),
                               t.nav.action == Wiki::Navigation::Refresh ? "Refreshing..." : "Loading...", Gw2Ui::HAlign::Right, Gw2Ui::VAlign::Middle,
                               Gw2Ui::kTextSelected, true, nullptr, 14.f, 0.f, 1.4f);
            }
        }
        else
        {
            Gw2Ui::EmptyState("Guild Wars 2 Wiki", "Search for an article to open it here.");
        }
    }

    std::string FileNameFromUrl(const std::string &url)
    {
        const size_t slash = url.find_last_of('/');
        std::string name = slash == std::string::npos ? url : url.substr(slash + 1);
        for (char &c : name)
            if (c == '_')
                c = ' ';
        return name;
    }

    void DrawLightbox()
    {
        if (s_lightboxUrl.empty())
            return;

        const ImVec2 windowMin = ImGui::GetWindowPos();
        const ImVec2 windowSize = ImGui::GetWindowSize();
        const ImVec2 windowMax(windowMin.x + windowSize.x, windowMin.y + windowSize.y);
        ImGui::SetNextWindowPos(windowMin, ImGuiCond_Always);
        ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.f);
        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings;
        if (!ImGui::Begin("##wikiLightboxOverlay", nullptr, flags))
        {
            ImGui::End();
            return;
        }

        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float margin = 28.f;
        const ImVec2 panelMin(std::floor(windowMin.x + margin), std::floor(windowMin.y + margin));
        const ImVec2 panelMax(std::floor(windowMax.x - margin), std::floor(windowMax.y - margin));
        const ImVec2 closeMin(panelMax.x - 86.f, panelMin.y + 10.f);
        const ImVec2 closeMax(closeMin.x + 72.f, closeMin.y + 26.f);
        const bool closeHovered = ImGui::IsMouseHoveringRect(closeMin, closeMax, true);

        if (!closeHovered)
        {
            ImGui::SetCursorScreenPos(windowMin);
            ImGui::InvisibleButton("##wikiLightboxBlocker", windowSize);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape))
            s_lightboxUrl.clear();
        if (s_lightboxUrl.empty())
        {
            ImGui::End();
            return;
        }

        dl->PushClipRect(windowMin, windowMax, true);
        dl->AddRectFilled(windowMin, windowMax, IM_COL32(0, 0, 0, 180));
        dl->AddRectFilled(panelMin, panelMax, IM_COL32(10, 12, 12, 235), 4.f);
        dl->AddRect(panelMin, panelMax, IM_COL32(164, 128, 61, 210), 4.f, 0, 1.f);

        const auto *tex = Wiki::Images::Get(s_lightboxUrl, true);
        const float titleH = 42.f;
        const float pad = 16.f;
        Gw2Ui::LabelDL(dl, ImVec2(panelMin.x + pad, panelMin.y + 9.f), ImVec2(panelMax.x - 96.f, panelMin.y + titleH),
                       FileNameFromUrl(s_lightboxUrl).c_str(), Gw2Ui::HAlign::Left, Gw2Ui::VAlign::Middle,
                       Gw2Ui::kTextSelected, true, nullptr, 18.f, 0.f, 1.4f);

        if (tex && tex->Resource && tex->Width > 0 && tex->Height > 0)
        {
            const float maxW = std::max(1.f, panelMax.x - panelMin.x - pad * 2.f);
            const float maxH = std::max(1.f, panelMax.y - panelMin.y - titleH - pad * 2.f);
            const float scale = std::min(maxW / (float)tex->Width, maxH / (float)tex->Height);
            const float drawScale = std::min(1.f, std::max(0.01f, scale));
            const ImVec2 imageSize(std::floor((float)tex->Width * drawScale), std::floor((float)tex->Height * drawScale));
            const ImVec2 imageMin(std::floor(panelMin.x + (panelMax.x - panelMin.x - imageSize.x) * 0.5f),
                                  std::floor(panelMin.y + titleH + (panelMax.y - panelMin.y - titleH - imageSize.y) * 0.5f));
            const ImVec2 imageMax(imageMin.x + imageSize.x, imageMin.y + imageSize.y);
            dl->AddRectFilled(ImVec2(imageMin.x - 1.f, imageMin.y - 1.f), ImVec2(imageMax.x + 1.f, imageMax.y + 1.f),
                              IM_COL32(0, 0, 0, 180));
            dl->AddImage((ImTextureID)tex->Resource, imageMin, imageMax);
        }
        else
        {
            Gw2Ui::LabelDL(dl, panelMin, panelMax, "Loading image...", Gw2Ui::HAlign::Center, Gw2Ui::VAlign::Middle,
                           Gw2Ui::kTextSub, true, nullptr, 18.f, 0.f, 1.4f);
        }
        dl->PopClipRect();

        ImGui::SetCursorScreenPos(closeMin);
        ImGui::PushID("wikiLightboxClose");
        if (Gw2Ui::ActionButton("Close", 72.f, 26.f))
            s_lightboxUrl.clear();
        ImGui::PopID();
        ImGui::End();
    }
}

namespace Wiki
{
    void OpenReader(App &app)
    {
        app.state.showWiki = true;
    }

    void OpenWiki(App &app, const std::string &titleOrUrl)
    {
        app.state.showWiki = true;
        RequestOpen(titleOrUrl);
    }

    void RequestOpen(const std::string &titleOrUrl)
    {
        if (!titleOrUrl.empty())
            s_pendingOpen = titleOrUrl; // drained by RenderReader (which has App&)
    }

    void RenderReader(App &app)
    {
        // One-time: restore last session's open tabs (BEFORE any external open, so it does not replace them). The
        // active tab loads now so it shows on open; the rest lazy-load on first switch.
        if (!s_tabsRestored)
        {
            s_tabsRestored = true;
            std::vector<std::string> titles;
            int active = 0;
            if (app.wiki.LoadOpenTabs(titles, active) && !titles.empty())
            {
                s_tabs.clear();
                for (const std::string &tt : titles)
                {
                    s_tabs.push_back(WikiTab{});
                    s_tabs.back().uid = s_nextUid++;
                    s_tabs.back().nav.target = ParseDestination(tt); // lazy-load on first switch
                }
                s_artTab = std::clamp(active, 0, (int)s_tabs.size() - 1);
                SwitchTab(app, s_artTab);
            }
        }
        // Apply a deferred App-free open (e.g. an item right-click) before the open-state gate.
        if (!s_pendingOpen.empty())
        {
            const std::string title = s_pendingOpen;
            s_pendingOpen.clear();
            app.state.showWiki = true;
            OpenExternal(app, title);
        }
        if (!app.state.showWiki)
        {
            s_wasOpen = false;
            return;
        }
        const bool justOpened = !s_wasOpen;
        s_wasOpen = true;
        if (justOpened)
        {
            s_prevWinW = app.config.wikiWindowW;
            s_prevWinH = app.config.wikiWindowH;
        }
        bool resizing = false;
        if (Gw2Ui::BeginWindow("Tyrian Codex Wiki", &app.state.showWiki, "Tyrian Codex", "Guild Wars 2 wiki",
                               kWikiTabs, kWikiTabCount, &s_activeTab, &app.config.wikiWindowW, &app.config.wikiWindowH, justOpened,
                               &resizing))
        {
            // The wiki feeds untrusted HTML/CSS through gumbo + litehtml. The outer entry.cpp Render
            // try/catch already guarantees GW2 can't crash; this LOCAL backstop additionally keeps the
            // rest of the overlay (Tray/Dashboard/HUD/Info Panel/Toast) alive when a page throws -- and
            // EndWindow is reached on both paths so ImGui stays balanced. (app.wiki.Pump() runs once per
            // frame in entry.cpp Render, so it is intentionally NOT called again here.)
            try
            {
                DeliverRequests(app);
                if (s_activeTab == 1)
                    DrawListTab(app, "Bookmarks", app.wiki.Bookmarks(), "No bookmarks yet -- open an article and tap the star to add it.");
                else if (s_activeTab == 2)
                    DrawListTab(app, "History", app.wiki.History(), "No history yet -- pages you open appear here.");
                else
                {
                    DrawTabStrip(app);
                    auto &tab = Active();
                    ImGui::PushID(int(tab.uid));
                    DrawTopBar(app);
                    ImGui::Dummy(ImVec2(1.f, 8.f));
                    DrawSearchPanel(app);
                    auto &nav = tab.nav;
                    if (!nav.error.empty())
                    {
                        ImGui::PushID("pageError");
                        const auto message = nav.target.title + " - " + nav.error;
                        if (Gw2Ui::ActionButton("Retry", 78.f)) nav.Start(app.wiki, nav.target, nav.action);
                        ImGui::SameLine();
                        Gw2Ui::LabelWrapped(message.c_str(), Gw2Ui::kTextSub, false, nullptr, 16.f);
                        ImGui::PopID();
                    }
                    ImGui::PopID();

                    float railW = app.config.wikiRailW;
                    const float ui = Gw2Ui::GlobalScale();
                    const float gap = 8.f * ui;
                    const ImVec2 avail = ImGui::GetContentRegionAvail();
                    const float height = std::max(80.f, avail.y);
                    const float zoom = app.config.wikiZoom.Effective(app.config.uiScale);
                    const float railMinW = std::max(kRailMinW * ui, 145.f * zoom + ImGui::GetStyle().ScrollbarSize);
                    const float articleMinW = 360.f * ui;
                    // Half the splitter extends past its center, then a full gap precedes the article.
                    const float dividerW = gap * 2.5f;
                    const bool sideBySide = avail.x >= railMinW + dividerW + articleMinW;

                    if (sideBySide)
                    {
                        const float railMaxW = std::max(railMinW, std::min(avail.x * 0.48f, avail.x - articleMinW - dividerW));
                        railW = std::clamp(railW, railMinW, railMaxW);
                        const float splitterX = ImGui::GetCursorScreenPos().x + railW + gap;

                        DrawRail(app, railW, height);
                        ImGui::SameLine(0.f, gap);
                        bool splitting = false;
                        if (Gw2Ui::VSplitter("##wikiRailSplit", splitterX, ImGui::GetCursorScreenPos().y, height,
                                             &railW, railMinW, railMaxW, &splitting))
                        {
                            app.config.wikiRailW = railW;
                            app.settingsDirty = true;
                        }
                        ImGui::SameLine(0.f, gap);
                        DrawArticle(app, std::max(1.f, ImGui::GetContentRegionAvail().x), height,
                                    zoom, resizing || splitting);
                    }
                    else
                    {
                        const float railH = std::min(std::max(180.f * ui, height * 0.34f), std::min(360.f * ui, height * 0.45f));
                        DrawRail(app, avail.x, railH);
                        ImGui::Dummy(ImVec2(1.f, gap));
                        DrawArticle(app, std::max(120.f * ui, ImGui::GetContentRegionAvail().x),
                                    std::max(80.f * ui, height - railH - gap), zoom, resizing);
                    }

                    DrawLightbox();
                    DrawExternalPrompt();
                }
            }
            catch (...)
            {
                static bool s_loggedWikiDrawError = false;
                if (!s_loggedWikiDrawError && APIDefs)
                {
                    APIDefs->Log(LOGL_CRITICAL, "Tyrian Codex", "Exception while rendering the wiki reader suppressed.");
                    s_loggedWikiDrawError = true;
                }
                Gw2Ui::EmptyState("Could not display this page", "An error occurred while rendering this wiki article.");
            }
            Gw2Ui::EndWindow();
        }
        // Persist a user window-resize: BeginWindow writes the new size back through the config pointers.
        if (std::fabs(app.config.wikiWindowW - s_prevWinW) > 0.5f || std::fabs(app.config.wikiWindowH - s_prevWinH) > 0.5f)
        {
            s_prevWinW = app.config.wikiWindowW;
            s_prevWinH = app.config.wikiWindowH;
            app.settingsDirty = true;
        }
        // Persist the open article tabs (debounced: one write per change, captured after this frame's draw).
        if (s_tabsDirty)
        {
            s_tabsDirty = false;
            std::vector<std::string> titles;
            titles.reserve(s_tabs.size());
            for (const WikiTab &tb : s_tabs)
            {
                const auto &saved = tb.nav.SavedDestination();
                titles.push_back(WithFragment(saved.title, saved.fragment));
            }
            app.wiki.SaveOpenTabs(titles, s_artTab);
        }
        if (!app.state.showWiki)
            s_wasOpen = false;
    }
}
