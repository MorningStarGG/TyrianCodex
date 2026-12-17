#include "Shared.h"
#include "ui/Gw2Ui.h"
#include "ui/gw2ui/Scale.h"
#include "ui/wiki/WikiContainer.h"
#include "ui/wiki/WikiImages.h"
#include "ui/wiki/WikiNativeRail.h"
#include "ui/wiki/WikiHtmlSanitizer.h"
#include "ui/wiki/WikiStyleAdapter.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <utility>

// Use the production sanitizer, CSS cascade, text measurement and painter offline.
NexusLinkData_t *NexusLink = nullptr;
namespace Wiki
{
    ImFont *QuoteFont() { return nullptr; }
    bool IsAllowedImageHost(const std::string &url) { return url.rfind("https://wiki.guildwars2.com/", 0) == 0; }
    std::string DecodeHtmlEntities(const std::string &input) { return input; }
}
namespace Tex
{
    const Texture_t *GetAssetTex(uint32_t) { return nullptr; }
    const Texture_t *GetFileTex(const char *) { return nullptr; }
}
namespace Gw2Ui
{
    float ContentWidth(float width) { return width; }
}
namespace ImageCache
{
    // A distinct texture ID lets the test inspect the actual painted icon in the draw list.
    static int iconId, overlayId;
    static bool ready = false;
    const Texture_t *GetUrl(const char *, const char *url)
    {
        static const Texture_t icon{20, 20, &iconId}, late{260, 42, &iconId}, overlay{300, 1200, &overlayId};
        if (ready && std::strstr(url, "/late.png")) return &late;
        if (Wiki::IsHeaderOverlay(url)) return &overlay;
        return std::strcmp(url, "https://wiki.guildwars2.com/images/shard.png") == 0 ? &icon : nullptr;
    }
    void PrefetchUrl(const char *, const char *) {}
}

namespace
{
    void Check(bool ok, const char *message)
    {
        if (!ok)
            throw std::runtime_error(message);
    }

    using Update = Wiki::ArticleRenderer::Update;
    using Color = litehtml::web_color;
    Color Composite(Color top, Color base)
    {
        const auto a = int(top.alpha);
        return Color((top.red * a + base.red * (255 - a) + 127) / 255,
                     (top.green * a + base.green * (255 - a) + 127) / 255,
                     (top.blue * a + base.blue * (255 - a) + 127) / 255);
    }
    void VerifyText(const litehtml::element::ptr &element, Color bg)
    {
        const auto &style = element->css();
        if (style.get_display() == litehtml::display_none)
            return;
        const auto &background = style.get_bg();
        bg = Composite(background.m_color, bg);
        if (std::any_of(background.m_image.begin(), background.m_image.end(),
                        [](const auto &image) { return !image.is_empty(); }))
        {
            std::string text;
            element->get_text(text);
            if (text.find_first_not_of(" \t\r\n") != std::string::npos)
            {
                Check(background.m_image.size() == 1 && Wiki::IsHeaderOverlay(background.m_image[0].url),
                      "Unmeasured artwork behind text");
                bg = Composite(Color(255, 255, 255, Wiki::HeaderOverlayAlpha), bg);
            }
        }
        for (auto &child : element->children())
        {
            if (!child->is_text())
                VerifyText(child, bg);
            else if (!child->is_space() && style.get_color().alpha)
            {
                Check(Wiki::Contrast(style.get_color(), bg) >= 4.5f, "Insufficient contrast after composition");
                Check(style.line_height().computed_value >= style.get_font_metrics().height, "Line shorter than the font");
            }
        }
    }

    // Inline-block wiki vendor tables need a generated table box around the row group.
    // Even a breakpoint with no matching elements used to remove that box.
    Wiki::ArticleRenderer Vendors()
    {
        auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <h2 id="vendors">Vendors</h2>
            <p id="wide">Available from the following merchants.</p>
            <table class="npc sortable table" id="stock"><tbody>
                <tr><th id="item">Item</th><th id="type">Type</th><th>Rarity</th><th>Level</th>
                    <th>Cost</th><th>Notes</th></tr>
                <tr><td id="first"><img src="/images/test.png" width="18" height="18"> Recipe</td>
                    <td id="second">Recipe sheet</td><td>Exotic</td><td>80</td>
                    <td><table><tr><td id="nested">5</td><td>Shards</td></tr></table></td>
                    <td>Requires the item <a id="link" href="/wiki/Trust">Trust</a>.</td></tr>
                <tr><td id="last">Armour</td><td>Equipment</td><td>Exotic</td><td>80</td>
                    <td>20</td><td>Requires the related collection achievement.</td></tr>
            </tbody></table><h2 id="next">Other sources</h2></div>)HTML", "Vendors");
        return Wiki::ArticleRenderer(page.articleHtml, Wiki::BuildTyrianWikiCss(R"CSS(
            .table { display: inline-block; }
            @media screen and (min-width: 820px) { #unused { color: red; } }
            @media screen and (max-width: 940px) { #wide { display: none; } }
        )CSS"));
    }

    void CheckVendorCells(Wiki::ArticleRenderer &article, bool wide)
    {
        const auto root = article.Document().root();
        auto box = [&](const char *selector)
        {
            auto element = root->select_one(selector);
            Check(element != nullptr, selector);
            auto bounds = element->get_placement();
            Check(bounds.width > 1 && bounds.height > 1, selector);
            return bounds;
        };
        Check((article.Layout().AnchorY("wide") >= 0) == wide, "Incorrect responsive CSS");
        const auto table = box("#stock"), header = box("#item"), first = box("#first"), last = box("#last");
        Check(header.right() <= box("#type").x && first.right() <= box("#second").x,
              "Vendor columns overlap");
        Check(header.bottom() <= first.y && first.bottom() <= last.y && box("#nested").bottom() <= last.y,
              "Vendor rows overlap");
        Check(table.height >= last.bottom() - header.y && box("#next").y >= table.bottom(),
              "Vendor table collapsed into the next section");
        // Inline anchors can have empty boxes. Their text runs own the actual glyph geometry.
        const auto link = root->select_one("#link");
        Check(link && !link->children().empty(), "Missing vendor link");
        const auto text = link->children().front()->get_placement();
        Check(text.width > 1.f && text.x > first.right() && text.y >= first.y && text.bottom() <= last.y,
              "Vendor link misplaced");
    }

    void VendorClicks()
    {
        auto article = Vendors();
        auto &io = ImGui::GetIO();
        float scrollY = 0.f;
        auto frame = [&](float zoom, bool down)
        {
            io.MouseDown[0] = down;
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Vendor clicks");
            const auto update = article.UpdateLayout({380, 120}, zoom, false, scrollY);
            Check(update == Update::Rebuilt || update == Update::Unchanged, "Vendor layout failed");
            const auto anchor = article.Document().root()->select_one("#link");
            Check(anchor && !anchor->children().empty(), "Missing clickable vendor text");
            const auto link = anchor->children().front()->get_placement();
            auto &bridge = article.Bridge();
            const ImVec2 scroll(bridge.Pixels(link.x) - 200.f, bridge.Pixels(link.y) - 40.f);
            Check(scroll.x > 0 && scroll.y > 0, "Link should exercise both scroll offsets");
            const ImVec2 origin(100.f - scroll.x, 100.f - scroll.y);
            io.MousePos = {300.f + bridge.Pixels(link.width * .5f), 140.f + bridge.Pixels(link.height * .5f)};
            Check(article.Draw(origin, scroll, true), "Vendor draw failed");
            Check(bridge.Tooltip() == "https://wiki.guildwars2.com/wiki/Trust", "Wrong vendor tooltip");
            auto url = bridge.TakeClickedUrl();
            ImGui::End();
            ImGui::Render();
            return url;
        };
        Check(frame(1.05f, true).empty(), "Link fired on press");
        Check(frame(1.35f, false).empty(), "A rebuilt document inherited the old click");
        Check(frame(1.35f, true).empty(), "Link fired on press after zoom");
        Check(frame(1.35f, false) == "https://wiki.guildwars2.com/wiki/Trust", "Scrolled vendor click missed");
    }

    void ResponsiveTables(bool custom, const std::vector<Gw2Ui::FontBake> &ladder)
    {
        auto article = Vendors();
        float scroll = 0.f;
        for (int i = 0; i < Gw2Ui::Scale::Count; ++i)
        {
            const float zoom = Gw2Ui::Scale::Value(i);
            Check(article.UpdateLayout({862, 400}, zoom, false, scroll) == Update::Rebuilt, "Zoom failed");
            CheckVendorCells(article, std::floor(862.f / zoom) > 940.f);
            Check(article.UpdateLayout({862, 400}, zoom, false, scroll) == Update::Unchanged, "Idle rebuild");
        }

        auto expect = [&](float width, bool drag, Update result, bool wide = false)
        {
            Check(article.UpdateLayout({width, 400}, 1.f, drag, scroll) == result, "Unexpected layout update");
            CheckVendorCells(article, wide);
        };
        expect(862, false, Update::Rebuilt);
        expect(821, false, Update::Reflowed);
        expect(820, false, Update::Reflowed);
        expect(819, false, Update::Rebuilt);
        expect(638, false, Update::Reflowed);
        expect(820, false, Update::Rebuilt);
        expect(940, false, Update::Reflowed);
        expect(941, false, Update::Rebuilt, true);

        // A single drag through both breakpoints rewraps immediately and commits CSS once.
        expect(900, true, Update::Reflowed, true);
        expect(638, true, Update::Reflowed, true);
        expect(638, true, Update::Unchanged, true);
        Check(article.UpdateLayout({0, 0}, 1.f, false, scroll) == Update::Unavailable, "Hidden viewport rendered");
        expect(638, false, Update::Rebuilt);
        expect(638, false, Update::Unchanged);
        expect(970, true, Update::Reflowed);
        expect(640, true, Update::Reflowed);
        expect(640, false, Update::Unchanged);
        expect(940, true, Update::Reflowed);
        expect(941, false, Update::Rebuilt, true);

        // A background tab can move in memory before its next layout and font change.
        auto moved = std::move(article);
        Check(moved.UpdateLayout({941, 400}, 1.f, false, scroll) == Update::Unchanged, "Tab lost layout");
        if (custom)
            Gw2Ui::SetGw2Font(nullptr, nullptr);
        else
            Gw2Ui::SetGw2FontLadder(ladder.data(), int(ladder.size()));
        Check(moved.UpdateLayout({941, 400}, 1.f, false, scroll) == Update::Rebuilt, "Stale font after tab switch");
        CheckVendorCells(moved, true);
        if (custom)
            Gw2Ui::SetGw2FontLadder(ladder.data(), int(ladder.size()));
        else
            Gw2Ui::SetGw2Font(nullptr, nullptr);
    }

    // Measure visible runs, since links and other inline elements can have empty boxes.
    void CheckCentered(const litehtml::element::ptr &root, const char *selector)
    {
        const auto cell = root->select_one(selector);
        Check(cell != nullptr, selector);
        const auto bounds = cell->get_placement();
        float top = bounds.bottom(), bottom = bounds.y;
        auto visit = [&](auto &&self, const litehtml::element::ptr &node) -> void
        {
            if (node->is_space() || node->css().get_display() == litehtml::display_none)
                return;
            if (node->is_text() || std::strcmp(node->get_tagName(), "img") == 0)
            {
                const auto run = node->get_placement();
                top = std::min(top, run.y);
                bottom = std::max(bottom, run.bottom());
                return;
            }
            for (const auto &child : node->children())
                self(self, child);
        };
        visit(visit, cell);
        // Icons align to the text baseline within each line. Allow for descenders.
        const float above = top - bounds.y, below = bounds.bottom() - bottom;
        const float line = cell->css().line_height().computed_value;
        Check(top < bottom && above >= 0 && below >= 0 && std::fabs(above - below) <= line * .5f, selector);
    }

    void TableAlignment()
    {
        auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <table><thead><tr><th id="short">Item</th><th colspan="4">Required<br>crafting<br>disciplines</th></tr></thead>
            <tbody><tr><td id="name"><a href="/wiki/Statue">Heart<br>Statue</a><br><small>Recipe</small></td>
                <td id="rarity" style="text-align:center"><b>Basic</b></td>
                <td id="icon"><img src="/craft" width="20" height="20"></td><td id="rating">300</td>
                <td><div class="ingredients"><dl><dt>24</dt><dd>Refined<br>Metal</dd><dt>1</dt><dd>Diamond</dd>
                    <dt>1</dt><dd>Shard</dd><dt>1</dt><dd>Snow</dd></dl></div></td></tr>
            <tr><td id="list"><div class="ingredients"><dl><dt>1</dt><dd>Shard</dd></dl></div></td>
                <td id="blocks">One<div>Two</div></td><td id="nestedCell"><table><tr><td>80</td></tr></table></td>
                <td id="span" rowspan="2">Both</td><td>1<br>2<br>3<br>4<br>5<br>6<br>7</td></tr>
            <tr style="vertical-align:top"><td id="top">Top</td><td id="bottom" valign="bottom"><div>End</div></td>
                <td id="float" style="vertical-align:middle"><img style="float:left" src="/badge" width="24" height="36"></td>
                <td>1<br>2<br>3<br>4</td></tr></tbody></table></div>)HTML", "Recipes");
        Wiki::ArticleRenderer article(std::move(page.articleHtml), Wiki::BuildTyrianWikiCss(""));
        float scroll = 0.f;
        auto check = [&](float width, float zoom, bool dragging)
        {
            auto result = article.UpdateLayout({width, 450}, zoom, dragging, scroll);
            Check(result != Update::Unavailable && result != Update::Failed, "Missing recipe table");
            auto &doc = article.Document();
            const auto root = doc.root();
            for (const auto *id : {"#short", "#name", "#rarity", "#icon", "#rating", "#list",
                                   "#blocks", "#nestedCell", "#span", "#float"})
                CheckCentered(root, id);

            const auto top = root->select_one("#top"), bottom = root->select_one("#bottom");
            Check(top && bottom && !top->children().empty() && !bottom->children().empty(), "Missing aligned cells");
            const auto first = top->get_placement(), last = bottom->get_placement();
            Check(top->children().front()->get_placement().bottom() < first.y + first.height / 2,
                  "Explicit row alignment lost");
            Check(bottom->children().front()->get_placement().y > last.y + last.height / 2,
                  "Explicit cell alignment lost");

            const auto link = root->select_one("#name > a");
            Check(link && link->children().size() == 3, "Missing two-line recipe link");
            for (const auto &word : {link->children().front(), link->children().back()})
            {
                const auto pos = word->get_placement();
                const float x = pos.x + pos.width / 2, y = pos.y + pos.height / 2;
                litehtml::position::vector redraw;
                doc.on_mouse_over(x, y, x, y, redraw);
                Check(doc.get_over_element() == link, "Centered link hit area moved away from text");
            }
        };
        for (int i = 0; i < Gw2Ui::Scale::Count; ++i)
            check(950, Gw2Ui::Scale::Value(i), false);
        for (float width : {950.f, 949.f, 550.f, 949.f, 950.f})
            check(width, 1.35f, true);
    }

    Wiki::ArticleRenderer Costs()
    {
        auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <table class="table"><tbody>
            <tr><td>Recipe<br>1<br>2<br>3<br>4</td><td id="pair" style="text-align:right">5&#160;<span class="currency"
                style="bottom: 3px; POSITION: relative"><span typeof="mw:File"><a title="Shard" href="/wiki/Shard"><img
                id="shard" class="mw-file-element" alt="Shard" width="20" height="20" src="/images/shard.png"></a></span></span>
                &#160;+&#160;10,003&nbsp;<span
                style="position:relative; bottom:2px;"><a href="/wiki/Karma"><img alt="Karma"
                width="18" height="14" src="/images/karma.png"></a></span></td></tr>
            <tr><td id="materials">Materials</td><td id="four">2 <a href="/wiki/A"><img width="20" height="20" src="/a"></a>
                + 100&#8239;<a href="/wiki/B"><img width="20" height="20" src="/b"></a>
                + 3 <span style="position:relative;bottom:1px"><img width="20" height="20" src="/c"></span>
                + 30 <img width="20" height="20" src="/d"></td></tr>
            <tr><td>BUY-4373</td><td id="clover" style="text-align:right">
                2&#160;<span typeof="mw:File"><a href="/wiki/Glob_of_Ectoplasm"><img width="20" height="20" src="/ecto"></a></span>
                + 2 <span typeof="mw:File"><a href="/wiki/Mystic_Coin"><img width="20" height="20" src="/coin"></a></span>
                + 2 <span style="position:relative; bottom:3px;"><span typeof="mw:File"><a href="/wiki/Spirit_Shard">
                <img width="20" height="20" src="/spirit"></a></span></span>
                + 150 <span typeof="mw:File"><a href="/wiki/Fractal_Relic"><img width="20" height="20" src="/relic"></a></span>
                </td></tr>
            <tr><td>Vault</td><td id="vault">60 <span class="inline-icon"><span typeof="mw:File">
                <a href="/wiki/Astral_Acclaim"><img width="20" height="20" src="/acclaim"></a></span></span></td></tr>
            <tr><td>Mixed</td><td id="mixed">5 <img src="/token" width="18" height="18"> +
                <span class="price" style="white-space:nowrap">2&nbsp;<a href="/wiki/Coin"><img src="/gold" width="18" height="18"></a>
                35&nbsp;<span typeof="mw:File"><a href="/wiki/Coin"><img src="/silver" width="18" height="18"></a></span>
                10&nbsp;<a href="/wiki/Coin"><img src="/copper" width="18" height="18"></a></span></td></tr>
            <tr><td id="single">1,234,567 <a href="/wiki/Other"><img src="/other" width="22" height="22"></a></td><td>Single</td></tr>
            </tbody></table>
            <p id="note">See <span style="position:relative; bottom:1px; right:1px;"><span typeof="mw:File"><a href="/wiki/Skill">
                <img id="skill" src="/skill" width="20" height="20"></a></span></span> for more information.</p>
            </div>)HTML", "Costs");
        Check(page.imageUrls.size() == 17, "Cost image prefetch lost or duplicated an icon");
        return Wiki::ArticleRenderer(std::move(page.articleHtml), Wiki::BuildTyrianWikiCss(
            ".table { display:inline-block; } @media screen and (min-width:820px) { #unused { color:red; } }"));
    }

    void CheckCostCell(const litehtml::element::ptr &root, const char *id, std::initializer_list<const char *> lines)
    {
        const auto cell = root->select_one(id);
        Check(cell && cell->select_one(".tc-cost"), id);
        const auto bounds = cell->get_placement();
        const auto parts = cell->select_all(".tc-cost-part");
        Check(parts.size() == lines.size(), "Unexpected cost component count");
        auto expected = lines.begin();
        float bottom = bounds.y;
        for (const auto &part : parts)
        {
            const auto line = part->get_placement();
            Check(line.y >= bottom - .5f && line.bottom() <= bounds.bottom() + .5f, "Cost lines overlap or escape");
            bottom = line.bottom();
            std::string text;
            float right = bounds.x;
            auto visit = [&](auto &&self, const litehtml::element::ptr &node) -> void
            {
                if (node->is_space())
                    return;
                if (!node->is_text() && std::strcmp(node->get_tagName(), "img") != 0)
                {
                    for (const auto &child : node->children())
                        self(self, child);
                    return;
                }
                const auto pos = node->get_placement();
                const float middle = line.y + line.height * .5f;
                Check(pos.width > 0 && pos.height > 0 && pos.x >= right - .5f && pos.right() <= bounds.right() + .5f,
                      "Cost overflow or horizontal overlap");
                Check(pos.y >= line.y - .5f && pos.bottom() <= line.bottom() + .5f &&
                      pos.y <= middle && pos.bottom() >= middle, "Amount and icon separated");
                right = pos.right();
                if (node->is_text())
                {
                    std::string run;
                    node->get_text(run);
                    for (unsigned char c : run)
                        if (c > ' ' && c < 128)
                            text += char(c);
                }
                else
                    text += '*';
            };
            visit(visit, part);
            Check(text == *expected++, "Price, plus sign or icon order changed");
            Check(std::fabs(right - bounds.right()) <= 1.f, "Cost lost right alignment");
        }
    }

    void CostLayouts()
    {
        auto article = Costs();
        float scroll = 0;
        auto check = [&](float width, float zoom, bool dragging)
        {
            const auto result = article.UpdateLayout({width, 300}, zoom, dragging, scroll);
            Check(result != Update::Unavailable && result != Update::Failed, "Cost layout unavailable");
            const auto root = article.Document().root();
            CheckCentered(root, "#materials");
            CheckCentered(root, "#pair");
            CheckCostCell(root, "#clover", {"2*", "+2*", "+2*", "+150*"});
            CheckCostCell(root, "#vault", {"60*"});
            CheckCostCell(root, "#pair", {"5*", "+10,003*"});
            CheckCostCell(root, "#four", {"2*", "+100*", "+3*", "+30*"});
            CheckCostCell(root, "#mixed", {"5*", "+2*35*10*"});
            CheckCostCell(root, "#single", {"1,234,567*"});
            const auto link = root->select_one(".currency.tc-inline-icon a");
            Check(link && link->select_one(".mw-file-element") &&
                  std::strcmp(link->get_attr("href", ""), "https://wiki.guildwars2.com/wiki/Shard") == 0,
                  "Lost wrapped icon or link");
            Check(root->select_one("#clover .tc-inline-icon img") && root->select_one("#note .tc-inline-icon img"),
                  "Wrapped icon kept its relative offset");
            const auto note = root->select_one("#note")->get_placement();
            const auto skill = root->select_one("#skill")->get_placement();
            Check(skill.y >= note.y - .01f && skill.bottom() <= note.bottom() + .01f, "Inline icon escaped its paragraph");
            VerifyText(root, Wiki::ArticleBackground);
        };
        for (int i = 0; i < Gw2Ui::Scale::Count; ++i)
            check(862, Gw2Ui::Scale::Value(i), false);
        for (float width : {1004.f, 1003.f, 1004.f})
            check(width, 1.f, true);
        check(160, 2.f, false);
        Check(article.Layout().width > 160.f, "Wide price must scroll horizontally");
        check(1100, 1.1f, false);
        for (int i = 0; i < 12; ++i)
            check(1100.f + i % 2, 1.1f, true);
        check(640, 1.1f, true);
        check(640, 1.1f, false);
        check(1100, 1.1f, false);
    }

    void CostInteractions()
    {
        auto article = Costs();
        auto &io = ImGui::GetIO();
        float scroll = 0;
        auto frame = [&](float width, bool dragging, bool down)
        {
            io.MouseDown[0] = down;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Cost icons");
            const auto update = article.UpdateLayout({width, 240}, 1.35f, dragging, scroll);
            Check(update != Update::Failed && update != Update::Unavailable, "Cost click layout failed");
            auto &bridge = article.Bridge();
            const auto root = article.Document().root();
            const auto part = root->select_one("#pair .tc-cost-part");
            const auto shard = root->select_one("#shard");
            Check(part && shard, "Missing cost line or wrapped Shard icon");
            const auto line = part->get_placement();
            const auto icon = shard->get_placement();
            const ImVec2 offset(40.f, 5.f), origin(20.f, 50.f);
            io.MousePos = {origin.x + bridge.Pixels(icon.x + icon.width * .5f),
                           origin.y + bridge.Pixels(icon.y + icon.height * .5f)};
            Check(article.Draw(origin, offset, true), "Cost draw failed");
            Check(bridge.Tooltip() == "Shard", "Cost tooltip missed");
            const auto *draw = ImGui::GetWindowDrawList();
            bool painted = false;
            for (const auto &cmd : draw->CmdBuffer)
            {
                if (cmd.TextureId != &ImageCache::iconId || !cmd.ElemCount)
                    continue;
                for (unsigned i = 0; i < cmd.ElemCount; ++i)
                {
                    const auto pos = draw->VtxBuffer[cmd.VtxOffset + draw->IdxBuffer[cmd.IdxOffset + i]].pos;
                    Check(pos.y >= origin.y + bridge.Pixels(line.y) - 1.f &&
                          pos.y <= origin.y + bridge.Pixels(line.bottom()) + 1.f, "Painted currency outside its line");
                }
                painted = true;
            }
            Check(painted, "Cost icon was not drawn");
            const auto image = bridge.TakeClickedImageUrl();
            ImGui::End();
            ImGui::Render();
            return image;
        };
        frame(520, false, false);
        frame(521, true, false);
        frame(520, true, false);
        Check(frame(520, false, true).empty(), "Image opened before release");
        Check(frame(520, false, false) == "https://wiki.guildwars2.com/images/shard.png", "Cost image missed");
    }

    void CostFallbacks()
    {
        const auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output"><table><tr>
            <td>20</td><td>5 <img src="/one"> per character</td>
            <td>2 <img src="/two"> + </td><td>10,03 <img src="/three"></td>
            <td>10 <a href="/item"><img src="/four"> Named item</a></td>
            <td><span class="price">Unknown <img src="/five"></span></td>
            <td>5 <img src="/six"> + 2 <img src="https://invalid.example/image" onerror="unsafe()"></td>
            <td><span style="position:relative;bottom:3px">A <img src="/seven"></span></td>
            <td><span style="position:absolute;bottom:2px"><img src="/eight"></span></td>
            <td><span style="position:relative;bottom:40px"><img src="/nine"></span></td>
            <td><span style="position:relative;bottom:2px"><img src="/ten" width="200"></span></td>
            <td>1 <span typeof="mw:File"><a href="/wiki/Test"><img src="/eleven"></a> Caption</span></td>
            <td>2 <span class="inline-icon"><img src="/twelve"><img src="/thirteen"></span></td>
            <td>3 <span typeof="mw:File/Thumb"><img src="/fourteen"></span></td>
            <td>4 <span typeof="mw:File"><img src="/fifteen" width="41"></span></td>
            <td>5 <span typeof="mw:File"><a href="/wiki/Item"><img src="https://invalid.example/icon"></a></span></td>
            <td>6 <span typeof="mw:File" style="position:absolute;bottom:3px"><img src="/sixteen"></span></td>
            <td>7 <span style="position:relative;bottom:3px"><span typeof="mw:File" class="metadata"><img src="/hidden"></span></span></td>
            <td>8 <span typeof="mw:File"><img src="/seventeen"></span> + 2 <span><img src="/eighteen"></span></td>
            </tr></table></div>)HTML", "Fallbacks");
        const auto &html = page.articleHtml;
        Check(html.find("tc-cost") == std::string::npos && html.find("tc-inline-icon") == std::string::npos,
              "Rewrote unrelated markup or an incomplete price");
        Check(html.find("per character") != std::string::npos && html.find("Named item") != std::string::npos &&
              html.find("bottom:40px") != std::string::npos && html.find("10,03") != std::string::npos,
              "Fallback dropped ordinary cell content");
        Check(html.find("Caption") != std::string::npos && html.find("/hidden") == std::string::npos,
              "Wrapper recognition changed caption or hidden content");
        Check(page.imageUrls.size() == 18 && html.find("invalid.example") == std::string::npos &&
              html.find("onerror") == std::string::npos, "Cost parsing bypassed image or attribute filtering");
    }

    void Sidebar()
    {
        const auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <div class="floatright"><img src="/images/banner.png" width="200"></div>
            <div class="recipe-box"><p>Ingredients</p></div>
            <div class="infobox crafting"><p class="heading">Material</p>
            <dl><dt>Disciplines used by</dt><dd>
              <span><a href="/wiki/Armorsmith" title="Armorsmith"><img src="/images/armor.png"></a> 400</span>
              <span><a href="/wiki/Handiworker" title="Handiworker"><img alt="icon.png" src="/images/hand.png"></a> 300</span>
            </dd><dt>Value</dt><dd><span class="price">6&nbsp;<a href="/wiki/Coin" title="Silver coin"><img src="/s"></a>
            40&nbsp;<a href="/wiki/Coin" title="Copper coin"><img src="/c"></a></span></dd></dl>
            <dl><dt>Collections</dt><dd class="mw-customtoggle-entries">Click to expand</dd></dl>
            <dl id="mw-customcollapsible-entries"><dt></dt><dd><a href="/wiki/Legend#one">One</a><br>
            <a href="/wiki/Legend#two">Two</a></dd></dl>
            <dl><dt>API</dt><dd><a href="https://api.guildwars2.com/v2/items?ids=19675&amp;lang=en">19675</a></dd>
            <dt>Game link</dt><dd><span class="gamelink" data-type="item" data-id="19675"></span></dd></dl></div>
            </div>)HTML", "Page");
        Check(page.articleHtml.find("Ingredients") != std::string::npos &&
              page.articleHtml.find("banner.png") != std::string::npos, "Sidebar removed article content");
        const auto rail = Wiki::BuildNativeRail(page.railHtml, "Page");
        Check(rail.title == "Material" && rail.isItem && rail.apiId == 19675 && rail.rows.size() == 5, "Item identification");
        const auto &skills = rail.rows[0].values;
        Check(skills.size() == 2 && skills[0].DisplayText() == "Armorsmith 400" &&
              skills[1].DisplayText() == "Handiworker 300" && !skills[0].href.empty() && !skills[0].iconUrl.empty(),
              "Sidebar lost a skill, level or link");
        const auto &coins = rail.rows[1].values;
        Check(coins.size() == 2 && coins[0].DisplayText() == "6 Silver coin" && coins[1].DisplayText() == "40 Copper coin",
              "Lost denomination");
        Check(!rail.rows[2].disclosure.empty() && rail.rows[2].values.size() == 2 &&
              rail.rows[2].values[1].href == "https://wiki.guildwars2.com/wiki/Legend#two", "Lost disclosure links");
        Check(rail.rows[4].values[0].text == "[&AgHbTAAA]", "Item link encoding");
        for (const char *cls : {"image", "mw-file-description"})
        {
            const auto area = Wiki::BuildNativeRail(std::string("<div class='infobox area'><p class='image_wrapper'><a class='") +
                cls + "' href='/wiki/File:Map'><img src='/images/map.png' width='200'></a><small>Map</small></p>"
                "<dl><dt>API</dt><dd>19675</dd></dl></div>", "Area");
            Check(!area.isItem && area.images.size() == 1 && area.images[0].caption == "Map", "Map identity or gallery");
        }
        const auto mixed = Wiki::BuildNativeRail("<div class='infobox item'><dl><dt>API</dt><dd>"
            "<a href='https://api.guildwars2.com/v2/items?ids=9'>42</a></dd></dl></div>", "Conflict");
        Check(!mixed.isItem, "Conflicting item ids");
        const auto recipe = Wiki::SanitizeArticleHtml("<div class='recipe-box'><img src='/icon'>Recipe</div>", "Recipe");
        Check(recipe.articleHtml.find("recipe-box") != std::string::npos, "Recipe became sidebar");
        const auto captioned = Wiki::SanitizeArticleHtml("<div class='tright'><img src='/images/one.png'>"
            "<a href='/wiki/Two'>Caption</a></div><div class='floatright'><img src='/images/banner.png'></div>", "Page");
        const auto banner = Wiki::BuildNativeRail(captioned.railHtml, "Page");
        Check(captioned.articleHtml.find("Caption") != std::string::npos &&
              captioned.articleHtml.find("one.png") != std::string::npos &&
              banner.imageUrl == "https://wiki.guildwars2.com/images/banner.png", "Caption or banner lost");
        const auto rejected = Wiki::SanitizeArticleHtml("<div class='tright'><img src='https://example.org/x.png'></div>", "Page");
        Check(rejected.railHtml.find("example.org") == std::string::npos, "Unapproved banner");
    }

    void SidebarLinks()
    {
        auto &io = ImGui::GetIO();
        const auto frame = [&](bool pressed, bool inside)
        {
            io.MouseDown[0] = pressed;
            io.MousePos = inside ? ImVec2(86, 106) : ImVec2(300, 106);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Sidebar");
            auto label = Gw2Ui::MeasureWrappedLabel("A Legendary Path: Astral Gifts", 125.f, 18.f, true);
            Check(label.inset > label.icon && label.height >= Gw2Ui::MeasureWrappedHeight(
                label.text.c_str(), label.size, label.width - label.inset), "Wrapped sidebar height");
            const auto *icon = Wiki::Images::Get("https://wiki.guildwars2.com/images/shard.png");
            const bool clicked = Gw2Ui::DrawWrappedLabel("##link", {80, 100}, label, icon, true);
            Check(ImGui::GetItemRectMax().x == 205.f && std::abs(ImGui::GetItemRectMax().y - (100.f + label.height)) < .1f,
                  "Sidebar hit box disagrees with paint");
            ImGui::End();
            ImGui::Render();
            return clicked;
        };
        Gw2Ui::SetGlobalScale(1.f);
        frame(false, true);
        Check(!frame(true, true) && frame(false, true), "Sidebar click");
        Check(!frame(true, true) && !frame(false, false), "Sidebar release outside");
    }

    void ArticlePanels()
    {
        const auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <div class="infobox item"><h2>Title</h2></div>
            <div class="recipe-box" id="box" style="margin:10px 1em 10px 0">
              <div class="heading">Ingredients</div>
              <dl><dt>Source</dt><dd><a href="/wiki/Forge">Forge</a></dd></dl>
            </div>
            <div class="nav"><div class="box">Navigation</div></div>
            <div class="infobox">Another box</div>
            <p id="layer" style="background-image:url(/images/art.png),linear-gradient(white,white)">Layered</p>
            <span id="icon" style="background-image:url(/images/shard.png)"></span>
            <a title="Currency name" href="/wiki/Currency"><img id="linked" width="20" height="20" src="/images/shard.png"></a>
            <a id="mixed" href="/wiki/Shard"><img src="/images/shard.png" width="20" height="20">Shard</a>
            <a name="legacy"></a>
            <img id="later" src="/images/late.png">
            </div>)HTML", "Test");
        auto css = Wiki::BuildTyrianWikiCss(R"CSS(
            div.recipe-box, div.infobox { background:white; background-image:linear-gradient(135deg,#fff,#eee); }
            div.nav .box { background-image:radial-gradient(#fff,#eee); }
            div.recipe-box .heading { background:#2c2216 url(/images/c/cc/Infobox_header_overlay.png); }
        )CSS");
        Wiki::ArticleRenderer article(page.articleHtml, css);
        float scroll = 0;
        Check(article.UpdateLayout({850, 650}, 1.f, false, scroll) == Update::Rebuilt, "Panel layout failed");
        auto root = article.Document().root();
        VerifyText(root, Wiki::ArticleBackground);
        Check(article.Layout().width <= 850 && article.Layout().height <= 650, "Spurious panel scroll range");
        Check(!root->select_one("#icon")->css().get_bg().m_image.empty(), "Lost standalone icon");
        auto &bridge = article.Bridge();
        Check(article.Layout().AnchorY("legacy") >= 0, "Lost named anchor");
        auto mixed = root->select_one("#mixed");
        bridge.on_anchor_click(mixed->get_attr("href"), mixed);
        Check(bridge.TakeClickedImageUrl().empty() && bridge.TakeClickedUrl() == "https://wiki.guildwars2.com/wiki/Shard",
              "Embedded image intercepted text link");
        auto linked = root->select_one("#linked");
        bridge.on_mouse_event(linked, litehtml::mouse_event_enter);
        Check(bridge.Tooltip() == "Currency name", "Lost enclosing link title");
        bridge.on_mouse_event(linked, litehtml::mouse_event_leave);
        Check(bridge.Tooltip().empty(), "Stale tooltip");
        const auto *draw = ImGui::GetWindowDrawList();
        const int start = draw->VtxBuffer.Size;
        Check(article.Draw({0, 0}, {}, false), "Panel paint failed");
        bool header = false, solid = false;
        for (const auto &cmd : draw->CmdBuffer)
        {
            if (cmd.TextureId != &ImageCache::overlayId || !cmd.ElemCount) continue;
            const auto &v = draw->VtxBuffer[cmd.VtxOffset + draw->IdxBuffer[cmd.IdxOffset]];
            Check((v.col >> IM_COL32_A_SHIFT) <= Wiki::HeaderOverlayAlpha, "Header overlay too bright");
            header = true;
        }
        for (int i = start; i + 2 < draw->VtxBuffer.Size; ++i)
        {
            const auto &a = draw->VtxBuffer[i], &b = draw->VtxBuffer[i + 2];
            if (a.col != b.col || b.pos.x - a.pos.x < 300 || b.pos.y - a.pos.y < 15) continue;
            Check(a.col != IM_COL32_WHITE, "White overpaint on a readable background");
            solid = true;
        }
        Check(header && solid, "Missing header or panel paint");
        const auto image = root->select_one("#later");
        Check(image->get_placement().width == 96, "Missing image placeholder");
        ImageCache::ready = true;
        Check(article.UpdateLayout({850, 650}, 1.f, false, scroll) == Update::Reflowed, "Late image ignored");
        Check(image->get_placement().width == 260 && image->get_placement().height == 42, "Stale intrinsic size");
        Check(article.UpdateLayout({850, 650}, 1.f, false, scroll) == Update::Unchanged, "Repeated image reflow");
        ImageCache::ready = false;
    }

    void Fixture(float zoom)
    {
        const std::string css = Wiki::BuildTyrianWikiCss(R"CSS(
            .table { --paper: #f3f3f3; }
            .table tr.odd { background-color:var(--paper); }
            .table th { color: #f5e6b4; background:rgb(238,238,238); }
            .tc-wiki-doc a:hover { background:#efefef; color:#dedede; }
            .table td.art { background-image:linear-gradient(white, #eee); }
            .table td.low { line-height:0.5; }
        )CSS");
        const auto page = Wiki::SanitizeArticleHtml(R"HTML(<div class="mw-parser-output">
            <h2 id="gear">Equipment</h2>
            <table class="table"><tr><th id="head">Rarity</th><th>Level</th></tr>
            <tr class="odd" id="row"><td class="low" style="color:rgb(25,25,25); background:rgba(255,238,202,0.7)">
                <span id="rarity" style="color:#653d05">Exotic</span></td><td>80</td></tr>
            <tr><td class="art" id="art">Ingredients</td><td>
            <table class="recipe-box"><tr><td style="background:#fafafa;color:#fefefe">Iron</td></tr></table>
            </td></tr></table>
            <p style="color:transparent" id="hidden">Hidden</p>
            <p>Repeat the recipe steps until all the ingredients are available for the next crafting step.</p>
            <h2 id="recipe">Recipes</h2><p><a href="/wiki/Iron" id="target">Iron</a></p>
            <a href="/wiki/File:Sample.png"><img src="/images/sample.png" width="40" height="18" id="picture"></a>
            <table style="min-width:950px;width:950px"><tr><td>Wide</td></tr></table></div>)HTML", "Test");
        Wiki::ArticleRenderer article(page.articleHtml, css);
        float scroll = 0.f;
        Check(article.UpdateLayout({600, 300}, zoom, false, scroll) == Update::Rebuilt, "Missing article");
        auto &bridge = article.Bridge();
        auto &doc = article.Document();
        auto find = [&](const char *selector)
        {
            auto node = doc.root()->select_one(selector);
            Check(node != nullptr, selector);
            return node;
        };
        const auto row = find("#row"), header = find("#head"), rarity = find("#rarity");
        const float actual = bridge.Pixels(header->css().get_font_metrics().font_size);
        const float expected = Gw2Ui::ResolveFontPixels(16.f * zoom, false).size;
        Check(std::fabs(actual - expected) < .01f, "Global UI scale was applied to the article font");
        const Color adapted = row->css().get_bg().m_color;
        Check(adapted.alpha && adapted.red < 100, "Variable background did not resolve to a dark surface");
        Check(header->css().get_bg().m_color.green < 100, "Light header background survived");
        Check(find("#hidden")->css().get_color().alpha == 0, "Transparent text became visible");
        Check(rarity->css().get_color().red > rarity->css().get_color().blue, "Semantic hue lost");
        Check(find("#art")->css().get_bg().m_image.empty(), "Decorative gradient survived behind text");
        Wiki::AdaptDocument(doc);
        Check(row->css().get_bg().m_color == adapted, "Repeated theme application changed the row");
        Check(std::fabs(Wiki::Contrast(Color::white, Color::black) - 21.f) < .01f, "Incorrect contrast ratio");

        const auto &layout = article.Layout();
        const auto a = layout.AnchorY("gear"), b = layout.AnchorY("recipe");
        Check(a >= 0.f && b > a, "Missing section anchors");
        const auto reading = layout.Capture((a + b) * .5f);
        Check(reading.anchor == "gear", "Wrong section bookmark");
        scroll = (a + b) * .5f;
        Check(article.UpdateLayout({360, 300}, zoom, false, scroll) == Update::Reflowed, "Unexpected rebuild");
        Check(layout.width >= bridge.Pixels(949.f), "Wide table must contribute to horizontal scroll range");
        const float middle = (layout.AnchorY("gear") + layout.AnchorY("recipe")) / 2.f;
        Check(std::fabs(scroll - middle) < .1f, "Section fraction lost during reflow");
        Check(std::fabs(layout.Restore({"removed", 0.f, .25f}) - layout.height / 4.f) < .1f, "Missing anchor fallback");
        const auto image = find("#picture")->get_placement();
        Check(std::fabs(image.width - 40.f) < 1.f && std::fabs(image.height - 18.f) < 1.f,
              "Explicit dimensions must stay in logical CSS pixels");
        VerifyText(doc.root(), Wiki::ArticleBackground);

        const auto link = find("#target")->get_placement();
        bridge.SetOrigin({35.f, 100.f - bridge.Pixels(link.y)});
        const ImVec2 mouse = bridge.DocumentPoint({35.f + bridge.Pixels(link.x + 3.f), 100.f + bridge.Pixels(5.f)});
        litehtml::position::vector redraw;
        const bool changed = doc.on_mouse_over(mouse.x, mouse.y, mouse.x, 5.f, redraw);
        Check(changed, "Hover selector did not match");
        Wiki::AdaptDocument(doc);
        VerifyText(doc.root(), Wiki::ArticleBackground);
        doc.on_lbutton_down(mouse.x, mouse.y, mouse.x, 5.f, redraw);
        doc.on_lbutton_up(mouse.x, mouse.y, mouse.x, 5.f, redraw);
        Check(bridge.TakeClickedUrl() == "https://wiki.guildwars2.com/wiki/Iron", "Scaled link missed");
        const float x = image.x + 3.f, y = image.y + 3.f;
        doc.on_mouse_over(x, y, x, y, redraw);
        doc.on_lbutton_down(x, y, x, y, redraw);
        doc.on_lbutton_up(x, y, x, y, redraw);
        Check(bridge.TakeClickedImageUrl() == "https://wiki.guildwars2.com/images/sample.png", "Image link missed");
        const auto start = ImGui::GetWindowDrawList()->VtxBuffer.Size;
        Check(article.Draw({35.f, 100.f - bridge.Pixels(link.y)}, {0.f, bridge.Pixels(link.y)}, false),
              "Article draw failed");
        Check(ImGui::GetWindowDrawList()->VtxBuffer.Size > start, "Article did not paint");
        const auto nextZoom = zoom == 2.f ? .6f : 2.f;
        Check(article.UpdateLayout({360, 300}, nextZoom, false, scroll) == Update::Rebuilt, "Zoom did not rebuild");
        Check(std::fabs(scroll - (layout.AnchorY("gear") + layout.AnchorY("recipe")) / 2.f) < .1f,
              "Zoom changed the bookmarked section");
    }
}

int main(int argc, char **argv)
{
    try
    {
        ImGui::CreateContext();
        auto &io = ImGui::GetIO();
        io.DisplaySize = {1000, 750};
        io.IniFilename = io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        std::vector<Gw2Ui::FontBake> ladder;
        Check(argc == 2, "Need bundled font path");
        for (int size = 12; size <= 32; size += 2)
        {
            auto *font = io.Fonts->AddFontFromFileTTF(argv[1], float(size));
            Check(font != nullptr, "Could not load Menomonia");
            ladder.push_back({float(size), font, nullptr});
        }
        io.Fonts->Build();
        CostFallbacks();
        Sidebar();
        for (bool custom : {false, true})
        {
            if (custom)
                Gw2Ui::SetGw2FontLadder(ladder.data(), int(ladder.size()));
            SidebarLinks();
            VendorClicks();
            CostInteractions();
            for (float global : {.6f, 1.f, 2.f})
                for (float zoom : {.6f, .75f, 1.f, 1.1f, 2.f})
                {
                    Gw2Ui::SetGlobalScale(global);
                    ImGui::NewFrame();
                    ImGui::SetNextWindowPos({0, 0});
                    ImGui::SetNextWindowSize(io.DisplaySize);
                    ImGui::Begin("Article");
                    if (global == 1.f && zoom == 1.f)
                    {
                        ResponsiveTables(custom, ladder);
                        ArticlePanels();
                        TableAlignment();
                        CostLayouts();
                    }
                    Fixture(zoom);
                    ImGui::End();
                    ImGui::Render();
                }
        }
        Gw2Ui::SetGw2Font(nullptr, nullptr);
        ImGui::DestroyContext();
        return 0;
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
