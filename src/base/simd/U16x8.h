// Eight whole numbers of 16 bits, for the light of eight pixels in a row. One source for every architecture, as F32x4.
// The signed ones' sums and products go on from the other end when they go past one.
#pragma once

#include "base/simd/U16x4.h"

#include <algorithm>
#include <cstdint>
#include <type_traits>

namespace base::simd
{
struct I16x8
{
#if APP_SIMD_NEON
    int16x8_t v;
#elif APP_SIMD_SSE2
    __m128i v;
#else
    std::int16_t v[8];
#endif

    static APP_ALWAYS_INLINE I16x8 load(const std::int16_t* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1q_s16(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))};
#else
        I16x8 r;
        std::copy_n(p, 8, r.v);
        return r;
#endif
    }
    static APP_ALWAYS_INLINE I16x8 splat(int x) noexcept
    {
#if APP_SIMD_NEON
        return {vdupq_n_s16(static_cast<std::int16_t>(x))};
#elif APP_SIMD_SSE2
        return {_mm_set1_epi16(static_cast<short>(x))};
#else
        I16x8 r;
        std::fill_n(r.v, 8, static_cast<std::int16_t>(x));
        return r;
#endif
    }
};

struct U16x8
{
#if APP_SIMD_NEON
    uint16x8_t v;
#elif APP_SIMD_SSE2
    __m128i v;
#else
    std::uint16_t v[8];
#endif

    static APP_ALWAYS_INLINE U16x8 load(const std::uint16_t* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1q_u16(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))};
#else
        U16x8 r;
        std::copy_n(p, 8, r.v);
        return r;
#endif
    }
    // Four from each of two places.
    static APP_ALWAYS_INLINE U16x8 load(const std::uint16_t* p, const std::uint16_t* q) noexcept
    {
#if APP_SIMD_NEON
        return {vcombine_u16(vld1_u16(p), vld1_u16(q))};
#elif APP_SIMD_SSE2
        return {_mm_unpacklo_epi64(U16x4::load(p).v, U16x4::load(q).v)};
#else
        U16x8 r;
        std::copy_n(p, 4, r.v);
        std::copy_n(q, 4, r.v + 4);
        return r;
#endif
    }
    static APP_ALWAYS_INLINE U16x8 splat(unsigned x) noexcept
    {
#if APP_SIMD_NEON
        return {vdupq_n_u16(static_cast<std::uint16_t>(x))};
#elif APP_SIMD_SSE2
        return {_mm_set1_epi16(static_cast<short>(x))};
#else
        U16x8 r;
        std::fill_n(r.v, 8, static_cast<std::uint16_t>(x));
        return r;
#endif
    }
    APP_ALWAYS_INLINE void store(std::uint16_t* p) const noexcept
    {
#if APP_SIMD_NEON
        vst1q_u16(p, v);
#elif APP_SIMD_SSE2
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v);
#else
        std::copy_n(v, 8, p);
#endif
    }
    APP_ALWAYS_INLINE void store(std::uint16_t* p, std::uint16_t* q) const noexcept
    {
#if APP_SIMD_NEON
        vst1_u16(p, vget_low_u16(v));
        vst1_u16(q, vget_high_u16(v));
#elif APP_SIMD_SSE2
        _mm_storel_epi64(reinterpret_cast<__m128i*>(p), v);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(q), _mm_srli_si128(v, 8));
#else
        std::copy_n(v, 4, p);
        std::copy_n(v + 4, 4, q);
#endif
    }
};

#if ! APP_SIMD_NEON && ! APP_SIMD_SSE2
// Each two's f, for the plain backend.
template <class To, class From, class F> APP_ALWAYS_INLINE To eachOf(From a, From b, F f) noexcept
{
    To r;
    for (int i = 0; i < 8; ++i)
        r.v[i] = static_cast<std::remove_reference_t<decltype(r.v[0])>>(f(int {a.v[i]}, int {b.v[i]}));
    return r;
}
#endif

APP_ALWAYS_INLINE I16x8 operator+ (I16x8 a, I16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s16_u16(vaddq_u16(vreinterpretq_u16_s16(a.v), vreinterpretq_u16_s16(b.v)))};
#elif APP_SIMD_SSE2
    return {_mm_add_epi16(a.v, b.v)};
#else
    return eachOf<I16x8>(a, b, [](int x, int y) { return x + y; });
#endif
}
APP_ALWAYS_INLINE I16x8 operator- (I16x8 a, I16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s16_u16(vsubq_u16(vreinterpretq_u16_s16(a.v), vreinterpretq_u16_s16(b.v)))};
#elif APP_SIMD_SSE2
    return {_mm_sub_epi16(a.v, b.v)};
#else
    return eachOf<I16x8>(a, b, [](int x, int y) { return x - y; });
#endif
}
APP_ALWAYS_INLINE I16x8 operator* (I16x8 a, I16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s16_u16(vmulq_u16(vreinterpretq_u16_s16(a.v), vreinterpretq_u16_s16(b.v)))};
#elif APP_SIMD_SSE2
    return {_mm_mullo_epi16(a.v, b.v)};
#else
    return eachOf<I16x8>(a, b, [](int x, int y) { return x * y; });
#endif
}
// Eight times a's lane N, and a + b · that lane of c.
template <int N> APP_ALWAYS_INLINE I16x8 splatLane(I16x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vdupq_lane_s16(a.v, N)};
#elif APP_SIMD_SSE2
    return {_mm_shuffle_epi32(_mm_shufflelo_epi16(a.v, N * 0x55), 0)};
#else
    return I16x8::splat(a.v[N]);
#endif
}
template <int N> APP_ALWAYS_INLINE I16x8 plusLane(I16x8 a, I16x8 b, I16x4 c) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s16_u16(vmlaq_lane_u16(vreinterpretq_u16_s16(a.v), vreinterpretq_u16_s16(b.v),
                                                 vreinterpret_u16_s16(c.v), N))};
#else
    return a + b * splatLane<N>(c);
#endif
}
// a · b / 32,768, to the nearest. Not both of them −32,768.
APP_ALWAYS_INLINE I16x8 partOf(I16x8 a, I16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vqrdmulhq_s16(a.v, b.v)};
#elif APP_SIMD_SSE2
    // Twice the high half, and the low half's two highest bits rounded.
    const auto low = _mm_srli_epi16(_mm_mullo_epi16(a.v, b.v), 14);
    return {_mm_add_epi16(_mm_slli_epi16(_mm_mulhi_epi16(a.v, b.v), 1),
                          _mm_srli_epi16(_mm_add_epi16(low, _mm_set1_epi16(1)), 1))};
#else
    return eachOf<I16x8>(a, b, [](int x, int y) { return (x * y + 0x4000) >> 15; });
#endif
}
APP_ALWAYS_INLINE I16x8 min(I16x8 a, I16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vminq_s16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_min_epi16(a.v, b.v)};
#else
    return eachOf<I16x8>(a, b, [](int x, int y) { return std::min(x, y); });
#endif
}
// How far each is from 0: up to 32,768.
APP_ALWAYS_INLINE U16x8 sizeOf(I16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_u16_s16(vabsq_s16(a.v))};
#elif APP_SIMD_SSE2
    return {_mm_max_epi16(a.v, _mm_sub_epi16(_mm_setzero_si128(), a.v))};
#else
    return eachOf<U16x8>(a, a, [](int x, int) { return x < 0 ? -x : x; });
#endif
}
// The same bits.
APP_ALWAYS_INLINE I16x8 signedOf(U16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s16_u16(a.v)};
#elif APP_SIMD_SSE2
    return {a.v};
#else
    I16x8 r;
    for (int i = 0; i < 8; ++i)
        r.v[i] = static_cast<std::int16_t>(a.v[i]);
    return r;
#endif
}
APP_ALWAYS_INLINE U16x8 unsignedOf(I16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_u16_s16(a.v)};
#elif APP_SIMD_SSE2
    return {a.v};
#else
    U16x8 r;
    for (int i = 0; i < 8; ++i)
        r.v[i] = static_cast<std::uint16_t>(a.v[i]);
    return r;
#endif
}
// Each, and 0 for those below zero; and eight times that, of none over 8,191.
APP_ALWAYS_INLINE U16x8 floored(I16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_u16_s16(vmaxq_s16(a.v, vdupq_n_s16(0)))};
#elif APP_SIMD_SSE2
    return {_mm_max_epi16(a.v, _mm_setzero_si128())};
#else
    return eachOf<U16x8>(a, a, [](int x, int) { return std::max(x, 0); });
#endif
}
APP_ALWAYS_INLINE U16x8 eightTimesFloored(I16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vqshluq_n_s16(a.v, 3)};
#elif APP_SIMD_SSE2
    return {_mm_slli_epi16(floored(a).v, 3)};
#else
    return eachOf<U16x8>(a, a, [](int x, int) { return 8 * std::max(x, 0); });
#endif
}

APP_ALWAYS_INLINE U16x8 operator+ (U16x8 a, U16x8 b) noexcept // past the end it goes on from 0
{
    return unsignedOf(signedOf(a) + signedOf(b));
}
APP_ALWAYS_INLINE U16x8 max(U16x8 a, U16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vmaxq_u16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_add_epi16(_mm_subs_epu16(a.v, b.v), b.v)};
#else
    return eachOf<U16x8>(a, b, [](int x, int y) { return std::max(x, y); });
#endif
}
// a − b, and 0 where b is more.
APP_ALWAYS_INLINE U16x8 lessOf(U16x8 a, U16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vqsubq_u16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_subs_epu16(a.v, b.v)};
#else
    return eachOf<U16x8>(a, b, [](int x, int y) { return std::max(x - y, 0); });
#endif
}
// a · b / 65,536, rounded down.
APP_ALWAYS_INLINE U16x8 highOf(U16x8 a, U16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vcombine_u16(vshrn_n_u32(vmull_u16(vget_low_u16(a.v), vget_low_u16(b.v)), 16),
                         vshrn_n_u32(vmull_u16(vget_high_u16(a.v), vget_high_u16(b.v)), 16))};
#elif APP_SIMD_SSE2
    return {_mm_mulhi_epu16(a.v, b.v)};
#else
    return eachOf<U16x8>(a, b, [](int x, int y) {
        return static_cast<int>(static_cast<std::uint32_t>(x) * static_cast<std::uint32_t>(y) >> 16);
    });
#endif
}
APP_ALWAYS_INLINE U16x8 operator& (U16x8 a, U16x8 b) noexcept
{
#if APP_SIMD_NEON
    return {vandq_u16(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_and_si128(a.v, b.v)};
#else
    return eachOf<U16x8>(a, b, [](int x, int y) { return x & y; });
#endif
}
// a · 2ⁿ (what is too much is lost), and a / 2ⁿ, rounded down.
template <int N> APP_ALWAYS_INLINE U16x8 shiftedUp(U16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vshlq_n_u16(a.v, N)};
#elif APP_SIMD_SSE2
    return {_mm_slli_epi16(a.v, N)};
#else
    return eachOf<U16x8>(a, a, [](int x, int) { return x << N; });
#endif
}
template <int N> APP_ALWAYS_INLINE U16x8 shiftedDown(U16x8 a) noexcept
{
#if APP_SIMD_NEON
    return {vshrq_n_u16(a.v, N)};
#elif APP_SIMD_SSE2
    return {_mm_srli_epi16(a.v, N)};
#else
    return eachOf<U16x8>(a, a, [](int x, int) { return x >> N; });
#endif
}
} // namespace base::simd
