// Multiply a voice by its gain and add a silent tail.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
APP_ALWAYS_INLINE F32x4 gainWithSilentTail(F32x4 x, F32x4 gain) noexcept
{
    const auto product = x * gain;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // ARMv7 NEON multiplication already flushes subnormals and canonicalizes
    // NaNs. Adding +0 can only change -0. Match just that bit pattern
    // so the positive zero lane needs no separate magnitude mask.
    const auto bits = vreinterpretq_u32_f32(product.v);
    const auto negativeZero = vceqq_u32(bits, vdupq_n_u32(0x80000000u));
    return {vreinterpretq_f32_u32(vbicq_u32(bits, negativeZero))};
#else
    return product + F32x4::zero();
#endif
}
} // namespace base::simd
