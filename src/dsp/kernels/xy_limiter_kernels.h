// XY FX's safety limiter (engine/fx/XyFx.h): a zero-latency stereo peak limiter on the wet signal, so a runaway
// effect (a resonant filter sweep, a self-oscillating feedback) cannot blow out the bus. Per block:
//
//   peak     max |x| over both channels (dsp::peakAbs: NEON on the unit)
//   target   peak > ceiling ? ceiling / peak : 1 (instant attack: the gain falls to the need at once)
//   gain     rises back towards 1 with the exponential per-block coefficient (50 ms), landing exactly on 1 once
//            float rounding stalls the rise, so a block under the ceiling at unity gain is bit-transparent
//   out      the wet block × the linear ramp gain0 → gain1, hard-clamped to ±ceiling: the output never exceeds
//            the ceiling, even on the block a peak arrives on (the ramp's first samples pass hot; the clamp holds)
//
// Cost on the SP-16's Cortex-A9 (NEON, 64 frames): one peak scan plus, only while limiting, one ramped
// multiply-clamp pass — about two NEON operations a sample, no delay line, no per-sample gain recurrence, no
// logarithm. Off, or under the ceiling at unity gain, it is one peak scan and an early return. Real-time safe.
//
// scalar:: and vec:: (base::simd: NEON on ARM, SSE2 on x86-64 — never fused, so every path rounds alike) are bit
// for bit equal (tests/unit/engine/test_xyfx.cpp). Hot helpers are inline (the device ABI is softfp: float
// arguments travel in core registers).
#pragma once

#include "base/simd/F32x4.h"

namespace dsp::xy_limiter
{
inline constexpr float kCeilingDb = -0.3f; // the fixed ceiling, in dBFS (the LIMITER effect's own default)
inline constexpr float kCeiling = 0.96605086f; // float(pow(10, −0.3/20)) (a unit test pins the bits)
inline constexpr double kReleaseSeconds = 0.050; // 50 ms back to unity

// The block's gain target for its peak (≤ 1).
inline float targetFor(float peak) noexcept
{
    return peak > kCeiling ? kCeiling / peak : 1.0f;
}

// One block of exponential release from g (attack is instant: the caller takes the target instead). Lands exactly
// on 1 once a step no longer moves the gain, so the idle state is bit-transparent again (as the LIMITER's).
inline float releaseBlock(float g, float rel) noexcept
{
    const float next = 1.0f + (g - 1.0f) * rel;
    return next == g ? 1.0f : next;
}

namespace scalar
{
// l, r: n frames in place; sample i rides g0 + step·i (one multiply, one add — never fused) and is clamped to
// ±ceiling. n ≤ 0 touches nothing.
inline void applyRamp(float* l, float* r, int n, float g0, float step) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float g = g0 + step * static_cast<float>(i);
        const float a = l[i] * g, b = r[i] * g;
        l[i] = a < -kCeiling ? -kCeiling : (a > kCeiling ? kCeiling : a);
        r[i] = b < -kCeiling ? -kCeiling : (b > kCeiling ? kCeiling : b);
    }
}
} // namespace scalar

namespace vec
{
// End of the 4-wide part: the loops run [0, nv) in quads and [nv, n) one by one (as dsp::compressor: one index
// carried from the quad loop into the tail made GCC at -O3 derive an unbounded tail trip count once). n ≤ 0 runs
// neither loop.
constexpr int vectorEnd(int n) noexcept
{
    return n > 0 ? n - n % 4 : 0;
}

// The scalar loop above, four lanes at once: the lane gains are g0 + step·{i, i + 1, i + 2, i + 3} (the indices are
// exact as floats), the same multiply, add, multiply and clamp in the same order — bit for bit the scalar result.
inline void applyRamp(float* l, float* r, int n, float g0, float step) noexcept
{
    using base::simd::F32x4;
    using base::simd::I32x4;
    const int nv = vectorEnd(n);
    const F32x4 g0v = F32x4::splat(g0), stv = F32x4::splat(step);
    const F32x4 lo = F32x4::splat(-kCeiling), hi = F32x4::splat(kCeiling);
    const I32x4 four = I32x4::splat(4);
    I32x4 idx = I32x4::set(0, 1, 2, 3);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 gv = g0v + stv * toFloat(idx);
        clamp(F32x4::load(l + i) * gv, lo, hi).store(l + i);
        clamp(F32x4::load(r + i) * gv, lo, hi).store(r + i);
        idx = idx + four;
    }
    for (int i = nv; i < n; ++i)
    {
        const float g = g0 + step * static_cast<float>(i);
        const float a = l[i] * g, b = r[i] * g;
        l[i] = a < -kCeiling ? -kCeiling : (a > kCeiling ? kCeiling : a);
        r[i] = b < -kCeiling ? -kCeiling : (b > kCeiling ? kCeiling : b);
    }
}
} // namespace vec
} // namespace dsp::xy_limiter
