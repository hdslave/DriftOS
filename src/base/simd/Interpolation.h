// Four-frame interpolation helpers for playback and gain ramps.
#pragma once

#include "base/simd/F32x4.h"

#include <cstdint>

namespace base::simd
{
// Each input holds four taps or gains for one frame. Group corresponding values across frames.
APP_ALWAYS_INLINE void transposeFrames(F32x4& a, F32x4& b, F32x4& c, F32x4& d) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // ARMv7 can interleave both halves in one VZIP. Pair even and odd frames first, then merge them.
    const auto ac = vzipq_f32(a.v, c.v), bd = vzipq_f32(b.v, d.v);
    const auto lo = vzipq_f32(ac.val[0], bd.val[0]), hi = vzipq_f32(ac.val[1], bd.val[1]);
    a.v = lo.val[0];
    b.v = lo.val[1];
    c.v = hi.val[0];
    d.v = hi.val[1];
#else
    transpose4(a, b, c, d);
#endif
}

// Low words of four successive Q32.32 positions. Adding four steps modulo 2^32 advances the
// fractions exactly, even in reverse. The caller keeps the 64-bit positions for the sample indices.
class FractionRamp
{
public:
    FractionRamp(std::uint32_t start, std::uint32_t step) noexcept
    {
#if APP_SIMD_NEON
        const std::uint32_t lanes[] {start, start + step, start + 2u * step, start + 3u * step};
        values_ = vld1q_u32(lanes);
        delta_ = vdupq_n_u32(4u * step);
 #if ! APP_SIMD_NEON_64
        // ARMv7 NEON always rounds to nearest. Use the original conversion for other VFP rounding modes.
        unsigned fpscr;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
        nearest_ = (fpscr & (3u << 22)) == 0;
 #endif
#else
        (void) start;
        (void) step;
#endif
    }

    template <class Scalar>
    APP_ALWAYS_INLINE F32x4 next(Scalar scalar) noexcept
    {
#if APP_SIMD_NEON
 #if ! APP_SIMD_NEON_64
        if (! nearest_)
            return scalar();
 #else
        (void) scalar;
 #endif
        const auto result = vcvtq_n_f32_u32(values_, 32);
        values_ = vaddq_u32(values_, delta_);
        return {result};
#else
        return scalar();
#endif
    }

private:
#if APP_SIMD_NEON
    uint32x4_t values_, delta_;
 #if ! APP_SIMD_NEON_64
    bool nearest_;
 #endif
#endif
};
} // namespace base::simd
