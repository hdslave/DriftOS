// Peak of a span of held samples in the scope's power-of-two ring. Split at the wrap so each
// vector read stays in the ring and the tail never includes samples outside the requested span.
#pragma once

#include "base/simd/F32x4.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace gui::screens
{
inline float scopePeak(const float* samples, std::uint32_t mask, std::uint32_t start, int count) noexcept
{
    using base::simd::F32x4;
    auto peak = F32x4::zero();
    const auto infinity = bitsOf(F32x4::splat(std::numeric_limits<float>::infinity()));
    float tail = 0.0f;
    auto at = start & mask;
    while (count > 0)
    {
        const int run = std::min(count, static_cast<int>(mask + 1u - at));
        const float* x = samples + at;
        int i = 0;
        for (; i + 4 <= run; i += 4)
        {
            const auto sample = abs(F32x4::load(x + i));
            // Match the scalar scan: an unordered sample leaves the current peak intact. (Compared as whole numbers: no
            // number is above infinity then, and every vector unit compares those four at a time.)
            peak = max(peak, select(greaterThan(bitsOf(sample), infinity), F32x4::zero(), sample));
        }
        for (; i < run; ++i)
            tail = std::max(tail, std::abs(x[i]));
        count -= run;
        at = 0;
    }
    return std::max(tail, horizontalMax(peak));
}
} // namespace gui::screens
