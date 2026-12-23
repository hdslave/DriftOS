// SAMPLE controls in Sound Mode 2000. Keep project, MIDI and lock values in their original units.
// Converting on read also covers values from before the mode was selected.
#pragma once

#include "base/NearMath.h"

#include <algorithm>
#include <cmath>

namespace model::mode2000
{
inline constexpr int kMaxValue = 100;
inline constexpr int kMaxTune = 120;

// The MPC program's TUNE range is documented. Ten cents per step is an estimate.
// Apply it to track pitch (including locks) before adding a note's own transposition.
inline int tune(float cents) noexcept
{
    return static_cast<int>(base::lroundExact(std::clamp(cents, -1200.0f, 1200.0f) / 10.0f));
}

constexpr int value(int index) noexcept
{
    return (std::clamp(index, 0, 127) * kMaxValue + 63) / 127;
}

// Use the nearest of the original indices for a given setting. Walking the displayed values
// instead of the indices avoids repeated numbers and lost detents in a multi-step turn.
constexpr int index(int setting) noexcept
{
    return (std::clamp(setting, 0, kMaxValue) * 127 + kMaxValue / 2) / kMaxValue;
}
} // namespace model::mode2000
