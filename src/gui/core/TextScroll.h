// Clock for a filename marquee. A step moves the shaped text run by one surface pixel.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gui
{
struct TextScrollTick
{
    std::uint64_t step = 0;
    unsigned holdSteps = 36;
};

class TextScrollCadence
{
public:
    explicit TextScrollCadence(double refreshHz = 60) noexcept
    {
        const auto hz = std::isfinite(refreshHz) && refreshHz > 0
                            ? static_cast<unsigned>(std::round(std::clamp(refreshHz, 1.0, 1000.0)))
                            : 60u;
        // A fixed number of display ticks per pixel keeps the motion even, including on 50 Hz and 75 Hz outputs.
        framesPerStep_ = (hz + kMaxStepsPerSecond - 1) / kMaxStepsPerSecond;
        const unsigned millisPerSecond = 1000;
        const unsigned divisor = millisPerSecond * framesPerStep_;
        holdSteps_ = (kHoldMs * hz + divisor - 1) / divisor;
    }

    TextScrollTick atFrame(std::uint64_t frame) const noexcept { return {frame / framesPerStep_, holdSteps_}; }

    // Offscreen callers can supply timestamps without a display loop.
    static TextScrollTick atTime(double nowMs) noexcept
    {
        constexpr auto nominalHold = kHoldMs * kMaxStepsPerSecond / 1000;
        const auto steps = std::max(0.0, nowMs) * (kMaxStepsPerSecond / 1000.0);
        return {static_cast<std::uint64_t>(steps + 0.000001), nominalHold};
    }

private:
    static constexpr unsigned kMaxStepsPerSecond = 30, kHoldMs = 1200;
    unsigned framesPerStep_ = 1, holdSteps_ = 0;
};
} // namespace gui
