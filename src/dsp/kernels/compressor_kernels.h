// Compressor kernels (spec 02-features/effects/compressor.md FX-1120/1123/1125; research
// docs/effects/compressor.md, CC BY 4.0; arithmetic operation for operation as the MIT model tools/fx/compressor.py).
// The per-block scalar work (gain computer, target tracking, the geometric ramp and the slew limiter, which are serial
// recurrences) lives in engine/fx/effects/Compressor.cpp; these are its vectorisable stages, each with a scalar
// reference (`scalar::`) and a four-lane version (`vec::`, base::simd: abs/max/compare/select/mul/add — never fused),
// bit for bit equal on normal (finite) inputs (tests/unit/fx/test_fx_dyn_simd.cpp):
//
//   peakDetect         the peak detector 0xf8b88: level = max over the block of max(|L|, |R|), floored at 1e-8, and the
//                      1-based position of its FIRST occurrence (the attack ramp length, FX-1120/1160)
//   hpfPeakDetect      the same peak detector fed by a 12 dB/oct Butterworth TPT SVF sidechain HPF; input meters
//                      still read the unfiltered signal
//   rmsSquareMeter     max(L², R²) and unfiltered input peaks in one 4-wide pass for RMS mode
//   hpfRmsSquareMeter  the same with the stereo TPT SVF sidechain HPF on the detector signal only
//   applyGain          out = f32(g[i]·in[i]) on both channels (FX-1123 "out = gain·in")
//   crossfade          the look-ahead mix a = f32(f32(d·c) + f32(x·f)) with per-sample c = 1 − f, f (FX-1125), non-fused
//   copyBlock          inline F32x4 + scalar tail copy for non-overlapping ring segments (avoids libc memcpy PLT)
//
// Hot helpers are inline (the device ABI is softfp: float arguments travel in core registers).
#pragma once

#include "base/Compiler.h"
#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"

#include <cmath>
#include <numbers>

namespace dsp::compressor
{
constexpr float kLevelFloor = 1e-8f; // 0x322bcc77 (FX-1120)

struct ScHpfCoefs
{
    float a1 = 0.0f, g = 0.0f, kg = 0.0f;
};

struct ScHpfState
{
    float ic1[2]{}, ic2[2]{};
    void zero() noexcept { ic1[0] = ic1[1] = ic2[0] = ic2[1] = 0.0f; }
    bool finite() const noexcept { return (ic1[0] + ic1[1] + ic2[0] + ic2[1]) * 0.0f == 0.0f; }
};

inline ScHpfCoefs designScHpf(double fs, double fc) noexcept
{
    const double hi = 0.49 * fs;
    fc = fc < 5.0 ? 5.0 : (fc > hi ? hi : fc);
    const double g = std::tan(std::numbers::pi * fc / fs);
    constexpr double k = std::numbers::sqrt2;
    const double kg = k + g;
    const double a1 = 1.0 / (1.0 + g * kg);
    return {static_cast<float>(a1), static_cast<float>(g), static_cast<float>(kg)};
}

// End of the 4-wide part: the loops run [0, nv) in quads and [nv, n) one by one, two loops with their own induction
// variables and fixed bounds (one index carried from the quad loop into the tail made GCC at -O3 derive an unbounded
// tail trip count once inlined with n = 64: -Waggressive-loop-optimizations). n <= 0 runs neither loop.
constexpr int vectorEnd(int n) noexcept
{
    return n > 0 ? n - n % 4 : 0;
}

inline void copyBlock(float* APP_RESTRICT dst, const float* APP_RESTRICT src, int n) noexcept
{
    if (n <= 0)
        return;
    using base::simd::F32x4;
    int i = 0;
    for (; i + 4 <= n; i += 4)
        F32x4::load(src + i).store(dst + i);
    if (i + 2 <= n)
    {
        dst[i] = src[i];
        dst[i + 1] = src[i + 1];
        i += 2;
    }
    if (i < n)
        dst[i] = src[i];
}

inline void copyStereoBlock(float* APP_RESTRICT dstL, float* APP_RESTRICT dstR, const float* APP_RESTRICT srcL,
                            const float* APP_RESTRICT srcR, int n) noexcept
{
    if (n <= 0)
        return;
    using base::simd::F32x4;
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        F32x4::load(srcL + i).store(dstL + i);
        F32x4::load(srcR + i).store(dstR + i);
    }
    if (i + 2 <= n)
    {
        dstL[i] = srcL[i];
        dstL[i + 1] = srcL[i + 1];
        dstR[i] = srcR[i];
        dstR[i + 1] = srcR[i + 1];
        i += 2;
    }
    if (i < n)
    {
        dstL[i] = srcL[i];
        dstR[i] = srcR[i];
    }
}

namespace scalar
{
inline float stepScHpf(float x, const ScHpfCoefs& c, float& ic1, float& ic2) noexcept
{
    APP_FX_NOFUSE
    const float hp = c.a1 * ((x - (c.kg * ic1)) - ic2);
    const float ghp = c.g * hp;
    const float v1 = ic1 + ghp;
    ic1 = v1 + ghp;
    const float gv1 = c.g * v1;
    const float v2 = ic2 + gv1;
    ic2 = v2 + gv1;
    return hp;
}

// Returns the level; pos = 1-based in-block position of the first maximum (1 when n <= 0).
inline float peakDetect(const float* l, const float* r, int n, int& pos) noexcept
{
    float peak = 0.0f;
    pos = 1;
    for (int i = 0; i < n; ++i)
    {
        float a = l[i], b = r[i];
        if (a <= 0.0f)
            a = -a;
        if (b <= 0.0f)
            b = -b;
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    return peak;
}

inline float hpfPeakDetect(const float* l, const float* r, int n, const ScHpfCoefs& c, ScHpfState& st, int& pos,
                           float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    float peak = 0.0f, mL = 0.0f, mR = 0.0f;
    pos = 1;
    float ic1L = st.ic1[0], ic2L = st.ic2[0], ic1R = st.ic1[1], ic2R = st.ic2[1];
    for (int i = 0; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        if (al > mL)
            mL = al;
        if (ar > mR)
            mR = ar;
        const float hl = stepScHpf(lv, c, ic1L, ic2L);
        const float hr = stepScHpf(rv, c, ic1R, ic2R);
        float a = absf(hl), b = absf(hr);
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    st.ic1[0] = ic1L;
    st.ic2[0] = ic2L;
    st.ic1[1] = ic1R;
    st.ic2[1] = ic2R;
    inL = mL;
    inR = mR;
    return peak;
}

inline bool rmsSquareMeter(const float* l, const float* r, float* sq, int n, float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    float mL = 0.0f, mR = 0.0f, maxSq = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        if (al > mL)
            mL = al;
        if (ar > mR)
            mR = ar;
        const float a = lv * lv, b = rv * rv;
        const float sqv = a > b ? a : b;
        sq[i] = sqv;
        if (sqv > maxSq)
            maxSq = sqv;
    }
    inL = mL;
    inR = mR;
    return maxSq == 0.0f;
}

inline bool hpfRmsSquareMeter(const float* l, const float* r, float* sq, int n, const ScHpfCoefs& c, ScHpfState& st,
                              float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    float mL = 0.0f, mR = 0.0f, maxSq = 0.0f;
    float ic1L = st.ic1[0], ic2L = st.ic2[0], ic1R = st.ic1[1], ic2R = st.ic2[1];
    for (int i = 0; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        if (al > mL)
            mL = al;
        if (ar > mR)
            mR = ar;
        const float hl = stepScHpf(lv, c, ic1L, ic2L);
        const float hr = stepScHpf(rv, c, ic1R, ic2R);
        const float a = hl * hl, b = hr * hr;
        const float sqv = a > b ? a : b;
        sq[i] = sqv;
        if (sqv > maxSq)
            maxSq = sqv;
    }
    st.ic1[0] = ic1L;
    st.ic2[0] = ic2L;
    st.ic1[1] = ic1R;
    st.ic2[1] = ic2R;
    inL = mL;
    inR = mR;
    return maxSq == 0.0f;
}

inline void applyGain(const float* g, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        outL[i] = g[i] * inL[i];
        outR[i] = inR[i] * g[i];
    }
}

// a[i] = f32(f32(d[i]·c[i]) + f32(x[i]·f[i])), in place on a (a may alias d).
inline void crossfade(float* a, const float* d, const float* x, const float* c, const float* f, int n) noexcept
{
    APP_FX_NOFUSE
    for (int i = 0; i < n; ++i)
    {
        const float p = d[i] * c[i];
        const float q = x[i] * f[i];
        a[i] = p + q;
    }
}
} // namespace scalar

namespace vec
{
using dsp::compressor::vectorEnd;

APP_ALWAYS_INLINE base::simd::F32x2 stepScHpf2(base::simd::F32x2 x, base::simd::F32x2 a1, base::simd::F32x2 g,
                                               base::simd::F32x2 kg, base::simd::F32x2& ic1,
                                               base::simd::F32x2& ic2) noexcept
{
    using base::simd::F32x2;
    const F32x2 hp = a1 * ((x - (kg * ic1)) - ic2);
    const F32x2 ghp = g * hp;
    const F32x2 v1 = ic1 + ghp;
    ic1 = v1 + ghp;
    const F32x2 gv1 = g * v1;
    const F32x2 v2 = ic2 + gv1;
    ic2 = v2 + gv1;
    return hp;
}

inline float peakDetect(const float* l, const float* r, int n, int& pos, float& inL, float& inR) noexcept
{
    // Per lane: the largest value and the index of its first occurrence (strictly greater replaces), then across lanes
    // the largest value with the smallest index — the scalar loop's result for finite input.
    using base::simd::F32x4;
    using base::simd::I32x4;
    const int nv = vectorEnd(n);
    const F32x4 floor = F32x4::splat(kLevelFloor);
    F32x4 best = F32x4::zero(), peakL = best, peakR = best;
    I32x4 idx = I32x4::set(0, 1, 2, 3);
    I32x4 bestIdx = idx;
    const I32x4 four = I32x4::splat(4);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 a = abs(F32x4::load(l + i));
        const F32x4 b = abs(F32x4::load(r + i));
        peakL = max(peakL, a);
        peakR = max(peakR, b);
        const F32x4 m = max(max(a, b), floor);
        // Both magnitudes are nonnegative. Integer comparison avoids four scalar tests on ARMv7.
        const auto gt = greaterThan(bitsOf(m), bitsOf(best));
        best = select(gt, m, best);
        bestIdx = select(gt, idx, bestIdx);
        idx = idx + four;
    }
    inL = horizontalMax(peakL);
    inR = horizontalMax(peakR);
    float bv[4];
    int bi[4];
    best.store(bv);
    bestIdx.store(bi);
    float peak = 0.0f;
    int at = -1;
    if (nv > 0)
        for (int k = 0; k < 4; ++k)
            if (bv[k] > peak || (bv[k] == peak && at >= 0 && bi[k] < at))
            {
                peak = bv[k];
                at = bi[k];
            }
    pos = at >= 0 ? at + 1 : 1;
    for (int i = nv; i < n; ++i) // tail (n % 4 != 0): later samples win only when strictly greater
    {
        float a = absf(l[i]), b = absf(r[i]);
        inL = a > inL ? a : inL;
        inR = b > inR ? b : inR;
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    return peak;
}

inline float peakDetect(const float* l, const float* r, int n, int& pos) noexcept
{
    float inL, inR;
    return peakDetect(l, r, n, pos, inL, inR);
}

inline float hpfPeakDetect(const float* l, const float* r, int n, const ScHpfCoefs& c, ScHpfState& st, int& pos,
                           float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x2;
    using base::simd::F32x4;
    using base::simd::I32x4;
    const int nv = vectorEnd(n);
    const F32x4 floor = F32x4::splat(kLevelFloor);
    F32x4 best = F32x4::zero(), peakL = best, peakR = best;
    I32x4 idx = I32x4::set(0, 1, 2, 3);
    I32x4 bestIdx = idx;
    const I32x4 four = I32x4::splat(4);
    const F32x2 a1 = F32x2::splat(c.a1), g = F32x2::splat(c.g), kg = F32x2::splat(c.kg);
    F32x2 ic1 = F32x2::load(st.ic1), ic2 = F32x2::load(st.ic2);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 vl = F32x4::load(l + i);
        const F32x4 vr = F32x4::load(r + i);
        peakL = max(peakL, abs(vl));
        peakR = max(peakR, abs(vr));
        F32x4 hl4, hr4;
#if APP_SIMD_NEON
        const auto in = vzipq_f32(vl.v, vr.v);
        const auto h0 = stepScHpf2(F32x2{vget_low_f32(in.val[0])}, a1, g, kg, ic1, ic2);
        const auto h1 = stepScHpf2(F32x2{vget_high_f32(in.val[0])}, a1, g, kg, ic1, ic2);
        const auto h2 = stepScHpf2(F32x2{vget_low_f32(in.val[1])}, a1, g, kg, ic1, ic2);
        const auto h3 = stepScHpf2(F32x2{vget_high_f32(in.val[1])}, a1, g, kg, ic1, ic2);
        const auto out = vuzpq_f32(base::simd::join(h0, h1).v, base::simd::join(h2, h3).v);
        hl4 = F32x4{out.val[0]};
        hr4 = F32x4{out.val[1]};
#else
        const auto h0 = stepScHpf2(F32x2::set(l[i], r[i]), a1, g, kg, ic1, ic2);
        const auto h1 = stepScHpf2(F32x2::set(l[i + 1], r[i + 1]), a1, g, kg, ic1, ic2);
        const auto h2 = stepScHpf2(F32x2::set(l[i + 2], r[i + 2]), a1, g, kg, ic1, ic2);
        const auto h3 = stepScHpf2(F32x2::set(l[i + 3], r[i + 3]), a1, g, kg, ic1, ic2);
        hl4 = F32x4::set(h0.lo(), h1.lo(), h2.lo(), h3.lo());
        hr4 = F32x4::set(h0.hi(), h1.hi(), h2.hi(), h3.hi());
#endif
        const F32x4 m = max(max(abs(hl4), abs(hr4)), floor);
        const auto gt = greaterThan(bitsOf(m), bitsOf(best));
        best = select(gt, m, best);
        bestIdx = select(gt, idx, bestIdx);
        idx = idx + four;
    }
    inL = horizontalMax(peakL);
    inR = horizontalMax(peakR);
    float bv[4];
    int bi[4];
    best.store(bv);
    bestIdx.store(bi);
    float peak = 0.0f;
    int at = -1;
    if (nv > 0)
        for (int j = 0; j < 4; ++j)
            if (bv[j] > peak || (bv[j] == peak && at >= 0 && bi[j] < at))
            {
                peak = bv[j];
                at = bi[j];
            }
    pos = at >= 0 ? at + 1 : 1;
    for (int i = nv; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        inL = al > inL ? al : inL;
        inR = ar > inR ? ar : inR;
        const F32x2 h = stepScHpf2(F32x2::set(lv, rv), a1, g, kg, ic1, ic2);
        float a = absf(h.lo()), b = absf(h.hi());
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    ic1.store(st.ic1);
    ic2.store(st.ic2);
    return peak;
}

inline bool rmsSquareMeter(const float* l, const float* r, float* sq, int n, float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
    F32x4 peakL = F32x4::zero(), peakR = peakL, maxSq = peakL;
#if defined(__GNUC__) && ! defined(__clang__)
#pragma GCC unroll 2
#endif
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 vl = F32x4::load(l + i);
        const F32x4 vr = F32x4::load(r + i);
        peakL = max(peakL, abs(vl));
        peakR = max(peakR, abs(vr));
        const F32x4 sqv = max(vl * vl, vr * vr);
        sqv.store(sq + i);
        maxSq = max(maxSq, sqv);
    }
    inL = horizontalMax(peakL);
    inR = horizontalMax(peakR);
    float ms = horizontalMax(maxSq);
    for (int i = nv; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        inL = al > inL ? al : inL;
        inR = ar > inR ? ar : inR;
        const float a = lv * lv, b = rv * rv;
        const float sqv = a > b ? a : b;
        sq[i] = sqv;
        if (sqv > ms)
            ms = sqv;
    }
    return ms == 0.0f;
}

inline bool hpfRmsSquareMeter(const float* l, const float* r, float* sq, int n, const ScHpfCoefs& c, ScHpfState& st,
                              float& inL, float& inR) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x2;
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
    F32x4 peakL = F32x4::zero(), peakR = peakL, maxSq = peakL;
    const F32x2 a1 = F32x2::splat(c.a1), g = F32x2::splat(c.g), kg = F32x2::splat(c.kg);
    F32x2 ic1 = F32x2::load(st.ic1), ic2 = F32x2::load(st.ic2);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 vl = F32x4::load(l + i);
        const F32x4 vr = F32x4::load(r + i);
        peakL = max(peakL, abs(vl));
        peakR = max(peakR, abs(vr));
        F32x4 hl4, hr4;
#if APP_SIMD_NEON
        const auto in = vzipq_f32(vl.v, vr.v);
        const auto h0 = stepScHpf2(F32x2{vget_low_f32(in.val[0])}, a1, g, kg, ic1, ic2);
        const auto h1 = stepScHpf2(F32x2{vget_high_f32(in.val[0])}, a1, g, kg, ic1, ic2);
        const auto h2 = stepScHpf2(F32x2{vget_low_f32(in.val[1])}, a1, g, kg, ic1, ic2);
        const auto h3 = stepScHpf2(F32x2{vget_high_f32(in.val[1])}, a1, g, kg, ic1, ic2);
        const auto out = vuzpq_f32(base::simd::join(h0, h1).v, base::simd::join(h2, h3).v);
        hl4 = F32x4{out.val[0]};
        hr4 = F32x4{out.val[1]};
#else
        const auto h0 = stepScHpf2(F32x2::set(l[i], r[i]), a1, g, kg, ic1, ic2);
        const auto h1 = stepScHpf2(F32x2::set(l[i + 1], r[i + 1]), a1, g, kg, ic1, ic2);
        const auto h2 = stepScHpf2(F32x2::set(l[i + 2], r[i + 2]), a1, g, kg, ic1, ic2);
        const auto h3 = stepScHpf2(F32x2::set(l[i + 3], r[i + 3]), a1, g, kg, ic1, ic2);
        hl4 = F32x4::set(h0.lo(), h1.lo(), h2.lo(), h3.lo());
        hr4 = F32x4::set(h0.hi(), h1.hi(), h2.hi(), h3.hi());
#endif
        const F32x4 sqv = max(hl4 * hl4, hr4 * hr4);
        sqv.store(sq + i);
        maxSq = max(maxSq, sqv);
    }
    inL = horizontalMax(peakL);
    inR = horizontalMax(peakR);
    float ms = horizontalMax(maxSq);
    for (int i = nv; i < n; ++i)
    {
        const float lv = l[i], rv = r[i];
        const float al = absf(lv), ar = absf(rv);
        inL = al > inL ? al : inL;
        inR = ar > inR ? ar : inR;
        const F32x2 h = stepScHpf2(F32x2::set(lv, rv), a1, g, kg, ic1, ic2);
        const float hl = h.lo(), hr = h.hi();
        const float a = hl * hl, b = hr * hr;
        const float sqv = a > b ? a : b;
        sq[i] = sqv;
        if (sqv > ms)
            ms = sqv;
    }
    ic1.store(st.ic1);
    ic2.store(st.ic2);
    return ms == 0.0f;
}

inline void applyGain(const float* g, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 gv = F32x4::load(g + i);
        (gv * F32x4::load(inL + i)).store(outL + i);
        (F32x4::load(inR + i) * gv).store(outR + i);
    }
    for (int i = nv; i < n; ++i)
    {
        outL[i] = g[i] * inL[i];
        outR[i] = inR[i] * g[i];
    }
}

inline void crossfade(float* a, const float* d, const float* x, const float* c, const float* f, int n) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
#if defined(__GNUC__) && ! defined(__clang__)
#pragma GCC unroll 2
#endif
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 p = F32x4::load(d + i) * F32x4::load(c + i);
        const F32x4 q = F32x4::load(x + i) * F32x4::load(f + i);
        (p + q).store(a + i);
    }
    for (int i = nv; i < n; ++i)
    {
        const float p = d[i] * c[i];
        const float q = x[i] * f[i];
        a[i] = p + q;
    }
}
} // namespace vec
} // namespace dsp::compressor
