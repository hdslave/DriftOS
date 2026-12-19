// Multiply by one lane without a round trip through memory on 32-bit NEON.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
template <int Lane>
APP_ALWAYS_INLINE F32x4 multiplyLane(F32x4 a, F32x4 b) noexcept
{
    static_assert(Lane >= 0 && Lane < 4);
#if APP_SIMD_NEON
    if constexpr (Lane < 2)
        return {vmulq_lane_f32(a.v, vget_low_f32(b.v), Lane)};
    else
        return {vmulq_lane_f32(a.v, vget_high_f32(b.v), Lane - 2)};
#else
    return a * b.lane(Lane);
#endif
}
} // namespace base::simd
