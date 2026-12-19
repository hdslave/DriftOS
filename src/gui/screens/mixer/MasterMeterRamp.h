// MASTER METER's colours: one continuous gradient down a scale, no zones and no steps.
//
// The stops are blended in OKLCH (even lightness, the hue turned the short way round), so green reaches yellow through
// lime and red through orange without the brown a straight RGB mix passes through; two hues more than 90° apart are
// blended straight across in OKLab instead of through every hue between them. Each blend eases in and out of its stops.
//
// A ramp is a column of 256 pixels. lit(t) is a cropped view of it, the column from t down, so a level keeps its colour
// as the bar moves (as MIXER's meter ramps do).
#pragma once

#include "gui/render/DrawList.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace gui::screens
{
// 0xAARRGGBB, opaque: a at t = 0, b at t = 1.
std::uint32_t blendInk(std::uint32_t a, std::uint32_t b, float t) noexcept;
// The ink at `lightness` and `chroma` times its own; a darkened yellow turns toward amber and a lime toward green,
// neither to olive.
std::uint32_t shadeInk(std::uint32_t ink, float lightness, float chroma) noexcept;

class MasterMeterRamp
{
public:
    static constexpr std::size_t kRows = 256, kMaxStops = 8;
    struct Stop
    {
        float at = 0.0f; // 0 = the scale's top, 1 = its bottom; ascending
        std::uint32_t ink = 0;
        bool operator== (const Stop&) const = default;
    };
    MasterMeterRamp() = default;
    MasterMeterRamp(const MasterMeterRamp&) = delete; // the images point into it
    MasterMeterRamp& operator= (const MasterMeterRamp&) = delete;

    // Nothing to do when the stops did not change; else every pixel anew, at a new serial.
    void set(std::span<const Stop> stops) noexcept;

    const Image& area() const noexcept { return area_; } // the whole column, fading out downward
    const Image& lit(float t) const noexcept { return litTail_[row(t)]; }
    std::uint32_t litInk(float t) const noexcept { return litPx_[row(t)]; }

private:
    static std::size_t row(float t) noexcept;

    std::array<Stop, kMaxStops> stops_ {};
    std::size_t count_ = 0;
    std::array<std::uint32_t, kRows> areaPx_ {}, litPx_ {};
    Image area_ {};
    std::array<Image, kRows> litTail_ {};
};
} // namespace gui::screens
