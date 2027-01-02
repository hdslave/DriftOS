// Two floats (the L/R lanes of a stereo recursive filter), one source for every architecture, with the same no-fuse
// rule as F32x4: separate multiply and add, so the NEON, SSE2 and scalar builds give identical bits.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
struct F32x2
{
#if APP_SIMD_NEON
    float32x2_t v;
#elif APP_SIMD_SSE2
    __m128 v; // lanes 0 and 1 used; 2 and 3 hold zeros
#else
    float v[2];
#endif

    static APP_ALWAYS_INLINE F32x2 set(float a, float b) noexcept
    {
#if APP_SIMD_NEON
        return {vset_lane_f32(b, vdup_n_f32(a), 1)};
#elif APP_SIMD_SSE2
        return {_mm_setr_ps(a, b, 0.0f, 0.0f)};
#else
        return {{a, b}};
#endif
    }
    static APP_ALWAYS_INLINE F32x2 load(const float* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1_f32(p)};
#else
        return set(p[0], p[1]);
#endif
    }
    static APP_ALWAYS_INLINE F32x2 splat(float x) noexcept
    {
#if APP_SIMD_NEON
        return {vdup_n_f32(x)};
#else
        return set(x, x);
#endif
    }
    APP_ALWAYS_INLINE float lo() const noexcept
    {
#if APP_SIMD_NEON
        return vget_lane_f32(v, 0);
#elif APP_SIMD_SSE2
        return _mm_cvtss_f32(v);
#else
        return v[0];
#endif
    }
    APP_ALWAYS_INLINE float hi() const noexcept
    {
#if APP_SIMD_NEON
        return vget_lane_f32(v, 1);
#elif APP_SIMD_SSE2
        return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)));
#else
        return v[1];
#endif
    }
    APP_ALWAYS_INLINE void store(float* p) const noexcept
    {
#if APP_SIMD_NEON
        vst1_f32(p, v);
#else
        p[0] = lo();
        p[1] = hi();
#endif
    }
};

#if APP_SIMD_NEON
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {neon(a.v, b.v)}; }
#elif APP_SIMD_SSE2
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {sse(a.v, b.v)}; }
#else
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {{op(a.v[0], b.v[0]), op(a.v[1], b.v[1])}}; }
#endif
APP_SIMD_BIN2(add, vadd_f32, _mm_add_ps, detail::add)
APP_SIMD_BIN2(sub, vsub_f32, _mm_sub_ps, detail::sub)
APP_SIMD_BIN2(mul, vmul_f32, _mm_mul_ps, detail::mul)
APP_SIMD_BIN2(min, vmin_f32, _mm_min_ps, detail::min)
APP_SIMD_BIN2(max, vmax_f32, _mm_max_ps, detail::max)
#undef APP_SIMD_BIN2

APP_ALWAYS_INLINE F32x2 operator+ (F32x2 a, F32x2 b) noexcept { return add(a, b); }
APP_ALWAYS_INLINE F32x2 operator- (F32x2 a, F32x2 b) noexcept { return sub(a, b); }
APP_ALWAYS_INLINE F32x2 operator* (F32x2 a, F32x2 b) noexcept { return mul(a, b); }
APP_ALWAYS_INLINE F32x2 operator* (F32x2 a, float s) noexcept { return mul(a, F32x2::splat(s)); }

// a times lane `Lane` of b.
template <int Lane> APP_ALWAYS_INLINE F32x2 mulLane(F32x2 a, F32x4 b) noexcept
{
    static_assert(Lane >= 0 && Lane < 4);
#if APP_SIMD_NEON
    if constexpr (Lane < 2)
        return {vmul_lane_f32(a.v, vget_low_f32(b.v), Lane)};
    else
        return {vmul_lane_f32(a.v, vget_high_f32(b.v), Lane - 2)};
#elif APP_SIMD_SSE2
    return {_mm_mul_ps(a.v, _mm_shuffle_ps(b.v, b.v, _MM_SHUFFLE(Lane, Lane, Lane, Lane)))};
#else
    return {{a.v[0] * b.v[Lane], a.v[1] * b.v[Lane]}};
#endif
}

// As for four lanes, ARMv7 VMLA keeps the two roundings of a separate multiply and add.
template <int Lane> APP_ALWAYS_INLINE F32x2 plusLane(F32x2 sum, F32x2 a, F32x4 b) noexcept
{
    static_assert(Lane >= 0 && Lane < 4);
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    return {vmla_lane_f32(sum.v, a.v, Lane < 2 ? vget_low_f32(b.v) : vget_high_f32(b.v), Lane & 1)};
#else
    return sum + mulLane<Lane>(a, b);
#endif
}

// Two F32x2 as the low (lanes 0, 1) and high (lanes 2, 3) halves of one F32x4, and back.
APP_ALWAYS_INLINE F32x4 join(F32x2 low, F32x2 high) noexcept
{
#if APP_SIMD_NEON
    return {vcombine_f32(low.v, high.v)};
#elif APP_SIMD_SSE2
    return {_mm_movelh_ps(low.v, high.v)};
#else
    return {{low.v[0], low.v[1], high.v[0], high.v[1]}};
#endif
}
APP_ALWAYS_INLINE F32x2 lowHalf(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vget_low_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_movelh_ps(a.v, _mm_setzero_ps())};
#else
    return {{a.v[0], a.v[1]}};
#endif
}
APP_ALWAYS_INLINE F32x2 highHalf(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vget_high_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_movehl_ps(_mm_setzero_ps(), a.v)};
#else
    return {{a.v[2], a.v[3]}};
#endif
}

// x where |x| ≥ limit (limit > 0), else +0: a recursive filter's guard `if (fabs(y) < limit) y = 0`. A NaN stays.
APP_ALWAYS_INLINE F32x2 zeroBelow(F32x2 x, F32x2 limit) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpret_f32_u32(vbic_u32(vreinterpret_u32_f32(x.v), vcalt_f32(x.v, limit.v)))};
#elif APP_SIMD_SSE2
    const __m128 magnitude = _mm_andnot_ps(_mm_set1_ps(-0.0f), x.v);
    return {_mm_andnot_ps(_mm_cmplt_ps(magnitude, limit.v), x.v)};
#else
    F32x2 r;
    for (int k = 0; k < 2; ++k)
    {
        const float magnitude = x.v[k] < 0.0f ? -x.v[k] : x.v[k];
        r.v[k] = magnitude < limit.v[k] ? 0.0f : x.v[k];
    }
    return r;
#endif
}
// The same on four lanes. A lane whose limit is 0 keeps its value.
APP_ALWAYS_INLINE F32x4 zeroBelow(F32x4 x, F32x4 limit) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(x.v), vcaltq_f32(x.v, limit.v)))};
#else
    return join(zeroBelow(lowHalf(x), lowHalf(limit)), zeroBelow(highHalf(x), highHalf(limit)));
#endif
}
// Same two roundings as the F32x4 overload, for a stereo pair.
APP_ALWAYS_INLINE F32x2 addProduct(F32x2 sum, F32x2 a, F32x2 b) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    return {vmla_f32(sum.v, a.v, b.v)};
#else
    return sum + a * b;
#endif
}
} // namespace base::simd
