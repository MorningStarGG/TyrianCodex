#pragma once

#include "app/wiki/WikiService.h"
#include "util/ImageCache.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace Wiki::Images
{
    // Catalog art is trusted separately. Never allow an article to select a catalog host.
    inline bool Allowed(const std::string &url, bool catalog)
    {
        return IsAllowedImageHost(url) || (catalog && url.rfind("https://render.guildwars2.com/", 0) == 0);
    }

    inline std::string TextureId(const std::string &url)
    {
        std::uint64_t hash = 1469598103934665603ull;
        for (unsigned char c : url)
            hash = (hash ^ c) * 1099511628211ull;
        char id[32];
        std::snprintf(id, sizeof(id), "TC_WIKI_IMG_%llx", (unsigned long long)hash);
        return id;
    }

    inline const Texture_t *Get(const std::string &url, bool catalog = false)
    {
        return Allowed(url, catalog) ? ImageCache::GetUrl(TextureId(url).c_str(), url.c_str()) : nullptr;
    }

    inline void Prefetch(const std::string &url, bool catalog = false)
    {
        if (Allowed(url, catalog))
            ImageCache::PrefetchUrl(TextureId(url).c_str(), url.c_str());
    }

    inline std::string Original(const std::string &url)
    {
        const std::string prefix = "/images/thumb/";
        const auto thumb = url.find(prefix);
        const auto last = url.rfind('/');
        if (thumb == std::string::npos || last <= thumb + prefix.size())
            return url;
        return url.substr(0, thumb) + "/images/" + url.substr(thumb + prefix.size(), last - thumb - prefix.size());
    }
}
