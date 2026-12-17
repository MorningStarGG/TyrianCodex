#pragma once

#include <algorithm>
#include <vector>

namespace Gw2Ui
{
    struct TabRange
    {
        int first = 0, end = 0;
        float maxWidth = 0.f;
        bool overflow = false;
    };

    // Reserve both paging controls only on overflow. Always include the selected
    // tab and keep its title and close button inside the available strip.
    inline TabRange VisibleTabs(const std::vector<float> &widths, int selected, float available,
                                float gap, float controlWidth)
    {
        const int count = int(widths.size());
        if (!count || available <= 0.f) return {};
        selected = std::clamp(selected, 0, count - 1);
        float total = (count - 1) * gap;
        for (float width : widths) total += width;
        const bool overflow = count > 1 && total > available;
        const float space = std::max(1.f, available - (overflow ? 2.f * (controlWidth + gap) : 0.f));
        TabRange range{selected, selected + 1, space, overflow};
        float used = std::min(space, widths[selected]);
        while (range.first > 0 && used + gap + widths[range.first - 1] <= space)
            used += gap + widths[--range.first];
        while (range.end < count && used + gap + widths[range.end] <= space)
            used += gap + widths[range.end++];
        return range;
    }
}
