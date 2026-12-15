#pragma once
#include "util/Win32.h"
#include <cmath>

namespace MapInput
{
    struct Desktop
    {
        RECT client, desktop; // client in local coordinates, virtual desktop in screen coordinates
        POINT origin;

        bool Contains(POINT p) const
        {
            return p.x >= desktop.left && p.x < desktop.right && p.y >= desktop.top && p.y < desktop.bottom;
        }
        bool Point(float x, float y, POINT &screen) const
        {
            if (!std::isfinite(x) || !std::isfinite(y) || x < client.left || y < client.top ||
                x >= client.right || y >= client.bottom || desktop.right - desktop.left <= 1 ||
                desktop.bottom - desktop.top <= 1)
                return false;
            const LONG px = std::lround(x), py = std::lround(y);
            if (px >= client.right || py >= client.bottom)
                return false;
            screen = {origin.x + px, origin.y + py};
            return Contains(screen);
        }
        INPUT Move(POINT p) const
        {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dx = std::lround((p.x - desktop.left) * 65535.0 / (desktop.right - desktop.left - 1));
            input.mi.dy = std::lround((p.y - desktop.top) * 65535.0 / (desktop.bottom - desktop.top - 1));
            input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            return input;
        }
    };

    struct Result
    {
        unsigned sent, expected;
        bool released, restored;
        bool Complete() const { return sent == expected && released && restored; }
    };

    constexpr int Steps = 6;
    // Only the prefix from event 2 through the penultimate event owns a
    // synthetic press. Never send an extra release for an untouched mouse.
    template <class Send, class Restore>
    Result Submit(const Desktop &desktop, POINT from, POINT to, bool drag, Send send, Restore restore)
    {
        INPUT seq[Steps + 3]{};
        unsigned count = 0;
        seq[count++] = desktop.Move(from);
        seq[count++].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; // INPUT_MOUSE == 0
        if (drag)
            for (int i = 1; i <= Steps; ++i)
            {
                const double t = double(i) / Steps;
                seq[count++] = desktop.Move({std::lround(from.x + (to.x - from.x) * t),
                                             std::lround(from.y + (to.y - from.y) * t)});
            }
        seq[count++].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        const unsigned sent = send(seq, count);
        const bool released = sent < 2 || sent == count || send(&seq[count - 1], 1) == 1;
        const bool restored = !sent || restore();
        return {sent, count, released, restored};
    }
}
