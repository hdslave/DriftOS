// Integer PCM conversion steps for the codec (platform/imx6/io/CodecMap) and the int16 sample reader (dsp/SampleBuffer),
// one source per architecture (NEON on ARM, SSE2 on x86-64, plain lanes elsewhere or with APP_SIMD_SCALAR). Each step
// gives the bits of the per-sample scalar form (platform::shared::toS16 / toS24 / fromS24 with a gain, dsp::toFloat):
// tests/unit/platform_imx6/test_codec_simd.cpp and tests/unit/dsp/test_sample_buffer.cpp compare them, and
// scripts/armel-check.sh runs those on the unit's ABI (NEON).
//
//   quantize            round(clamp(x·gain, ±1)·fullScale) half away from zero: the same operations in the same order
//                       as the scalar form (no fused step: -ffp-contract=off). On ARMv7 NEON a subnormal flushes to
//                       zero, which changes nothing: such values quantize to 0 either way
//   storeInterleaved    a0 b0 a1 b1 a2 b2 a3 b3 (vst2q)
//   loadDeinterleaved   the inverse (vld2q)
//   signExtend24        bit 23 copied into the top byte (S24_LE's padding is never trusted)
//   storeS16Transposed  eight columns of four 32-bit samples (each within ±32767) → four rows of eight int16
//   loadS16             four int16 as floats (exact)
#pragma once

#include "base/simd/F32x4.h" // the backend selection (APP_SIMD_NEON / APP_SIMD_SSE2 / APP_SIMD_PLAIN)

#include <cstddef>
#include <cstdint>

namespace base::simd
{
APP_ALWAYS_INLINE I32x4 quantize(F32x4 x, F32x4 gain, F32x4 fullScale) noexcept
{
    const F32x4 s = clamp(x * gain, F32x4::splat(-1.0f), F32x4::splat(1.0f)) * fullScale;
    return truncToInt(s + select(greaterEqual(s, F32x4::zero()), F32x4::splat(0.5f), F32x4::splat(-0.5f)));
}

// Round an in-range PCM word to nearest even without a per-sample libm call.
// NEON also saturates out-of-range results and converts NaN to zero.
APP_ALWAYS_INLINE I32x4 roundEvenToInt(F32x4 scaled) noexcept
{
#if APP_SIMD_NEON
    // ARMv7 NEON arithmetic rounds to nearest even. Applying the signed 2^23 bias
    // aligns a binary32's least significant bit with the integer's least significant bit.
    // Larger values already have no fractional bits.
    const auto magnitude = F32x4::splat(0x1p23f);
    const auto offset = select(lessThan(scaled, F32x4::zero()), F32x4::splat(-0x1p23f), magnitude);
    const auto rounded = (scaled + offset) - offset;
    return truncToInt(select(lessThan(abs(scaled), magnitude), rounded, scaled));
#else
    const auto whole = truncToInt(scaled);
    const auto wholeFloat = toFloat(whole);
    const auto half = truncToInt(wholeFloat * F32x4::splat(0.5f));
    const auto even = equal(whole - half - half, I32x4::splat(0));
    const auto fraction = abs(scaled - wholeFloat);
    const auto halfway = F32x4::splat(0.5f);
    const auto keep = lessThan(fraction, halfway) | (lessEqual(fraction, halfway) & even);
    const auto step = select(lessThan(scaled, F32x4::zero()), I32x4::splat(-1), I32x4::splat(1));
    return whole + select(keep, I32x4::splat(0), step);
#endif
}

// Split a PCM word into two signed lanes with the same bits as its high and low 16-bit halves.
APP_ALWAYS_INLINE void splitS32(I32x4 word, I32x4& high, I32x4& low) noexcept
{
#if APP_SIMD_NEON
    high = {vshrq_n_s32(word.v, 16)};
    low = {vshrq_n_s32(vshlq_n_s32(word.v, 16), 16)};
#elif APP_SIMD_SSE2
    high = {_mm_srai_epi32(word.v, 16)};
    low = {_mm_srai_epi32(_mm_slli_epi32(word.v, 16), 16)};
#else
    for (int k = 0; k < 4; ++k)
    {
        high.v[k] = word.v[k] >> 16;
        low.v[k] = static_cast<std::int16_t>(word.v[k]);
    }
#endif
}

APP_ALWAYS_INLINE void storeInterleaved(int* p, I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    int32x4x2_t pair;
    pair.val[0] = a.v;
    pair.val[1] = b.v;
    vst2q_s32(p, pair);
#elif APP_SIMD_SSE2
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p), _mm_unpacklo_epi32(a.v, b.v));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p + 4), _mm_unpackhi_epi32(a.v, b.v));
#else
    for (int k = 0; k < 4; ++k)
    {
        p[2 * k] = a.v[k];
        p[2 * k + 1] = b.v[k];
    }
#endif
}

APP_ALWAYS_INLINE void loadDeinterleaved(const int* p, I32x4& a, I32x4& b) noexcept
{
#if APP_SIMD_NEON
    const int32x4x2_t pair = vld2q_s32(p);
    a.v = pair.val[0];
    b.v = pair.val[1];
#elif APP_SIMD_SSE2
    // a0 b0 a1 b1 | a2 b2 a3 b3 → a0 a1 b0 b1 | a2 a3 b2 b3 → the low and high halves.
    const __m128i lo = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), _MM_SHUFFLE(3, 1, 2, 0));
    const __m128i hi =
        _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 4)), _MM_SHUFFLE(3, 1, 2, 0));
    a.v = _mm_unpacklo_epi64(lo, hi);
    b.v = _mm_unpackhi_epi64(lo, hi);
#else
    for (int k = 0; k < 4; ++k)
    {
        a.v[k] = p[2 * k];
        b.v[k] = p[2 * k + 1];
    }
#endif
}

APP_ALWAYS_INLINE I32x4 signExtend24(I32x4 x) noexcept
{
#if APP_SIMD_NEON
    return {vshrq_n_s32(vshlq_n_s32(x.v, 8), 8)};
#elif APP_SIMD_SSE2
    return {_mm_srai_epi32(_mm_slli_epi32(x.v, 8), 8)};
#else
    I32x4 r;
    for (int k = 0; k < 4; ++k)
        r.v[k] = static_cast<int>(static_cast<unsigned>(x.v[k]) << 8) >> 8;
    return r;
#endif
}

// Row r (r = 0…3) at dst + r·stride holds lane r of cols[0…7] (eight columns). The narrowing saturates (vqmovn) on
// NEON and casts elsewhere: the same values for the ±32767 this is given.
APP_ALWAYS_INLINE void storeS16Transposed(const I32x4* cols, std::int16_t* dst, std::size_t stride) noexcept
{
#if APP_SIMD_NEON
    int16x4x2_t pair[4]; // columns 2k and 2k+1 interleaved: x0 y0 x1 y1 | x2 y2 x3 y3
    for (int k = 0; k < 4; ++k)
        pair[k] = vzip_s16(vqmovn_s32(cols[2 * k].v), vqmovn_s32(cols[2 * k + 1].v));
    // Pairs of those, as 32-bit lanes: a0 holds rows 0 and 1 of columns 0-3, a1 rows 2 and 3; b0, b1 columns 4-7.
    const auto zip = [&pair](int x, int y, int half) noexcept
    {
        return vzip_s32(vreinterpret_s32_s16(pair[x].val[half]), vreinterpret_s32_s16(pair[y].val[half]));
    };
    const int32x2x2_t a0 = zip(0, 1, 0), a1 = zip(0, 1, 1), b0 = zip(2, 3, 0), b1 = zip(2, 3, 1);
    vst1q_s16(dst, vcombine_s16(vreinterpret_s16_s32(a0.val[0]), vreinterpret_s16_s32(b0.val[0])));
    vst1q_s16(dst + stride, vcombine_s16(vreinterpret_s16_s32(a0.val[1]), vreinterpret_s16_s32(b0.val[1])));
    vst1q_s16(dst + 2 * stride, vcombine_s16(vreinterpret_s16_s32(a1.val[0]), vreinterpret_s16_s32(b1.val[0])));
    vst1q_s16(dst + 3 * stride, vcombine_s16(vreinterpret_s16_s32(a1.val[1]), vreinterpret_s16_s32(b1.val[1])));
#else
    int lanes[8][4];
    for (int k = 0; k < 8; ++k)
        cols[k].store(lanes[k]);
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < 8; ++k)
            dst[static_cast<std::size_t>(r) * stride + static_cast<std::size_t>(k)] =
                static_cast<std::int16_t>(lanes[k][r]);
#endif
}
APP_ALWAYS_INLINE F32x4 loadS16(const std::int16_t* p) noexcept
{
#if APP_SIMD_NEON
    return {vcvtq_f32_s32(vmovl_s16(vld1_s16(p)))};
#elif APP_SIMD_SSE2
    const __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
    return {_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 16))}; // each sample twice, then sign-extended
#else
    return F32x4::set(p[0], p[1], p[2], p[3]);
#endif
}
} // namespace base::simd
