// Vectors from and to memory in a row, the pointer left behind them.
//
// On ARMv7 the step belongs in the load or store. GCC does not combine them in a loop of known length: it works out
// every address apart and keeps the ones it has no register for on the stack, which can take longer than the arithmetic.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
// Eight floats of one load. ARMv7 keeps the pair in neighbouring registers: read the halves, and do not build one from
// two results (GCC does that through the stack).
struct F32x8
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    float32x4x2_t v;
    APP_ALWAYS_INLINE F32x4 lo() const noexcept { return {v.val[0]}; }
    APP_ALWAYS_INLINE F32x4 hi() const noexcept { return {v.val[1]}; }
    static APP_ALWAYS_INLINE F32x8 splat(float x) noexcept { return {{{vdupq_n_f32(x), vdupq_n_f32(x)}}}; }
#else
    F32x4 v[2];
    APP_ALWAYS_INLINE F32x4 lo() const noexcept { return v[0]; }
    APP_ALWAYS_INLINE F32x4 hi() const noexcept { return v[1]; }
    static APP_ALWAYS_INLINE F32x8 splat(float x) noexcept { return {{F32x4::splat(x), F32x4::splat(x)}}; }
#endif
};

APP_ALWAYS_INLINE F32x8 loadNext(const float*& p) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    F32x8 x;
    __asm__("vld1.32 %h0, [%1]!" : "=w"(x.v), "+r"(p) : "m"(*reinterpret_cast<const float (*)[8]>(p)));
    return x;
#else
    const F32x8 x {{F32x4::load(p), F32x4::load(p + 4)}};
    p += 8;
    return x;
#endif
}

APP_ALWAYS_INLINE void storeNext(float*& p, const F32x8& x) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    __asm__("vst1.32 %h2, [%1]!" : "=m"(*reinterpret_cast<float (*)[8]>(p)), "+r"(p) : "w"(x.v));
#else
    x.v[0].store(p);
    x.v[1].store(p + 4);
    p += 8;
#endif
}

APP_ALWAYS_INLINE void storeNext(float*& p, F32x4 x) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    __asm__("vst1.32 {%e2, %f2}, [%1]!" : "=m"(*reinterpret_cast<float (*)[4]>(p)), "+r"(p) : "w"(x.v));
#else
    x.store(p);
    p += 4;
#endif
}
} // namespace base::simd
