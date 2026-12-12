// Low words of four successive Q32.32 positions. Adding four steps modulo 2^32 advances the
// fractions exactly, even in reverse. The caller keeps the 64-bit positions for the sample indices.
#pragma once

#include "base/simd/F32x4.h"

#include <cstdint>

namespace base::simd
{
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
