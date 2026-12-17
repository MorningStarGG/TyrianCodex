#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace Gw2Ui::Scale
{
    inline constexpr int Min = 60, Max = 200, Step = 5, Count = (Max - Min) / Step + 1;
    inline int Index(float scale)
    {
        const float percent = std::isfinite(scale) ? std::clamp(scale * 100.f, float(Min), float(Max)) : 100.f;
        return int(std::lround((percent - Min) / Step));
    }
    inline constexpr float Value(int index)
    {
        return (Min + std::clamp(index, 0, Count - 1) * Step) / 100.f;
    }
    inline float Snap(float scale) { return Value(Index(scale)); }
    inline const char *const *Labels()
    {
        struct Names
        {
            std::array<std::string, Count> storage;
            std::array<const char *, Count> labels;
            Names()
            {
                for (int i = 0; i < Count; ++i)
                {
                    storage[i] = std::to_string(Min + Step * i) + "%";
                    labels[i] = storage[i].c_str();
                }
            }
        };
        static const Names names;
        return names.labels.data();
    }

    // Zero means no independent preference yet. Following the UI never overwrites a saved zoom.
    struct Inherited
    {
        bool follow = true;
        float independent = 0.f;

        float Effective(float parent) const { return Snap(follow || independent <= 0.f ? parent : independent); }
        void Set(float value)
        {
            independent = Snap(value);
            follow = false;
        }
        void Follow(bool on, float parent)
        {
            if (!on && (!std::isfinite(independent) || independent <= 0.f))
                independent = Snap(parent);
            follow = on;
        }
        void Normalize(float parent)
        {
            independent = independent > 0.f && std::isfinite(independent) ? Snap(independent) : 0.f;
            Follow(follow, parent);
        }
    };
}
