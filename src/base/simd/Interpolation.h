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

// Each address points to exactly two readable taps. Unzip four pairs without
// reading across a sample boundary, including for reverse and repeated indices.
APP_ALWAYS_INLINE F32x4 linearFrames(const float* a, const float* b, const float* c, const float* d, F32x4 x) noexcept
{
#if APP_SIMD_NEON
    const auto ab = vcombine_f32(vld1_f32(a), vld1_f32(b));
    const auto cd = vcombine_f32(vld1_f32(c), vld1_f32(d));
    const auto taps = vuzpq_f32(ab, cd);
    const F32x4 first {taps.val[0]}, second {taps.val[1]};
#else
    const auto first = F32x4::set(a[0], b[0], c[0], d[0]);
    const auto second = F32x4::set(a[1], b[1], c[1], d[1]);
#endif
    return first + x * (second - first);
}

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
APP_ALWAYS_INLINE bool nearestRounding() noexcept
{
    unsigned fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    return (fpscr & (3u << 22)) == 0;
}

APP_ALWAYS_INLINE bool sameBits(F32x4 a, F32x4 b) noexcept
{
    const auto diff = vreinterpretq_u64_u32(veorq_u32(vreinterpretq_u32_f32(a.v), vreinterpretq_u32_f32(b.v)));
    return vget_lane_u64(vorr_u64(vget_low_u64(diff), vget_high_u64(diff)), 0) == 0;
}

// Inputs here are nonnegative. The smallest nonzero input remains normal
// after scaling. Clamp the exponent change at zero to preserve +0.
template <unsigned Bits>
APP_ALWAYS_INLINE F32x4 scaleFractionDown(F32x4 x) noexcept
{
    const auto bits = vreinterpretq_u32_f32(x.v);
    const auto shift = vminq_u32(bits, vdupq_n_u32(Bits << 23));
    return {vreinterpretq_f32_u32(vsubq_u32(bits, shift))};
}
#endif

// Q32 fractions are either +0 or at least 2^-32. Decreasing the exponent
// by one is exact for every nonzero input, including a fraction rounded to 1.
APP_ALWAYS_INLINE F32x4 halfFraction(F32x4 x) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return scaleFractionDown<1>(x);
#else
    return F32x4::splat(0.5f) * x;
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
 #if APP_SIMD_NEON_64
        const std::uint32_t lanes[] {start, start + step, start + 2u * step, start + 3u * step};
        values_ = vld1q_u32(lanes);
        delta_ = vdupq_n_u32(4u * step);
 #else
        // Build the four low words in registers. Integer multiply-add wraps
        // modulo 2^32 just like the scalar lane initializers above.
        const uint32x4_t index {0, 1, 2, 3};
        const auto stride = vdupq_n_u32(step);
        values_ = vmlaq_u32(vdupq_n_u32(start), stride, index);
        delta_ = vshlq_n_u32(stride, 2);
        // ARMv7 NEON always rounds to nearest. Use the original conversion for other VFP rounding modes.
        nearest_ = nearestRounding();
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
        // Integer-to-float rounds once. The exact 2^-32 scaling can use
        // the integer pipeline, including when the word rounds up to 2^32.
        const auto result = scaleFractionDown<32>({vcvtq_f32_u32(values_)}).v;
 #else
        (void) scalar;
        const auto result = vcvtq_n_f32_u32(values_, 32);
 #endif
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
