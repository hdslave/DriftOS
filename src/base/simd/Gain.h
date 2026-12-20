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

// Apply a held, non-unity gain to one planar channel with a silent release tail.
// On ARMv7 a paired load/store covers eight frames, with no lane crossing the block.
template <int Frames>
APP_ALWAYS_INLINE void gainWithSilentTailBlock(float* samples, F32x4 gain) noexcept
{
    static_assert(Frames % 8 == 0);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    for (int i = 0; i < Frames; i += 8)
    {
        auto pair = vld2q_f32(samples + i);
        pair.val[0] = gainWithSilentTail(F32x4 {pair.val[0]}, gain).v;
        pair.val[1] = gainWithSilentTail(F32x4 {pair.val[1]}, gain).v;
        vst2q_f32(samples + i, pair);
    }
#else
    for (int i = 0; i < Frames; i += 4)
        gainWithSilentTail(F32x4::load(samples + i), gain).store(samples + i);
#endif
}
} // namespace base::simd
