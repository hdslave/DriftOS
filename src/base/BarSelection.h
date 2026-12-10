// The edit page shared by the step keys, the screen and the bar lamps.
#pragma once

#include "base/Limits.h"

#include <algorithm>

namespace base
{
inline int barCount(int steps) noexcept
{
    return (std::clamp(steps, 1, kStepsPerPattern) - 1) / kStepsPerBar + 1;
}

class BarSelection
{
public:
    void setCount(int count) noexcept
    {
        count_ = count;
        if (pinned_ >= count_)
            pinned_ = follows_ ? -1 : count_ - 1;
    }

    void followStep(int step) noexcept { playBar_ = step < 0 ? 0 : step / kStepsPerBar; }

    // BAR MODE (model/BarMode.h): 8 BARS follows playback until a bar is pinned (the same bar again follows again);
    // 4 BARS, as stock, shows the bar a BAR key chose until another is chosen.
    void setFollows(bool on) noexcept
    {
        if (on == follows_)
            return;
        if (! on && pinned_ < 0)
            pinned_ = shown();
        follows_ = on;
    }

    void select(int bar) noexcept
    {
        if (bar >= 0 && bar < count_)
            pinned_ = follows_ && pinned_ == bar ? -1 : bar;
    }

    int shown() const noexcept
    {
        return pinned_ >= 0 ? pinned_ : follows_ ? std::min(playBar_, count_ - 1) : 0;
    }
    bool following() const noexcept { return follows_ && pinned_ < 0; }
    bool follows() const noexcept { return follows_; }

private:
    int count_ = 1;
    int pinned_ = -1;
    int playBar_ = 0;
    bool follows_ = true;
};
} // namespace base
