// Per-lane peak magnitudes for audio meters.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
class Peak
{
public:
    APP_ALWAYS_INLINE void add(F32x4 x) noexcept
    {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        // IEEE magnitudes sort as unsigned words. Keep the peak dependency
        // on the integer pipeline while the meter sums squares in float.
        bits_ = vmaxq_u32(bits_, vreinterpretq_u32_f32(vabsq_f32(x.v)));
#else
        peak_ = max(peak_, abs(x));
#endif
    }

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    static APP_ALWAYS_INLINE void stereo(const Peak& left, const Peak& right, float& l, float& r) noexcept
    {
        // Reduce both channels in registers, with the same pair order and NaN choices as horizontalMax.
        const auto reduce = [](F32x4 a, F32x4 b) {
            const auto x = vuzpq_f32(a.v, b.v);
            const F32x4 even {x.val[0]}, odd {x.val[1]};
            return select(greaterThan(even, odd), even, odd);
        };
        const auto pairs = reduce(left.lanes(), right.lanes());
        const auto peaks = reduce(pairs, pairs);
        l = vgetq_lane_f32(peaks.v, 0);
        r = vgetq_lane_f32(peaks.v, 1);
    }
#endif

    APP_ALWAYS_INLINE float result() const noexcept
    {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        return horizontalMax(lanes());
#else
        return horizontalMax(peak_);
#endif
    }

private:
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    APP_ALWAYS_INLINE F32x4 lanes() const noexcept
    {
        // ARMv7 NEON flushes subnormals and canonicalizes NaNs. A single
        // floating max per lane preserves both rules before the reduction.
        return max(F32x4 {vreinterpretq_f32_u32(bits_)}, F32x4::zero());
    }

    uint32x4_t bits_ = vdupq_n_u32(0);
#else
    F32x4 peak_ = F32x4::zero();
#endif
};
} // namespace base::simd
