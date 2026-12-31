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
//             cascade() runs a chain of filters two at a time, cascadeBlock() a chain that stands still for a block
//   Glide     one parameter moving 55 % of the way to its target per sub-block (about 15 ms for a full move at 16
//             frames per sub-block and 44.1 kHz), landing exactly on the target, so "flat" is bit-exact again once a
//             knob stops
//   GainRamp  a linear gain over one block; exact (and skipped at unity) when still. applyScalar() is the reference;
//             apply() lays the reference's running gain out first, then multiplies four frames at a time
#pragma once

#include "base/Limits.h"
#include "base/NearMath.h"
#include "base/simd/F32x2.h"
#include "dsp/Vec.h"
#include "dsp/kernels/dynamics_math.h"
#include "dsp/kernels/filter_fdlibm.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <type_traits>

namespace dsp::strip
{
constexpr int kSub = 16;          // control sub-block: coefficients are recomputed at most every 16 frames
constexpr float kTiny = 1.0e-15f; // state below this is flushed to zero

// The unit's single-precision libm uses these fdlibm operations. Keeping
// the base constant lets the compiler fold the log of ten out of powf.
// Other targets keep their own libm rounding.
inline float powerOfTen(float exponent) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return dsp::fdlibm::powf(10.0f, exponent);
#else
    return std::pow(10.0f, exponent);
#endif
}

inline float dbToGain(float db) noexcept
{
    return powerOfTen(db * 0.05f);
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
    // Bell and Full ramp only the output mix for kSub frames. Glide interpolates all
    // coefficients over the supplied frame count for the fixed-frequency DJ bands.
    struct Mix { float m0 = 1, m1 = 0, m2 = 0; };
    enum class Ramp { None, Bell, Full, Glide };

    // Both layouts feed the same arithmetic. Interleaved keeps a block in
    // L/R pairs across multiple passes without reassembling each sample.
    struct Planar
    {
        float* left;
        float* right;
        base::simd::F32x2 load(int i) const noexcept { return base::simd::F32x2::set(left[i], right[i]); }
        void store(int i, base::simd::F32x2 x) const noexcept
        {
            left[i] = x.lo();
            right[i] = x.hi();
        }
    };
    struct Interleaved
    {
        float* data;
        base::simd::F32x2 load(int i) const noexcept { return base::simd::F32x2::load(data + 2 * i); }
        void store(int i, base::simd::F32x2 x) const noexcept { x.store(data + 2 * i); }
    };

    // For moving-gain filters, glide the poles and output mix together. The states carry
    // through the move, even when a gain changes sign. Store the exact endpoint each time.
    void glideTo(const Svf& next, float* left, float* right, int n) noexcept
    {
        using base::simd::F32x2;
        auto k = stereoCoefs();
        const auto d = k.deltaTo(next.stereoCoefs(), n);
        F32x2 c1 = F32x2::set(l1, r1), c2 = F32x2::set(l2, r2);
        const Planar block {left, right};
        for (int i = 0; i < n; ++i)
        {
            k.advance(d);
            block.store(i, step<Ramp::None>(k, c1, c2, block.load(i)));
        }
        *this = next;
        keep(c1, c2);
    }

    // Left and right in one F32x2.
    template <Ramp R = Ramp::None>
    void process(float* left, float* right, int n, Mix start = {1, 0, 0}) noexcept
    {
        process<R>(Planar{left, right}, n, start);
    }
    template <Ramp R, class Stereo>
    void process(Stereo block, int n, Mix start) noexcept
    {
        using base::simd::F32x2;
        auto k = stereoCoefs();
        Delta<F32x2> delta{};
        if constexpr (R != Ramp::None)
            delta = beginRamp(k, F32x2::splat(start.m0), F32x2::splat(start.m1), F32x2::splat(start.m2));
        F32x2 c1 = F32x2::set(l1, r1), c2 = F32x2::set(l2, r2);
        for (int i = 0; i < n; ++i)
        {
            if constexpr (R != Ramp::None)
                delta.advance<R>(k);
            block.store(i, step<R>(k, c1, c2, block.load(i)));
        }
        keep(c1, c2);
    }
    // first, then second, over the same n frames: lanes 0 and 1 are first's left and right, lanes 2 and 3 second's,
    // which runs one frame behind (frame t − 1 of second takes frame t − 1 of first's output, made the step before).
    template <Ramp R = Ramp::None>
    static void processPair(Svf& first, Svf& second, float* left, float* right, int n,
                            Mix start1 = {1, 0, 0}, Mix start2 = {1, 0, 0}) noexcept
    {
        processPair<R>(first, second, Planar{left, right}, n, start1, start2);
    }
    template <Ramp R> using Edge = std::conditional_t<R == Ramp::Glide, const Svf&, Mix>;
    // Whole: n is a multiple of kSub, and each filter's state is flushed after every kSub frames, as one call for
    // each sub-block does.
    template <Ramp R, bool Whole = false, class Stereo>
    static void processPair(Svf& first, Svf& second, Stereo block, int n, Edge<R> edge1, Edge<R> edge2) noexcept
    {
        using base::simd::F32x2;
        using base::simd::F32x4;
        if (n <= 0) // nothing to filter: the states are still flushed, as each one's own call does
        {
            first.process<Ramp::None>(block, 0, {});
            second.process<Ramp::None>(block, 0, {});
            return;
        }
        const auto both = [&](float Svf::* m) noexcept
        {
            return join(F32x2::splat(first.*m), F32x2::splat(second.*m));
        };
        Coefs<F32x4> k {both(&Svf::a1), both(&Svf::a2), both(&Svf::a3), both(&Svf::m0),
                        both(&Svf::m1), both(&Svf::m2)};
        Delta<F32x4> delta{};
        Coefs<F32x4> glide{};
        if constexpr (R == Ramp::Glide)
        {
            // The supplied filters are the endpoints. Start the lower lanes one frame ahead.
            const auto end = [&](float Svf::* m) { return join(F32x2::splat(edge1.*m), F32x2::splat(edge2.*m)); };
            glide = k.deltaTo({end(&Svf::a1), end(&Svf::a2), end(&Svf::a3),
                               end(&Svf::m0), end(&Svf::m1), end(&Svf::m2)}, n);
            const auto lead = [](F32x4 v, F32x4 d) { return join(lowHalf(v + d), highHalf(v)); };
            k = {lead(k.a1, glide.a1), lead(k.a2, glide.a2), lead(k.a3, glide.a3),
                 lead(k.m0, glide.m0), lead(k.m1, glide.m1), lead(k.m2, glide.m2)};
        }
        else if constexpr (R != Ramp::None)
        {
            const auto starts = [&](float Mix::* m) { return join(F32x2::splat(edge1.*m), F32x2::splat(edge2.*m)); };
            delta = beginRamp(k, starts(&Mix::m0), starts(&Mix::m1), starts(&Mix::m2));
            // The pipelined second filter is one sample behind the first.
            k.m1 = join(lowHalf(k.m1 + delta.m1), highHalf(k.m1));
            if constexpr (R == Ramp::Full)
            {
                k.m0 = join(lowHalf(k.m0 + delta.m0), highHalf(k.m0));
                k.m2 = join(lowHalf(k.m2 + delta.m2), highHalf(k.m2));
            }
        }
        const Coefs<F32x2> k1 {lowHalf(k.a1), lowHalf(k.a2), lowHalf(k.a3), lowHalf(k.m0),
                               lowHalf(k.m1), lowHalf(k.m2)};

        F32x2 p1 = F32x2::set(first.l1, first.r1), p2 = F32x2::set(first.l2, first.r2);
        F32x2 q1 = F32x2::set(second.l1, second.r1), q2 = F32x2::set(second.l2, second.r2);
        F32x2 between = step<R>(k1, p1, p2, block.load(0)); // first's frame 0
        F32x4 c1 = join(p1, q1), c2 = join(p2, q2);
        const auto processFrame = [&](int t) {
            if constexpr (R == Ramp::Glide)
                k.advance(glide);
            else if constexpr (R != Ramp::None)
                delta.advance<R>(k);
            const F32x4 y = step<R>(k, c1, c2, join(block.load(t), between));
            between = lowHalf(y);
            block.store(t - 1, highHalf(y));
        };
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        // Two frames hide part of the ramp latency on the Cortex-A9.
        // Larger unrolls spill live coefficients from the NEON registers.
        if constexpr (R == Ramp::Full)
        {
#pragma GCC unroll 2
            for (int t = 1; t < n; ++t)
                processFrame(t);
        }
        else
#endif
        if constexpr (Whole)
        {
            const F32x2 tiny = F32x2::splat(kTiny), keepAll = F32x2::splat(0.0f);
            const F32x4 firstTiny = join(tiny, keepAll), secondTiny = join(keepAll, tiny);
            for (int t = 1;;)
            {
                for (const int next = (t | (kSub - 1)) + 1; t < next; ++t)
                    processFrame(t);
                if (t >= n)
                    break;
                // The first filter has ended a sub-block. The second ends it with the next frame.
                c1 = zeroBelow(c1, firstTiny);
                c2 = zeroBelow(c2, firstTiny);
                processFrame(t++);
                c1 = zeroBelow(c1, secondTiny);
                c2 = zeroBelow(c2, secondTiny);
            }
        }
        else
        {
            for (int t = 1; t < n; ++t)
                processFrame(t);
        }
        p1 = lowHalf(c1);
        p2 = lowHalf(c2);
        q1 = highHalf(c1);
        q2 = highHalf(c2);
        if constexpr (R == Ramp::Glide)
        {
            k.advance(glide);
            first = edge1;
            second = edge2;
        }
        else if constexpr (R != Ramp::None)
            delta.advance<R>(k);
        const Coefs<F32x2> k2 {highHalf(k.a1), highHalf(k.a2), highHalf(k.a3), highHalf(k.m0),
                               highHalf(k.m1), highHalf(k.m2)};
        const F32x2 out = step<R>(k2, q1, q2, between); // second's last frame
        block.store(n - 1, out);
        first.keep(p1, p2);
        second.keep(q1, q2);
    }
    // The two designs start from the same stereo state. Compute them
    // side by side, keeping only the new history after the crossfade.
    static void transition(const Svf& before, Svf& after, Planar block) noexcept
    {
        using namespace base::simd;
        const auto both = [&](float Svf::* m) {
            return join(F32x2::splat(before.*m), F32x2::splat(after.*m));
        };
        const Coefs<F32x4> k{both(&Svf::a1), both(&Svf::a2), both(&Svf::a3),
                             both(&Svf::m0), both(&Svf::m1), both(&Svf::m2)};
        auto c1 = join(F32x2::set(before.l1, before.r1), F32x2::set(after.l1, after.r1));
        auto c2 = join(F32x2::set(before.l2, before.r2), F32x2::set(after.l2, after.r2));
        const auto increment = F32x2::splat(1.0f / kSub);
        auto mix = increment;
        for (int i = 0; i < kSub; ++i)
        {
            const auto x = block.load(i);
            const auto y = step<Ramp::None>(k, c1, c2, join(x, x));
            const auto old = lowHalf(y), next = highHalf(y);
            block.store(i, i == kSub - 1 ? next : addProduct(old, mix, next - old));
            mix = mix + increment;
        }
        after.keep(highHalf(c1), highHalf(c2));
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
    // cascade() for each sub-block in turn, over filters that no knob moves during the block: the same bits, set up once.
    static void cascadeBlock(Svf* const* filters, int count, float* left, float* right) noexcept
    {
        constexpr int n = base::kBlockFrames;
        static_assert(n % kSub == 0);
        int i = 0;
        for (; i + 2 <= count; i += 2)
            processPair<Ramp::None, true>(*filters[i], *filters[i + 1], Planar{left, right}, n, {}, {});
        if (i < count)
            filters[i]->processBlock({left, right});
    }
    static void cascadeScalar(Svf* const* filters, int count, float* left, float* right, int n) noexcept
    {
        for (int i = 0; i < count; ++i)
            filters[i]->processScalar(left, right, n);
    }
    static double prewarp(double fs, double f) noexcept
    {
        f = std::min(std::max(f, 10.0), 0.45 * fs);
        return std::tan(std::numbers::pi * f / fs);
    }
    void design(Shape s, double fs, double f, double q, double gainDb) noexcept
    {
        designWarped(s, prewarp(fs, f), q, std::pow(10.0, gainDb / 40.0));
    }
    // A moving-gain EQ can reuse the prewarped frequency while gain changes.
    void designWarped(Shape s, double t, double q, double a) noexcept
    {
        designDamped(s, t, q, a, 1.0 / q);
    }
    // Shelves can reuse damping (1/Q) through gain changes. A bell
    // recalculates it below because its damping also depends on gain.
    void designDamped(Shape s, double t, double q, double a, double k) noexcept
    {
        double g = t, mm0 = 1.0, mm1 = 0.0, mm2 = 0.0;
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
    // An odd cascade ends with one stereo filter. Keep its coefficients and states across
    // the block, clearing tiny states on the same frames as separate sub-block calls.
    void processBlock(Planar block) noexcept
    {
        using base::simd::F32x2;
        const auto k = stereoCoefs();
        F32x2 c1 = F32x2::set(l1, r1), c2 = F32x2::set(l2, r2);
        const auto tiny = F32x2::splat(kTiny);
        for (int s = 0; s < base::kBlockFrames; s += kSub)
        {
            if (s != 0)
            {
                c1 = zeroBelow(c1, tiny);
                c2 = zeroBelow(c2, tiny);
            }
            for (int i = s; i < s + kSub; ++i)
                block.store(i, step<Ramp::None>(k, c1, c2, block.load(i)));
        }
        keep(c1, c2);
    }

    template <typename V> struct Coefs
    {
        V a1, a2, a3, m0, m1, m2;
        Coefs deltaTo(const Coefs& end, int frames) const noexcept
        {
            const auto scale = V::splat(1.0f / static_cast<float>(frames));
            return {(end.a1 - a1) * scale, (end.a2 - a2) * scale, (end.a3 - a3) * scale,
                    (end.m0 - m0) * scale, (end.m1 - m1) * scale, (end.m2 - m2) * scale};
        }
        void advance(const Coefs& d) noexcept
        {
            a1 = a1 + d.a1;
            a2 = a2 + d.a2;
            a3 = a3 + d.a3;
            m0 = m0 + d.m0;
            m1 = m1 + d.m1;
            m2 = m2 + d.m2;
        }
    };
    Coefs<base::simd::F32x2> stereoCoefs() const noexcept
    {
        using base::simd::F32x2;
        return {F32x2::splat(a1), F32x2::splat(a2), F32x2::splat(a3),
                F32x2::splat(m0), F32x2::splat(m1), F32x2::splat(m2)};
    }
    template <typename V> struct Delta
    {
        V m0, m1, m2;
        template <Ramp R> APP_ALWAYS_INLINE void advance(Coefs<V>& k) const noexcept
        {
            k.m1 = k.m1 + m1;
            if constexpr (R == Ramp::Full)
            {
                k.m0 = k.m0 + m0;
                k.m2 = k.m2 + m2;
            }
        }
    };
    template <typename V>
    static APP_ALWAYS_INLINE Delta<V> beginRamp(Coefs<V>& k, V m0, V m1, V m2) noexcept
    {
        constexpr float scale = 1.0f / kSub;
        Delta<V> delta{(k.m0 - m0) * scale, (k.m1 - m1) * scale, (k.m2 - m2) * scale};
        k.m0 = m0;
        k.m1 = m1;
        k.m2 = m2;
        return delta;
    }
    // One frame, lane by lane the reference's operations in its order; c1 and c2 are the states.
    template <Ramp R, typename V> static APP_ALWAYS_INLINE V step(const Coefs<V>& k, V& c1, V& c2, V x) noexcept
    {
        const V v3 = x - c2;
        const V v1 = addProduct(k.a1 * c1, k.a2, v3);
        const V v2 = addProduct(addProduct(c2, k.a2, c1), k.a3, v3);
        c1 = (v1 + v1) - c1;
        c2 = (v2 + v2) - c2;
        if constexpr (R == Ramp::Bell)
            return addProduct(x, k.m1, v1);
        return addProduct(addProduct(k.m0 * x, k.m1, v1), k.m2, v2);
    }
    void keep(base::simd::F32x2 c1, base::simd::F32x2 c2) noexcept // the states back, flushed as the reference does
    {
        const auto tiny = base::simd::F32x2::splat(kTiny);
        c1 = zeroBelow(c1, tiny);
        c2 = zeroBelow(c2, tiny);
        l1 = c1.lo();
        r1 = c1.hi();
        l2 = c2.lo();
        r2 = c2.hi();
    }
};

// A band often glides along only one axis. Keep the independent parts of
// the design across sub-blocks. Clear this cache on sample-rate changes.
struct EqDesign
{
    base::Memo<float, double> warp, amplitude;

    // The glide already works in octaves. For exponential knob laws,
    // use the straight line in log space, with the original computation
    // at a float rounding boundary (including cancellation near Q = 1).
    static APP_ALWAYS_INLINE float logTarget(double baseHz, double ratio, double position) noexcept
    {
        const double level = std::log2(baseHz) + std::log2(ratio) * position;
        if (static_cast<float>(level - 2.0e-13) == static_cast<float>(level + 2.0e-13))
            return static_cast<float>(level);
        return static_cast<float>(std::log2(baseHz * std::pow(ratio, position)));
    }

    // A falling shelf can overshoot if the old mix is applied to the new
    // poles. Run both designs from the same state and blend their outputs.
    // Only the new state carries into the next sub-block. Off means dry.
    template <bool Vector>
    static void transition(Svf before, Svf& after, float* l, float* r) noexcept
    {
        if constexpr (Vector)
            if (before.on && after.on)
                return Svf::transition(before, after, {l, r});
        alignas(16) float oldL[kSub], oldR[kSub];
        std::copy_n(l, kSub, oldL);
        std::copy_n(r, kSub, oldR);
        const auto run = [](Svf& f, float* left, float* right) {
            if (! f.on)
                return;
            if constexpr (Vector)
                f.process(left, right, kSub);
            else
                f.processScalar(left, right, kSub);
        };
        run(before, oldL, oldR);
        run(after, l, r);
        for (int i = 0; i < kSub - 1; ++i)
        {
            const float mix = static_cast<float>(i + 1) / kSub;
            l[i] = oldL[i] + mix * (l[i] - oldL[i]);
            r[i] = oldR[i] + mix * (r[i] - oldR[i]);
        }
    }

    // Bound the fast exponential to intermediate glide points. Always use
    // the original double design at the target and cache only those values.
    static double hz(const Glide& logHz) noexcept
    {
        if (logHz.moving() && logHz.cur >= 0.0f && logHz.cur <= 16.0f)
            return dynamics::exp2Normal(static_cast<double>(logHz.cur));
        return std::exp2(static_cast<double>(logHz.cur));
    }

    static double frequencyWarp(double fs, const Glide& logHz) noexcept
    {
        const double f = hz(logHz);
        if (! logHz.moving())
            return Svf::prewarp(fs, f);
        return dynamics::tanDoubleAngle((0.5 * std::numbers::pi) * std::min(std::max(f, 10.0), 0.45 * fs) / fs);
    }

    void apply(Svf& filter, Svf::Shape shape, double fs, const Glide& logHz, double q, const Glide& db) noexcept
    {
        const auto fixedWarp = [fs](float logFreq) { return Svf::prewarp(fs, std::exp2(static_cast<double>(logFreq))); };
        const auto fixedGain = [](float gain) { return std::pow(10.0, static_cast<double>(gain) / 40.0); };
        const double t = logHz.moving() ? frequencyWarp(fs, logHz) : warp.get(logHz.cur, fixedWarp);
        constexpr double scale = std::numbers::log2e * std::numbers::ln10 / 40.0;
        const double a = db.moving() && std::fabs(db.cur) <= 15.0f
                             ? dynamics::exp2Normal(scale * static_cast<double>(db.cur))
                             : amplitude.get(db.cur, fixedGain);
        filter.designWarped(shape, t, q, a);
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
