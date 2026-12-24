// Four whole numbers of 16 bits, for a picture's light. One source for every architecture, as F32x4.
#pragma once

#include "base/simd/F32x4.h"

#include <algorithm>
#include <cstdint>

namespace base::simd
{
struct U16x4
{
#if APP_SIMD_NEON
    uint16x4_t v;
#elif APP_SIMD_SSE2
    __m128i v; // lanes 0 … 3 used
#else
    std::uint16_t v[4];
#endif

    static APP_ALWAYS_INLINE U16x4 load(const std::uint16_t* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1_u16(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p))};
#else
        return {{p[0], p[1], p[2], p[3]}};
#endif
    }
    APP_ALWAYS_INLINE void store(std::uint16_t* p) const noexcept
    {
#if APP_SIMD_NEON
        vst1_u16(p, v);
#elif APP_SIMD_SSE2
        _mm_storel_epi64(reinterpret_cast<__m128i*>(p), v);
#else
        std::copy_n(v, 4, p);
#endif
    }
};

// The greater of each two.
APP_ALWAYS_INLINE U16x4 max(U16x4 a, U16x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vmax_u16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_add_epi16(_mm_subs_epu16(a.v, b.v), b.v)};
#else
    U16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = std::max(a.v[i], b.v[i]);
    return r;
#endif
}

// Four whole numbers of 16 bits with a sign. No sum or difference may go past either end.
struct I16x4
{
#if APP_SIMD_NEON
    int16x4_t v;
#elif APP_SIMD_SSE2
    __m128i v; // lanes 0 … 3 used
#else
    std::int16_t v[4];
#endif

    static APP_ALWAYS_INLINE I16x4 load(const std::int16_t* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1_s16(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p))};
#else
        return {{p[0], p[1], p[2], p[3]}};
#endif
    }
    static APP_ALWAYS_INLINE I16x4 splat(int x) noexcept
    {
        const auto s = static_cast<std::int16_t>(x);
#if APP_SIMD_NEON
        return {vdup_n_s16(s)};
#elif APP_SIMD_SSE2
        return {_mm_set1_epi16(s)};
#else
        return {{s, s, s, s}};
#endif
    }
};
APP_ALWAYS_INLINE I16x4 operator+ (I16x4 a, I16x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vadd_s16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_add_epi16(a.v, b.v)};
#else
    I16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<std::int16_t>(a.v[i] + b.v[i]);
    return r;
#endif
}
APP_ALWAYS_INLINE I16x4 operator- (I16x4 a, I16x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vsub_s16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_sub_epi16(a.v, b.v)};
#else
    I16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<std::int16_t>(a.v[i] - b.v[i]);
    return r;
#endif
}
APP_ALWAYS_INLINE I16x4 scaled(I16x4 a, int by) noexcept
{
#if APP_SIMD_NEON
    return {vmul_n_s16(a.v, static_cast<std::int16_t>(by))};
#elif APP_SIMD_SSE2
    return {_mm_mullo_epi16(a.v, _mm_set1_epi16(static_cast<short>(by)))};
#else
    I16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<std::int16_t>(a.v[i] * by);
    return r;
#endif
}
APP_ALWAYS_INLINE I16x4 min(I16x4 a, I16x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vmin_s16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_min_epi16(a.v, b.v)};
#else
    I16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = std::min(a.v[i], b.v[i]);
    return r;
#endif
}
// Each, and 0 for those below zero.
APP_ALWAYS_INLINE U16x4 floored(I16x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpret_u16_s16(vmax_s16(a.v, vdup_n_s16(0)))};
#elif APP_SIMD_SSE2
    return {_mm_max_epi16(a.v, _mm_setzero_si128())};
#else
    U16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<std::uint16_t>(std::max<int>(a.v[i], 0));
    return r;
#endif
}
// Four times each, and 0 for those below zero. None over 16,383.
APP_ALWAYS_INLINE U16x4 fourTimesFloored(I16x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vqshlu_n_s16(a.v, 2)};
#elif APP_SIMD_SSE2
    return {_mm_slli_epi16(_mm_max_epi16(a.v, _mm_setzero_si128()), 2)};
#else
    U16x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<std::uint16_t>(4 * std::max<int>(a.v[i], 0));
    return r;
#endif
}
} // namespace base::simd
