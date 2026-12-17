#include "ui/wiki/WikiNativeRail.h"

#include "app/wiki/WikiService.h"
#include "ui/wiki/WikiHtmlSanitizer.h"

#include <gumbo.h>

#include <algorithm>
#include <charconv>
#include <string_view>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace Wiki
{
    std::string NativeRailItem::DisplayText() const
    {
        if (quantity.empty()) return text;
        if (text.empty()) return quantity;
        return amountFirst ? quantity + " " + text : text + " " + quantity;
    }

    std::string RailLabelKey(std::string label)
    {
        label.erase(std::remove_if(label.begin(), label.end(), [](unsigned char c) { return !std::isalnum(c); }), label.end());
        for (char &c : label) c = char(std::tolower((unsigned char)c));
        return label;
    }

    namespace
    {
        std::string Lower(std::string s)
        {
            for (char& c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }

        std::string Trim(std::string s)
        {
            while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
            while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
            return s;
        }

        std::string CollapseSpace(const std::string& s)
        {
            std::string out;
            out.reserve(s.size());
            bool pendingSpace = false;
            for (unsigned char ch : s)
            {
                if (std::isspace(ch))
                {
                    pendingSpace = !out.empty();
                    continue;
                }
                if (pendingSpace) { out.push_back(' '); pendingSpace = false; }
                out.push_back((char)ch);
            }
            return Trim(out);
        }

        void ReplaceAll(std::string& s, const char* from, const char* to)
        {
            const size_t n = std::strlen(from);
            if (n == 0) return;
            size_t p = 0;
            while ((p = s.find(from, p)) != std::string::npos)
            {
                s.replace(p, n, to);
                p += std::strlen(to);
            }
        }

        // Fold the Unicode punctuation the wiki uses into ASCII, so it renders in the Menomonia atlas (which has
        // no glyphs for U+2013 etc. and would draw ImGui's '?' fallback -- e.g. "1-25" came out as "1?25").
        void TransliteratePunct(std::string& s)
        {
            ReplaceAll(s, "\xE2\x80\x93", "-");    // en dash
            ReplaceAll(s, "\xE2\x80\x94", "-");    // em dash
            ReplaceAll(s, "\xE2\x80\x98", "'");    // left single quote
            ReplaceAll(s, "\xE2\x80\x99", "'");    // right single quote
            ReplaceAll(s, "\xE2\x80\x9C", "\"");   // left double quote
            ReplaceAll(s, "\xE2\x80\x9D", "\"");   // right double quote
            ReplaceAll(s, "\xE2\x80\xA6", "...");  // horizontal ellipsis
            ReplaceAll(s, "\xE2\x80\xA2", "*");    // bullet
            ReplaceAll(s, "\xC3\x97", "x");        // multiplication sign
            ReplaceAll(s, "\xE2\x80\xAF", " ");    // narrow no-break space
            ReplaceAll(s, "\xC2\xA0", " ");        // non-breaking space
        }

        std::string CleanText(std::string s)
        {
            s = DecodeHtmlEntities(s);
            ReplaceAll(s, "\xE2\x86\x97", ""); // external-link arrow icon text
            TransliteratePunct(s);
            return CollapseSpace(s);
        }

        std::string Attr(const GumboElement& e, const char* name)
        {
            if (GumboAttribute* a = gumbo_get_attribute(&e.attributes, name))
                return a->value ? a->value : "";
            return {};
        }

        bool ContainsClass(const std::string& classes, const char* needle)
        {
            const std::string want = Lower(needle);
            std::istringstream in(classes);
            std::string c;
            while (in >> c)
                if (Lower(c) == want) return true;
            return false;
        }

        bool HasClass(const GumboElement& e, const char* name)
        {
            return ContainsClass(Attr(e, "class"), name);
        }

        bool IsElement(const GumboNode* node, GumboTag tag)
        {
            return node && node->type == GUMBO_NODE_ELEMENT && node->v.element.tag == tag;
        }

        bool IsBlockTag(GumboTag tag)
        {
            return tag == GUMBO_TAG_DIV || tag == GUMBO_TAG_P || tag == GUMBO_TAG_LI ||
                   tag == GUMBO_TAG_UL || tag == GUMBO_TAG_OL;
        }

        void TextFromNode(const GumboNode* node, std::string& out)
        {
            if (!node) return;
            if (node->type == GUMBO_NODE_TEXT || node->type == GUMBO_NODE_WHITESPACE)
            {
                if (node->v.text.text) out += node->v.text.text;
                return;
            }
            if (node->type != GUMBO_NODE_ELEMENT && node->type != GUMBO_NODE_TEMPLATE) return;
            if (node->v.element.tag == GUMBO_TAG_IMG)
            {
                return;
            }
            if (node->v.element.tag == GUMBO_TAG_BR)
            {
                out.push_back(' ');
                return;
            }
            const GumboVector* children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
                TextFromNode((const GumboNode*)children->data[i], out);
            if (IsBlockTag(node->v.element.tag)) out.push_back(' ');
        }

        std::string NodeText(const GumboNode* node)
        {
            std::string s;
            TextFromNode(node, s);
            return CleanText(s);
        }

        const GumboNode* FindFirst(const GumboNode* node, GumboTag tag)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
            if (node->v.element.tag == tag) return node;
            const GumboVector* children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
                if (const GumboNode* hit = FindFirst((const GumboNode*)children->data[i], tag)) return hit;
            return nullptr;
        }

        const GumboNode* FindFirstWithClass(const GumboNode* node, const char* className)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
            if (HasClass(node->v.element, className)) return node;
            const GumboVector* children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
                if (const GumboNode* hit = FindFirstWithClass((const GumboNode*)children->data[i], className)) return hit;
            return nullptr;
        }

        const GumboNode* FindRailRoot(const GumboNode* node)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
            const GumboElement& e = node->v.element;
            if (HasClass(e, "infobox") || HasClass(e, "tc-wiki-rail-fallback"))
                return node;
            const GumboVector* children = &e.children;
            for (unsigned int i = 0; i < children->length; ++i)
                if (const GumboNode* hit = FindRailRoot((const GumboNode*)children->data[i])) return hit;
            return nullptr;
        }

        const GumboNode* FindRailTable(const GumboNode* node)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
            const GumboElement& e = node->v.element;
            if (e.tag == GUMBO_TAG_TABLE && (HasClass(e, "infobox") || HasClass(e, "recipe-box"))) return node;
            const GumboVector* children = &e.children;
            for (unsigned int i = 0; i < children->length; ++i)
                if (const GumboNode* hit = FindRailTable((const GumboNode*)children->data[i])) return hit;
            return nullptr;
        }

        void FindFirstImage(const GumboNode* node, std::string& imageUrl, std::string& imageHref)
        {
            if (!node || !imageUrl.empty()) return;
            if (node->type != GUMBO_NODE_ELEMENT) return;

            const GumboElement& e = node->v.element;
            if (e.tag == GUMBO_TAG_A)
            {
                std::string priorHref = imageHref;
                std::string href = Attr(e, "href");
                if (!href.empty()) imageHref = ResolveWikiUrl(href);
                const GumboVector* children = &e.children;
                for (unsigned int i = 0; i < children->length; ++i)
                    FindFirstImage((const GumboNode*)children->data[i], imageUrl, imageHref);
                if (imageUrl.empty()) imageHref = std::move(priorHref);
                return;
            }

            if (e.tag == GUMBO_TAG_IMG)
            {
                std::string src = Attr(e, "src");
                const auto resolved = ResolveWikiUrl(src);
                if (IsAllowedImageHost(resolved)) imageUrl = resolved;
                return;
            }

            const GumboVector* children = &e.children;
            for (unsigned int i = 0; i < children->length; ++i)
                FindFirstImage((const GumboNode*)children->data[i], imageUrl, imageHref);
        }

        bool Numeric(const std::string &text)
        {
            return !text.empty() && std::isdigit((unsigned char)text.front()) &&
                   text.find_first_not_of("0123456789,.") == std::string::npos;
        }

        // Price markup places the amount BEFORE its icon. Disciplines put the
        // level AFTER it. Never pair across a line break or an unrelated link.
        struct CellValues
        {
            std::vector<NativeRailItem> items;
            std::string pending;
            bool canTakeLevel = false;

            void Flush()
            {
                auto text = CleanText(pending);
                pending.clear();
                if (!text.empty())
                {
                    if (canTakeLevel && Numeric(text))
                        items.back().quantity = std::move(text);
                    else
                        items.push_back({std::move(text), {}});
                }
                canTakeLevel = false;
            }

            void Collect(const GumboNode *node, bool price = false)
            {
                if (!node) return;
                if (node->type == GUMBO_NODE_TEXT || node->type == GUMBO_NODE_WHITESPACE)
                {
                    pending += node->v.text.text;
                    return;
                }
                if (node->type != GUMBO_NODE_ELEMENT) return;
                const auto &e = node->v.element;
                if (e.tag == GUMBO_TAG_BR) { Flush(); return; }
                if (e.tag == GUMBO_TAG_IMG || e.tag == GUMBO_TAG_A)
                {
                    NativeRailItem value{NodeText(node), ResolveWikiUrl(Attr(e, "href"))};
                    const auto *img = FindFirst(node, GUMBO_TAG_IMG);
                    if (img)
                    {
                        const auto url = ResolveWikiUrl(Attr(img->v.element, "src"));
                        if (IsAllowedImageHost(url)) value.iconUrl = url;
                        if (value.text.empty()) value.text = CleanText(Attr(e, "title"));
                        if (value.text.empty()) value.text = CleanText(Attr(img->v.element, "alt"));
                        if (price && Numeric(CleanText(pending)))
                        {
                            value.quantity = CleanText(pending);
                            value.amountFirst = true;
                            pending.clear();
                        }
                    }
                    Flush();
                    if (!value.text.empty() || !value.iconUrl.empty() || !value.quantity.empty())
                    {
                        canTakeLevel = img && !price;
                        items.push_back(std::move(value));
                    }
                    return;
                }
                const bool isPrice = HasClass(e, "price");
                const bool block = isPrice || IsBlockTag(e.tag);
                if (block) Flush();
                for (unsigned i = 0; i < e.children.length; ++i)
                    Collect(static_cast<const GumboNode *>(e.children.data[i]), price || isPrice);
                if (block) Flush();
            }
        };

        std::vector<NativeRailItem> CellItems(const GumboNode *cell)
        {
            CellValues values;
            values.Collect(cell);
            values.Flush();
            return std::move(values.items);
        }

        void DirectCells(const GumboNode* tr, std::vector<const GumboNode*>& cells)
        {
            if (!IsElement(tr, GUMBO_TAG_TR)) return;
            const GumboVector* children = &tr->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
            {
                const GumboNode* child = (const GumboNode*)children->data[i];
                if (IsElement(child, GUMBO_TAG_TH) || IsElement(child, GUMBO_TAG_TD))
                    cells.push_back(child);
            }
        }

        void CollectRows(const GumboNode* node, std::vector<const GumboNode*>& rows)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return;
            if (node->v.element.tag == GUMBO_TAG_TR)
            {
                rows.push_back(node);
                return;
            }

            const GumboVector* children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
            {
                const GumboNode* child = (const GumboNode*)children->data[i];
                if (IsElement(child, GUMBO_TAG_TABLE) && child != node) continue;
                CollectRows(child, rows);
            }
        }

        void CollectDefinitionLists(const GumboNode* node, std::vector<const GumboNode*>& lists)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return;
            if (node->v.element.tag == GUMBO_TAG_DL)
            {
                lists.push_back(node);
                return;
            }
            const GumboVector* children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
                CollectDefinitionLists((const GumboNode*)children->data[i], lists);
        }

        std::string DisclosureId(const GumboElement &e)
        {
            constexpr std::string_view prefix = "mw-customtoggle-";
            std::istringstream classes(Attr(e, "class"));
            std::string token;
            while (classes >> token)
                if (token.rfind(prefix, 0) == 0 && token.size() > prefix.size())
                    return "mw-customcollapsible-" + token.substr(prefix.size());
            return {};
        }

        void AppendDefinitionRows(const GumboNode *root, NativeRail &rail)
        {
            std::vector<const GumboNode *> lists;
            CollectDefinitionLists(root, lists);
            for (auto *dl : lists)
            {
                NativeRailRow row;
                auto flush = [&] {
                    if (row.label.empty()) return;
                    rail.rows.push_back(std::move(row));
                    row = {};
                };
                const auto &children = dl->v.element.children;
                for (unsigned i = 0; i < children.length; ++i)
                {
                    const auto *child = static_cast<const GumboNode *>(children.data[i]);
                    if (IsElement(child, GUMBO_TAG_DT))
                    {
                        flush();
                        row.label = NodeText(child);
                    }
                    else if (IsElement(child, GUMBO_TAG_DD) && !row.label.empty())
                    {
                        auto id = DisclosureId(child->v.element);
                        if (!id.empty())
                        {
                            const auto target = std::find_if(lists.begin(), lists.end(), [&](const auto *list) {
                                return Attr(list->v.element, "id") == id;
                            });
                            if (target != lists.end())
                            {
                                auto entries = CellItems(*target);
                                if (!entries.empty())
                                {
                                    row.disclosure = id;
                                    row.values = std::move(entries);
                                    continue;
                                }
                            }
                            // Suppress dead browser instructions if the wiki omitted the target.
                            row.values.push_back({"Unavailable", {}});
                            continue;
                        }
                        auto items = CellItems(child);
                        row.values.insert(row.values.end(), items.begin(), items.end());
                    }
                }
                flush();
            }
        }

        int PositiveId(std::string_view s)
        {
            int id = 0;
            const auto parsed = std::from_chars(s.data(), s.data() + s.size(), id);
            return parsed.ec == std::errc{} && parsed.ptr == s.data() + s.size() && id > 0 ? id : 0;
        }

        void IdentifyRail(const GumboNode *root, NativeRail &rail)
        {
            const auto &e = root->v.element;
            const bool itemClass = HasClass(e, "item");
            const bool area = HasClass(e, "area") || HasClass(e, "zone") || HasClass(e, "instance") ||
                              HasClass(e, "strike") || HasClass(e, "region");
            for (const auto &row : rail.rows)
            {
                if (RailLabelKey(row.label) != "api") continue;
                if (rail.apiId || row.values.size() != 1) { rail.isItem = false; return; }
                const auto &v = row.values.front();
                rail.apiId = PositiveId(v.text);
                if (!rail.apiId || area) return;
                if (v.href.empty()) { rail.isItem = itemClass; continue; }
                constexpr std::string_view endpoint = "https://api.guildwars2.com/v2/items";
                std::string_view url(v.href);
                if (url.substr(0, endpoint.size()) != endpoint) return;
                url.remove_prefix(endpoint.size());
                if (url.substr(0, 1) == "/")
                    rail.isItem = PositiveId(url.substr(1, url.find('?') - 1)) == rail.apiId;
                else if (url.substr(0, 1) == "?")
                {
                    int ids = 0;
                    while (!url.empty())
                    {
                        url.remove_prefix(1);
                        const auto arg = url.substr(0, url.find('&'));
                        if (arg.substr(0, 4) == "ids=")
                        {
                            if (ids) return;
                            ids = PositiveId(arg.substr(4));
                            if (!ids) return;
                        }
                        url.remove_prefix(arg.size());
                    }
                    rail.isItem = ids == rail.apiId;
                }
            }
        }

        // A region/area infobox stat is the OUTER <span style="white-space:nowrap;">86<span class="inline-icon">
        // ...</span></span>. Collect those outer spans (the ones that CONTAIN an .inline-icon but aren't it).
        void CollectStatSpans(const GumboNode* node, std::vector<const GumboNode*>& out)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return;
            const GumboElement& e = node->v.element;
            if (e.tag == GUMBO_TAG_SPAN && !HasClass(e, "inline-icon") && FindFirstWithClass(node, "inline-icon"))
            {
                out.push_back(node);
                return;   // don't recurse -- the inner .inline-icon span belongs to this stat
            }
            const GumboVector* children = &e.children;
            for (unsigned int i = 0; i < children->length; ++i)
                CollectStatSpans((const GumboNode*)children->data[i], out);
        }

        void CollectStats(const GumboNode* root, NativeRail& rail)
        {
            const GumboNode* stats = FindFirstWithClass(root, "statistics");
            if (!stats) return;
            std::vector<const GumboNode*> spans;
            CollectStatSpans(stats, spans);
            for (const GumboNode* span : spans)
            {
                NativeRailStat st;
                st.count = NodeText(span);   // img produces no text, so this is just the number
                std::string href;
                FindFirstImage(span, st.iconUrl, href);
                if (const GumboNode* a = FindFirst(span, GUMBO_TAG_A))
                    st.label = Attr(a->v.element, "title");
                if (!st.iconUrl.empty()) rail.stats.push_back(std::move(st));
            }
        }

        // Collect the non-icon infobox images: the area map (<p class="image_wrapper">, with its <small> caption),
        // any "Image(s)" screenshot, and (for item/decoration infoboxes) the gallery screenshots -- each a bare
        // <a class="image">. Skips the header icon (.infobox-icon) + stat icons (.statistics/.inline-icon). minWidth
        // gates by the rendered img width so small inline row icons aren't mistaken for gallery images (0 = no gate).
        void CollectAreaImageNodes(const GumboNode* node, bool inWrapper, std::string wrapperCaption,
                                   std::vector<NativeRailImage>& out, int minWidth)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return;
            const GumboElement& e = node->v.element;
            if (HasClass(e, "statistics") || HasClass(e, "inline-icon") || HasClass(e, "infobox-icon")) return;

            if (HasClass(e, "image_wrapper"))
            {
                std::string cap;
                if (const GumboNode* s = FindFirst(node, GUMBO_TAG_SMALL)) cap = NodeText(s);
                const GumboVector* ch = &e.children;
                for (unsigned int i = 0; i < ch->length; ++i)
                    CollectAreaImageNodes((const GumboNode*)ch->data[i], true, cap, out, minWidth);
                return;
            }

            if (e.tag == GUMBO_TAG_A && (HasClass(e, "image") || HasClass(e, "mw-file-description")))
            {
                NativeRailImage im;
                FindFirstImage(node, im.url, im.href);
                int iw = 0;
                if (const GumboNode* img = FindFirst(node, GUMBO_TAG_IMG)) iw = std::atoi(Attr(img->v.element, "width").c_str());
                if (!im.href.empty()) im.href = ResolveWikiUrl(Attr(e, "href"));
                im.caption = inWrapper ? wrapperCaption : std::string();
                if (!im.url.empty() && iw >= minWidth && out.size() < 4) out.push_back(std::move(im));
                return;   // the <img> inside is this anchor's image
            }

            const GumboVector* ch = &e.children;
            for (unsigned int i = 0; i < ch->length; ++i)
                CollectAreaImageNodes((const GumboNode*)ch->data[i], inWrapper, wrapperCaption, out, minWidth);
        }
    }

    NativeRail BuildNativeRail(const std::string& railHtml, const std::string& fallbackTitle)
    {
        NativeRail rail;
        rail.title = CleanText(fallbackTitle);
        if (railHtml.empty()) return rail;

        try
        {
            GumboOutput* gumbo = gumbo_parse_with_options(&kGumboDefaultOptions, railHtml.data(), railHtml.size());
            if (!gumbo) return rail;
            struct Guard
            {
                GumboOutput* g;
                ~Guard() { if (g) gumbo_destroy_output(&kGumboDefaultOptions, g); }
            } guard{ gumbo };

            const GumboNode* root = FindRailRoot(gumbo->root);
            if (!root) root = gumbo->root;

            // A region/area infobox has a completion-stats block and/or a captioned map image. For those we render
            // the stats row + the map/screenshot images (NOT a header icon -- the first <img> there is a stat icon,
            // which is what put a stray heart in the header). Plain item infoboxes keep the small header icon.
            const bool areaStyle = FindFirstWithClass(root, "statistics") || FindFirstWithClass(root, "image_wrapper");
            if (areaStyle)
            {
                CollectStats(root, rail);
                CollectAreaImageNodes(root, false, {}, rail.images, 0);
            }
            else
            {
                const auto *icon = FindFirstWithClass(root, "infobox-icon");
                if (icon || IsElement(root, GUMBO_TAG_TABLE) || HasClass(root->v.element, "tc-wiki-rail-banner"))
                    FindFirstImage(icon ? icon : root, rail.imageUrl, rail.imageHref);
                CollectAreaImageNodes(root, false, {}, rail.images, 80);      // + large gallery/screenshot images (item/decoration infoboxes)
                if (!rail.imageUrl.empty())                                   // never repeat the header icon as a gallery image
                    rail.images.erase(std::remove_if(rail.images.begin(), rail.images.end(),
                        [&](const NativeRailImage& im) { return im.url == rail.imageUrl; }), rail.images.end());
            }

            if (const GumboNode* h = FindFirst(root, GUMBO_TAG_H2))
            {
                const std::string t = NodeText(h);
                if (!t.empty()) rail.title = t;
            }
            if (const GumboNode* h = FindFirstWithClass(root, "heading"))
            {
                const std::string t = NodeText(h);
                if (!t.empty()) rail.title = t;
            }

            AppendDefinitionRows(root, rail);
            if (!rail.rows.empty()) { IdentifyRail(root, rail); return rail; }

            const GumboNode* table = FindRailTable(root);
            if (!table) table = IsElement(root, GUMBO_TAG_TABLE) ? root : FindFirst(root, GUMBO_TAG_TABLE);
            if (!table) return rail;

            std::vector<const GumboNode*> trs;
            CollectRows(table, trs);
            for (const GumboNode* tr : trs)
            {
                std::vector<const GumboNode*> cells;
                DirectCells(tr, cells);
                if (cells.empty()) continue;

                if (cells.size() == 1)
                {
                    const std::string text = NodeText(cells[0]);
                    if (!text.empty() && (rail.title.empty() || rail.title == CleanText(fallbackTitle)))
                        rail.title = text;
                    continue;
                }

                NativeRailRow row;
                row.label = NodeText(cells[0]);
                for (size_t i = 1; i < cells.size(); ++i)
                {
                    std::vector<NativeRailItem> items = CellItems(cells[i]);
                    row.values.insert(row.values.end(), items.begin(), items.end());
                }
                if (row.label.empty() && row.values.empty()) continue;
                rail.rows.push_back(std::move(row));
            }
            IdentifyRail(root, rail);
        }
        catch (...) {}
        return rail;
    }
}
