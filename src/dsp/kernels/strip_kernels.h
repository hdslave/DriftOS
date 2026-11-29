// The DSP kit of CHANNEL EQ and TRANSIENT (ported from tristantinus's SP-16 APP, its own code): a second-order filter
// in the trapezoidal state-variable form, a parameter glide and a linear gain ramp. Plain C++, no allocation.
//
//   Svf       A. Simper's (Cytomic) "SvfLinearTrapOptimised2": the RBJ cookbook's bell, shelves and 12 dB cuts
//             (bilinear, prewarped at f), stereo with one coefficient set. It stays stable and smooth while its
//             coefficients move every sub-block, where a direct-form biquad blew up in the original's "random knob
//             every block" test. States below kTiny are flushed to zero (denormal guard).
//   Glide     one parameter moving 55 % of the way to its target per sub-block (about 15 ms for a full move at 16
//             frames per sub-block and 44.1 kHz), landing exactly on the target, so "flat" is bit-exact again once a
//             knob stops
//   GainRamp  a linear gain over one block; exact (and skipped at unity) when still
#pragma once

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
    void process(float* left, float* right, int n) noexcept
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
};

struct GainRamp
{
    float cur = 1.0f, target = 1.0f;
    void snap(float v) noexcept { cur = target = v; }
    void apply(float* left, float* right, int n) noexcept // y = x·g, g ramping to target over this block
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
};
} // namespace dsp::strip
