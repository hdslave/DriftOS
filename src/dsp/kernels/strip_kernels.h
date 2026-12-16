// The DSP kit of CHANNEL EQ and TRANSIENT (ported from tristantinus's SP-16 APP, its own code): a second-order filter
// in the trapezoidal state-variable form, a parameter glide and a linear gain ramp. No allocation.
//
//   Svf       A. Simper's (Cytomic) "SvfLinearTrapOptimised2": the RBJ cookbook's bell, shelves and 12 dB cuts
//             (bilinear, prewarped at f), stereo with one coefficient set. It stays stable and smooth while its
//             coefficients move every sub-block, where a direct-form biquad blew up in the original's "random knob
//             every block" test. States below kTiny are flushed to zero (denormal guard).
//             processScalar() is the reference. process() runs left and right as the two lanes of one F32x2, and
//             processPair() runs two filters in series as the four lanes of one F32x4, the second one frame behind
//             the first (its input is the first one's output). Each value goes through the reference's operations
//             in the reference's order, so all three give the same bits (tests/unit/fx/test_fx_channeleq.cpp);
//             cascade() runs a chain of filters two at a time
//   Glide     one parameter moving 55 % of the way to its target per sub-block (about 15 ms for a full move at 16
//             frames per sub-block and 44.1 kHz), landing exactly on the target, so "flat" is bit-exact again once a
//             knob stops
//   GainRamp  a linear gain over one block; exact (and skipped at unity) when still. applyScalar() is the reference;
//             apply() lays the reference's running gain out first, then multiplies four frames at a time
#pragma once

#include "base/simd/F32x2.h"
#include "dsp/Vec.h"

#include <algorithm>
#include <cmath>

namespace dsp::strip
{
constexpr int kSub = 16;          // control sub-block: coefficients are recomputed at most every 16 frames
constexpr float kTiny = 1.0e-15f; // state below this is flushed to zero

inline float dbToGain(float db) noexcept
{
    return std::pow(10.0f, db * 0.05f);
}

inline bool silent(const float* l, const float* r, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        if (l[i] != 0.0f || r[i] != 0.0f)
            return false;
    return true;
}

struct Glide
{
    float cur = 0.0f, target = 0.0f;
    float eps = 1.0e-4f; // snap distance, in the parameter's own unit
    void snap(float v) noexcept { cur = target = v; }
    bool moving() const noexcept { return cur != target; }
    bool step() noexcept // one sub-block; true = the value changed
    {
        if (cur == target)
            return false;
        cur += (target - cur) * 0.55f;
        if (std::fabs(target - cur) < eps)
            cur = target;
        return true;
    }
};

struct Svf
{
    float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f, m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;
    float l1 = 0.0f, l2 = 0.0f, r1 = 0.0f, r2 = 0.0f; // ic1eq / ic2eq per channel
    bool on = false;                                  // false = identity, skipped (a flat band, a cut that is OFF)

    enum Shape
    {
        Bell,
        LowShelf,
        HighShelf,
        HighPass,
        LowPass
    };

    void clear() noexcept { l1 = l2 = r1 = r2 = 0.0f; }
    float stateMax() const noexcept
    {
        return std::max(std::max(std::fabs(l1), std::fabs(l2)), std::max(std::fabs(r1), std::fabs(r2)));
    }
    void processScalar(float* left, float* right, int n) noexcept
    {
        float c1 = l1, c2 = l2, d1 = r1, d2 = r2;
        for (int i = 0; i < n; ++i)
        {
            const float x = left[i], v3 = x - c2, v1 = a1 * c1 + a2 * v3, v2 = c2 + a2 * c1 + a3 * v3;
            c1 = 2.0f * v1 - c1;
            c2 = 2.0f * v2 - c2;
            left[i] = m0 * x + m1 * v1 + m2 * v2;
            const float y = right[i], w3 = y - d2, w1 = a1 * d1 + a2 * w3, w2 = d2 + a2 * d1 + a3 * w3;
            d1 = 2.0f * w1 - d1;
            d2 = 2.0f * w2 - d2;
            right[i] = m0 * y + m1 * w1 + m2 * w2;
        }
        l1 = std::fabs(c1) < kTiny ? 0.0f : c1;
        l2 = std::fabs(c2) < kTiny ? 0.0f : c2;
        r1 = std::fabs(d1) < kTiny ? 0.0f : d1;
        r2 = std::fabs(d2) < kTiny ? 0.0f : d2;
    }
    // Left and right in one F32x2.
    void process(float* left, float* right, int n) noexcept
    {
        using base::simd::F32x2;
        const Coefs<F32x2> k {F32x2::splat(a1), F32x2::splat(a2), F32x2::splat(a3), F32x2::splat(m0),
                              F32x2::splat(m1), F32x2::splat(m2), F32x2::splat(2.0f)};
        F32x2 c1 = F32x2::set(l1, r1), c2 = F32x2::set(l2, r2);
        for (int i = 0; i < n; ++i)
        {
            const F32x2 y = step(k, c1, c2, F32x2::set(left[i], right[i]));
            left[i] = y.lo();
            right[i] = y.hi();
        }
        keep(c1, c2);
    }
    // first, then second, over the same n frames: lanes 0 and 1 are first's left and right, lanes 2 and 3 second's,
    // which runs one frame behind (frame t − 1 of second takes frame t − 1 of first's output, made the step before).
    static void processPair(Svf& first, Svf& second, float* left, float* right, int n) noexcept
    {
        using base::simd::F32x2;
        using base::simd::F32x4;
        if (n <= 0) // nothing to filter: the states are still flushed, as each one's own call does
        {
            first.process(left, right, 0);
            second.process(left, right, 0);
            return;
        }
        const auto both = [&](float Svf::* m) noexcept
        {
            return F32x4::set(first.*m, first.*m, second.*m, second.*m);
        };
        const Coefs<F32x4> k {both(&Svf::a1), both(&Svf::a2), both(&Svf::a3), both(&Svf::m0),
                              both(&Svf::m1), both(&Svf::m2), F32x4::splat(2.0f)};
        const Coefs<F32x2> k1 {lowHalf(k.a1), lowHalf(k.a2), lowHalf(k.a3), lowHalf(k.m0),
                               lowHalf(k.m1), lowHalf(k.m2), lowHalf(k.two)};
        const Coefs<F32x2> k2 {highHalf(k.a1), highHalf(k.a2), highHalf(k.a3), highHalf(k.m0),
                               highHalf(k.m1), highHalf(k.m2), highHalf(k.two)};
        F32x2 p1 = F32x2::set(first.l1, first.r1), p2 = F32x2::set(first.l2, first.r2);
        F32x2 q1 = F32x2::set(second.l1, second.r1), q2 = F32x2::set(second.l2, second.r2);
        F32x2 between = step(k1, p1, p2, F32x2::set(left[0], right[0])); // first's frame 0
        F32x4 c1 = join(p1, q1), c2 = join(p2, q2);
        for (int t = 1; t < n; ++t)
        {
            const F32x4 y = step(k, c1, c2, join(F32x2::set(left[t], right[t]), between));
            between = lowHalf(y);
            const F32x2 out = highHalf(y);
            left[t - 1] = out.lo();
            right[t - 1] = out.hi();
        }
        p1 = lowHalf(c1);
        p2 = lowHalf(c2);
        q1 = highHalf(c1);
        q2 = highHalf(c2);
        const F32x2 out = step(k2, q1, q2, between); // second's last frame
        left[n - 1] = out.lo();
        right[n - 1] = out.hi();
        first.keep(p1, p2);
        second.keep(q1, q2);
    }
    // filters[0 … count) in series over n frames, as calling each one's process() in turn does.
    static void cascade(Svf* const* filters, int count, float* left, float* right, int n) noexcept
    {
        int i = 0;
        for (; i + 2 <= count; i += 2)
            processPair(*filters[i], *filters[i + 1], left, right, n);
        if (i < count)
            filters[i]->process(left, right, n);
    }
    static void cascadeScalar(Svf* const* filters, int count, float* left, float* right, int n) noexcept
    {
        for (int i = 0; i < count; ++i)
            filters[i]->processScalar(left, right, n);
    }
    void design(Shape s, double fs, double f, double q, double gainDb) noexcept
    {
        f = std::min(std::max(f, 10.0), 0.45 * fs);
        const double a = std::pow(10.0, gainDb / 40.0), t = std::tan(3.14159265358979323846 * f / fs);
        double g = t, k = 1.0 / q, mm0 = 1.0, mm1 = 0.0, mm2 = 0.0;
        switch (s)
        {
        case Bell:
            k = 1.0 / (q * a);
            mm1 = k * (a * a - 1.0);
            break;
        case LowShelf:
            g = t / std::sqrt(a);
            mm1 = k * (a - 1.0);
            mm2 = a * a - 1.0;
            break;
        case HighShelf:
            g = t * std::sqrt(a);
            mm0 = a * a;
            mm1 = k * (1.0 - a) * a;
            mm2 = 1.0 - a * a;
            break;
        case HighPass:
            mm1 = -k;
            mm2 = -1.0;
            break;
        case LowPass:
            mm0 = 0.0;
            mm2 = 1.0;
            break;
        }
        const double aa1 = 1.0 / (1.0 + g * (g + k)), aa2 = g * aa1, aa3 = g * aa2;
        a1 = static_cast<float>(aa1);
        a2 = static_cast<float>(aa2);
        a3 = static_cast<float>(aa3);
        m0 = static_cast<float>(mm0);
        m1 = static_cast<float>(mm1);
        m2 = static_cast<float>(mm2);
    }
private:
    template <typename V> struct Coefs
    {
        V a1, a2, a3, m0, m1, m2, two;
    };
    // One frame, lane by lane the reference's operations in its order; c1 and c2 are the states.
    template <typename V> static APP_ALWAYS_INLINE V step(const Coefs<V>& k, V& c1, V& c2, V x) noexcept
    {
        const V v3 = x - c2;
        const V v1 = k.a1 * c1 + k.a2 * v3;
        const V v2 = c2 + k.a2 * c1 + k.a3 * v3;
        c1 = k.two * v1 - c1;
        c2 = k.two * v2 - c2;
        return k.m0 * x + k.m1 * v1 + k.m2 * v2;
    }
    void keep(base::simd::F32x2 c1, base::simd::F32x2 c2) noexcept // the states back, flushed as the reference does
    {
        l1 = std::fabs(c1.lo()) < kTiny ? 0.0f : c1.lo();
        l2 = std::fabs(c2.lo()) < kTiny ? 0.0f : c2.lo();
        r1 = std::fabs(c1.hi()) < kTiny ? 0.0f : c1.hi();
        r2 = std::fabs(c2.hi()) < kTiny ? 0.0f : c2.hi();
    }
};

struct GainRamp
{
    float cur = 1.0f, target = 1.0f;
    void snap(float v) noexcept { cur = target = v; }
    void applyScalar(float* left, float* right, int n) noexcept // y = x·g, g ramping to target over this block
    {
        if (cur == target)
        {
            if (cur == 1.0f)
                return;
            for (int i = 0; i < n; ++i)
            {
                left[i] *= cur;
                right[i] *= cur;
            }
            return;
        }
        const float d = (target - cur) / static_cast<float>(n);
        float g = cur;
        for (int i = 0; i < n; ++i)
        {
            g += d;
            left[i] *= g;
            right[i] *= g;
        }
        cur = std::fabs(target - g) < 1.0e-6f ? target : g;
    }
    void apply(float* left, float* right, int n) noexcept
    {
        if (cur == target)
        {
            if (cur == 1.0f)
                return;
            vec::mul(left, cur, n);
            vec::mul(right, cur, n);
            return;
        }
        constexpr int kChunk = 64; // lint-ok: the gains of one pass (a block is 64 frames)
        const float d = (target - cur) / static_cast<float>(n);
        float g = cur;
        alignas(16) float gains[kChunk];
        for (int done = 0; done < n; done += kChunk)
        {
            const int m = n - done < kChunk ? n - done : kChunk;
            for (int i = 0; i < m; ++i)
            {
                g += d;
                gains[i] = g;
            }
            vec::mulv(left + done, gains, m);
            vec::mulv(right + done, gains, m);
        }
        cur = std::fabs(target - g) < 1.0e-6f ? target : g;
    }
};
} // namespace dsp::strip
