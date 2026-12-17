#pragma once

#include <string>
#include <litehtml.h>

namespace Wiki
{
    inline const litehtml::web_color ArticleBackground{20, 18, 16};
    // Bound the brightest possible blend even if the wiki replaces its header overlay.
    inline constexpr unsigned char HeaderOverlayAlpha = 71;
    bool IsHeaderOverlay(const std::string &url);
    // After cascade, including inline declarations, variables and dynamic pseudo-classes.
    void AdaptDocument(litehtml::document &doc);
    float Contrast(litehtml::web_color text, litehtml::web_color opaqueBackground);
    // Recognize the wiki's small baseline adjustments on image-only spans.
    bool IsIconAlignment(const std::string &style);
    std::string BuildTyrianWikiCss(const std::string& wikiCss);
}
