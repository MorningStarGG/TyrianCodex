#include "ui/wiki/WikiStyleAdapter.h"
#include "ui/wiki/WikiHtmlSanitizer.h"

#include <litehtml/css_parser.h>

#include <algorithm>
#include <string_view>
#include <cmath>
#include <string>

namespace Wiki
{
    namespace
    {
        struct Rgb { int r = 0, g = 0, b = 0; };
        struct Hsl { float h = 0.f, s = 0.f, l = 0.f; };

        float Clamp01(float v) { return std::max(0.f, std::min(1.f, v)); }

        Hsl ToHsl(Rgb c)
        {
            const float r = c.r / 255.f, g = c.g / 255.f, b = c.b / 255.f;
            const float mx = std::max({ r, g, b });
            const float mn = std::min({ r, g, b });
            Hsl hsl;
            hsl.l = (mx + mn) * 0.5f;
            if (mx == mn) return hsl;
            const float d = mx - mn;
            hsl.s = hsl.l > 0.5f ? d / (2.f - mx - mn) : d / (mx + mn);
            if (mx == r) hsl.h = (g - b) / d + (g < b ? 6.f : 0.f);
            else if (mx == g) hsl.h = (b - r) / d + 2.f;
            else hsl.h = (r - g) / d + 4.f;
            hsl.h /= 6.f;
            return hsl;
        }

        float HueToRgb(float p, float q, float t)
        {
            if (t < 0.f) t += 1.f;
            if (t > 1.f) t -= 1.f;
            if (t < 1.f / 6.f) return p + (q - p) * 6.f * t;
            if (t < 1.f / 2.f) return q;
            if (t < 2.f / 3.f) return p + (q - p) * (2.f / 3.f - t) * 6.f;
            return p;
        }

        Rgb FromHsl(Hsl hsl)
        {
            float r, g, b;
            if (hsl.s == 0.f) r = g = b = hsl.l;
            else
            {
                const float q = hsl.l < 0.5f ? hsl.l * (1.f + hsl.s) : hsl.l + hsl.s - hsl.l * hsl.s;
                const float p = 2.f * hsl.l - q;
                r = HueToRgb(p, q, hsl.h + 1.f / 3.f);
                g = HueToRgb(p, q, hsl.h);
                b = HueToRgb(p, q, hsl.h - 1.f / 3.f);
            }
            return Rgb{ (int)std::round(Clamp01(r) * 255.f), (int)std::round(Clamp01(g) * 255.f), (int)std::round(Clamp01(b) * 255.f) };
        }

        using Color = litehtml::web_color;

        Color Over(Color top, Color base)
        {
            const auto mix = [alpha = int(top.alpha)](int a, int b)
            { return (a * alpha + b * (255 - alpha) + 127) / 255; };
            return Color(mix(top.red, base.red), mix(top.green, base.green), mix(top.blue, base.blue));
        }

        float Luminance(Color c)
        {
            auto linear = [](float value)
            {
                const float v = value / 255.f;
                return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
            };
            return 0.2126f * linear(c.red) + 0.7152f * linear(c.green) + 0.0722f * linear(c.blue);
        }

        Color WithLightness(Color c, float lightness)
        {
            auto hsl = ToHsl({c.red, c.green, c.blue});
            hsl.l = lightness;
            const auto rgb = FromHsl(hsl);
            return Color(rgb.r, rgb.g, rgb.b, c.alpha);
        }

        // Already dark surfaces and legible foregrounds are fixed points. A hover change can
        // recompute just one subtree, leaving the rest of our previous pass in place.
        Color Surface(Color c, bool header)
        {
            if (c.alpha && Luminance(c) > 0.095f)
                return WithLightness(c, header ? 0.17f : 0.13f);
            return c;
        }

        Color Readable(Color text, Color surface)
        {
            if (!text.alpha || Contrast(text, surface) >= 4.5f)
                return text;
            text.alpha = 255;
            for (float light : {0.68f, 0.76f, 0.84f, 0.92f})
            {
                const Color candidate = WithLightness(text, light);
                if (Contrast(candidate, surface) >= 4.5f)
                    return candidate;
            }
            return litehtml::web_color::white;
        }

        // Keep standalone CSS icons. Only a box containing visible text needs a contrast check.
        bool HasText(const litehtml::element &el)
        {
            if (el.is_text())
                return !el.is_space();
            if (el.css().get_display() == litehtml::display_none)
                return false;
            for (const auto &child : el.children())
                if (HasText(*child))
                    return true;
            return false;
        }

        void Adapt(litehtml::element &el, Color surface)
        {
            auto &css = el.css_w();
            auto &line = css.line_height_w().computed_value;
            if (line > 0)
                line = std::max(line, css.get_font_metrics().height);
            if (el.is_text())
                return;
            const auto display = css.get_display();
            if (display == litehtml::display_none)
                return;
            const std::string_view tag(el.get_tagName());
            const auto &bg = css.get_bg();
            const auto color = Surface(bg.m_color, tag == "th");
            surface = Over(color, surface);

            // Resolve every layer AFTER the cascade. A gradient is painted on top of
            // background-color, even on plain divs, nested boxes and hover states.
            bool removeArt = std::any_of(bg.m_image.begin(), bg.m_image.end(),
                                         [](const auto &layer) { return !layer.is_empty(); }) && HasText(el);
            if (removeArt && bg.m_image.size() == 1 && IsHeaderOverlay(bg.m_image.front().url))
            {
                const Color brightest = Over(Color(255, 255, 255, HeaderOverlayAlpha), surface);
                if (Contrast(Color::white, brightest) >= 4.5f)
                {
                    surface = brightest;
                    removeArt = false;
                }
            }
            if (removeArt || color != bg.m_color)
            {
                auto adjusted = bg;
                adjusted.m_color = color;
                if (removeArt)
                    adjusted.m_image.clear();
                css.set_bg(adjusted);
            }
            css.set_color(Readable(css.get_color(), surface));
            if (css.get_borders().is_visible())
            {
                auto borders = css.get_borders();
                for (auto *side : {&borders.top, &borders.left, &borders.bottom, &borders.right})
                    if (side->color.alpha && Luminance(side->color) > 0.45f)
                        side->color = WithLightness(side->color, 0.4f);
                css.set_borders(borders);
            }
            for (const auto &child : el.children())
                Adapt(*child, surface);
        }
    }

    float Contrast(litehtml::web_color text, litehtml::web_color background)
    {
        const float a = Luminance(Over(text, background)), b = Luminance(background);
        return (std::max(a, b) + 0.05f) / (std::min(a, b) + 0.05f);
    }

    bool IsHeaderOverlay(const std::string &url)
    {
        return ResolveWikiUrl(url) == "https://wiki.guildwars2.com/images/c/cc/Infobox_header_overlay.png";
    }

    void AdaptDocument(litehtml::document &doc)
    {
        if (auto root = doc.root())
            Adapt(*root, ArticleBackground);
    }

    bool IsIconAlignment(const std::string &style)
    {
        // Only replace a pure icon alignment style. Let the same CSS parser that
        // renders the article handle case, whitespace and declaration order.
        litehtml::raw_declaration::vector declarations;
        litehtml::raw_rule::vector rules;
        litehtml::css_parser(litehtml::normalize(style, litehtml::f_componentize))
            .consume_style_block_contents(declarations, rules);
        constexpr float maxAlignmentPx = 4.f;
        bool relative = false, baseline = false;
        for (const auto &decl : declarations)
        {
            if (decl.value.size() != 1)
                return false;
            const auto &value = decl.value.front();
            const auto name = litehtml::lowcase(decl.name);
            if (name == "position" && value.ident() == "relative")
                relative = true;
            else if ((name == "bottom" || name == "right" || name == "left") &&
                     value.type == litehtml::DIMENSION && litehtml::lowcase(value.unit) == "px" &&
                     std::fabs(value.n.number) <= maxAlignmentPx)
                baseline |= name == "bottom";
            else
                return false;
        }
        return relative && baseline && rules.empty();
    }

    std::string BuildTyrianWikiCss(const std::string& wikiCss)
    {
        std::string css = wikiCss;
        css += R"CSS(
html, body, .mw-parser-output, .tc-wiki-doc {
  color: #E8DDC6;
  background: transparent;
  font-family: Menomonia, Arial, sans-serif;
  font-size: 17px;
  line-height: 1.45;
}
/* Keep the inset inside the viewport. The UA body margins increase the scroll area. */
html, body { margin: 0; padding: 0; }
.tc-wiki-doc { padding: 8px 8px 28px; }
.tc-wiki-doc div.infobox, .tc-wiki-doc div.recipe-box {
  float: none;
  margin-left: 0 !important;
  margin-right: 0 !important;
}
.tc-wiki-doc h1 { display: none; }
a, a:link, a:visited { color: #67AFFF; text-decoration: none; }
a:hover { color: #9CCBFF; text-decoration: underline; }
p { margin: 0 0 0.85em 0; }
h1, h2, h3, h4, h5, h6 {
  color: #FFDD82;
  border-bottom: 1px solid rgba(196, 176, 128, 0.32);
  margin: 1.0em 0 0.45em 0;
  padding-bottom: 0.18em;
  font-weight: bold;
}
ul, ol { margin-top: 0.2em; margin-bottom: 0.7em; }
li { margin: 0.12em 0; }
table, .table, .wikitable {
  border-collapse: collapse;
  background-color: rgba(20, 20, 18, 0.58);
  color: #E8DDC6;
  max-width: 100%;
  box-sizing: border-box;
}
.tc-wiki-doc table { max-width: 100%; box-sizing: border-box; }
/* Keep litehtml's inherited alignment. Row groups default to middle. */
td, th {
  border: 1px solid rgba(169, 139, 82, 0.38);
  padding: 5px 7px;
}
tr:nth-child(even) { background-color: rgba(48, 44, 37, 0.55); }
th { font-weight: bold; color: #F5E6B4; background-color: #393129; }
table, td, th, li, p, small {
  line-height: 1.35;
}
.tc-wiki-doc table,
.tc-wiki-doc td,
.tc-wiki-doc th {
  font-size: 16px;
}
.tc-wiki-doc small,
.tc-wiki-doc .small,
.tc-wiki-doc .navbox,
.tc-wiki-doc .navbox td,
.tc-wiki-doc .navbox th,
.tc-wiki-doc .navbox li {
  font-size: 15px;
  line-height: 1.35;
}
.infobox, .recipe-box {
  width: 100%;
  max-width: 100%;
  box-sizing: border-box;
  background-color: rgba(20, 20, 18, 0.50);
  border: 1px solid rgba(169, 139, 82, 0.42);
}
.tc-wiki-doc div.infobox .wrapper,
.tc-wiki-doc div.recipe-box .wrapper {
  clear: both;
  padding: 0;
}
.tc-wiki-doc div.infobox dl,
.tc-wiki-doc div.recipe-box dl {
  clear: both;
  margin: 6px 0 6px 88px;
  padding: 0;
  border-left: 2px solid rgba(169, 139, 82, 0.78);
}
.tc-wiki-doc div.ingredients dl {
  clear: both;
  margin: 6px 0 6px 34px;
  padding: 0;
  border-left: 2px solid rgba(169, 139, 82, 0.72);
}
.tc-wiki-doc div.infobox dt,
.tc-wiki-doc div.recipe-box dt {
  float: left;
  clear: left;
  width: 88px;
  box-sizing: border-box;
  margin: 0 0 0 -88px;
  padding: 3px 8px 3px 3px;
  border: 0;
  line-height: 1.45;
  text-align: right;
  font-weight: bold;
}
.tc-wiki-doc div.infobox dd,
.tc-wiki-doc div.recipe-box dd {
  float: none;
  display: block;
  min-height: 22px;
  margin: 0;
  padding: 3px 7px;
  border: 0;
  line-height: 1.45;
}
.tc-wiki-doc div.recipe-box .subheading {
  clear: both;
  margin-top: 7px;
  margin-bottom: 5px;
}
.tc-wiki-doc div.ingredients dt {
  float: left;
  clear: left;
  width: 34px;
  box-sizing: border-box;
  margin: 0 0 0 -34px;
  padding: 2px 6px 2px 2px;
  border: 0;
  line-height: 1.45;
  text-align: right;
  font-weight: normal;
}
.tc-wiki-doc div.ingredients dd {
  float: none;
  display: block;
  min-height: 24px;
  margin: 0;
  padding: 2px 7px;
  border: 0;
  line-height: 1.45;
}
.tc-wiki-doc .tc-chatlink {
  white-space: nowrap;
  cursor: pointer;
}
.tc-wiki-doc .tc-cost {
  display: block;
  text-align: right;
}
.tc-wiki-doc .tc-cost-part {
  display: block;
  white-space: nowrap;
}
.tc-wiki-doc .tc-cost-part .price { white-space: nowrap; }
.tc-wiki-doc .tc-inline-icon img, .tc-wiki-doc .tc-cost-part img {
  vertical-align: middle;
}
.infobox img, .recipe-box img, .floatright img, .thumb img, .gallery img {
  max-width: 100%;
  height: auto;
}
.floatright, .tright {
  float: right;
  max-width: 45%;
  margin: 0 0 0.75em 1em;
}
ul.gallery {
  display: block;
  margin: 0.4em 0;
  padding: 0;
}
li.gallerybox {
  display: inline-block;
  vertical-align: top;
  margin: 6px;
  padding: 6px;
  background-color: rgba(12, 12, 12, 0.40);
  border: 1px solid rgba(169, 139, 82, 0.35);
}
div.gallerytext { font-size: 15px; color: #D9CFAF; text-align: center; }
.inline-icon, .item-icon.small, .item-icon.medium { display: inline-block; vertical-align: middle; }
.tc-wiki-doc .inline-icon img { position: static; bottom: auto; vertical-align: middle; }
.inline-icon img, .item-icon.small img { width: 20px; height: 20px; }
.item-icon.medium img { width: 35px; height: 35px; }
.tc-unsupported-widget {
  margin: 10px 0;
  padding: 12px;
  border: 1px solid rgba(169, 139, 82, 0.55);
  background-color: rgba(20, 18, 14, 0.72);
  color: #E8DDC6;
}
)CSS";
        return css;
    }
}
