#pragma once

#include "gui/core/Touch.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>

namespace gui
{
// Follow the XY FX list's tolerance for finger movement on the resistive screen. Pick on release so
// a scroll starting on the focused row never opens, deletes or loads it.
class FileListTouch
{
public:
    void cancel() { pressed_ = -1; }

    template<class Tap>
    bool handle(const hal::ControlEvent& event, RectF area, float pitch, int visible, int count, int& first, Tap tap)
    {
        const float x = touch::x(event), y = touch::y(event);
        if (event.value == touch::kDown)
        {
            cancel();
            if (! contains(area, x, y))
                return false;
            pressed_ = first + static_cast<int>((y - area.y) / pitch);
            start_ = first;
            x_ = x;
            y_ = y;
            scrolled_ = false;
            return true;
        }
        if (pressed_ < 0)
            return false;
        constexpr float slop = 40;
        const float dy = y - y_;
        scrolled_ |= std::abs(dy) > slop || std::abs(x - x_) > slop;
        if (scrolled_)
            first = std::clamp(start_ - static_cast<int>(std::lround(dy / pitch)), 0, std::max(0, count - visible));
        if (event.value == touch::kUp)
        {
            const int row = pressed_;
            cancel();
            if (! scrolled_ && row < count && x >= area.x - slop && x < area.x + area.w + slop)
                tap(row);
        }
        return true;
    }

private:
    int pressed_ = -1, start_ = 0;
    float x_ = 0, y_ = 0;
    bool scrolled_ = false;
};
} // namespace gui
