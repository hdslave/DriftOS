// Building blocks of the Vintage Pitch Shifter (engine/fx/effects/VintagePitch.*): a model of a late-1970s
// digital harmonizer (10-bit ramp A/D, 1K-word RAM window, two read taps with a staircase crossfade, multiplying
// D/As, 2:1 / 1:2 compander around the converters). Our own design, ported from a standalone emulation of the
// hardware written for this project; nothing here is reconstructed from any instrument firmware.
//
//   V2<Vec>   the lane pair the whole per-sample chain runs on: L in lane 0, R in lane 1. V2<true> wraps a NEON
//              float32x2_t, V2<false> is the scalar reference with the same operations in the same order (products
//              never fused: APP_FX_NOFUSE; no division, no libm: floor, log2 and exp2 are integer/polynomial), so the
//              two are bit-equal on normal inputs (tests/unit/fx/test_fx_vpitch.cpp, run under qemu-arm by
//              scripts/neon-tests.sh).
//   Rng2       one xorshift32 per lane (A/D gating noise).
//   Svf2       TPT state-variable low-pass (anti-alias filter, reconstruction filter).
//   Shelf2     first-order shelf (pre-/de-emphasis), TDF-II.
//   Dc2        one-pole high-pass (coupling capacitors).
//   Comp2      compressor: emphasis, feedback mean-square detector, 2:1 about the unity point, VCA asymmetry.
//   Expand2    expander: coupling, feed-forward detector (the compressor's mirror), 1:2, de-emphasis.
//   Out2       output buffer: coupling, slew limit, C1 knee to the rails.
//   Blep2      the D/A's zero-order hold rendered at the host rate with 2-point polyBLEP residuals.
//
// Every block takes host-rate samples; coefficients are set at control rate (never per sample).
#pragma once

#include "base/simd/F32x2.h"
#include "dsp/Numerics.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>


// The SP-16's processor: its compiler spills these loops' constants, or moves its pairs about, where they fit.
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && defined(__thumb2__) && ! defined(__ARM_FEATURE_FMA)
#define APP_VPITCH_ASM 1
#endif

namespace dsp::vpitch
{
// Hardware constants (the emulation's tags: [M] manual-level facts, [I] inferred/calibrated).
constexpr float kFrefHz = 33488.0f;    // A/D frame clock: 8 × 4186 Hz [M]
constexpr float kFinGridHz = 12.85e6f; // read-clock re-timing grid (51.4 MHz / 4) [I]
constexpr int kAdcMid = 512;           // 10-bit offset binary [M]
constexpr int kWindow = 1024;          // pointer span: 1024 words = 30.6 ms [M]
constexpr int kRamWords = 8192;        // window + 120 ms of ADD'L DELAY at FREF, power of two
constexpr std::uint32_t kRamMask = kRamWords - 1;
constexpr int kEchoWords = 1024;   // tap B = tap A, 1024 read events later [M]
constexpr int kXfadeLength = 1024; // CD4020 counts per crossfade window [M]
constexpr int kXfadeHalf = kXfadeLength / 2;
constexpr int kXfadeSteps = 128; // of the staircase each way
constexpr float kRatioMin = 0.5f, kRatioMax = 2.0f; // VCO floor / two reads per frame [M]
constexpr float kAaEdgeHz = 12000.0f;               // 4-pole anti-alias filter, peaked [M]/[I]
constexpr float kReconHz = 15000.0f;                // 2-pole reconstruction filter [I]
constexpr float kReconQ = 0.85f;
constexpr float kEmphasisZeroHz = 1500.0f; // compander pre-emphasis shelf start [I]
constexpr float kEmphasisDb = 10.0f;
constexpr float kCompRefLog2 = -1.0f; // compander unity point: a full-scale sine (mean square 0.5)
constexpr float kCompMinLog2 = -24.0f * 0.16609640474f, kCompMaxLog2 = 45.0f * 0.16609640474f;
constexpr float kExpMinLog2 = -60.0f * 0.16609640474f, kExpMaxLog2 = 24.0f * 0.16609640474f;
constexpr float kVcaAsymComp = 0.0020f, kVcaAsymExp = -0.0015f; // residual 2nd harmonic of the VCAs [I]
constexpr float kAttackMs = 2.0f, kReleaseMs = 40.0f;
constexpr float kExpCouplingHz = 8.0f, kOutCouplingHz = 4.5f;
constexpr float kOutRail = 13.0f / 8.0f;       // ±13 V rails over the 8 V peak full scale
constexpr float kOutSlewFsPerUs = 0.6f / 8.0f; // LM301A slew, full scale per µs [I]

// ------------------------------------------------------------------------------------------------ the lane pair

// A word of the RAM: L's 10-bit code below R's, each ×4 — where it is in a D/A's table of floats, in bytes.
constexpr std::uint32_t wordOf(std::int32_t l, std::int32_t r) noexcept
{
    return static_cast<std::uint32_t>(l) * 4u | static_cast<std::uint32_t>(r) * 4u << 16;
}

template <bool Vec> struct V2;
template <bool Vec> struct M2; // lane mask

// sum ± a·b, rounded twice in both lane types. ARMv7's VMLA and VMLS round the product too: the same bits, one step.
template <bool Vec> APP_ALWAYS_INLINE V2<Vec> plus(V2<Vec> sum, V2<Vec> a, V2<Vec> b) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    if constexpr (Vec)
        return {{vmla_f32(sum.v.v, a.v.v, b.v.v)}};
    else
#endif
        return sum + a * b;
}
template <bool Vec> APP_ALWAYS_INLINE V2<Vec> minus(V2<Vec> sum, V2<Vec> a, V2<Vec> b) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    if constexpr (Vec)
        return {{vmls_f32(sum.v.v, a.v.v, b.v.v)}};
    else
#endif
        return sum - a * b;
}

template <> struct M2<false>
{
    bool a = false, b = false;
    friend M2 operator|(M2 x, M2 y) noexcept { return {x.a || y.a, x.b || y.b}; }
};
template <> struct V2<false>
{
    float a = 0.0f, b = 0.0f;

    static V2 dup(float x) noexcept { return {x, x}; }
    static V2 make(float l, float r) noexcept { return {l, r}; }
    static V2 load(const float* l, const float* r) noexcept { return {*l, *r}; }
    static V2 loadPair(const float* p) noexcept { return {p[0], p[1]}; } // L, R
    void storePair(float* p) const noexcept
    {
        p[0] = a;
        p[1] = b;
    }
    float first() const noexcept { return a; }
    float second() const noexcept { return b; }
    // The lanes' bits: from 0 on they are in the numbers' order.
    std::int32_t firstBits() const noexcept { return std::bit_cast<std::int32_t>(a); }
    std::int32_t secondBits() const noexcept { return std::bit_cast<std::int32_t>(b); }

    friend V2 operator+(V2 x, V2 y) noexcept { APP_FX_NOFUSE return {x.a + y.a, x.b + y.b}; }
    friend V2 operator-(V2 x, V2 y) noexcept { APP_FX_NOFUSE return {x.a - y.a, x.b - y.b}; }
    friend V2 operator*(V2 x, V2 y) noexcept { APP_FX_NOFUSE return {x.a * y.a, x.b * y.b}; }
    friend V2 operator*(V2 x, float g) noexcept { APP_FX_NOFUSE return {x.a * g, x.b * g}; }
    friend V2 vmin(V2 x, V2 y) noexcept { return {x.a < y.a ? x.a : y.a, x.b < y.b ? x.b : y.b}; }
    friend V2 vmax(V2 x, V2 y) noexcept { return {x.a > y.a ? x.a : y.a, x.b > y.b ? x.b : y.b}; }
    friend V2 vabs(V2 x) noexcept { return {x.a < 0.0f ? -x.a : x.a, x.b < 0.0f ? -x.b : x.b}; }
    friend M2<false> gt(V2 x, V2 y) noexcept { return {x.a > y.a, x.b > y.b}; }
    friend M2<false> lt(V2 x, V2 y) noexcept { return {x.a < y.a, x.b < y.b}; }
    friend V2 select(M2<false> m, V2 x, V2 y) noexcept { return {m.a ? x.a : y.a, m.b ? x.b : y.b}; }
    friend V2 copySign(V2 mag, V2 sign) noexcept // |mag| with the sign bit of `sign`
    {
        return {bits(mag.a, sign.a), bits(mag.b, sign.b)};
    }
    // Without what is behind the point (|x| < 2^31).
    friend V2 whole(V2 x) noexcept
    {
        return {static_cast<float>(static_cast<std::int32_t>(x.a)), static_cast<float>(static_cast<std::int32_t>(x.b))};
    }
    // floor() through truncation (vcvt semantics, |x| < 2^31) and a −1 where the truncation rounded up.
    friend V2 vfloor(V2 x) noexcept { return {floor1(x.a), floor1(x.b)}; }
    // The whole parts of values from 0 on, ANDed with `mask` (the A/D's dead LSBs), as a word of the RAM: see wordOf().
    void toWord(std::int32_t mask, std::uint32_t& word) const noexcept
    {
        word = wordOf(static_cast<std::int32_t>(a) & mask, static_cast<std::int32_t>(b) & mask);
    }
    friend V2 fastLog2(V2 x) noexcept { return {log2one(x.a), log2one(x.b)}; }
    friend V2 fastExp2(V2 x) noexcept { return {exp2one(x.a), exp2one(x.b)}; }

    static float floor1(float x) noexcept
    {
        float t = static_cast<float>(static_cast<std::int32_t>(x));
        if (t > x)
            t = t - 1.0f;
        return t;
    }
    // log2(x), x > 0: exponent + a 4th-order mantissa fit (max abs error ≈ 2e-4)
    static float log2one(float x) noexcept
    {
        APP_FX_NOFUSE
        std::uint32_t i;
        std::memcpy(&i, &x, 4);
        const float e = static_cast<float>(static_cast<std::int32_t>((i >> 23) & 0xFFu) - 127);
        i = (i & 0x007FFFFFu) | 0x3F800000u;
        float m;
        std::memcpy(&m, &i, 4);
        float p = m * -0.07915037f;
        p = p + 0.62881573f;
        p = p * m;
        p = p - 2.08106020f;
        p = p * m;
        p = p + 4.02837277f;
        p = p * m;
        p = p - 2.49677377f;
        return e + p;
    }
    // 2^x, |x| <= 60 (max rel error ≈ 7e-6)
    static float exp2one(float x) noexcept
    {
        APP_FX_NOFUSE
        const float fi = floor1(x);
        const float f = x - fi;
        float p = f * 0.01367653f;
        p = p + 0.05166688f;
        p = p * f;
        p = p + 0.24171026f;
        p = p * f;
        p = p + 0.69293129f;
        p = p * f;
        p = p + 1.00000728f;
        const std::uint32_t bits = static_cast<std::uint32_t>(static_cast<std::int32_t>(fi) + 127) << 23;
        float s;
        std::memcpy(&s, &bits, 4);
        return p * s;
    }
    static float bits(float mag, float sign) noexcept
    {
        std::uint32_t m, s;
        std::memcpy(&m, &mag, 4);
        std::memcpy(&s, &sign, 4);
        m = (m & 0x7FFFFFFFu) | (s & 0x80000000u);
        float r;
        std::memcpy(&r, &m, 4);
        return r;
    }
};

// The vector lane pair: base::simd::F32x2, and on NEON the bit-level helpers (floor, codes, the log/exp fits, copySign,
// compares) in the same register too: the same operations, so bit-equal to V2<false>. Elsewhere those go lane by lane
// through the scalar pair's own functions.
#if APP_SIMD_NEON
template <> struct M2<true>
{
    uint32x2_t m;
    friend M2 operator|(M2 x, M2 y) noexcept { return {vorr_u32(x.m, y.m)}; }
};
#else
template <> struct M2<true>
{
    bool a = false, b = false;
    friend M2 operator|(M2 x, M2 y) noexcept { return {x.a || y.a, x.b || y.b}; }
};
#endif
template <> struct V2<true>
{
    using S = V2<false>;
    base::simd::F32x2 v = base::simd::F32x2::splat(0.0f);

    static V2 dup(float x) noexcept { return {base::simd::F32x2::splat(x)}; }
    static V2 make(float l, float r) noexcept { return {base::simd::F32x2::set(l, r)}; }
    static V2 loadPair(const float* p) noexcept { return {base::simd::F32x2::load(p)}; }
    void storePair(float* p) const noexcept { v.store(p); }

    friend V2 operator+(V2 x, V2 y) noexcept { return {x.v + y.v}; }
    friend V2 operator-(V2 x, V2 y) noexcept { return {x.v - y.v}; }
    friend V2 operator*(V2 x, V2 y) noexcept { return {x.v * y.v}; }
    friend V2 operator*(V2 x, float g) noexcept { return {x.v * g}; }
    friend V2 vmin(V2 x, V2 y) noexcept { return {min(x.v, y.v)}; }
    friend V2 vmax(V2 x, V2 y) noexcept { return {max(x.v, y.v)}; }
#if APP_SIMD_NEON
    static V2 load(const float* l, const float* r) noexcept { return {{vld1_lane_f32(r, vld1_dup_f32(l), 1)}}; }
    friend V2 vabs(V2 x) noexcept { return {{vabs_f32(x.v.v)}}; }
    friend M2<true> gt(V2 x, V2 y) noexcept
    {
 #if APP_SIMD_NEON_64 || defined(__clang__)
        return {vcgt_f32(x.v.v, y.v.v)};
 #else
        uint32x2_t m; // GCC compares ARMv7's float vectors a lane at a time: the instruction itself
        __asm__("vcgt.f32 %P0, %P1, %P2" : "=w"(m) : "w"(x.v.v), "w"(y.v.v));
        return {m};
 #endif
    }
    friend M2<true> lt(V2 x, V2 y) noexcept { return gt(y, x); }
    friend V2 select(M2<true> m, V2 x, V2 y) noexcept { return {{vbsl_f32(m.m, x.v.v, y.v.v)}}; }
    friend V2 copySign(V2 mag, V2 sign) noexcept { return {{vbsl_f32(vdup_n_u32(0x80000000u), sign.v.v, mag.v.v)}}; }
    friend V2 whole(V2 x) noexcept { return {{vcvt_f32_s32(vcvt_s32_f32(x.v.v))}}; }
    friend V2 vfloor(V2 x) noexcept
    {
        const V2 t = whole(x);
        const auto one = vand_u32(gt(t, x).m, vreinterpret_u32_f32(vdup_n_f32(1.0f)));
        return t - V2{{vreinterpret_f32_u32(one)}};
    }
    float first() const noexcept { return v.lo(); }
    float second() const noexcept { return v.hi(); }
    std::int32_t firstBits() const noexcept { return vget_lane_s32(vreinterpret_s32_f32(v.v), 0); }
    std::int32_t secondBits() const noexcept { return vget_lane_s32(vreinterpret_s32_f32(v.v), 1); }
    void toWord(std::int32_t mask, std::uint32_t& word) const noexcept
    {
        const auto codes = vreinterpret_u16_s32(vand_s32(vcvt_n_s32_f32(v.v, 2), vdup_n_s32(mask * 4)));
        vst1_lane_u32(&word, vreinterpret_u32_u16(vuzp_u16(codes, codes).val[0]), 0);
    }
    friend V2 fastLog2(V2 x) noexcept
    {
        const auto i = vreinterpret_u32_f32(x.v.v);
        const auto exponent = vand_u32(vshr_n_u32(i, 23), vdup_n_u32(0xFFu));
        const V2 e{{vcvt_f32_s32(vsub_s32(vreinterpret_s32_u32(exponent), vdup_n_s32(127)))}};
        const V2 m{{vreinterpret_f32_u32(vorr_u32(vand_u32(i, vdup_n_u32(0x007FFFFFu)), vdup_n_u32(0x3F800000u)))}};
        V2 p = plus(dup(0.62881573f), m, dup(-0.07915037f));
        p = plus(dup(-2.08106020f), p, m);
        p = plus(dup(4.02837277f), p, m);
        p = plus(dup(-2.49677377f), p, m);
        return e + p;
    }
    friend V2 fastExp2(V2 x) noexcept
    {
        const V2 low = vfloor(x), f = x - low;
        V2 p = plus(dup(0.05166688f), f, dup(0.01367653f));
        p = plus(dup(0.24171026f), p, f);
        p = plus(dup(0.69293129f), p, f);
        p = plus(dup(1.00000728f), p, f);
        const auto bits = vshl_n_s32(vadd_s32(vcvt_s32_f32(low.v.v), vdup_n_s32(127)), 23);
        return p * V2{{vreinterpret_f32_s32(bits)}};
    }
#else
    static V2 load(const float* l, const float* r) noexcept { return make(*l, *r); }
    static V2 of(S x) noexcept { return make(x.a, x.b); }
    S pair() const noexcept { return {v.lo(), v.hi()}; }
    friend V2 vabs(V2 x) noexcept { return of(vabs(x.pair())); }
    friend M2<true> gt(V2 x, V2 y) noexcept
    {
        const auto m = gt(x.pair(), y.pair());
        return {m.a, m.b};
    }
    friend M2<true> lt(V2 x, V2 y) noexcept { return gt(y, x); }
    friend V2 select(M2<true> m, V2 x, V2 y) noexcept { return of(select(M2<false>{m.a, m.b}, x.pair(), y.pair())); }
    friend V2 copySign(V2 mag, V2 sign) noexcept { return of(copySign(mag.pair(), sign.pair())); }
    friend V2 whole(V2 x) noexcept { return of(whole(x.pair())); }
    friend V2 vfloor(V2 x) noexcept { return of(vfloor(x.pair())); }
    float first() const noexcept { return v.lo(); }
    float second() const noexcept { return v.hi(); }
    std::int32_t firstBits() const noexcept { return pair().firstBits(); }
    std::int32_t secondBits() const noexcept { return pair().secondBits(); }
    void toWord(std::int32_t mask, std::uint32_t& word) const noexcept { pair().toWord(mask, word); }
    friend V2 fastLog2(V2 x) noexcept { return of(fastLog2(x.pair())); }
    friend V2 fastExp2(V2 x) noexcept { return of(fastExp2(x.pair())); }
#endif
};


// plus() and minus() with one lane of b for both.
template <int Lane, bool Vec> APP_ALWAYS_INLINE V2<Vec> plusLane(V2<Vec> sum, V2<Vec> a, V2<Vec> b) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    if constexpr (Vec)
        return {{vmla_lane_f32(sum.v.v, a.v.v, b.v.v, Lane)}};
    else
#endif
        return sum + a * (Lane == 0 ? b.first() : b.second());
}
template <int Lane, bool Vec> APP_ALWAYS_INLINE V2<Vec> minusLane(V2<Vec> sum, V2<Vec> a, V2<Vec> b) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    if constexpr (Vec)
        return {{vmls_lane_f32(sum.v.v, a.v.v, b.v.v, Lane)}};
    else
#endif
        return sum - a * (Lane == 0 ? b.first() : b.second());
}

#if APP_VPITCH_ASM
// Only the ARM assembly uses fixed offsets. SSE2 holds the same two lanes in a 16-byte register.
constexpr std::size_t kPairSize = sizeof(V2<true>);
static_assert(kPairSize == 8);
#endif

// Two events' pairs next to each other, and back.
APP_ALWAYS_INLINE base::simd::F32x4 sideBySide(V2<true> first, V2<true> second) noexcept
{
    return join(first.v, second.v);
}

// How often either lane of a mask was set, counted in the lanes' own registers.
template <bool Vec> struct Tally2
{
    std::uint32_t n = 0;
    void add(M2<Vec> m) noexcept { n += m.a || m.b ? 1u : 0u; }
    std::uint32_t count() const noexcept { return n; }
};
#if APP_SIMD_NEON
template <> struct Tally2<true>
{
    uint32x2_t n = vdup_n_u32(0);
    void add(M2<true> m) noexcept { n = vsub_u32(n, vpmax_u32(m.m, m.m)); }
    std::uint32_t count() const noexcept { return vget_lane_u32(n, 0); }
};
#endif

// clamp(x, lo, hi) as vmax(vmin(x, hi), lo) — the same order in both lane types.
template <bool Vec> inline V2<Vec> clamp2(V2<Vec> x, float lo, float hi) noexcept
{
    return vmax(vmin(x, V2<Vec>::dup(hi)), V2<Vec>::dup(lo));
}

// ------------------------------------------------------------------------------------------------ noise

// xorshift32 per lane (the lanes start from different seeds); bipolar() = int32 · 2^-31, in both lanes the same way.
constexpr float kUnit = 4.656612873e-10f; // 2^-31
template <bool Vec> struct Rng2
{
    std::uint32_t s[2] = {0x9E3779B9u, 0x7F4A7C15u};
    void seed(std::uint32_t l, std::uint32_t r) noexcept
    {
        s[0] = l != 0u ? l : 0x9E3779B9u;
        s[1] = r != 0u ? r : 0x7F4A7C15u;
    }
    V2<Vec> bipolar() noexcept
    {
        float o[2];
        for (int k = 0; k < 2; ++k)
        {
            std::uint32_t x = s[k];
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            s[k] = x;
            o[k] = static_cast<float>(static_cast<std::int32_t>(x)) * kUnit;
        }
        return V2<Vec>::make(o[0], o[1]);
    }
};
#if APP_SIMD_NEON
template <> struct Rng2<true>
{
    uint32x2_t s = vdup_n_u32(0x9E3779B9u);
    void seed(std::uint32_t l, std::uint32_t r) noexcept
    {
        s = vset_lane_u32(r != 0u ? r : 0x7F4A7C15u, vdup_n_u32(l != 0u ? l : 0x9E3779B9u), 1);
    }
    V2<true> bipolar() noexcept
    {
        s = veor_u32(s, vshl_n_u32(s, 13));
        s = veor_u32(s, vshr_n_u32(s, 17));
        s = veor_u32(s, vshl_n_u32(s, 5));
        return {{vcvt_n_f32_s32(vreinterpret_s32_u32(s), 31)}}; // rounded once: the scaling is exact
    }
};
#endif

// Scalar xorshift32 (shared control: VCO drift and read-clock jitter).
struct Rng
{
    std::uint32_t s = 0x9E3779B9u;
    constexpr void seed(std::uint32_t v) noexcept { s = v != 0u ? v : 0x9E3779B9u; }
    constexpr std::uint32_t next() noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    constexpr float bipolar() noexcept { return static_cast<float>(static_cast<std::int32_t>(next())) * kUnit; }
};

// ------------------------------------------------------------------------------------------------ filters

struct SvfCoefs // TPT state-variable low-pass (Zavalishin), set at control rate
{
    float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f;
    void setup(double fs, double fcHz, double q) noexcept
    {
        const double fc = fcHz < 10.0 ? 10.0 : (fcHz > 0.49 * fs ? 0.49 * fs : fcHz);
        const double g = std::tan(3.141592653589793 * fc / fs);
        const double k = 1.0 / q;
        const double b1 = 1.0 / (1.0 + g * (g + k));
        a1 = static_cast<float>(b1);
        a2 = static_cast<float>(g * b1);
        a3 = static_cast<float>(g * g * b1);
    }
};

// The coefficients in both lanes: made once a block, so that its loop has them (and the state, copied) in registers.
template <bool Vec> struct SvfLanes
{
    V2<Vec> a1, a2, a3;
    explicit SvfLanes(const SvfCoefs& c) noexcept
        : a1(V2<Vec>::dup(c.a1)), a2(V2<Vec>::dup(c.a2)), a3(V2<Vec>::dup(c.a3))
    {
    }
};

template <bool Vec> struct Svf2
{
    V2<Vec> ic1 = V2<Vec>::dup(0.0f), ic2 = V2<Vec>::dup(0.0f);
    void reset() noexcept { ic1 = ic2 = V2<Vec>::dup(0.0f); }
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> x, const SvfLanes<Vec>& c) noexcept
    {
        APP_FX_NOFUSE
        const V2<Vec> v3 = x - ic2;
        const V2<Vec> v1 = plus(ic1 * c.a1, v3, c.a2);
        const V2<Vec> v2 = plus(plus(ic2, ic1, c.a2), v3, c.a3);
        ic1 = v1 + v1 - ic1;
        ic2 = v2 + v2 - ic2;
        return v2;
    }
};

// Two Svf2, the second fed by the first. In step() the second is a frame behind, so that they go side by side: `mid` is
// what the first gave last time, and of what comes back the low half is the first's, the high half the second's.
class SvfPair
{
public:
    SvfPair(const Svf2<true>& first, const Svf2<true>& second, const SvfCoefs& a, const SvfCoefs& b) noexcept
        : ic1_(sideBySide(first.ic1, second.ic1)), ic2_(sideBySide(first.ic2, second.ic2)),
          a1_(F::set(a.a1, a.a1, b.a1, b.a1)), a2_(F::set(a.a2, a.a2, b.a2, b.a2)), a3_(F::set(a.a3, a.a3, b.a3, b.a3))
    {
    }
    APP_ALWAYS_INLINE base::simd::F32x4 step(V2<true> x, V2<true> mid) noexcept
    {
        APP_FX_NOFUSE
        const F v3 = sideBySide(x, mid) - ic2_;
        const F v1 = addProduct(ic1_ * a1_, v3, a2_);
        const F v2 = addProduct(addProduct(ic2_, ic1_, a2_), v3, a3_);
        ic1_ = v1 + v1 - ic1_;
        ic2_ = v2 + v2 - ic2_;
        return v2;
    }
    Svf2<true> first() const noexcept { return {{lowHalf(ic1_)}, {lowHalf(ic2_)}}; }
    Svf2<true> second() const noexcept { return {{highHalf(ic1_)}, {highHalf(ic2_)}}; }

private:
    using F = base::simd::F32x4;
    F ic1_, ic2_, a1_, a2_, a3_;
};

// `first`, then `second`, over 4 × quads pairs, in place: side by side as in a SvfPair, all but the first pair and the
// last.
inline void filterPairs(Svf2<true>& first, Svf2<true>& second, const SvfCoefs& a, const SvfCoefs& b, float* pairs,
                        int quads) noexcept
{
    using V = V2<true>;
    V mid = first.process(V::loadPair(pairs), SvfLanes<true>(a));
    float* const last = pairs + 8 * quads - 2;
#if APP_VPITCH_ASM
    // The second in the low halves. The first of each four pairs has no part in the first round.
    struct alignas(16) State
    {
        float a1[4], a2[4], a3[4];
        V ic1[2], ic2[2];
    } state {{b.a1, b.a1, a.a1, a.a1}, {b.a2, b.a2, a.a2, a.a2}, {b.a3, b.a3, a.a3, a.a3},
             {second.ic1, first.ic1}, {second.ic2, first.ic2}};
    static_assert(offsetof(State, ic1) == 48 && sizeof(State) == 80);
    float* out = pairs;
    State* at = &state;
    asm volatile("vldmia %[state], {d0-d9}\n\t"
                 "vldr d23, [%[mid]]\n\t"
                 "vld1.32 {d24-d27}, [%[in]]!\n\t"
                 "b 2f\n\t"
                 "1:\n"
                 "vld1.32 {d24-d27}, [%[in]]!\n\t"
                 "vext.32 q9, q11, q12, #2\n\t" // what the first gave last, for the second; its own frame
                 "vsub.f32 q9, q9, q4\n\t"
                 "vmul.f32 q10, q3, q0\n\t"
                 "vorr q11, q4, q4\n\t"
                 "vmla.f32 q11, q3, q1\n\t"
                 "vmla.f32 q10, q9, q1\n\t"
                 "vmla.f32 q11, q9, q2\n\t"
                 "vadd.f32 q10, q10, q10\n\t"
                 "vsub.f32 q3, q10, q3\n\t"
                 "vst1.32 {d22}, [%[out]]!\n\t"
                 "vadd.f32 q10, q11, q11\n\t"
                 "vsub.f32 q4, q10, q4\n\t"
                 "2:\n"
                 "vorr d24, d23, d23\n\t"
                 "vsub.f32 q9, q12, q4\n\t"
                 "vmul.f32 q10, q3, q0\n\t"
                 "vorr q11, q4, q4\n\t"
                 "vmla.f32 q11, q3, q1\n\t"
                 "vmla.f32 q10, q9, q1\n\t"
                 "vmla.f32 q11, q9, q2\n\t"
                 "vadd.f32 q10, q10, q10\n\t"
                 "vsub.f32 q3, q10, q3\n\t"
                 "vst1.32 {d22}, [%[out]]!\n\t"
                 "vadd.f32 q10, q11, q11\n\t"
                 "vsub.f32 q4, q10, q4\n\t"
                 "vext.32 q9, q11, q13, #2\n\t"
                 "vsub.f32 q9, q9, q4\n\t"
                 "vmul.f32 q10, q3, q0\n\t"
                 "vorr q11, q4, q4\n\t"
                 "vmla.f32 q11, q3, q1\n\t"
                 "vmla.f32 q10, q9, q1\n\t"
                 "vmla.f32 q11, q9, q2\n\t"
                 "vadd.f32 q10, q10, q10\n\t"
                 "vsub.f32 q3, q10, q3\n\t"
                 "vst1.32 {d22}, [%[out]]!\n\t"
                 "vadd.f32 q10, q11, q11\n\t"
                 "vsub.f32 q4, q10, q4\n\t"
                 "vorr d26, d23, d23\n\t"
                 "vsub.f32 q9, q13, q4\n\t"
                 "vmul.f32 q10, q3, q0\n\t"
                 "vorr q11, q4, q4\n\t"
                 "vmla.f32 q11, q3, q1\n\t"
                 "vmla.f32 q10, q9, q1\n\t"
                 "vmla.f32 q11, q9, q2\n\t"
                 "vadd.f32 q10, q10, q10\n\t"
                 "vsub.f32 q3, q10, q3\n\t"
                 "vst1.32 {d22}, [%[out]]!\n\t"
                 "vadd.f32 q10, q11, q11\n\t"
                 "vsub.f32 q4, q10, q4\n\t"
                 "subs %[quads], %[quads], #1\n\t"
                 "bne 1b\n\t"
                 "vstr d23, [%[mid]]\n\t"
                 "add %[state], %[state], #48\n\t"
                 "vstmia %[state], {d6-d9}"
                 : [in] "+&r"(pairs), [out] "+&r"(out), [quads] "+&r"(quads), [state] "+&r"(at)
                 : [mid] "r"(&mid)
                 : "q0", "q1", "q2", "q3", "q4", "q9", "q10", "q11", "q12", "q13", "cc", "memory");
    first = {state.ic1[1], state.ic2[1]};
    second = {state.ic1[0], state.ic2[0]};
#else
    SvfPair both(first, second, a, b);
    for (float* p = pairs + 2; p <= last; p += 2)
    {
        const auto o = both.step(V::loadPair(p), mid);
        mid = {lowHalf(o)};
        V {highHalf(o)}.storePair(p - 2);
    }
    first = both.first();
    second = both.second();
#endif
    second.process(mid, SvfLanes<true>(b)).storePair(last);
}

struct ShelfCoefs // H(s) = (1 + s/wz) / (1 + s/wp), bilinear with pre-warping
{
    float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f;
    void setup(double fs, double fzHz, double fpHz) noexcept
    {
        const double K = 2.0 * fs;
        const auto warp = [&](double f)
        {
            f = f < 1.0 ? 1.0 : (f > 0.45 * fs ? 0.45 * fs : f);
            return K * std::tan(3.141592653589793 * f / fs);
        };
        const double wz = warp(fzHz), wp = warp(fpHz);
        const double a0 = 1.0 + K / wp;
        b0 = static_cast<float>((1.0 + K / wz) / a0);
        b1 = static_cast<float>((1.0 - K / wz) / a0);
        a1 = static_cast<float>((1.0 - K / wp) / a0);
    }
};

template <bool Vec> struct ShelfLanes
{
    V2<Vec> b0, b1, a1;
    explicit ShelfLanes(const ShelfCoefs& c) noexcept
        : b0(V2<Vec>::dup(c.b0)), b1(V2<Vec>::dup(c.b1)), a1(V2<Vec>::dup(c.a1))
    {
    }
};

template <bool Vec> struct Shelf2
{
    V2<Vec> z = V2<Vec>::dup(0.0f);
    void reset() noexcept { z = V2<Vec>::dup(0.0f); }
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> x, const ShelfLanes<Vec>& c) noexcept
    {
        APP_FX_NOFUSE
        const V2<Vec> y = plus(z, x, c.b0);
        z = minus(x * c.b1, y, c.a1);
        return y;
    }
};

template <bool Vec> struct Dc2 // one-pole high-pass: y = x − x1 + R·y1
{
    V2<Vec> x1 = V2<Vec>::dup(0.0f), y1 = V2<Vec>::dup(0.0f);
    void reset() noexcept { x1 = y1 = V2<Vec>::dup(0.0f); }
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> x, V2<Vec> R) noexcept
    {
        APP_FX_NOFUSE
        const V2<Vec> y = plus(x - x1, y1, R);
        x1 = x;
        y1 = y;
        return y;
    }
};

// ------------------------------------------------------------------------------------------------ compander

struct CompanderCoefs
{
    float att = 0.01f, rel = 0.001f; // detector one-pole coefficients
    ShelfCoefs emph, deemph;
    float expCouplingR = 0.999f;
    float slope1 = 1.0f, slope2 = 1.0f; // expander gain law × (1 + mismatch), lane L / lane R
};

template <bool Vec> struct CompanderLanes
{
    V2<Vec> att, rel, expCouplingR, slopes; // slopes: half of slope1 and slope2
    ShelfLanes<Vec> emph, deemph;
    explicit CompanderLanes(const CompanderCoefs& c) noexcept
        : att(V2<Vec>::dup(c.att)), rel(V2<Vec>::dup(c.rel)), expCouplingR(V2<Vec>::dup(c.expCouplingR)),
          slopes(V2<Vec>::make(0.5f * c.slope1, 0.5f * c.slope2)), emph(c.emph), deemph(c.deemph)
    {
    }
};

// The compander's VCA gain is a function of its detector only (2 ms attack, 40 ms release), so it is evaluated once
// per kGainQuad samples (log2 → exp2, the dear part) and ramped linearly to the new value over the quad: the
// per-sample work is the emphasis, the VCA multiply and the detector. Both sides use the same quad and the same lag,
// so a pure delay between them still reconstructs the input.
constexpr int kGainQuad = 4;

// Mean-square detector + VCA, compressor side (the detector listens to the VCA's own output: attack lag). The VCA's
// output stage clips at the ±13 V rails (kOutRail of the A/D's full scale) before the detector hears it: after
// silence the gain is at its +45 dB lift for the few samples the feedback detector lags, and an unclipped overshoot of
// 30× full scale would leave the compressor's detector hundreds of times above the expander's (which only sees the
// A/D's clip) — every hit after a pause would come out 6–9 dB low. Rail-clipped, the two detectors disagree by
// < 2 dB for a few samples.
template <bool Vec> struct Comp2
{
    Shelf2<Vec> emph;
    V2<Vec> p = V2<Vec>::dup(1e-6f);
    V2<Vec> g = gainOf(V2<Vec>::dup(1e-6f)), dg = V2<Vec>::dup(0.0f);
    static APP_ALWAYS_INLINE V2<Vec> gainOf(V2<Vec> p) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        return fastExp2(
            clamp2((V::dup(kCompRefLog2) - fastLog2(p + V::dup(1e-12f))) * V::dup(0.5f), kCompMinLog2, kCompMaxLog2));
    }
    void reset() noexcept
    {
        emph.reset();
        p = V2<Vec>::dup(1e-6f);
        g = gainOf(p);
        dg = V2<Vec>::dup(0.0f);
    }
    APP_ALWAYS_INLINE void quad() noexcept // once per kGainQuad samples, before the first
    {
        APP_FX_NOFUSE
        dg = (gainOf(p) - g) * V2<Vec>::dup(1.0f / kGainQuad);
    }
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> x, const CompanderLanes<Vec>& c) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        const V xe = emph.process(x, c.emph);
        g = g + dg;
        V y = xe * g;
        y = plus(y, y * y, V::dup(kVcaAsymComp));
        y = clamp2(y, -kOutRail, kOutRail);
        const V y2 = y * y;
        const V k = select(gt(y2, p), c.att, c.rel);
        p = plus(p, y2 - p, k);
        return y;
    }
};

// comp.quad() and process() for `quads` × kGainQuad pairs, in place.
inline void compressPairs(Comp2<true>& comp, const CompanderLanes<true>& lanes, float* pairs, int quads) noexcept
{
#if APP_VPITCH_ASM
    // gainOf() in half the steps: its constants come from a table, eight at a time, and what is added to them stays
    // where they were; the detector is never below 0, so there is no sign to take off its exponent.
#define APP_TWICE(x) x, x
    alignas(8) static constexpr float kTable[] = {
        APP_TWICE(1e-12f), APP_TWICE(std::bit_cast<float>(0x007FFFFFu)), APP_TWICE(1.0f), APP_TWICE(-0.07915037f),
        APP_TWICE(0.62881573f), APP_TWICE(-2.08106020f), APP_TWICE(4.02837277f), APP_TWICE(-2.49677377f),
        APP_TWICE(0.5f * kCompRefLog2), APP_TWICE(0.5f), APP_TWICE(kCompMaxLog2), APP_TWICE(kCompMinLog2),
        APP_TWICE(0.01367653f), APP_TWICE(0.05166688f), APP_TWICE(0.24171026f), APP_TWICE(0.69293129f),
        APP_TWICE(1.00000728f), APP_TWICE(kOutRail), APP_TWICE(kOutRail), APP_TWICE(-kOutRail), APP_TWICE(-kOutRail),
        APP_TWICE(kVcaAsymComp), APP_TWICE(1.0f / kGainQuad)};
#undef APP_TWICE
    static_assert(offsetof(CompanderLanes<true>, emph) == 4 * kPairSize && offsetof(Comp2<true>, p) == kPairSize &&
                  offsetof(Comp2<true>, g) == 2 * kPairSize && offsetof(Comp2<true>, dg) == 3 * kPairSize);
    const float* table = kTable;
    const void* k = &lanes;
    asm volatile("vldmia %[k], {d2-d3}\n\t" // attack, release
                 "vldr d0, [%[k], #32]\n\t" // the emphasis
                 "vldr d1, [%[k], #40]\n\t"
                 "vldr d9, [%[k], #48]\n\t"
                 "vldr d18, [%[c]]\n\t"
                 "vldr d10, [%[c], #8]\n\t"
                 "vldr d31, [%[c], #16]\n\t"
                 "add %[k], %[table], #136\n\t"
                 "vldmia %[k], {d4-d7}\n\t"
                 "vldr d11, [%[k], #32]\n\t"
                 "vldr d12, [%[k], #40]\n\t"
                 "1:\n"
                 "vldmia %[table]!, {d19-d26}\n\t" // gainOf(): log2 …
                 "vadd.f32 d19, d19, d10\n\t"
                 "vsub.i32 d27, d19, d21\n\t"
                 "vbif d19, d21, d20\n\t" // the mantissa, 1 to 2
                 "vshr.s32 d27, d27, #23\n\t"
                 "vmla.f32 d23, d19, d22\n\t"
                 "vcvt.f32.s32 d27, d27\n\t"
                 "vmla.f32 d24, d23, d19\n\t"
                 "vmla.f32 d25, d24, d19\n\t"
                 "vmla.f32 d26, d25, d19\n\t"
                 "vadd.f32 d27, d27, d26\n\t"
                 "vldmia %[table]!, {d19-d26}\n\t"
                 "vmls.f32 d19, d27, d20\n\t"
                 "vmin.f32 d19, d19, d21\n\t"
                 "vmax.f32 d19, d19, d22\n\t"
                 "vcvt.s32.f32 d20, d19\n\t" // … exp2: its floor() …
                 "vcvt.f32.s32 d21, d20\n\t"
                 "vcgt.f32 d21, d21, d19\n\t"
                 "vadd.i32 d20, d20, d21\n\t"
                 "vcvt.f32.s32 d21, d20\n\t"
                 "vldr d22, [%[table]]\n\t"
                 "vsub.f32 d19, d19, d21\n\t"
                 "vmla.f32 d24, d19, d23\n\t"
                 "vshl.i32 d20, d20, #23\n\t"
                 "vmla.f32 d25, d24, d19\n\t"
                 "vmla.f32 d26, d25, d19\n\t"
                 "vmla.f32 d22, d26, d19\n\t"
                 "vadd.i32 d27, d22, d20\n\t" // … and 2^n: n more in the exponent
                 "sub %[table], %[table], #128\n\t"
                 "vsub.f32 d27, d27, d31\n\t"
                 "vmul.f32 d8, d27, d12\n\t"
                 "vld1.32 {d24-d27}, [%[pairs]]\n\t"
                 "vmla.f32 d18, d24, d0\n\t" // the emphasis and the gain's ramp
                 "vmul.f32 d19, d24, d1\n\t"
                 "vadd.f32 d28, d31, d8\n\t"
                 "vmls.f32 d19, d18, d9\n\t"
                 "vadd.f32 d29, d28, d8\n\t"
                 "vmla.f32 d19, d25, d0\n\t"
                 "vmul.f32 d20, d25, d1\n\t"
                 "vadd.f32 d30, d29, d8\n\t"
                 "vmls.f32 d20, d19, d9\n\t"
                 "vadd.f32 d31, d30, d8\n\t"
                 "vmla.f32 d20, d26, d0\n\t"
                 "vmul.f32 d21, d26, d1\n\t"
                 "vmul.f32 q12, q9, q14\n\t"
                 "vmls.f32 d21, d20, d9\n\t"
                 "vmul.f32 d18, d27, d1\n\t"
                 "vmla.f32 d21, d27, d0\n\t"
                 "vmul.f32 q8, q12, q12\n\t"
                 "vmul.f32 q13, q10, q15\n\t"
                 "vmls.f32 d18, d21, d9\n\t"
                 "vmla.f32 q12, q8, d11[0]\n\t" // the VCA's bow and its rails
                 "vmul.f32 q11, q13, q13\n\t"
                 "vmin.f32 q12, q12, q2\n\t"
                 "vmla.f32 q13, q11, d11[0]\n\t"
                 "vmax.f32 q12, q12, q3\n\t"
                 "vmin.f32 q13, q13, q2\n\t"
                 "vmul.f32 q8, q12, q12\n\t"
                 "vmax.f32 q13, q13, q3\n\t"
                 "vmul.f32 q11, q13, q13\n\t"
                 "vsub.f32 d19, d16, d10\n\t"
                 "vcgt.f32 d20, d16, d10\n\t"
                 "vbsl d20, d2, d3\n\t"
                 "vmla.f32 d10, d19, d20\n\t"
                 "vsub.f32 d19, d17, d10\n\t"
                 "vcgt.f32 d20, d17, d10\n\t"
                 "vbsl d20, d2, d3\n\t"
                 "vmla.f32 d10, d19, d20\n\t"
                 "vst1.32 {d24-d27}, [%[pairs]]!\n\t"
                 "vsub.f32 d19, d22, d10\n\t"
                 "vcgt.f32 d20, d22, d10\n\t"
                 "vbsl d20, d2, d3\n\t"
                 "vmla.f32 d10, d19, d20\n\t"
                 "vsub.f32 d19, d23, d10\n\t"
                 "vcgt.f32 d20, d23, d10\n\t"
                 "vbsl d20, d2, d3\n\t"
                 "vmla.f32 d10, d19, d20\n\t"
                 "subs %[quads], %[quads], #1\n\t"
                 "bne 1b\n\t"
                 "vstr d18, [%[c]]\n\t"
                 "vstr d10, [%[c], #8]\n\t"
                 "vstr d31, [%[c], #16]\n\t"
                 "vstr d8, [%[c], #24]"
                 : [table] "+&r"(table), [k] "+&r"(k), [pairs] "+&r"(pairs), [quads] "+&r"(quads)
                 : [c] "r"(&comp)
                 : "q0", "q1", "q2", "q3", "q4", "q5", "d12", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc",
                   "memory");
#else
    using V = V2<true>;
    for (float* const end = pairs + 2 * kGainQuad * quads; pairs != end;)
    {
        comp.quad();
        for (float* const next = pairs + 2 * kGainQuad; pairs != next; pairs += 2)
            comp.process(V::loadPair(pairs), lanes).storePair(pairs);
    }
#endif
}

// Expander: detector on its input (the compressed signal), lagging like the compressor's, so a pure delay between
// the two reconstructs the input; pitch shift, splices and clipping in between mistrack naturally.
template <bool Vec> struct Expand2
{
    Dc2<Vec> coupling;
    Shelf2<Vec> deemph;
    V2<Vec> p = V2<Vec>::dup(1e-6f);
    V2<Vec> g = V2<Vec>::dup(1.0f), dg = V2<Vec>::dup(0.0f);
    static APP_ALWAYS_INLINE V2<Vec> gainOf(V2<Vec> p, const CompanderLanes<Vec>& k) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        return fastExp2(
            clamp2((fastLog2(p + V::dup(1e-12f)) - V::dup(kCompRefLog2)) * k.slopes, kExpMinLog2, kExpMaxLog2));
    }
    void reset(const CompanderCoefs& k) noexcept
    {
        coupling.reset();
        deemph.reset();
        p = V2<Vec>::dup(1e-6f);
        g = gainOf(p, CompanderLanes<Vec>(k));
        dg = V2<Vec>::dup(0.0f);
    }
    APP_ALWAYS_INLINE void quad(const CompanderLanes<Vec>& k) noexcept { quad(gainOf(p, k)); }
    APP_ALWAYS_INLINE void quad(V2<Vec> next) noexcept // … with gainOf(p) worked out before: see expanderGains()
    {
        APP_FX_NOFUSE
        dg = (next - g) * V2<Vec>::dup(1.0f / kGainQuad);
    }
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> c, const CompanderLanes<Vec>& k) noexcept
    {
        return play(listen(c, k), k);
    }
    // process() in halves: the detector, which hears nothing of the other's …
    APP_ALWAYS_INLINE V2<Vec> listen(V2<Vec> c, const CompanderLanes<Vec>& k) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        c = coupling.process(c, k.expCouplingR);
        const V c2 = c * c;
        const V a = select(gt(c2, p), k.att, k.rel);
        p = plus(p, c2 - p, a);
        return c;
    }
    // … and the VCA.
    APP_ALWAYS_INLINE V2<Vec> play(V2<Vec> c, const CompanderLanes<Vec>& k) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        g = g + dg;
        V y = c * g;
        y = plus(y, y * y, V::dup(kVcaAsymExp));
        return deemph.process(y, k.deemph);
    }
};

// Expand2::gainOf() of `count` pairs, an even number of them, two pairs at a time.
inline void expanderGains(float* pairs, int count, const CompanderLanes<true>& k) noexcept
{
    APP_FX_NOFUSE
    using namespace base::simd;
    using F = F32x4;
    const F slopes = sideBySide(k.slopes, k.slopes), one = F::splat(1.0f);
    for (float* const end = pairs + 2 * count; pairs != end; pairs += 4)
    {
        // fastLog2() …
        const I32x4 i = bitsOf(F::load(pairs) + F::splat(1e-12f)), exponent = shiftedDown<23>(i) - I32x4::splat(127);
        const F m = fromBits(i - shiftedUp<23>(exponent));
        F p = addProduct(F::splat(0.62881573f), m, F::splat(-0.07915037f));
        p = addProduct(F::splat(-2.08106020f), p, m);
        p = addProduct(F::splat(4.02837277f), p, m);
        p = addProduct(F::splat(-2.49677377f), p, m);
        // … the slope, and fastExp2()
        const F x = max(min((toFloat(exponent) + p - F::splat(kCompRefLog2)) * slopes, F::splat(kExpMaxLog2)),
                        F::splat(kExpMinLog2));
        const F whole = toFloat(truncToInt(x)), low = whole - select(greaterThan(whole, x), one, F::zero());
        const F f = x - low;
        p = addProduct(F::splat(0.05166688f), f, F::splat(0.01367653f));
        p = addProduct(F::splat(0.24171026f), p, f);
        p = addProduct(F::splat(0.69293129f), p, f);
        p = addProduct(F::splat(1.00000728f), p, f);
        (p * fromBits(shiftedUp<23>(truncToInt(low) + I32x4::splat(127)))).store(pairs);
    }
}

// ------------------------------------------------------------------------------------------------ output stage

// Coupling capacitor, LM301A slew limit; its rails: see atRails().
template <bool Vec> struct Out2
{
    Dc2<Vec> coupling;
    V2<Vec> y = V2<Vec>::dup(0.0f);
    void reset() noexcept
    {
        coupling.reset();
        y = V2<Vec>::dup(0.0f);
    }
    // `least` = −maxStep
    APP_ALWAYS_INLINE V2<Vec> process(V2<Vec> x, V2<Vec> couplingR, V2<Vec> maxStep, V2<Vec> least) noexcept
    {
        APP_FX_NOFUSE
        using V = V2<Vec>;
        const V d = vmax(vmin(coupling.process(x, couplingR) - y, maxStep), least);
        y = y + d;
        return y;
    }
};

// The other way, `quads` × kGainQuad pairs: the reconstruction filter and the expander's detector for all of them, in
// place, and what the detector stood at before each four …
inline void listenToPairs(Svf2<true>& recon, const SvfLanes<true>& low, Expand2<true>& expand,
                          const CompanderLanes<true>& lanes, float* pairs, float* before, int quads) noexcept
{
#if APP_VPITCH_ASM
    static_assert(offsetof(CompanderLanes<true>, expCouplingR) == 2 * kPairSize &&
                  offsetof(Expand2<true>, p) == 3 * kPairSize && kGainQuad == 4);
    asm volatile("vldmia %[low], {d0-d2}\n\t"
                 "vldr d3, [%[k], #16]\n\t"
                 "vldmia %[k], {d4-d5}\n\t"
                 "vldmia %[recon], {d6-d7}\n\t"
                 "vldr d17, [%[e]]\n\t" // the coupling's last in …
                 "vldr d31, [%[e], #8]\n\t" // … and out
                 "vldr d8, [%[e], #24]\n\t"
                 "1:\n"
                 "vst1.32 {d8}, [%[gains]]!\n\t"
                 "vld1.32 {d24-d27}, [%[pairs]]\n\t"
                 "vsub.f32 d24, d24, d7\n\t"
                 "vmul.f32 d18, d6, d0\n\t"
                 "vorr d16, d7, d7\n\t"
                 "vmla.f32 d16, d6, d1\n\t"
                 "vmla.f32 d18, d24, d1\n\t"
                 "vmla.f32 d16, d24, d2\n\t"
                 "vadd.f32 d18, d18, d18\n\t"
                 "vsub.f32 d6, d18, d6\n\t"
                 "vadd.f32 d18, d16, d16\n\t"
                 "vsub.f32 d28, d16, d17\n\t"
                 "vsub.f32 d7, d18, d7\n\t"
                 "vmla.f32 d28, d31, d3\n\t"
                 "vsub.f32 d25, d25, d7\n\t"
                 "vmul.f32 d18, d6, d0\n\t"
                 "vorr d17, d7, d7\n\t"
                 "vmla.f32 d17, d6, d1\n\t"
                 "vmla.f32 d18, d25, d1\n\t"
                 "vmla.f32 d17, d25, d2\n\t"
                 "vadd.f32 d18, d18, d18\n\t"
                 "vsub.f32 d6, d18, d6\n\t"
                 "vadd.f32 d18, d17, d17\n\t"
                 "vsub.f32 d29, d17, d16\n\t"
                 "vsub.f32 d7, d18, d7\n\t"
                 "vmla.f32 d29, d28, d3\n\t"
                 "vmul.f32 q11, q14, q14\n\t"
                 "vsub.f32 d19, d22, d8\n\t"
                 "vcgt.f32 d20, d22, d8\n\t"
                 "vbsl d20, d4, d5\n\t"
                 "vmla.f32 d8, d19, d20\n\t"
                 "vsub.f32 d19, d23, d8\n\t"
                 "vcgt.f32 d20, d23, d8\n\t"
                 "vbsl d20, d4, d5\n\t"
                 "vmla.f32 d8, d19, d20\n\t"
                 "vsub.f32 d26, d26, d7\n\t"
                 "vmul.f32 d18, d6, d0\n\t"
                 "vorr d16, d7, d7\n\t"
                 "vmla.f32 d16, d6, d1\n\t"
                 "vmla.f32 d18, d26, d1\n\t"
                 "vmla.f32 d16, d26, d2\n\t"
                 "vadd.f32 d18, d18, d18\n\t"
                 "vsub.f32 d6, d18, d6\n\t"
                 "vadd.f32 d18, d16, d16\n\t"
                 "vsub.f32 d30, d16, d17\n\t"
                 "vsub.f32 d7, d18, d7\n\t"
                 "vmla.f32 d30, d29, d3\n\t"
                 "vsub.f32 d27, d27, d7\n\t"
                 "vmul.f32 d18, d6, d0\n\t"
                 "vorr d17, d7, d7\n\t"
                 "vmla.f32 d17, d6, d1\n\t"
                 "vmla.f32 d18, d27, d1\n\t"
                 "vmla.f32 d17, d27, d2\n\t"
                 "vadd.f32 d18, d18, d18\n\t"
                 "vsub.f32 d6, d18, d6\n\t"
                 "vadd.f32 d18, d17, d17\n\t"
                 "vsub.f32 d31, d17, d16\n\t"
                 "vsub.f32 d7, d18, d7\n\t"
                 "vmla.f32 d31, d30, d3\n\t"
                 "vmul.f32 q11, q15, q15\n\t"
                 "vsub.f32 d19, d22, d8\n\t"
                 "vcgt.f32 d20, d22, d8\n\t"
                 "vbsl d20, d4, d5\n\t"
                 "vmla.f32 d8, d19, d20\n\t"
                 "vsub.f32 d19, d23, d8\n\t"
                 "vcgt.f32 d20, d23, d8\n\t"
                 "vbsl d20, d4, d5\n\t"
                 "vmla.f32 d8, d19, d20\n\t"
                 "vst1.32 {d28-d31}, [%[pairs]]!\n\t"
                 "subs %[quads], %[quads], #1\n\t"
                 "bne 1b\n\t"
                 "vstmia %[recon], {d6-d7}\n\t"
                 "vstr d17, [%[e]]\n\t"
                 "vstr d31, [%[e], #8]\n\t"
                 "vstr d8, [%[e], #24]"
                 : [pairs] "+&r"(pairs), [gains] "+&r"(before), [quads] "+&r"(quads)
                 : [low] "r"(&low), [k] "r"(&lanes), [recon] "r"(&recon), [e] "r"(&expand)
                 : "q0", "q1", "q2", "q3", "d8", "q8", "q9", "d20", "q11", "q12", "q13", "q14", "q15", "cc", "memory");
#else
    using V = V2<true>;
    for (float* const end = pairs + 2 * kGainQuad * quads; pairs != end; before += 2)
    {
        expand.p.storePair(before);
        for (float* const next = pairs + 2 * kGainQuad; pairs != next; pairs += 2)
            expand.listen(recon.process(V::loadPair(pairs), low), lanes).storePair(pairs);
    }
#endif
}

// … then, with expanderGains() of those, its VCA and the output buffer.
inline void playPairs(Expand2<true>& expand, Out2<true>& out, const CompanderLanes<true>& lanes, V2<true> couplingR,
                      V2<true> maxStep, V2<true> least, const float* pairs, const float* gains, float* to,
                      int quads) noexcept
{
#if APP_VPITCH_ASM
    static_assert(offsetof(CompanderLanes<true>, deemph) == 7 * kPairSize &&
                  offsetof(Expand2<true>, deemph) == 2 * kPairSize && offsetof(Expand2<true>, g) == 4 * kPairSize &&
                  offsetof(Expand2<true>, dg) == 5 * kPairSize && offsetof(Out2<true>, y) == 2 * kPairSize &&
                  kGainQuad == 4);
    asm volatile("vldr d0, [%[k], #56]\n\t" // the de-emphasis
                 "vldr d1, [%[k], #64]\n\t"
                 "vldr d2, [%[k], #72]\n\t"
                 "vmov.f32 d5, #0.25\n\t"
                 "vdup.32 d6, %[bow]\n\t"
                 "vldr d18, [%[e], #16]\n\t"
                 "vldr d31, [%[e], #32]\n\t"
                 "vldmia %[o], {d21-d22}\n\t" // the coupling
                 "vldr d13, [%[o], #16]\n\t"
                 "vorr d15, d22, d22\n\t"
                 "1:\n"
                 "vld1.32 {d27}, [%[gains]]!\n\t"
                 "vsub.f32 d27, d27, d31\n\t"
                 "vmul.f32 d8, d27, d5\n\t"
                 "vld1.32 {d24-d27}, [%[pairs]]!\n\t"
                 "vadd.f32 d28, d31, d8\n\t"
                 "vadd.f32 d29, d28, d8\n\t"
                 "vadd.f32 d30, d29, d8\n\t"
                 "vadd.f32 d31, d30, d8\n\t"
                 "vmul.f32 q12, q12, q14\n\t"
                 "vmul.f32 q13, q13, q15\n\t"
                 "vmul.f32 q8, q12, q12\n\t"
                 "vmul.f32 q11, q13, q13\n\t"
                 "vmla.f32 q12, q8, d6[0]\n\t"
                 "vmla.f32 q13, q11, d6[0]\n\t"
                 "vmla.f32 d18, d24, d0\n\t"
                 "vmul.f32 d19, d24, d1\n\t"
                 "vsub.f32 d14, d18, d21\n\t"
                 "vmls.f32 d19, d18, d2\n\t"
                 "vmla.f32 d14, d15, %P[r]\n\t"
                 "vsub.f32 d7, d14, d13\n\t"
                 "vmin.f32 d7, d7, %P[most]\n\t"
                 "vmax.f32 d7, d7, %P[least]\n\t"
                 "vadd.f32 d10, d13, d7\n\t"
                 "vmla.f32 d19, d25, d0\n\t"
                 "vmul.f32 d20, d25, d1\n\t"
                 "vsub.f32 d15, d19, d18\n\t"
                 "vmls.f32 d20, d19, d2\n\t"
                 "vmla.f32 d15, d14, %P[r]\n\t"
                 "vsub.f32 d7, d15, d10\n\t"
                 "vmin.f32 d7, d7, %P[most]\n\t"
                 "vmax.f32 d7, d7, %P[least]\n\t"
                 "vadd.f32 d11, d10, d7\n\t"
                 "vmla.f32 d20, d26, d0\n\t"
                 "vmul.f32 d21, d26, d1\n\t"
                 "vsub.f32 d14, d20, d19\n\t"
                 "vmls.f32 d21, d20, d2\n\t"
                 "vmla.f32 d14, d15, %P[r]\n\t"
                 "vsub.f32 d7, d14, d11\n\t"
                 "vmin.f32 d7, d7, %P[most]\n\t"
                 "vmax.f32 d7, d7, %P[least]\n\t"
                 "vadd.f32 d12, d11, d7\n\t"
                 "vmla.f32 d21, d27, d0\n\t"
                 "vmul.f32 d18, d27, d1\n\t"
                 "vsub.f32 d15, d21, d20\n\t"
                 "vmls.f32 d18, d21, d2\n\t"
                 "vmla.f32 d15, d14, %P[r]\n\t"
                 "vsub.f32 d7, d15, d12\n\t"
                 "vmin.f32 d7, d7, %P[most]\n\t"
                 "vmax.f32 d7, d7, %P[least]\n\t"
                 "vadd.f32 d13, d12, d7\n\t"
                 "vst1.32 {d10-d13}, [%[to]]!\n\t"
                 "subs %[quads], %[quads], #1\n\t"
                 "bne 1b\n\t"
                 "vstr d18, [%[e], #16]\n\t"
                 "vstr d31, [%[e], #32]\n\t"
                 "vstr d8, [%[e], #40]\n\t"
                 "vstr d21, [%[o]]\n\t"
                 "vstr d15, [%[o], #8]\n\t"
                 "vstr d13, [%[o], #16]"
                 : [pairs] "+&r"(pairs), [gains] "+&r"(gains), [to] "+&r"(to), [quads] "+&r"(quads)
                 : [k] "r"(&lanes), [e] "r"(&expand), [o] "r"(&out), [r] "w"(couplingR.v.v), [most] "w"(maxStep.v.v),
                   [least] "w"(least.v.v), [bow] "r"(kVcaAsymExp)
                 : "q0", "d2", "d5", "q3", "d8", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15",
                   "cc", "memory");
#else
    using V = V2<true>;
    for (const float* const end = pairs + 2 * kGainQuad * quads; pairs != end; gains += 2)
    {
        expand.quad(V::loadPair(gains));
        for (const float* const next = pairs + 2 * kGainQuad; pairs != next; pairs += 2, to += 2)
            out.process(expand.play(V::loadPair(pairs), lanes), couplingR, maxStep, least).storePair(to);
    }
#endif
}

// Then a C1 knee to the rails (division-free): linear to 0.8 of the rail, y = a − 1.25·(a − 0.8)² up to 1.2, the rail
// above. It remembers nothing, so it takes four samples at a time.
APP_ALWAYS_INLINE base::simd::F32x4 atRails(base::simd::F32x4 y) noexcept
{
    APP_FX_NOFUSE
    using F = base::simd::F32x4;
    const F a = abs(y * F::splat(1.0f / kOutRail));
    const F over = max(a - F::splat(0.8f), F::splat(0.0f));
    const F k = min(over, F::splat(0.4f));
    return withSign(min(a, F::splat(1.2f)) - k * k * F::splat(1.25f), y) * F::splat(kOutRail);
}

// ------------------------------------------------------------------------------------------------ the crossfade

// The CD4020 window that hides the read pointer's jumps: some clocks after one, a 0 → 1 → 0 staircase on REFA.
struct Crossfade
{
    int countdown = -1, count = -1;
    bool idle() const noexcept { return countdown < 0 && count < 0; }
    // One LTCHB clock: where the staircase is, 0 … kXfadeSteps.
    int step() noexcept
    {
        if (countdown >= 0)
        {
            if (countdown == 0)
                count = 0;
            --countdown;
        }
        if (count < 0)
            return 0;
        const int up = count < kXfadeHalf ? count : kXfadeLength - count;
        if (++count >= kXfadeLength)
            count = -1;
        return up / kClocksPerStep;
    }
    // The same for the next clocks at once, `most` at most: how many they are, and with what count. It goes on from `from`
    // by one a clock, and step() is atCount() of it.
    APP_ALWAYS_INLINE int counts(int most, int& from) noexcept
    {
        if (countdown == 0)
        {
            countdown = -1;
            count = 0;
        }
        else if (countdown > 0)
            most = std::min(most, countdown);
        from = count < 0 ? kIdle : count;
        if (count >= 0 && (count += most) >= kXfadeLength)
            count = -1;
        if (countdown > 0)
            countdown -= most;
        return most;
    }
    static constexpr int atCount(int c) noexcept
    {
        return std::max(std::min(c, kXfadeLength - c), 0) / kClocksPerStep;
    }
    static constexpr int kIdle = -(1 << 20); // … for far more clocks than a block has

private:
    static constexpr int kClocksPerStep = kXfadeHalf / kXfadeSteps;
};

// ------------------------------------------------------------------------------------------------ D/A rendering

// Zero-order hold of a D/A updated at asynchronous instants t ∈ [0, 1) of the host sample, rendered with 2-point
// polyBLEP residuals: the staircase's own images below the host Nyquist stay (they are the sound of a pitched-down
// harmonizer); only the extra aliasing of a naive host-rate hold is removed.
template <bool Vec> struct Blep2
{
    V2<Vec> level = V2<Vec>::dup(0.0f), pending = V2<Vec>::dup(0.0f), acc = V2<Vec>::dup(0.0f);
    void reset() noexcept { level = pending = acc = V2<Vec>::dup(0.0f); }
    APP_ALWAYS_INLINE void begin() noexcept
    {
        acc = level + pending;
        pending = V2<Vec>::dup(0.0f);
    }
    APP_ALWAYS_INLINE void step(V2<Vec> next, V2<Vec> t) noexcept // t: the same in both lanes
    {
        APP_FX_NOFUSE
        const V2<Vec> half = V2<Vec>::dup(0.5f), u = V2<Vec>::dup(1.0f) - t;
        const V2<Vec> cu = (u * u) * half, ct = (t * t) * half;
        const V2<Vec> d = next - level;
        acc = plus(acc, d, cu);
        pending = minus(pending, d, ct);
        level = next;
    }
    // The same with (cu, ct) worked out before: see blepWeights().
    APP_ALWAYS_INLINE void stepWith(V2<Vec> next, V2<Vec> weights) noexcept
    {
        APP_FX_NOFUSE
        const V2<Vec> d = next - level;
        acc = plusLane<0>(acc, d, weights);
        pending = minusLane<1>(pending, d, weights);
        level = next;
    }
};

// step()'s cu and ct for four of its t, side by side.
APP_ALWAYS_INLINE void blepWeights(float* pairs, base::simd::F32x4 t) noexcept
{
    APP_FX_NOFUSE
    using F = base::simd::F32x4;
    const F half = F::splat(0.5f), u = F::splat(1.0f) - t;
    base::simd::storePairs(pairs, (u * u) * half, (t * t) * half);
}

// 4-point Hermite between x0 and x1 of four (L, R) pairs xm1, x0, x1, x2 at t, the same in both lanes (the A/D's
// sample-and-hold instant between two host samples).
template <bool Vec> APP_ALWAYS_INLINE V2<Vec> hermite(const float* pairs, V2<Vec> t) noexcept
{
    APP_FX_NOFUSE
    using V = V2<Vec>;
    V xm1, x0, x1, x2;
    if constexpr (Vec)
    {
        const auto a = base::simd::F32x4::load(pairs), b = base::simd::F32x4::load(pairs + 4);
        xm1 = {lowHalf(a)};
        x0 = {highHalf(a)};
        x1 = {lowHalf(b)};
        x2 = {highHalf(b)};
    }
    else
    {
        xm1 = V::loadPair(pairs);
        x0 = V::loadPair(pairs + 2);
        x1 = V::loadPair(pairs + 4);
        x2 = V::loadPair(pairs + 6);
    }
    const V half = V::dup(0.5f);
    const V c1 = (x1 - xm1) * half;
    const V c2 = minus(plus(minus(xm1, x0, V::dup(2.5f)), x1, V::dup(2.0f)), x2, half);
    const V c3 = plus((x2 - xm1) * half, x0 - x1, V::dup(1.5f));
    return plus(x0, plus(c1, plus(c2, c3, t), t), t);
}

// The same for two instants of two places at once: t = (t of a, t of a, t of b, t of b).
APP_ALWAYS_INLINE base::simd::F32x4 hermitePair(const float* a, const float* b, base::simd::F32x4 t) noexcept
{
    APP_FX_NOFUSE
    using base::simd::addProduct;
    using base::simd::F32x2;
    using base::simd::plusLane;
    using F = base::simd::F32x4;
    const F xm1 = join(F32x2::load(a), F32x2::load(b)), x0 = join(F32x2::load(a + 2), F32x2::load(b + 2));
    const F x1 = join(F32x2::load(a + 4), F32x2::load(b + 4)), x2 = join(F32x2::load(a + 6), F32x2::load(b + 6));
    const F half = F::splat(0.5f), by = F::set(-2.5f, 2.0f, -0.5f, 1.5f);
    const F c1 = (x1 - xm1) * half;
    const F c2 = plusLane<2>(plusLane<1>(plusLane<0>(xm1, x0, by), x1, by), x2, by);
    const F c3 = plusLane<3>((x2 - xm1) * half, x0 - x1, by);
    return addProduct(x0, addProduct(c1, addProduct(c2, c3, t), t), t);
}

// The A/D's frames two at a time, as VintagePitch's Trims::convert() does one: hermite(), sample and hold, the
// converter's bow, gain and noise, and the words of the RAM. The numbers stand as the SP-16's processor loads them.
struct alignas(16) AdcPairs
{
    float by[4] {-2.5f, 2.0f, -0.5f, 1.5f}; // hermitePair()'s
    float bow = 0.0f, gain = 0.0f, noiseLsb = 0.0f, half = 0.5f;
    float mid[4] {}, offset[4] {};
    float most[4] {1023.99994f, 1023.99994f, 1023.99994f, 1023.99994f}, full[4] {1023.0f, 1023.0f, 1023.0f, 1023.0f};
    std::int32_t mask[4] {}; // of a code ×4
    float acq[2] {};
    V2<true> held {}; // the state from here on
    Rng2<true> noise {};
    Tally2<true> limits {};

    // at: each frame's four host samples; t: its place between the middle two, twice.
    void run(const float* const* at, const float* t, std::uint32_t* words, int pairs) noexcept;
};

inline void AdcPairs::run(const float* const* at, const float* t, std::uint32_t* words, int pairs) noexcept
{
    APP_FX_NOFUSE
#if APP_VPITCH_ASM
    static_assert(offsetof(AdcPairs, held) == 120 && offsetof(AdcPairs, limits) == 136);
    if (pairs <= 0)
        return;
    const float *a, *b;
    asm volatile("vldmia %[k], {d0-d15}\n\t"
                 "vldr d30, [%[k], #128]\n\t"
                 "vmov.i32 d31, #0\n"
                 "1:\n\t"
                 "ldrd %[a], %[b], [%[at]], #8\n\t"
                 "vld1.32 {d16-d19}, [%[a]]\n\t" // −1, 0, 1, 2 of the first …
                 "vld1.32 {d20-d23}, [%[b]]\n\t" // … and of the second frame
                 "vshl.i32 d28, d30, #13\n\t"
                 "vswp d17, d20\n\t"
                 "vswp d19, d22\n\t"
                 "veor d30, d30, d28\n\t"
                 "vld1.32 {d24-d25}, [%[t]]!\n\t"
                 "vsub.f32 q13, q9, q8\n\t"
                 "vshr.u32 d28, d30, #17\n\t"
                 "veor d30, d30, d28\n\t"
                 "vsub.f32 q14, q11, q8\n\t"
                 "vmla.f32 q8, q10, d0[0]\n\t"
                 "vmul.f32 q13, q13, d3[1]\n\t"
                 "vmul.f32 q14, q14, d3[1]\n\t"
                 "vmla.f32 q8, q9, d0[1]\n\t"
                 "vsub.f32 q9, q10, q9\n\t"
                 "vmla.f32 q8, q11, d1[0]\n\t"
                 "vmla.f32 q14, q9, d1[1]\n\t"
                 "vshl.i32 d22, d30, #5\n\t"
                 "vmla.f32 q8, q14, q12\n\t"
                 "veor d30, d30, d22\n\t"
                 "vmla.f32 q13, q8, q12\n\t"
                 "vshl.i32 d22, d30, #13\n\t"
                 "vmla.f32 q10, q13, q12\n\t"
                 "vcvt.f32.s32 d24, d30, #31\n\t" // the first frame's noise
                 "veor d30, d30, d22\n\t"
                 "vsub.f32 d20, d20, d15\n\t"
                 "vshr.u32 d22, d30, #17\n\t"
                 "vmla.f32 d15, d20, d14[0]\n\t"
                 "veor d30, d30, d22\n\t"
                 "vsub.f32 d21, d21, d15\n\t"
                 "vorr d16, d15, d15\n\t"
                 "vshl.i32 d22, d30, #5\n\t"
                 "vmla.f32 d15, d21, d14[0]\n\t"
                 "vmov.f32 q10, #0.5\n\t"
                 "veor d30, d30, d22\n\t"
                 "vorr d17, d15, d15\n\t"
                 "vcvt.f32.s32 d25, d30, #31\n\t"
                 "vmul.f32 q9, q8, q8\n\t"
                 "vsub.f32 q9, q9, q10\n\t"
                 "vorr q10, q3, q3\n\t"
                 "vmla.f32 q8, q9, d2[0]\n\t"
                 "vmla.f32 q10, q8, d2[1]\n\t"
                 "vorr q8, q2, q2\n\t"
                 "vmla.f32 q8, q10, q2\n\t"
                 "vmla.f32 q8, q12, d3[0]\n\t"
                 "vclt.f32 q9, q8, #0\n\t"
                 "vcgt.f32 q10, q8, q4\n\t"
                 "vmin.f32 q8, q8, q5\n\t"
                 "vorr q9, q9, q10\n\t"
                 "vcvt.u32.f32 q8, q8, #2\n\t" // below 0 it is 0
                 "vpmax.u32 d18, d18, d19\n\t"
                 "vand q8, q8, q6\n\t"
                 "vsub.i32 d31, d31, d18\n\t"
                 "subs %[n], %[n], #1\n\t"
                 "vmovn.i32 d16, q8\n\t"
                 "vst1.32 {d16}, [%[words]]!\n\t"
                 "bne 1b\n\t"
                 "vldr d16, [%[k], #136]\n\t"
                 "vpadd.i32 d31, d31, d31\n\t"
                 "vstr d15, [%[k], #120]\n\t"
                 "vadd.i32 d31, d31, d16\n\t"
                 "vstr d30, [%[k], #128]\n\t"
                 "vstr d31, [%[k], #136]"
                 : [at] "+&r"(at), [t] "+&r"(t), [words] "+&r"(words), [n] "+&r"(pairs), [a] "=&r"(a), [b] "=&r"(b)
                 : [k] "r"(this)
                 : "q0", "q1", "q2", "q3", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15",
                   "cc", "memory");
#else
    using base::simd::addProduct;
    using base::simd::plusLane;
    using F = base::simd::F32x4;
    using V = V2<true>;
    const V least = V::dup(0.0f), top = V::dup(most[0]), last = V::dup(full[0]), track = V::load(acq, acq + 1);
    const F trims = F::load(&bow);
    for (int k = 0; k < pairs; ++k, at += 2, t += 4, words += 2)
    {
        const F in = hermitePair(at[0], at[1], F::load(t));
        const V first = plus(held, V {lowHalf(in)} - held, track);
        held = plus(first, V {highHalf(in)} - first, track);
        const F h = sideBySide(first, held);
        const F u = plusLane<1>(F::load(offset), plusLane<0>(h, h * h - F::splat(half), trims), trims);
        const V noise1 = noise.bipolar(), noise2 = noise.bipolar();
        const F code = plusLane<2>(addProduct(F::load(mid), u, F::load(mid)), sideBySide(noise1, noise2), trims);
        const V codes[] = {{lowHalf(code)}, {highHalf(code)}};
        for (int j = 0; j < 2; ++j)
        {
            limits.add(lt(codes[j], least) | gt(codes[j], top));
            vmin(vmax(codes[j], least), last).toWord(mask[0] / 4, words[j]);
        }
    }
#endif
}
} // namespace dsp::vpitch
