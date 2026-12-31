// The strokes a player wrote or recorded in a pattern, folded into one bar for each track. MY PARTS arranges the
// generated kit around them, and TECHNO always listens to them (Generative.h arrangeKit).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace engine::seq
{
struct KitSteps
{
    std::array<std::uint16_t, base::kTracks> any{};   // bit i: the track plays step i in some bar
    std::array<std::uint16_t, base::kTracks> every{}; // ... and in all of them
    std::array<std::uint8_t, base::kTracks> cycle{};  // how many steps the loop has, 0 = not in sixteenths
    std::uint16_t loose = 0;   // tracks whose loop is not in step with the bar: the kit does not lean on them
    std::uint16_t printed = 0; // tracks whose steps are a freeze of their generator

    // A loop of `length` steps is in step with the bar.
    static constexpr bool inBars(int length) noexcept
    {
        return length % base::kStepsPerBar == 0 || (length > 0 && base::kStepsPerBar % length == 0);
    }
    // Call sounds(i) once per point in [0, length). The caller can map it straight to a stored cell.
    // A straight track steps in sixteenths.
    template <class Sounds> void fold(int track, int length, bool straight, Sounds sounds) noexcept
    {
        constexpr int kBar = base::kStepsPerBar;
        const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
        unsigned some = 0, missing = 0;
        for (int i = 0; i < length; ++i)
            (sounds(i) ? some : missing) |= 1u << (i % kBar);
        // A short cycle that divides the bar has the same hits on every repeat.
        if (length > 0 && length < kBar && kBar % length == 0)
            for (int width = length; width < kBar; width *= 2)
                some |= some << width;
        any[t] = static_cast<std::uint16_t>(some);
        every[t] = static_cast<std::uint16_t>(some & ~missing);
        cycle[t] = static_cast<std::uint8_t>(straight && length < 256 ? length : 0);
        const auto bit = 1u << t;
        loose = static_cast<std::uint16_t>(straight && inBars(length) ? loose & ~bit : loose | bit);
    }
    // One track's strokes from another pattern.
    void take(const KitSteps& other, std::size_t track) noexcept
    {
        const auto bit = 1u << track;
        any[track] = other.any[track];
        every[track] = other.every[track];
        cycle[track] = other.cycle[track];
        loose = static_cast<std::uint16_t>((loose & ~bit) | (other.loose & bit));
        printed = static_cast<std::uint16_t>((printed & ~bit) | (other.printed & bit));
    }
    friend bool operator==(const KitSteps&, const KitSteps&) = default;
};
} // namespace engine::seq
