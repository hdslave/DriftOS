// CHANNEL EQ (fx/effects/ChannelEq.*; ported from tristantinus's SP-16 APP): flat is bit-exact, each band's
// gain where it acts and nowhere else, the LO CUT slope, OUTPUT GAIN, stability with a random knob every block (the
// original's test), and exact zero out for zero in.
#include "unit/fx/FxTestUtil.h"

#include "fx/effects/ChannelEq.h"
#include "fx/effects/ParamEq.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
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
