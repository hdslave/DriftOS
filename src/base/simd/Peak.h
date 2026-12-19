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

    APP_ALWAYS_INLINE float result() const noexcept
    {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        // ARMv7 NEON flushes subnormals and canonicalizes NaNs. A single
        // floating max per lane preserves both rules before the reduction.
        return horizontalMax(max(F32x4 {vreinterpretq_f32_u32(bits_)}, F32x4::zero()));
#else
        return horizontalMax(peak_);
#endif
    }

private:
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    uint32x4_t bits_ = vdupq_n_u32(0);
#else
    F32x4 peak_ = F32x4::zero();
#endif
};
} // namespace base::simd
