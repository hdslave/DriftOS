// A set of 0-based steps in a native pattern.
#pragma once

#include "base/Limits.h"

#include <bitset>
#include <cstdint>

namespace base
{
using StepMask = std::bitset<kStepsPerPattern>;

inline StepMask stepBit(int step) noexcept
{
    StepMask mask;
    mask[step] = true;
    return mask;
}

// Extract one page of step keys from a pattern-wide selection.
inline std::uint16_t stepKeyBits(const StepMask& steps, int first) noexcept
{
    return static_cast<std::uint16_t>(((steps >> first) & StepMask{0xFFFFu}).to_ulong());
}
} // namespace base
