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
    // NaNs. Adding +0 can only turn -0 into +0. Clear zero lanes on the
    // integer pipeline while the next product is in flight.
    const auto bits = vreinterpretq_u32_f32(product.v);
    return {vreinterpretq_f32_u32(vandq_u32(bits, vtstq_u32(bits, vdupq_n_u32(0x7fffffffu))))};
#else
    return product + F32x4::zero();
#endif
}
} // namespace base::simd
