#include "ui/wiki/WikiHtmlSanitizer.h"
#include "ui/wiki/WikiStyleAdapter.h"

#include "app/wiki/WikiService.h" // Wiki::IsAllowedImageHost + Wiki::DecodeHtmlEntities (shared)

#include "util/ChatLink.h"
#include <gumbo.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Wiki
{
    namespace
    {
        std::string Lower(std::string s)
        {
            for (char &c : s)
                c = (char)std::tolower((unsigned char)c);
            return s;
        }

        std::string Trim(std::string s)
        {
            while (!s.empty() && std::isspace((unsigned char)s.front()))
                s.erase(s.begin());
            while (!s.empty() && std::isspace((unsigned char)s.back()))
                s.pop_back();
            return s;
        }

        std::string StripTags(const std::string &s)
        {
            std::string out;
            bool tag = false;
            for (char c : s)
            {
                if (c == '<')
                {
                    tag = true;
                    continue;
                }
                if (c == '>')
                {
                    tag = false;
                    continue;
                }
                if (!tag)
                    out.push_back(c);
            }
            return out;
        }

        std::string PlainHtmlText(const std::string &html)
        {
            return Trim(DecodeHtmlEntities(StripTags(html))); // Wiki::DecodeHtmlEntities (shared, in WikiService)
        }

        bool ContainsClass(const std::string &classes, const char *needle)
        {
            const std::string n = Lower(needle);
            std::istringstream in(classes);
            std::string c;
            while (in >> c)
                if (Lower(c) == n)
                    return true;
            return false;
        }

        std::string Attr(const GumboElement &e, const char *name)
        {
            if (GumboAttribute *a = gumbo_get_attribute(&e.attributes, name))
                return a->value ? a->value : "";
            return {};
        }

        bool HasClass(const GumboElement &e, const char *name)
        {
            return ContainsClass(Attr(e, "class"), name);
        }

        bool HasAnyClass(const GumboElement &e, std::initializer_list<const char *> names)
        {
            for (const char *n : names)
                if (HasClass(e, n))
                    return true;
            return false;
        }

        bool StyleHidden(const GumboElement &e)
        {
            const std::string s = Lower(Attr(e, "style"));
            return s.find("display:none") != std::string::npos ||
                   s.find("display: none") != std::string::npos ||
                   s.find("visibility:hidden") != std::string::npos ||
                   s.find("visibility: hidden") != std::string::npos;
        }

        bool IsUnsafeUrl(const std::string &url)
        {
            const std::string u = Lower(url);
            return u.find("javascript:") == 0 || u.find("data:text/html") == 0 || u.find("vbscript:") == 0;
        }

        bool SafeInlineStyle(const std::string &style)
        {
            const std::string s = Lower(style);
            return s.find("expression(") == std::string::npos &&
                   s.find("javascript:") == std::string::npos &&
                   s.find("behavior:") == std::string::npos &&
                   s.find("-moz-binding") == std::string::npos;
        }

        std::string EscapeText(const std::string &s)
        {
            std::string out;
            out.reserve(s.size());
            for (char c : s)
            {
                switch (c)
                {
                case '&':
                    out += "&amp;";
                    break;
                case '<':
                    out += "&lt;";
                    break;
                case '>':
                    out += "&gt;";
                    break;
                default:
                    out.push_back(c);
                    break;
                }
            }
            return out;
        }

        std::string EscapeAttr(const std::string &s)
        {
            std::string out;
            out.reserve(s.size());
            for (char c : s)
            {
                switch (c)
                {
                case '&':
                    out += "&amp;";
                    break;
                case '<':
                    out += "&lt;";
                    break;
                case '>':
                    out += "&gt;";
                    break;
                case '"':
                    out += "&quot;";
                    break;
                default:
                    out.push_back(c);
                    break;
                }
            }
            return out;
        }

        int ChatTypeCode(const std::string &raw)
        {
            const std::string type = Lower(Trim(raw));
            if (type == "item")
                return 2;
            if (type == "text")
                return 3;
            if (type == "map")
                return 4;
            if (type == "skill")
                return 6;
            if (type == "trait")
                return 7;
            if (type == "recipe")
                return 9;
            if (type == "skin")
                return 10;
            if (type == "outfit")
                return 11;
            return 0;
        }

        std::string BuildChatLink(const std::string &type, int id)
        {
            const int code = ChatTypeCode(type);
            if (code <= 0 || id <= 0)
                return {};

            return ChatLink::Encode(static_cast<unsigned char>(code), id);
        }

        std::string TagName(const GumboNode *node)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT)
                return {};
            const char *norm = gumbo_normalized_tagname(node->v.element.tag);
            if (norm && *norm)
                return norm;
            GumboStringPiece p = node->v.element.original_tag;
            gumbo_tag_from_original_text(&p);
            return p.data ? std::string(p.data, p.length) : std::string();
        }

        bool IsSkippedElement(const GumboElement &e)
        {
            const std::string id = Lower(Attr(e, "id"));
            if (id == "toc" || id == "mw-toc-heading")
                return true;
            if (e.tag == GUMBO_TAG_SCRIPT || e.tag == GUMBO_TAG_FORM || e.tag == GUMBO_TAG_IFRAME ||
                e.tag == GUMBO_TAG_OBJECT || e.tag == GUMBO_TAG_EMBED || e.tag == GUMBO_TAG_INPUT ||
                e.tag == GUMBO_TAG_BUTTON || e.tag == GUMBO_TAG_TEXTAREA || e.tag == GUMBO_TAG_SELECT ||
                e.tag == GUMBO_TAG_NOSCRIPT)
                return true;

            if (StyleHidden(e))
                return true;
            if (HasAnyClass(e, {"mw-editsection", "mw-empty-elt", "metadata", "noprint", "wikipopup",
                                "reference", "references", "printfooter", "catlinks", "navbox", "sistersitebox",
                                "plainlinksneverexpand", "toc", "toctitle", "mw-toc"}))
                return true;
            return false;
        }

        const GumboNode *OnlyElement(const GumboElement &parent)
        {
            const GumboNode *element = nullptr;
            for (unsigned i = 0; i < parent.children.length; ++i)
            {
                const auto *child = static_cast<const GumboNode *>(parent.children.data[i]);
                if (child->type == GUMBO_NODE_WHITESPACE || child->type == GUMBO_NODE_COMMENT)
                    continue;
                if (child->type != GUMBO_NODE_ELEMENT || element)
                    return nullptr;
                element = child;
            }
            return element;
        }

        // Recognition and serialization must agree about which images can be used.
        std::string ArticleImageUrl(const std::string &src)
        {
            if (src.empty() || IsUnsafeUrl(src))
                return {};
            auto url = ResolveWikiUrl(src);
            if (!IsAllowedImageHost(url))
                return {};
            return url;
        }

        // A banner can replace a standalone image. Keep captions, galleries and
        // links to other articles in the document where they remain usable.
        bool IsImageRailCandidate(const GumboNode *node)
        {
            const auto &outer = node->v.element;
            if (!HasClass(outer, "floatright") && !HasClass(outer, "tright")) return false;
            while (node)
            {
                const auto &e = node->v.element;
                if (IsSkippedElement(e)) return false;
                if (e.tag == GUMBO_TAG_IMG) return !ArticleImageUrl(Attr(e, "src")).empty();
                if (e.tag == GUMBO_TAG_A)
                {
                    const auto href = ResolveWikiUrl(Attr(e, "href"));
                    if (!href.empty() && href.rfind("https://wiki.guildwars2.com/wiki/File:", 0) != 0)
                        return false;
                }
                node = OnlyElement(e);
            }
            return false;
        }

        bool IsUnsupportedWidget(const GumboElement &e)
        {
            return HasAnyClass(e, {"zone-map", "leaflet-container", "interactive-map"}) ||
                   (Attr(e, "id").find("map") != std::string::npos && HasClass(e, "map"));
        }

        // Select one visible infobox before removing anything from the article.
        // A floated thumbnail is a fallback only. Recipes belong to the article.
        const GumboNode *SelectRail(const GumboNode *node, const GumboNode *&thumbnail)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
            const auto &e = node->v.element;
            if (IsSkippedElement(e) || IsUnsupportedWidget(e) || HasClass(e, "recipe-box"))
                return nullptr;
            if (HasClass(e, "infobox")) return node;
            if (!thumbnail && IsImageRailCandidate(node))
                thumbnail = node;
            for (unsigned i = 0; i < e.children.length; ++i)
                if (auto hit = SelectRail(static_cast<const GumboNode *>(e.children.data[i]), thumbnail))
                    return hit;
            return nullptr;
        }

        bool IsVoidTag(const std::string &tag)
        {
            static const std::unordered_set<std::string> kVoid = {
                "area", "base", "br", "col", "embed", "hr", "img", "input",
                "link", "meta", "param", "source", "track", "wbr"};
            return kVoid.count(tag) != 0;
        }

        bool KeepAttrForTag(const std::string &tag, const std::string &name)
        {
            if (name == "class" || name == "id" || name == "title" || name == "style")
                return true;
            if ((name == "href" || name == "name") && tag == "a")
                return true;
            if ((name == "src" || name == "alt" || name == "width" || name == "height") && tag == "img")
                return true;
            if (name == "colspan" || name == "rowspan" || name == "align" || name == "valign")
                return true;
            if (name.find("data-file-") == 0)
                return true;
            return false;
        }

        // Gumbo already decoded entities. Whitespace between amounts and icons
        // can be ordinary HTML space, NBSP or narrow NBSP.
        void SkipSpaces(std::string_view &text)
        {
            while (!text.empty())
            {
                if (std::isspace((unsigned char)text.front()))
                    text.remove_prefix(1);
                else if (text.substr(0, 2) == "\xC2\xA0")
                    text.remove_prefix(2);
                else if (text.substr(0, 3) == "\xE2\x80\xAF")
                    text.remove_prefix(3);
                else
                    break;
            }
        }

        bool IsIconImage(const GumboElement &img)
        {
            // Allow the wiki's small and medium icons, leaving larger artwork alone.
            constexpr unsigned maxIconSize = 40;
            for (const char *dimension : {"width", "height"})
            {
                const auto value = Attr(img, dimension);
                if (value.empty())
                    continue;
                unsigned pixels = 0;
                const char *end = value.data() + value.size();
                const auto result = std::from_chars(value.data(), end, pixels);
                if (result.ec != std::errc() || result.ptr != end || !pixels || pixels > maxIconSize)
                    return false;
            }
            return !ArticleImageUrl(Attr(img, "src")).empty();
        }

        // MediaWiki can wrap a linked image in mw:File, inline-icon and a
        // baseline adjustment. Follow only these single-child wrappers. Keep
        // the original nodes for serialization so links and titles survive.
        bool IsIcon(const GumboNode *node)
        {
            while (node && node->type == GUMBO_NODE_ELEMENT)
            {
                const auto &e = node->v.element;
                if (IsSkippedElement(e))
                    return false;
                if (e.tag == GUMBO_TAG_IMG)
                    return IsIconImage(e);
                if (e.tag == GUMBO_TAG_SPAN)
                {
                    const auto style = Attr(e, "style");
                    const bool supported = style.empty()
                        ? Attr(e, "typeof") == "mw:File" || HasClass(e, "inline-icon")
                        : IsIconAlignment(style);
                    if (!supported)
                        return false;
                }
                else if (e.tag != GUMBO_TAG_A)
                    return false;
                node = OnlyElement(e);
            }
            return false;
        }

        // Keep the original digits and punctuation. Reject malformed thousands
        // groups and any trailing prose so partial matches preserve the original cell.
        std::string_view ReadAmount(std::string_view text)
        {
            const auto start = text;
            const auto digits = [](std::string_view s) { return s.substr(0, s.find_first_not_of("0123456789")); };
            const auto first = digits(text);
            if (first.empty())
                return {};
            text.remove_prefix(first.size());
            while (!text.empty() && text.front() == ',')
            {
                text.remove_prefix(1);
                if (first.size() > 3 || digits(text).size() != 3)
                    return {};
                text.remove_prefix(3);
            }
            const auto amount = start.substr(0, start.size() - text.size());
            SkipSpaces(text);
            return text.empty() ? amount : std::string_view{};
        }

        struct CostPart
        {
            std::string amount;
            const GumboNode *iconOrPrice;
        };

        // Match the entire cell before serializing anything so a failed match has
        // no side effects. A price span already groups all its coin denominations.
        std::vector<CostPart> ReadCost(const GumboElement &cell, bool denominations = false)
        {
            std::vector<CostPart> parts;
            std::string pending;
            for (unsigned i = 0; i < cell.children.length; ++i)
            {
                const auto *node = static_cast<const GumboNode *>(cell.children.data[i]);
                if (node->type == GUMBO_NODE_COMMENT || node->type == GUMBO_NODE_WHITESPACE)
                    continue;
                if (node->type == GUMBO_NODE_TEXT)
                {
                    pending += node->v.text.text;
                    continue;
                }
                if (node->type != GUMBO_NODE_ELEMENT)
                    return {};
                std::string_view text(pending);
                SkipSpaces(text);
                if (!denominations && !parts.empty())
                {
                    if (text.empty() || text.front() != '+')
                        return {};
                    text.remove_prefix(1);
                    SkipSpaces(text);
                }

                const auto &e = node->v.element;
                if (!denominations && e.tag == GUMBO_TAG_SPAN && HasClass(e, "price"))
                {
                    if (!text.empty() || IsSkippedElement(e) || ReadCost(e, true).empty())
                        return {};
                    parts.push_back({{}, node});
                }
                else
                {
                    const auto amount = ReadAmount(text);
                    if (amount.empty() || !IsIcon(node))
                        return {};
                    parts.push_back({std::string(amount), node});
                }
                pending.clear();
            }
            std::string_view tail(pending);
            SkipSpaces(tail);
            if (!tail.empty())
                return {};
            return parts;
        }

        std::string SerializeNode(const GumboNode *node, const GumboNode *rail, SanitizedHtml &out);

        std::string SerializeChildren(const GumboNode *node, const GumboNode *rail, SanitizedHtml &out)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT)
                return {};
            std::string s;
            const auto &parent = node->v.element;
            if (parent.tag == GUMBO_TAG_TD)
            {
                const auto parts = ReadCost(parent);
                if (!parts.empty())
                {
                    s = "<span class=\"tc-cost\">";
                    for (size_t i = 0; i < parts.size(); ++i)
                    {
                        const auto &part = parts[i];
                        s += "<span class=\"tc-cost-part\">";
                        if (i != 0)
                            s += "+&#160;";
                        if (!part.amount.empty())
                            s += part.amount + "&#160;";
                        s += SerializeNode(part.iconOrPrice, rail, out);
                        s += "</span>";
                    }
                    return s + "</span>";
                }
            }
            const GumboVector *children = &parent.children;
            for (unsigned int i = 0; i < children->length; ++i)
                s += SerializeNode((const GumboNode *)children->data[i], rail, out);
            return s;
        }

        std::string SerializeElement(const GumboNode *node, const GumboNode *rail, SanitizedHtml &out)
        {
            const GumboElement &e = node->v.element;
            if (IsSkippedElement(e))
                return {};

            if (IsUnsupportedWidget(e))
            {
                out.skippedWidgets.push_back("interactive map");
                return "<div class=\"tc-unsupported-widget\"><b>Interactive map</b><br/>This wiki widget requires browser JavaScript.</div>";
            }

            if (HasClass(e, "gamelink"))
            {
                const std::string link = BuildChatLink(Attr(e, "data-type"), std::atoi(Attr(e, "data-id").c_str()));
                if (link.empty())
                    return {};
                return "<a class=\"tc-chatlink\" href=\"#tc-chatlink:" + EscapeAttr(link) +
                       "\" title=\"Click to copy chat link\">" + EscapeText(link) + "</a>";
            }

            if (node == rail)
            {
                if (HasClass(e, "infobox"))
                    out.railHtml = SerializeElement(node, nullptr, out);
                else
                    out.railHtml = "<div class=\"tc-wiki-rail-fallback tc-wiki-rail-banner\"><h2>" +
                        EscapeText(out.railTitle) + "</h2>" + SerializeElement(node, nullptr, out) + "</div>";
                return {};
            }

            std::string tag = TagName(node);
            if (tag.empty())
                return SerializeChildren(node, rail, out);

            if (tag == "html" || tag == "body")
                return SerializeChildren(node, rail, out);
            if (tag == "head" || tag == "style" || tag == "meta" || tag == "link")
                return {};

            // litehtml accumulates relative offsets on inline spans at every reflow.
            // Replace the baseline nudge once and let the image align in normal flow.
            const bool alignIcon = e.tag == GUMBO_TAG_SPAN && !Attr(e, "style").empty() && IsIcon(node);
            std::string s = "<" + tag;
            if (alignIcon)
            {
                const auto classes = Attr(e, "class");
                s += " class=\"tc-inline-icon";
                if (!classes.empty())
                    s += " " + EscapeAttr(classes);
                s += "\"";
            }
            const GumboVector *attrs = &e.attributes;
            for (unsigned int i = 0; i < attrs->length; ++i)
            {
                const GumboAttribute *a = (const GumboAttribute *)attrs->data[i];
                if (!a || !a->name || !a->value)
                    continue;
                std::string name = Lower(a->name);
                if (name.rfind("on", 0) == 0)
                    continue;
                if (alignIcon && (name == "style" || name == "class"))
                    continue;
                if (!KeepAttrForTag(tag, name))
                    continue;
                std::string value = a->value;
                if (name == "style" && !SafeInlineStyle(value))
                    continue;
                if (name == "src") // KeepAttrForTag limits src to images.
                {
                    value = ArticleImageUrl(value);
                    if (value.empty())
                        continue;
                    out.imageUrls.push_back(value);
                }
                else if (name == "href")
                {
                    if (IsUnsafeUrl(value))
                        continue;
                    value = ResolveWikiUrl(value);
                }
                s += " " + name + "=\"" + EscapeAttr(value) + "\"";
            }
            s += ">";
            if (!IsVoidTag(tag))
            {
                s += SerializeChildren(node, rail, out);
                s += "</" + tag + ">";
            }
            return s;
        }

        std::string SerializeNode(const GumboNode *node, const GumboNode *rail, SanitizedHtml &out)
        {
            if (!node)
                return {};
            switch (node->type)
            {
            case GUMBO_NODE_TEXT:
            case GUMBO_NODE_WHITESPACE:
                return EscapeText(node->v.text.text ? node->v.text.text : "");
            case GUMBO_NODE_ELEMENT:
            case GUMBO_NODE_TEMPLATE:
                return SerializeElement(node, rail, out);
            default:
                return {};
            }
        }

        const GumboNode *FindParserOutput(const GumboNode *node)
        {
            if (!node || node->type != GUMBO_NODE_ELEMENT)
                return nullptr;
            if (HasClass(node->v.element, "mw-parser-output"))
                return node;
            const GumboVector *children = &node->v.element.children;
            for (unsigned int i = 0; i < children->length; ++i)
            {
                if (const GumboNode *hit = FindParserOutput((const GumboNode *)children->data[i]))
                    return hit;
            }
            return nullptr;
        }
    }

    std::string ResolveWikiUrl(const std::string &url, const std::string &baseUrl)
    {
        if (url.empty())
            return {};
        if (url.rfind("//", 0) == 0)
            return "https:" + url;
        if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0)
            return url;
        if (url[0] == '/')
            return std::string("https://wiki.guildwars2.com") + url;
        if (url[0] == '#')
            return url;
        size_t slash = baseUrl.find_last_of('/');
        const std::string base = (slash == std::string::npos) ? baseUrl : baseUrl.substr(0, slash + 1);
        return base + url;
    }

    SanitizedHtml SanitizeArticleHtml(const std::string &html, const std::string &title)
    {
        SanitizedHtml out;
        try
        {
            std::string plainTitle = PlainHtmlText(title);
            if (plainTitle.empty())
                plainTitle = title;
            GumboOutput *gumbo = gumbo_parse_with_options(&kGumboDefaultOptions, html.data(), html.size());
            if (!gumbo)
            {
                out.articleHtml = "<div class=\"tc-wiki-doc\"><p>Could not parse wiki article.</p></div>";
                return out;
            }
            // RAII: gumbo_destroy_output must run even if the recursive serialize below throws.
            struct GumboGuard
            {
                GumboOutput *g;
                ~GumboGuard()
                {
                    if (g)
                        gumbo_destroy_output(&kGumboDefaultOptions, g);
                }
            } guard{gumbo};

            const GumboNode *root = FindParserOutput(gumbo->root);
            if (!root)
                root = gumbo->root;
            out.railTitle = plainTitle;
            const GumboNode *thumbnail = nullptr;
            const auto *rail = SelectRail(root, thumbnail);
            if (!rail) rail = thumbnail;
            out.articleHtml = "<div class=\"tc-wiki-doc\"><h1>" + EscapeText(plainTitle) + "</h1>" + SerializeChildren(root, rail, out) + "</div>";
            if (out.railHtml.empty())
                out.railHtml = "<div class=\"tc-wiki-rail-fallback\"><h2>" + EscapeText(plainTitle) + "</h2></div>";
        }
        catch (...)
        {
            // Never let a parse/serialize failure escape into the render path; return a safe article.
            out = SanitizedHtml{};
            out.articleHtml = "<div class=\"tc-wiki-doc\"><p>Could not display this wiki article.</p></div>";
        }
        return out;
    }
}
