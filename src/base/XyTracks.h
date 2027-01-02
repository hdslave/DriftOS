// XY FX input on the chosen output. A nonnegative value is a mask of track numbers (zero bypasses XY).
#pragma once

#include "base/Limits.h"

#include <cstdint>

namespace base::xy
{
inline constexpr int kOutput = -1, kGroupA = -2, kGroupB = -3;
inline constexpr int kAllTracks = (1 << kPlaybackTracks) - 1;
constexpr int selection(int value) noexcept
{
    return value < 0 ? value : value & kAllTracks;
}

constexpr int resolve(int selection, std::uint16_t groupB) noexcept
{
    if (selection == kGroupA)
        return kAllTracks & ~groupB;
    if (selection == kGroupB)
        return kAllTracks & groupB;
    return xy::selection(selection);
}
} // namespace base::xy
