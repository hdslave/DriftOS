// AUTO WAH (fx/effects/AutoWah.*; ported from tristantinus's SP-16 APP): the filter stays stable at the top of
// its sweep with the lowest RESONANCE (the original's 0.24·fs ceiling alone diverges there: the negative control
// below shows the unclamped coefficient breaks the stability bound), the sweep follows the envelope, the band-pass
// shape, and exact zero out for zero in.
#include "unit/fx/FxTestUtil.h"

#include "fx/effects/AutoWah.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using fx::AutoWah;

namespace
{
constexpr int N = base::kBlockFrames;

struct Noise // xorshift32, uniform in (−a, a)
{
    std::uint32_t s = 0x5EED1600u;
    float next(float a)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return a * (static_cast<float>(s >> 8) * (2.0f / 16777216.0f) - 1.0f);
    }
};

AutoWah make(double fs, float sens, float freq, float range, float res)
{
    AutoWah w;
    w.prepare(fs, N);
    w.setParam(0, sens);
    w.setParam(1, freq);
    w.setParam(2, range);
    w.setParam(3, res);
    w.setParam(5, 1.0f);
    w.reset();
    return w;
}

// Peak |wet| of a sine at `hz` after a settling second.
float sinePeak(AutoWah& w, double fs, double hz, float amp)
{
    const auto ctx = fxtest::context(fs);
    float peak = 0.0f;
    const int blocks = static_cast<int>(2.0 * fs / N);
    for (int b = 0; b < blocks; ++b)
    {
        float l[N], r[N];
        for (int i = 0; i < N; ++i)
            l[i] = r[i] = amp * static_cast<float>(std::sin(6.283185307179586 * hz * (b * N + i) / fs));
        w.process(l, r, ctx);
        if (b > blocks / 2)
            for (int i = 0; i < N; ++i)
                peak = std::max(peak, std::fabs(l[i]));
    }
    return peak;
}
} // namespace

TEST_CASE("fx.autowah: stable at the top of the sweep with RESONANCE 0 at 44.1/48/96 kHz", "[fx][autowah]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("fs " << fs);
        // negative control: the original's coefficient at 0.24·fs breaks g² + 2g/Q < 4 at Q = 0.7
        const double g = 2.0 * std::sin(3.14159265358979 * 0.24), d = 1.0 / 0.7;
        CHECK(g * g + 2.0 * g * d > 4.0);
        auto w = make(fs, 1.0f, 1.0f, 1.0f, 0.0f); // +36 dB, 1 kHz, 5 octaves, Q 0.7
        const auto ctx = fxtest::context(fs);
        Noise n;
        float peak = 0.0f;
        for (int b = 0; b < static_cast<int>(2.0 * fs / N); ++b)
        {
            float l[N], r[N];
            for (int i = 0; i < N; ++i)
                l[i] = r[i] = n.next(1.0f);
            w.process(l, r, ctx);
            for (int i = 0; i < N; ++i)
            {
                REQUIRE(std::isfinite(l[i]));
                peak = std::max(peak, std::fabs(l[i]));
            }
        }
        CHECK(peak < 20.0f);
        const float lg = w.lastCoefficient(), dd = 1.0f / 0.7f;
        CHECK(lg * lg + 2.0f * lg * dd < 4.0f * 0.9f);            // held inside the bound with margin
        CHECK(w.lastCutoffHz() == static_cast<float>(0.24 * fs)); // the sweep did reach the ceiling
    }
}

TEST_CASE("fx.autowah: the sweep follows the envelope; the band passes FREQUENCY, not far from it", "[fx][autowah]")
{
    const double fs = 44100.0;
    auto quiet = make(fs, 0.5f, 0.3f, 0.7f, 0.5f);
    auto loud = make(fs, 0.5f, 0.3f, 0.7f, 0.5f);
    sinePeak(quiet, fs, 440.0, 0.001f);
    sinePeak(loud, fs, 440.0, 0.8f);
    CHECK(loud.lastCutoffHz() > 2.0f * quiet.lastCutoffHz());
    // RANGE 0: a fixed band-pass at FREQUENCY 100·10^0.5 = 316 Hz
    auto at = make(fs, 0.0f, 0.5f, 0.0f, 0.5f), below = make(fs, 0.0f, 0.5f, 0.0f, 0.5f),
         above = make(fs, 0.0f, 0.5f, 0.0f, 0.5f);
    const float pAt = sinePeak(at, fs, 316.0, 0.1f), pBelow = sinePeak(below, fs, 316.0 / 8, 0.1f),
                pAbove = sinePeak(above, fs, 316.0 * 8, 0.1f);
    CHECK(pAt > 4.0f * pBelow);
    CHECK(pAt > 4.0f * pAbove);
}

TEST_CASE("fx.autowah: zero in gives exactly zero out, from fresh and after a sound has died away", "[fx][autowah][contract]")
{
    const double fs = 44100.0;
    auto w = make(fs, 0.5f, 0.3f, 0.7f, 0.5f);
    const auto ctx = fxtest::context(fs);
    auto zeros = [&](int blocks)
    {
        bool exact = true;
        for (int b = 0; b < blocks; ++b)
        {
            float l[N]{}, r[N]{};
            w.process(l, r, ctx);
            exact = exact && std::all_of(l, l + N, [](float x) { return x == 0.0f; }) &&
                    std::all_of(r, r + N, [](float x) { return x == 0.0f; });
        }
        return exact;
    };
    CHECK(zeros(4));
    float l[N], r[N];
    std::fill(l, l + N, 0.5f);
    std::fill(r, r + N, -0.5f);
    w.process(l, r, ctx);
    zeros(2000); // the ring dies away (the anti-denormal floor keeps it from exact zero until the idle point)
    const float before = w.envelope();
    CHECK(zeros(4));
    CHECK(w.envelope() > 0.0f);
    CHECK(w.envelope() < before);

    // A hit on the final frame of just one channel must wake the detector.
    std::fill_n(l, N, 0.0f);
    std::fill_n(r, N, 0.0f);
    r[N - 1] = -0.25f;
    w.process(l, r, ctx);
    CHECK(w.envelope() > before);
    CHECK(r[N - 1] != 0.0f);
}

TEST_CASE("fx.autowah: changing RESONANCE refreshes the cached filter coefficient at constant cutoff", "[fx][autowah]")
{
    const double fs = 44100.0;
    const auto ctx = fxtest::context(fs);
    // Drive the sweep to the ceiling fMax_ at high resonance (gMax_ above 2·sin(0.24·π)), then lower resonance to 0
    // (gMax_ below 2·sin(0.24·π)): the cutoff f stays equal to lastF_, so derive() must invalidate the cached g.
    auto w = make(fs, 1.0f, 1.0f, 1.0f, 1.0f);
    for (int b = 0; b < 40; ++b)
    {
        float l[N], r[N];
        std::fill(l, l + N, 1.0f);
        std::fill(r, r + N, 1.0f);
        w.process(l, r, ctx);
    }
    const float fBefore = w.lastCutoffHz();
    const float gHighRes = w.lastCoefficient();
    REQUIRE(fBefore == static_cast<float>(0.24 * fs));

    w.setParam(3, 0.0f); // RESONANCE 0 -> Q = 0.7, clamps g well below gHighRes
    float l[N], r[N];
    std::fill(l, l + N, 1.0f);
    std::fill(r, r + N, 1.0f);
    w.process(l, r, ctx);
    CHECK(w.lastCutoffHz() == fBefore);
    CHECK(w.lastCoefficient() < gHighRes);
    const float dd = 1.0f / 0.7f;
    CHECK(w.lastCoefficient() * w.lastCoefficient() + 2.0f * w.lastCoefficient() * dd < 4.0f * 0.9f);
}
