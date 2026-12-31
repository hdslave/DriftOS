// CHANNEL EQ (fx/effects/ChannelEq.*; ported from tristantinus's SP-16 APP): flat is bit-exact, each band's
// gain where it acts and nowhere else, the LO CUT slope, OUTPUT GAIN, stability with a random knob every block (the
// original's test), and exact zero out for zero in. The kit's vector kernels (the two-lane filter, two filters in one
// register, the gain ramp) and both EQs built on them give the bits of their scalar references.
#include "unit/fx/FxTestUtil.h"

#include "base/os/Fpu.h"
#include "dsp/kernels/strip_kernels.h"
#include "fx/effects/ChannelEq.h"
#include "fx/effects/ParamEq.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <type_traits>
#include <vector>

using fx::ChannelEq;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kFs = 48000.0;

float gainV(double dB) // ±15 dB in 0.1 dB steps as the catalogue's step fraction
{
    return static_cast<float>((dB * 10.0 + 150.0) / 300.0);
}

// Gain in dB of a sine at `hz` through the EQ (RMS of the last 0.2 s of 0.6 s, L channel).
float gainAt(fx::EffectBase& eq, double hz)
{
    eq.reset();
    const auto ctx = fxtest::context(kFs);
    const int blocks = static_cast<int>(0.6 * kFs / N), from = static_cast<int>(0.4 * kFs / N);
    double in2 = 0, out2 = 0;
    for (int b = 0; b < blocks; ++b)
    {
        float l[N], r[N];
        for (int i = 0; i < N; ++i)
            l[i] = r[i] = 0.25f * static_cast<float>(std::sin(6.283185307179586 * hz * (b * N + i) / kFs));
        const std::vector<float> x(l, l + N);
        eq.process(l, r, ctx);
        if (b >= from)
            for (int i = 0; i < N; ++i)
            {
                const auto xi = static_cast<double>(x[static_cast<std::size_t>(i)]), yi = static_cast<double>(l[i]);
                in2 += xi * xi;
                out2 += yi * yi;
            }
    }
    return static_cast<float>(10.0 * std::log10(out2 / in2));
}

ChannelEq make()
{
    ChannelEq eq;
    eq.prepare(kFs, N);
    eq.reset();
    return eq;
}
} // namespace

TEST_CASE("fx.channeleq: flat (every gain 0 dB, LO CUT OFF) is bit-exact pass-through", "[fx][channeleq]")
{
    auto eq = make();
    const auto ctx = fxtest::context(kFs);
    std::uint32_t s = 12345u;
    for (int b = 0; b < 50; ++b)
    {
        float l[N], r[N], x[N], y[N];
        for (int i = 0; i < N; ++i)
        {
            s = s * 1664525u + 1013904223u;
            x[i] = l[i] = static_cast<float>(s >> 8) / 8388608.0f - 1.0f;
            y[i] = r[i] = -x[i];
        }
        eq.process(l, r, ctx);
        REQUIRE(std::equal(l, l + N, x));
        REQUIRE(std::equal(r, r + N, y));
    }
}

TEST_CASE("fx.channeleq: LOW, MID and HIGH act where they should; LO CUT and OUTPUT", "[fx][channeleq]")
{
    auto eq = make();
    eq.setParam(1, gainV(12.0)); // LOW +12 dB (shelf at 100 Hz)
    CHECK(std::fabs(gainAt(eq, 30.0) - 12.0f) < 1.0f);
    CHECK(std::fabs(gainAt(eq, 3000.0)) < 0.5f);
    eq.setParam(1, gainV(0.0));
    eq.setParam(2, 0.5f);        // MID FREQ 1 kHz
    eq.setParam(3, gainV(10.0)); // MID +10 dB
    CHECK(std::fabs(gainAt(eq, 1000.0) - 10.0f) < 0.5f);
    CHECK(std::fabs(gainAt(eq, 60.0)) < 0.5f);
    eq.setParam(3, gainV(0.0));
    eq.setParam(4, gainV(-10.0)); // HIGH −10 dB (shelf at 8 kHz)
    CHECK(gainAt(eq, 18000.0) < -8.0f);
    CHECK(std::fabs(gainAt(eq, 500.0)) < 0.5f);
    eq.setParam(4, gainV(0.0));
    eq.setParam(0, 1.0f); // LO CUT at 600 Hz, 12 dB/oct
    CHECK(gainAt(eq, 60.0) < -30.0f);
    CHECK(std::fabs(gainAt(eq, 6000.0)) < 0.5f);
    CHECK(ChannelEq::loCutHz(1.0f) == 600.0);
    CHECK(ChannelEq::loCutHz(0.0f) == 0.0);
    eq.setParam(0, 0.0f);
    eq.setParam(5, gainV(6.0)); // OUTPUT +6 dB
    CHECK(std::fabs(gainAt(eq, 1000.0) - 6.0f) < 0.05f);
}

TEST_CASE("fx.channeleq: a random knob every block stays bounded; zero in gives exactly zero out", "[fx][channeleq]")
{
    auto eq = make();
    const auto ctx = fxtest::context(kFs);
    std::uint32_t s = 777u;
    auto rnd = [&s]()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(s >> 8) / 16777216.0f;
    };
    float peak = 0.0f;
    for (int b = 0; b < 4000; ++b)
    {
        eq.setParam(static_cast<int>(rnd() * 10.0f), rnd());
        float l[N], r[N];
        for (int i = 0; i < N; ++i)
            l[i] = r[i] = 0.5f * (2.0f * rnd() - 1.0f);
        eq.process(l, r, ctx);
        for (int i = 0; i < N; ++i)
        {
            REQUIRE(std::isfinite(l[i]));
            peak = std::max(peak, std::fabs(l[i]));
        }
    }
    CHECK(peak <
          200.0f); // stacked bands and OUTPUT can add 45 dB to a 0.5 signal (89); a diverging filter goes far past
    bool exact = false;
    for (int b = 0; b < 2000 && ! exact; ++b)
    {
        float l[N]{}, r[N]{};
        eq.process(l, r, ctx);
        exact = std::all_of(l, l + N, [](float x) { return x == 0.0f; });
    }
    CHECK(exact);
    auto fresh = make();
    fresh.setParam(1, gainV(9.0));
    fresh.setParam(0, 0.4f);
    float l[N]{}, r[N]{};
    fresh.process(l, r, ctx);
    CHECK(std::all_of(l, l + N, [](float x) { return x == 0.0f; }));
}


TEST_CASE("fx.channeleq: SHIFT controls high cut, both shelves and mid Q", "[fx][channeleq]")
{
    auto eq = make();
    CHECK(gainAt(eq, 5000) == 0.0f);
    eq.setParam(6, 0.0f); // 1 kHz low-pass
    CHECK(gainAt(eq, 5000) < -26.0f);
    CHECK(std::abs(gainAt(eq, 100)) < 0.05f);
    eq.setParam(6, 1.0f);
    CHECK(gainAt(eq, 5000) == 0.0f);

    eq.setParam(1, gainV(10));
    eq.setParam(7, 0.0f);
    const float lowShelf25 = gainAt(eq, 100);
    eq.setParam(7, 1.0f);
    CHECK(gainAt(eq, 100) > lowShelf25 + 8);
    eq.setParam(1, gainV(0));

    eq.setParam(4, gainV(10));
    eq.setParam(9, 1.0f);
    const float highShelf16k = gainAt(eq, 4000);
    eq.setParam(9, 0.0f);
    CHECK(gainAt(eq, 4000) > highShelf16k + 8);
    eq.setParam(4, gainV(0));

    eq.setParam(3, gainV(10));
    eq.setParam(8, 0.0f);
    const float wide = gainAt(eq, 3000);
    eq.setParam(8, 1.0f);
    CHECK(gainAt(eq, 3000) < wide - 8);
    CHECK(gainAt(eq, 1000) == Catch::Approx(10.0f).margin(0.1f));
}

TEST_CASE("fx.parameq: flat is exact and all four bands process in the intended ranges", "[fx][parameq]")
{
    fx::ParamEq eq;
    eq.prepare(kFs, N);
    CHECK(gainAt(eq, 2000) == 0.0f);

    constexpr double probe[fx::ParamEq::kBands] = {25, 500, 2000, 16000};
    constexpr double outside[fx::ParamEq::kBands] = {2000, 4000, 250, 1000};
    for (int band = 0; band < fx::ParamEq::kBands; ++band)
    {
        INFO(band + 1);
        const int gainKnob = band * fx::ParamEq::kParamsPerBand + 1;
        eq.setParam(gainKnob, gainV(12));
        CHECK(gainAt(eq, probe[band]) > 11.0f);
        CHECK(std::abs(gainAt(eq, outside[band])) < 0.6f);
        eq.setParam(gainKnob, gainV(0));
    }
    CHECK(gainAt(eq, 2000) == 0.0f);
}

namespace
{
bool sameBits(const float* a, const float* b, int n)
{
    for (int i = 0; i < n; ++i)
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
            return false;
    return true;
}
bool sameState(const dsp::strip::Svf& a, const dsp::strip::Svf& b)
{
    const float x[] = {a.l1, a.l2, a.r1, a.r2}, y[] = {b.l1, b.l2, b.r1, b.r2};
    return sameBits(x, y, 4);
}
// A band, a shelf or a cut anywhere the EQs put one: 20 Hz … 18 kHz, Q 0.1 … 10, ±15 dB.
void designAny(dsp::strip::Svf& f, std::mt19937& rng)
{
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    using dsp::strip::Svf;
    constexpr Svf::Shape kShapes[] = {Svf::Bell, Svf::LowShelf, Svf::HighShelf, Svf::HighPass, Svf::LowPass};
    f.design(kShapes[rng() % std::size(kShapes)], kFs, 20.0 * std::pow(900.0, unit(rng)),
             0.1 * std::pow(100.0, unit(rng)), -15.0 + 30.0 * unit(rng));
}
} // namespace

TEST_CASE("strip kit: the vector filter, the pair and the cascade give the scalar reference's bits",
          "[fx][channeleq][simd]")
{
    using dsp::strip::Svf;
    const base::os::ScopedDenormalsOff ftz; // the audio thread's numerics (scalar code flushes like the vector code)
    std::mt19937 rng(31);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f);
    constexpr int kMost = 5;
    for (int trial = 0; trial < 300; ++trial)
    {
        const int count = 1 + trial % kMost;
        Svf got[kMost], want[kMost];
        Svf* gotList[kMost];
        Svf* wantList[kMost];
        for (int k = 0; k < count; ++k)
        {
            designAny(got[k], rng);
            if (trial % 3 == 1) // already ringing, the two channels apart; some states below the flush level
            {
                got[k].l1 = sample(rng);
                got[k].l2 = sample(rng);
                got[k].r1 = trial % 6 == 1 ? 3e-16f : sample(rng);
                got[k].r2 = sample(rng);
            }
            want[k] = got[k];
            gotList[k] = &got[k];
            wantList[k] = &want[k];
        }
        // Blocks in a row with the states carried: noise, then a level near the state flush, then silence; a
        // redesign between some blocks as the EQs' glides do; lengths 0 … 64 beside the EQs' 16.
        for (int block = 0; block < 60; ++block)
        {
            const int n = block % 5 == 2 ? static_cast<int>(rng() % 65u) : dsp::strip::kSub;
            const float level = block < 20 ? 1.0f : (block < 26 ? 1e-13f : 0.0f);
            if (block % 4 == 3)
            {
                const int k = static_cast<int>(rng() % static_cast<unsigned>(count));
                designAny(got[k], rng);
                want[k].a1 = got[k].a1;
                want[k].a2 = got[k].a2;
                want[k].a3 = got[k].a3;
                want[k].m0 = got[k].m0;
                want[k].m1 = got[k].m1;
                want[k].m2 = got[k].m2;
            }
            float gl[N + 4], gr[N + 4], wl[N + 4], wr[N + 4];
            for (int i = 0; i < N + 4; ++i)
            {
                gl[i] = wl[i] = level * sample(rng);
                gr[i] = wr[i] = trial % 4 == 2 ? 0.0f : level * sample(rng);
            }
            INFO("trial " << trial << " filters " << count << " block " << block << " n " << n);
            if (count == 1)
            {
                got[0].process(gl, gr, n);
                want[0].processScalar(wl, wr, n);
            }
            else if (count == 2 && block % 2 == 0)
            {
                Svf::processPair(got[0], got[1], gl, gr, n);
                want[0].processScalar(wl, wr, n);
                want[1].processScalar(wl, wr, n);
            }
            else
            {
                Svf::cascade(gotList, count, gl, gr, n);
                Svf::cascadeScalar(wantList, count, wl, wr, n);
            }
            REQUIRE(sameBits(gl, wl, N + 4)); // and nothing past n
            REQUIRE(sameBits(gr, wr, N + 4));
            for (int k = 0; k < count; ++k)
                REQUIRE(sameState(got[k], want[k]));
        }
        for (int k = 0; k < count; ++k) // a state is zero or at least the flush level after every call
            if (want[k].stateMax() != 0.0f)
                CHECK(want[k].stateMax() >= dsp::strip::kTiny);
    }
    // An empty block still flushes a state below the level, in the pair as in each filter's own call.
    Svf got[2], want[2];
    for (int k = 0; k < 2; ++k)
    {
        designAny(got[k], rng);
        got[k].l1 = 4e-16f;
        got[k].r2 = -7e-16f;
        got[k].l2 = 0.25f;
        want[k] = got[k];
    }
    float none = 0.0f;
    Svf::processPair(got[0], got[1], &none, &none, 0);
    want[0].processScalar(&none, &none, 0);
    want[1].processScalar(&none, &none, 0);
    for (int k = 0; k < 2; ++k)
    {
        CHECK(sameState(got[k], want[k]));
        CHECK(got[k].l1 == 0.0f);
        CHECK(got[k].l2 == 0.25f);
    }
}

TEST_CASE("strip kit: an unpaired band clears only sub-threshold state after frame 16", "[fx][channeleq][simd]")
{
    using dsp::strip::kSub;
    using dsp::strip::kTiny;
    using dsp::strip::Svf;
    // The identity state transition lets each accumulator be heard directly.
    for (bool first : {true, false})
    {
        Svf filter;
        filter.m0 = 0;
        filter.m1 = first ? 1.0f : 0.0f;
        filter.m2 = first ? 0.0f : 1.0f;
        const float below = std::nextafter(-kTiny, 0.0f);
        filter.l1 = filter.l2 = kTiny;
        filter.r1 = filter.r2 = below;
        Svf* list[] = {&filter};
        float left[N] {}, right[N] {};
        Svf::cascadeBlock(list, 1, left, right);
        for (int i = 0; i < N; ++i)
        {
            CHECK(left[i] == kTiny);
            CHECK(right[i] == (i < kSub ? below : 0.0f));
        }
        CHECK(filter.l1 == kTiny);
        CHECK(filter.l2 == kTiny);
        CHECK(filter.r1 == 0.0f);
        CHECK(filter.r2 == 0.0f);
    }
}

TEST_CASE("strip kit: a cascade over a whole block gives its sub-blocks' bits", "[fx][channeleq][simd]")
{
    using dsp::strip::Svf;
    constexpr int kSub = dsp::strip::kSub;
    const base::os::ScopedDenormalsOff ftz;
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f);
    constexpr int kMost = 5;
    int flushed = 0; // states that a sub-block inside a block flushed: the block must do it at the same frame
    for (int trial = 0; trial < 400; ++trial)
    {
        const int count = trial % (kMost + 1);
        Svf got[kMost], want[kMost];
        Svf* gotList[kMost];
        Svf* wantList[kMost];
        for (int k = 0; k < kMost; ++k)
        {
            designAny(got[k], rng);
            want[k] = got[k];
            gotList[k] = &got[k];
            wantList[k] = &want[k];
        }
        for (int block = 0; block < 40; ++block)
        {
            // Noise, then the tail through the flush level: silence after a last block close above it.
            const float level = block < 6 ? 1.0f : (block % 8 < 2 ? 2e-14f : 0.0f);
            float gl[N], gr[N], wl[N], wr[N];
            for (int i = 0; i < N; ++i)
            {
                gl[i] = wl[i] = level * sample(rng);
                gr[i] = wr[i] = level * sample(rng);
            }
            Svf::cascadeBlock(gotList, count, gl, gr);
            for (int s = 0; s < N; s += kSub)
            {
                Svf::cascadeScalar(wantList, count, wl + s, wr + s, kSub);
                for (int k = 0; k < count && s + kSub < N; ++k)
                    flushed += want[k].l1 == 0.0f && want[k].stateMax() != 0.0f;
            }
            INFO("trial " << trial << " filters " << count << " block " << block);
            REQUIRE(sameBits(gl, wl, N));
            REQUIRE(sameBits(gr, wr, N));
            for (int k = 0; k < count; ++k)
                REQUIRE(sameState(got[k], want[k]));
        }
    }
    CHECK(flushed > 100);
}

TEST_CASE("strip kit: the vector gain ramp gives the scalar reference's bits", "[fx][channeleq][simd]")
{
    std::mt19937 rng(32);
    std::uniform_real_distribution<float> sample(-1.5f, 1.5f), gain(0.0f, 4.0f);
    for (int trial = 0; trial < 900; ++trial)
    {
        const int n = trial <= 2 * N + 2 ? trial : 1 + static_cast<int>(rng() % 200u);
        dsp::strip::GainRamp got, want;
        const float from = trial % 5 == 0 ? 1.0f : gain(rng);
        got.cur = want.cur = from;
        got.target = want.target = trial % 3 == 0 ? from : (trial % 7 == 0 ? from + 5e-7f : gain(rng));
        std::vector<float> gl(204), gr(gl.size()), wl, wr;
        for (std::size_t i = 0; i < gl.size(); ++i)
        {
            gl[i] = sample(rng);
            gr[i] = trial % 4 == 0 ? -0.0f : sample(rng);
        }
        wl = gl;
        wr = gr;
        if (n > 0 || got.cur == got.target) // the reference divides by n when it ramps
        {
            got.apply(gl.data(), gr.data(), n);
            want.applyScalar(wl.data(), wr.data(), n);
        }
        INFO("trial " << trial << " n " << n);
        REQUIRE(sameBits(gl.data(), wl.data(), static_cast<int>(gl.size())));
        REQUIRE(sameBits(gr.data(), wr.data(), static_cast<int>(gr.size())));
        REQUIRE(std::bit_cast<std::uint32_t>(got.cur) == std::bit_cast<std::uint32_t>(want.cur));
    }
}

TEST_CASE("fx.channeleq, fx.parameq: process gives the scalar reference's bits with a knob moving every block",
          "[fx][channeleq][parameq][simd]")
{
    const base::os::ScopedDenormalsOff ftz;
    const auto ctx = fxtest::context(kFs);
    std::uint32_t s = 4242u;
    auto rnd = [&s]()
    {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(s >> 8) / 16777216.0f;
    };
    // The same knobs and the same signal into two instances; noise, then silence long enough for the idle path,
    // then noise again (the filters start from the cleared state in both).
    const auto run = [&](auto& vector, auto& scalar, int params)
    {
        for (int b = 0; b < 6000; ++b)
        {
            if (b % 3 != 2 && b / 40 % 2 == 0) // then 40 blocks at rest: the filters stand still
            {
                const int index = static_cast<int>(rnd() * static_cast<float>(params));
                const float value = b % 11 == 0 ? 0.5f : rnd(); // 0.5 = a gain of exactly 0 dB (the band goes off)
                vector.setParam(index, value);
                scalar.setParam(index, value);
            }
            const bool quiet = b >= 2000 && b < 4200;
            float gl[N], gr[N], wl[N], wr[N];
            for (int i = 0; i < N; ++i)
            {
                gl[i] = wl[i] = quiet ? 0.0f : 0.5f * (2.0f * rnd() - 1.0f);
                gr[i] = wr[i] = quiet ? 0.0f : 0.5f * (2.0f * rnd() - 1.0f);
            }
            vector.process(gl, gr, ctx);
            scalar.processScalar(wl, wr);
            INFO("block " << b);
            REQUIRE(sameBits(gl, wl, N));
            REQUIRE(sameBits(gr, wr, N));
        }
    };
    {
        auto vector = make(), scalar = make();
        run(vector, scalar, 10);
    }
    {
        fx::ParamEq vector, scalar;
        vector.prepare(kFs, N);
        scalar.prepare(kFs, N);
        run(vector, scalar, fx::ParamEq::kBands * fx::ParamEq::kParamsPerBand);
    }
}

TEST_CASE("fx.channeleq, fx.parameq: high shelf fades in from flat and settles at the requested gain",
          "[fx][channeleq][parameq]")
{
    const auto check = [](auto& eq, int knob)
    {
        for (double fs : {44100.0, 48000.0, 96000.0})
            for (float db : {-15.0f, 15.0f})
            {
                CAPTURE(fs, db);
                const auto ctx = fxtest::context(fs);
                eq.prepare(fs, N);
                eq.setParam(knob, gainV(0));
                eq.reset();
                eq.setParam(knob, gainV(static_cast<double>(db)));
                // At Nyquist the shelf reaches its full gain. Even at maximum
                // boost the first sample should take only one small step.
                constexpr float level = 0.125f;
                float l[N], r[N];
                for (int block = 0; block < 10; ++block)
                {
                    for (int i = 0; i < N; ++i)
                    {
                        l[i] = i % 2 == 0 ? level : -level;
                        r[i] = -l[i];
                    }
                    eq.process(l, r, ctx);
                    if (block == 0)
                    {
                        CHECK(std::fabs(l[0] - level) < 0.01f);
                        CHECK(std::fabs(r[0] + level) < 0.01f);
                    }
                }
                const float target = level * dsp::strip::dbToGain(db);
                CHECK(l[0] == Catch::Approx(target).margin(1.0e-5));
                CHECK(r[0] == Catch::Approx(-target).margin(1.0e-5));

                if (db > 0.0f)
                {
                    // A fast reversal must stay within the level of the
                    // original boost, including the first sub-block.
                    eq.setParam(knob, gainV(static_cast<double>(-db)));
                    for (int i = 0; i < N; ++i)
                    {
                        l[i] = i % 2 == 0 ? level : -level;
                        r[i] = -l[i];
                    }
                    eq.process(l, r, ctx);
                    CHECK(std::fabs(l[0] - target) < 0.05f);
                    for (int i = 0; i < N; ++i)
                    {
                        REQUIRE(std::fabs(l[i]) <= target + 1.0e-5f);
                        REQUIRE(std::fabs(r[i]) <= target + 1.0e-5f);
                    }
                    eq.setParam(knob, gainV(static_cast<double>(db)));
                }

                // A reused instance must design exactly the same filter as a
                // fresh one after a sample-rate change, including on reset.
                std::remove_reference_t<decltype(eq)> fresh;
                fresh.prepare(fs, N);
                fresh.setParam(knob, gainV(static_cast<double>(db)));
                fresh.reset();
                eq.reset();
                float a[N]{}, b[N]{};
                std::fill_n(l, N, 0.0f);
                std::fill_n(r, N, 0.0f);
                a[0] = l[0] = level;
                b[3] = r[3] = -level;
                fresh.process(a, b, ctx);
                eq.process(l, r, ctx);
                REQUIRE(sameBits(l, a, N));
                REQUIRE(sameBits(r, b, N));
            }
    };
    ChannelEq channel;
    fx::ParamEq param;
    check(channel, 4);
    check(param, 10);
}

TEST_CASE("fx.channeleq: octave targets preserve the original knob laws through float rounding", "[fx][channeleq]")
{
    const auto matches = [](double baseValue, double ratio) {
        for (int i = 0; i <= 1024; ++i)
        {
            const double v = static_cast<double>(i) / 1024.0;
            const float ref = static_cast<float>(std::log2(baseValue * std::pow(ratio, v)));
            if (dsp::strip::EqDesign::logTarget(baseValue, ratio, v) != ref)
                return false;
        }
        return true;
    };
    CHECK(matches(20.0, 30.0));
    CHECK(matches(100.0, 100.0));
    CHECK(matches(1000.0, 20.0));
    CHECK(matches(25.0, 16.0));
    CHECK(matches(0.1, 100.0));
    CHECK(matches(1000.0, 16.0));
    CHECK(matches(20.0, 1000.0));
}

TEST_CASE("fx.channeleq: fixed mixer tuning follows three moving gains and releases on retune",
          "[fx][channeleq][fixed-bands]")
{
    for (const double rate : {44100.0, 48000.0})
    {
        CAPTURE(rate);
        ChannelEq strip, reference;
        strip.prepareFixedBands(rate, N);
        reference.prepare(rate, N);
        const auto ctx = fxtest::context(rate);
        std::mt19937 generator(451);
        const auto unit = [&] { return static_cast<float>(generator() & 16383u) / 16383.0f; };
        const auto change = [&](int index, float v) {
            strip.setParam(index, v);
            reference.setParam(index, v);
        };
        float peakError = 0;
        for (int b = 0; b < 4096; ++b)
        {
            if (b % 7 == 0 || b % 7 == 1)
                for (const int i : {1, 3, 4})
                    change(i, b % 49 == 0 ? 0.5f : unit());
            if (b == 4000)
            {
                change(2, 0.25f);
                change(7, 0.75f);
                change(8, 0.9f);
                change(9, 0.35f);
            }
            if (b % 113 == 0)
            {
                strip.reset();
                reference.reset();
            }
            float l[N], r[N], x[N], y[N];
            for (int i = 0; i < N; ++i)
            {
                l[i] = x[i] = (unit() - 0.5f) * 0.2f;
                r[i] = y[i] = (unit() - 0.5f) * 0.2f;
            }
            strip.process(l, r, ctx);
            reference.process(x, y, ctx);
            for (int i = 0; i < N; ++i)
            {
                const float error = std::abs(l[i] - x[i]) + std::abs(r[i] - y[i]);
                if (! std::isfinite(error))
                    FAIL("nonfinite output");
                peakError = std::max(peakError, error);
            }
        }
        CHECK(peakError < 0.00001f);
    }
}
