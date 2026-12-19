// A row of four two-bit levels fits one SHIFT parameter. The first step is
// the most significant pair, so the encoder walks the displayed base-4 digits.
#pragma once

#include <algorithm>
#include <array>

namespace base::trance
{
inline constexpr int kGroups = 4, kGroupSize = 4, kSteps = kGroups * kGroupSize;
inline constexpr int kMaxWord = 255;
using Pattern = std::array<int, kGroups>;

// Meter 0 accumulates a peak. Meter 1 carries the latest sample, so send
// both one-based playheads there as one exact integer. Zero means idle.
struct Playheads
{
    int left = -1, right = -1; // zero-based grid columns
};

constexpr float encodePlayheads(int left, int right) noexcept
{
    return left > 0 ? static_cast<float>((left - 1) * kSteps + right) : 0.0f;
}

constexpr Playheads playheads(float value) noexcept
{
    if (! (value >= 1 && value <= kSteps * kSteps))
        return {};
    const int packed = static_cast<int>(value) - 1;
    return {packed / kSteps, packed % kSteps};
}

constexpr int word(float value) noexcept
{
    return value > 0 ? static_cast<int>(std::min(value, 1.0f) * kMaxWord + 0.5f) : 0;
}

constexpr float fraction(int packed) noexcept
{
    return static_cast<float>(packed) / kMaxWord;
}

constexpr int shift(int step) noexcept
{
    return 2 * (kGroupSize - 1 - step % kGroupSize);
}

constexpr int level(const Pattern& pattern, int step) noexcept
{
    return (pattern[step / kGroupSize] >> shift(step)) & 3;
}

constexpr int withLevel(int packed, int step, int value) noexcept
{
    return (packed & ~(3 << shift(step))) | (value << shift(step));
}
} // namespace base::trance
