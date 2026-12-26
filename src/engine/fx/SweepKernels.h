#pragma once
// The loops of SYNTH SWEEP and of the sweeps' room (XyOwnFx). Each is written plainly in plain::, and again for the
// SP-16's processor in the fewest steps it has: the same operations in the same order, so the same bits.
#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
#define APP_SWEEP_ARMV7 1 // VMLA rounds twice there, as a product and a sum do
#else
#define APP_SWEEP_ARMV7 0
#endif

namespace engine::fxbank::sweep
{
constexpr int kSaws = 7; // SUPERSAW's: the centre, then pairs a third, two thirds and all the way to the sides
constexpr float kPan[kSaws] = {0.0f, -0.35f, 0.35f, -0.7f, 0.7f, -1.0f, 1.0f};
constexpr float kPanned = 1.41f; // equal-ish power: the centre at 0.71 each side
constexpr float kRoomFeedback = 0.78f, kRoomDamp = 0.35f, kRoomWet = 0.12f;
constexpr int kCombs = 4, kAllpasses = 2, kRoomLines = kCombs + kAllpasses; // … each channel's

// The low-pass both channels go through (TPT state-variable), its coefficients and its level a step further each frame.
struct LowPass
{
    float a[4], aStep[4]; // a1, a2, a3, 0
    float ic1[2], ic2[2], gain[2], gainStep[2];
    float least[2] {1e-20f, 1e-20f}; // below it a state is 0: no denormals
};
// One channel of the room: four combs, damped, and two all-passes after them, each played and written in place.
struct Room
{
    float k[8] {0.25f, kRoomDamp, kRoomFeedback, 0.5f, kRoomWet, 0.0f, 0.0f, 0.0f};
    float damped[kCombs] {}; // the combs'
};

namespace plain
{
// A saw's straight part: out = 2·t − 1, and t goes on by hz · ratio · invRate a frame.
inline double saw(double t, const float* hz, float ratio, double invRate, float* out, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        out[i] = static_cast<float>(t + t - 1.0);
        t += static_cast<double>(hz[i] * ratio) * invRate;
    }
    return t;
}

// The seven saws (`stride` frames from one to the next) in stereo, times `norm`: left and right in turn.
inline void mix(const float* saws, int stride, float norm, float* pairs, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        float left = 0.0f, right = 0.0f;
        for (int v = 0; v < kSaws; ++v)
        {
            const float o = saws[v * stride + i];
            left += o * (0.5f - 0.5f * kPan[v]) * kPanned;
            right += o * (0.5f + 0.5f * kPan[v]) * kPanned;
        }
        pairs[2 * i] = left * norm;
        pairs[2 * i + 1] = right * norm;
    }
}

inline void lowPass(LowPass& s, const float* pairs, float* l, float* r, int n) noexcept
{
    float* const out[2] = {l, r};
    for (int i = 0; i < n; ++i)
    {
        for (int j = 0; j < 4; ++j)
            s.a[j] += s.aStep[j];
        for (int c = 0; c < 2; ++c)
        {
            s.gain[c] += s.gainStep[c];
            const float v3 = pairs[2 * i + c] - s.ic2[c];
            const float v1 = s.ic1[c] * s.a[0] + v3 * s.a[1];
            const float v2 = s.ic2[c] + s.ic1[c] * s.a[1] + v3 * s.a[2];
            s.ic1[c] = v1 + v1 - s.ic1[c];
            s.ic2[c] = v2 + v2 - s.ic2[c];
            if (std::fabs(s.ic1[c]) < s.least[c])
                s.ic1[c] = 0.0f;
            if (std::fabs(s.ic2[c]) < s.least[c])
                s.ic2[c] = 0.0f;
            out[c][i] = v2 * s.gain[c];
        }
    }
}

// `in` and its room added to `out`; from[] are the lines' places to read, to[] to write (the same, but on a first lap).
inline void room(Room& s, const float* in, const float* const (&from)[kRoomLines], float* const (&to)[kRoomLines],
                 float* out, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float x = in[i] * 0.25f;
        float y = 0.0f;
        for (int j = 0; j < kCombs; ++j)
        {
            const float o = from[j][i];
            s.damped[j] = o + (s.damped[j] - o) * kRoomDamp;
            to[j][i] = x + s.damped[j] * kRoomFeedback;
            y += o;
        }
        for (int j = kCombs; j < kRoomLines; ++j)
        {
            const float o = from[j][i];
            to[j][i] = y + o * 0.5f;
            y = o - y;
        }
        out[i] += in[i] + y * kRoomWet;
    }
}
} // namespace plain

inline double saw(double t, const float* hz, float ratio, double invRate, float* out, int n) noexcept
{
#if APP_SWEEP_ARMV7
    if (int left = n & ~3; left > 0)
    {
        n -= left;
        asm volatile("1:\n\t"
                     "vld1.32 {d0-d1}, [%[hz]]!\n\t"
                     "vadd.f64 d4, %P[t], %P[t]\n\t"
                     "vmul.f32 q0, q0, %q[ratio]\n\t"
                     "vsub.f64 d4, d4, %P[one]\n\t"
                     "vcvt.f64.f32 d5, s0\n\t"
                     "vcvt.f32.f64 s4, d4\n\t"
                     "vcvt.f64.f32 d6, s1\n\t"
                     "vmla.f64 %P[t], d5, %P[rate]\n\t"
                     "vcvt.f64.f32 d7, s2\n\t"
                     "vadd.f64 d4, %P[t], %P[t]\n\t"
                     "vmla.f64 %P[t], d6, %P[rate]\n\t"
                     "vsub.f64 d4, d4, %P[one]\n\t"
                     "vcvt.f64.f32 d5, s3\n\t"
                     "vcvt.f32.f64 s5, d4\n\t"
                     "vadd.f64 d4, %P[t], %P[t]\n\t"
                     "vmla.f64 %P[t], d7, %P[rate]\n\t"
                     "vsub.f64 d4, d4, %P[one]\n\t"
                     "subs %[n], %[n], #4\n\t"
                     "vcvt.f32.f64 s6, d4\n\t"
                     "vadd.f64 d4, %P[t], %P[t]\n\t"
                     "vmla.f64 %P[t], d5, %P[rate]\n\t"
                     "vsub.f64 d4, d4, %P[one]\n\t"
                     "vcvt.f32.f64 s7, d4\n\t"
                     "vst1.32 {d2-d3}, [%[out]]!\n\t"
                     "bne 1b"
                     : [t] "+&w"(t), [hz] "+&r"(hz), [out] "+&r"(out), [n] "+&r"(left)
                     : [ratio] "w"(vdupq_n_f32(ratio)), [rate] "w"(invRate), [one] "w"(1.0)
                     : "q0", "q1", "q2", "q3", "cc", "memory");
    }
#endif
    return plain::saw(t, hz, ratio, invRate, out, n);
}

// The next three: n > 0 and a multiple of 4.
APP_NOINLINE inline void mix(const float* saws, int stride, float norm, float* pairs, int n) noexcept
{
#if APP_SWEEP_ARMV7
    // The outermost two are on one side alone: their share of the other is 0.
    const float k[8] {0.5f + 0.5f * kPan[2], 0.5f - 0.5f * kPan[2], 0.5f + 0.5f * kPan[4], 0.5f - 0.5f * kPan[4],
                      0.5f, kPanned, norm, 0.0f};
    asm volatile("vld1.32 {d0-d3}, [%[k]]\n\t"
                 "vmov.i32 q15, #0\n"
                 "1:\n\t"
                 "vld1.32 {d16-d17}, [%[o]], %[row]\n\t"
                 "vld1.32 {d18-d19}, [%[o]], %[row]\n\t"
                 "vmul.f32 q8, q8, d2[0]\n\t"
                 "vld1.32 {d20-d21}, [%[o]], %[row]\n\t"
                 "vmul.f32 q2, q9, d0[0]\n\t"
                 "vld1.32 {d22-d23}, [%[o]], %[row]\n\t"
                 "vmul.f32 q8, q8, d2[1]\n\t"
                 "vld1.32 {d24-d25}, [%[o]], %[row]\n\t"
                 "vmul.f32 q9, q9, d0[1]\n\t"
                 "vld1.32 {d26-d27}, [%[o]], %[row]\n\t"
                 "vmul.f32 q2, q2, d2[1]\n\t"
                 "vld1.32 {d28-d29}, [%[o]]\n\t"
                 "vadd.f32 q8, q15, q8\n\t"
                 "sub %[o], %[o], %[back]\n\t"
                 "vmul.f32 q9, q9, d2[1]\n\t"
                 "vadd.f32 q2, q8, q2\n\t"
                 "vadd.f32 q3, q8, q9\n\t"
                 "vmul.f32 q8, q10, d0[1]\n\t"
                 "vmul.f32 q10, q10, d0[0]\n\t"
                 "vmul.f32 q9, q11, d1[0]\n\t"
                 "vmul.f32 q11, q11, d1[1]\n\t"
                 "vmul.f32 q8, q8, d2[1]\n\t"
                 "vmul.f32 q10, q10, d2[1]\n\t"
                 "vmul.f32 q9, q9, d2[1]\n\t"
                 "vmul.f32 q11, q11, d2[1]\n\t"
                 "vadd.f32 q2, q2, q8\n\t"
                 "vadd.f32 q3, q3, q10\n\t"
                 "vmul.f32 q8, q12, d1[1]\n\t"
                 "vmul.f32 q12, q12, d1[0]\n\t"
                 "vadd.f32 q2, q2, q9\n\t"
                 "vadd.f32 q3, q3, q11\n\t"
                 "vmul.f32 q8, q8, d2[1]\n\t"
                 "vmul.f32 q12, q12, d2[1]\n\t"
                 "vmul.f32 q13, q13, d2[1]\n\t"
                 "vmul.f32 q14, q14, d2[1]\n\t"
                 "vadd.f32 q2, q2, q8\n\t"
                 "vadd.f32 q3, q3, q12\n\t"
                 "vadd.f32 q2, q2, q13\n\t"
                 "vadd.f32 q3, q3, q14\n\t"
                 "subs %[n], %[n], #4\n\t"
                 "vmul.f32 q2, q2, d3[0]\n\t"
                 "vmul.f32 q3, q3, d3[0]\n\t"
                 "vst2.32 {d4-d7}, [%[pairs]]!\n\t"
                 "bne 1b"
                 : [o] "+&r"(saws), [pairs] "+&r"(pairs), [n] "+&r"(n)
                 : [k] "r"(k), [row] "r"(stride * 4), [back] "r"((kSaws - 1) * stride * 4 - 16)
                 : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc", "memory");
#else
    using base::simd::F32x4;
    for (int i = 0; i < n; i += 4)
    {
        auto left = F32x4::zero(), right = F32x4::zero();
        for (int v = 0; v < kSaws; ++v)
        {
            const auto o = F32x4::load(saws + v * stride + i);
            left = left + o * (0.5f - 0.5f * kPan[v]) * kPanned;
            right = right + o * (0.5f + 0.5f * kPan[v]) * kPanned;
        }
        base::simd::storePairs(pairs + 2 * i, left * norm, right * norm);
    }
#endif
}

APP_NOINLINE inline void lowPass(LowPass& s, const float* pairs, float* l, float* r, int n) noexcept
{
#if APP_SWEEP_ARMV7
    auto* state = &s;
    asm volatile("vld1.32 {d0-d3}, [%[s]]!\n\t"
                 "vld1.32 {d4-d7}, [%[s]]!\n\t"
                 "vld1.32 {d16}, [%[s]]\n"
                 "1:\n\t"
                 ".rept 4\n\t"
                 "vadd.f32 q0, q0, q1\n\t"
                 "vld1.32 {d17}, [%[pairs]]!\n\t"
                 "vsub.f32 d17, d17, d5\n\t"
                 "vadd.f32 d6, d6, d7\n\t"
                 "vmul.f32 d18, d4, d0[0]\n\t"
                 "vorr d19, d5, d5\n\t"
                 "vmla.f32 d19, d4, d0[1]\n\t"
                 "vmla.f32 d18, d17, d0[1]\n\t"
                 "vmla.f32 d19, d17, d1[0]\n\t"
                 "vadd.f32 d18, d18, d18\n\t"
                 "vadd.f32 d20, d19, d19\n\t"
                 "vmul.f32 d19, d19, d6\n\t"
                 "vsub.f32 d4, d18, d4\n\t"
                 "vsub.f32 d5, d20, d5\n\t"
                 "vst1.32 {d19[0]}, [%[l]]!\n\t"
                 "vacgt.f32 d18, d16, d4\n\t"
                 "vacgt.f32 d20, d16, d5\n\t"
                 "vst1.32 {d19[1]}, [%[r]]!\n\t"
                 "vbic d4, d4, d18\n\t"
                 "vbic d5, d5, d20\n\t"
                 ".endr\n\t"
                 "subs %[n], %[n], #4\n\t"
                 "bne 1b\n\t"
                 "sub %[s], %[s], #64\n\t"
                 "vst1.32 {d0-d3}, [%[s]]!\n\t"
                 "vst1.32 {d4-d7}, [%[s]]"
                 : [s] "+r"(state), [pairs] "+r"(pairs), [l] "+r"(l), [r] "+r"(r), [n] "+r"(n)
                 :
                 : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "cc", "memory");
#else
    using namespace base::simd;
    auto a = F32x4::load(s.a);
    const auto aStep = F32x4::load(s.aStep);
    auto ic1 = F32x2::load(s.ic1), ic2 = F32x2::load(s.ic2), gain = F32x2::load(s.gain);
    const auto gainStep = F32x2::load(s.gainStep), least = F32x2::load(s.least);
    for (int i = 0; i < n; ++i)
    {
        a = a + aStep;
        gain = gain + gainStep;
        const auto v3 = F32x2::load(pairs + 2 * i) - ic2;
        const auto v1 = mulLane<0>(ic1, a) + mulLane<1>(v3, a);
        const auto v2 = ic2 + mulLane<1>(ic1, a) + mulLane<2>(v3, a);
        ic1 = zeroBelow(v1 + v1 - ic1, least);
        ic2 = zeroBelow(v2 + v2 - ic2, least);
        const auto o = v2 * gain;
        l[i] = o.lo();
        r[i] = o.hi();
    }
    a.store(s.a);
    ic1.store(s.ic1);
    ic2.store(s.ic2);
    gain.store(s.gain);
#endif
}

APP_NOINLINE inline void room(Room& s, const float* in, const float* const (&from)[kRoomLines],
                              float* const (&to)[kRoomLines], float* out, int n) noexcept
{
    using base::simd::F32x4;
    int i = 0;
#if APP_SWEEP_ARMV7
    if (std::equal(std::begin(from), std::end(from), std::begin(to)))
    {
        float *c0 = to[0], *c1 = to[1], *c2 = to[2], *c3 = to[3], *p0 = to[4], *p1 = to[5];
        auto* k = &s;
        asm volatile("vld1.32 {d0-d3}, [%[k]]!\n\t"
                     "vld1.32 {d4-d5}, [%[k]]\n\t"
                     "vmov.i32 q3, #0\n"
                     "1:\n\t"
                     "vld1.32 {d16-d17}, [%[c0]]\n\t"
                     "vld1.32 {d18-d19}, [%[c1]]\n\t"
                     "vld1.32 {d20-d21}, [%[c2]]\n\t"
                     "vadd.f32 q13, q3, q8\n\t"
                     "vld1.32 {d22-d23}, [%[c3]]\n\t"
                     "vadd.f32 q13, q13, q9\n\t"
                     "vld1.32 {d30-d31}, [%[in]]!\n\t"
                     "vtrn.32 q8, q9\n\t"
                     "vadd.f32 q13, q13, q10\n\t"
                     "vmul.f32 q14, q15, d0[0]\n\t"
                     "vadd.f32 q13, q13, q11\n\t"
                     "vtrn.32 q10, q11\n\t"
                     "vswp d17, d20\n\t"
                     "vswp d19, d22\n\t"
                     "vsub.f32 q12, q2, q8\n\t"
                     "vmla.f32 q8, q12, d0[1]\n\t"
                     "vsub.f32 q12, q8, q9\n\t"
                     "vmla.f32 q9, q12, d0[1]\n\t"
                     "vsub.f32 q12, q9, q10\n\t"
                     "vmla.f32 q10, q12, d0[1]\n\t"
                     "vsub.f32 q12, q10, q11\n\t"
                     "vmla.f32 q11, q12, d0[1]\n\t"
                     "vorr q2, q11, q11\n\t"
                     "vtrn.32 q8, q9\n\t"
                     "vtrn.32 q10, q11\n\t"
                     "vswp d17, d20\n\t"
                     "vswp d19, d22\n\t"
                     "vmul.f32 q8, q8, d1[0]\n\t"
                     "vmul.f32 q9, q9, d1[0]\n\t"
                     "vmul.f32 q10, q10, d1[0]\n\t"
                     "vmul.f32 q11, q11, d1[0]\n\t"
                     "vadd.f32 q8, q14, q8\n\t"
                     "vadd.f32 q9, q14, q9\n\t"
                     "vadd.f32 q10, q14, q10\n\t"
                     "vadd.f32 q11, q14, q11\n\t"
                     "vst1.32 {d16-d17}, [%[c0]]!\n\t"
                     "vld1.32 {d16-d17}, [%[p0]]\n\t"
                     "vst1.32 {d18-d19}, [%[c1]]!\n\t"
                     "vmul.f32 q9, q8, d1[1]\n\t"
                     "vst1.32 {d20-d21}, [%[c2]]!\n\t"
                     "vld1.32 {d20-d21}, [%[p1]]\n\t"
                     "vadd.f32 q9, q13, q9\n\t"
                     "vsub.f32 q13, q8, q13\n\t"
                     "vst1.32 {d22-d23}, [%[c3]]!\n\t"
                     "vmul.f32 q11, q10, d1[1]\n\t"
                     "vld1.32 {d16-d17}, [%[out]]\n\t"
                     "vst1.32 {d18-d19}, [%[p0]]!\n\t"
                     "vadd.f32 q11, q13, q11\n\t"
                     "vsub.f32 q13, q10, q13\n\t"
                     "subs %[n], %[n], #4\n\t"
                     "vmul.f32 q13, q13, d2[0]\n\t"
                     "vst1.32 {d22-d23}, [%[p1]]!\n\t"
                     "vadd.f32 q13, q15, q13\n\t"
                     "vadd.f32 q8, q8, q13\n\t"
                     "vst1.32 {d16-d17}, [%[out]]!\n\t"
                     "bne 1b\n\t"
                     "vst1.32 {d4-d5}, [%[k]]"
                     : [c0] "+r"(c0), [c1] "+r"(c1), [c2] "+r"(c2), [c3] "+r"(c3), [p0] "+r"(p0), [p1] "+r"(p1),
                       [k] "+r"(k), [in] "+r"(in), [out] "+r"(out), [n] "+r"(n)
                     :
                     : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc", "memory");
        return;
    }
#endif
    auto damped = F32x4::load(s.damped);
    for (; i < n; i += 4)
    {
        const auto dry = F32x4::load(in + i);
        const auto x = dry * 0.25f;
        F32x4 o[] = {F32x4::load(from[0] + i), F32x4::load(from[1] + i), F32x4::load(from[2] + i),
                     F32x4::load(from[3] + i)};
        auto y = F32x4::zero() + o[0] + o[1] + o[2] + o[3];
        // Each comb's damping goes from frame to frame: the four combs side by side, a frame at a time.
        base::simd::transpose4(o[0], o[1], o[2], o[3]);
        for (auto& frame : o)
            frame = damped = frame + (damped - frame) * kRoomDamp;
        base::simd::transpose4(o[0], o[1], o[2], o[3]);
        for (int j = 0; j < kCombs; ++j)
            (x + o[j] * kRoomFeedback).store(to[j] + i);
        for (int j = kCombs; j < kRoomLines; ++j)
        {
            const auto late = F32x4::load(from[j] + i);
            (y + late * 0.5f).store(to[j] + i);
            y = late - y;
        }
        (F32x4::load(out + i) + (dry + y * kRoomWet)).store(out + i);
    }
    damped.store(s.damped);
}
} // namespace engine::fxbank::sweep
