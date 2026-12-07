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
            pinned_ = -1;
    }

    void followStep(int step) noexcept { playBar_ = step < 0 ? 0 : step / kStepsPerBar; }

    void select(int bar) noexcept
    {
        if (bar >= 0 && bar < count_)
            pinned_ = pinned_ == bar ? -1 : bar;
    }

    int shown() const noexcept { return pinned_ >= 0 ? pinned_ : std::min(playBar_, count_ - 1); }
    bool following() const noexcept { return pinned_ < 0; }

private:
    int count_ = 1;
    int pinned_ = -1;
    int playBar_ = 0;
};
} // namespace base
