#include "dsp/MeterAnalysis.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <random>

namespace
{
using Analysis = dsp::MeterAnalysis;
using Window = std::array<float, Analysis::kSize>;
Window sine(double hz, double rate, double amplitude = 0.5, double phase = 0.0)
{
    Window x {};
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / rate + phase));
    return x;
}
} // namespace

TEST_CASE("Tuner tracks detuned notes across the piano at both sample rates", "[meter-analysis][dsp]")
{
    for (const double rate : {44100.0, 48000.0})
    {
        auto meter = std::make_unique<Analysis>(rate);
        for (int note = 21; note <= 108; ++note)
        {
            const double hz = 440 * std::exp2((note - 69 + (note % 2 == 0 ? -0.237 : 0.043)) / 12);
            CAPTURE(rate, hz);
            const auto x = sine(hz, rate, 0.025, note);
            const auto reading = meter->measure(x, x);
            REQUIRE(reading.pitchHz > 0);
            CHECK(std::abs(1200 * std::log2(static_cast<double>(reading.pitchHz) / hz)) < 0.1);
            CHECK(reading.peakDb == Catch::Approx(-32.0412).margin(0.01));
        }
    }
}

TEST_CASE("Meter band limits include exact edge tones at different phases", "[meter-analysis][dsp]")
{
    for (const double rate : {44100.0, 48000.0})
    {
        auto meter = std::make_unique<Analysis>(rate);
        for (const double hz : {20.0, 25.0, 4200.0, 20000.0})
            for (int i = 0; i < 8; ++i)
            {
                CAPTURE(rate, hz, i);
                const auto x = sine(hz, rate, 0.5, i * std::numbers::pi / 8);
                const auto r = meter->measure(x, x);
                CHECK(r.peakHz == Catch::Approx(hz).margin(0.003));
                if (hz >= 25 && hz <= 4200)
                    CHECK(r.pitchHz == Catch::Approx(hz).margin(0.003));
                else
                    CHECK(r.pitchHz == 0);
            }
    }
}

TEST_CASE("Tuner follows a weak or missing fundamental but rejects silence, DC, noise and unrelated tones",
          "[meter-analysis][dsp]")
{
    constexpr double rate = 44100;
    auto meter = std::make_unique<Analysis>(rate);
    Window x {};
    CHECK(meter->measure(x, x).pitchHz == 0);
    x.fill(0.5f);
    CHECK(meter->measure(x, x).pitchHz == 0);
    x = sine(440, rate, 1e-6);
    CHECK(meter->measure(x, x).pitchHz == 0);
    std::mt19937 rng(10);
    for (auto& v : x)
        v = std::uniform_real_distribution<float>(-0.5f, 0.5f)(rng);
    CHECK(meter->measure(x, x).pitchHz == 0);
    CHECK(meter->measure(sine(417, rate), sine(563, rate)).pitchHz == 0);
    for (const double base : {41.2, 110.4, 311.126, 659.25})
        for (const double gain : {0.0, 0.06})
        {
            CAPTURE(base, gain);
            x = sine(base, rate, gain);
            const auto second = sine(2 * base, rate), third = sine(3 * base, rate, 0.18, 0.4);
            for (std::size_t i = 0; i < x.size(); ++i)
                x[i] += second[i] + third[i] + 0.15f;
            const auto r = meter->measure(x, x);
            CHECK(r.peakHz == Catch::Approx(2 * base).margin(0.01));
            CHECK(r.pitchHz == Catch::Approx(base).epsilon(0.0001));
        }
}

TEST_CASE("Tuner does not follow spurious subharmonics on bright square waves", "[meter-analysis][dsp]")
{
    auto meter = std::make_unique<Analysis>(44100);
    for (const double hz : {1495.0, 1896.79, 1960.35, 1982.0, 2261.31, 2496.33})
    {
        CAPTURE(hz);
        auto x = sine(hz, 44100);
        for (auto& v : x)
            v = std::copysign(0.5f, v);
        CHECK(meter->measure(x, x).pitchHz == Catch::Approx(hz).epsilon(0.0005));
    }
}

TEST_CASE("Spectrum retains opposite channels, measures mean power and keeps narrow peaks high in the treble",
          "[meter-analysis][dsp]")
{
    constexpr double rate = 44100;
    auto meter = std::make_unique<Analysis>(rate);
    const auto a = sine(997.4, rate), b = sine(997.4, rate, -0.5), c = sine(15846.1, rate, 0.25);
    const auto r = meter->measure(a, b);
    CHECK(r.peakDb == Catch::Approx(-6.0206).margin(0.01));
    CHECK(r.pitchHz == Catch::Approx(997.4).margin(0.01));
    CHECK(meter->measure(a, c).peakDb == Catch::Approx(-9.0309).margin(0.01));
    std::array<float, 361> curve {};
    meter->spectrum(curve, 20, 20000);
    const auto column = [](double hz) { return static_cast<std::size_t>(std::lround(120 * std::log10(hz / 20))); };
    CHECK(curve[column(997.4)] == Catch::Approx(-9.03).margin(1));
    CHECK(curve[column(15846.1)] == Catch::Approx(-15.05).margin(1));
    CHECK(curve[column(300)] < -90);
    meter->measure(Window {}, Window {});
    meter->spectrum(curve, 20, 20000);
    CHECK(*std::max_element(curve.begin(), curve.end()) <= -119.9f);
}

TEST_CASE("Tuner measures phase at the centre of each window on either channel", "[meter-analysis][dsp]")
{
    constexpr double rate = 44100;
    auto meter = std::make_unique<Analysis>(rate);
    for (const double hz : {110.75, 440.0, 442.5, 2001.9})
        for (const bool right : {false, true})
        {
            CAPTURE(hz, right);
            const double phase = 0.734;
            const auto tone = sine(hz, rate, 0.4, phase);
            const auto r = right ? meter->measure(Window {}, tone) : meter->measure(tone, Window {});
            REQUIRE(r.right == right);
            const double expected = phase / (2 * std::numbers::pi) - 0.25 + hz * Analysis::kSize / (2 * rate);
            CHECK(std::abs(std::remainder(static_cast<double>(r.phase) - expected, 1.0)) < 1e-5);
        }
}

TEST_CASE("Analysis discards non-finite bins and stale spectrum data before the next tone", "[meter-analysis][dsp]")
{
    auto meter = std::make_unique<Analysis>(44100);
    std::array<float, 361> db {};
    const auto tone = sine(440.125, 44100);
    for (const float invalid : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
    {
        REQUIRE(meter->measure(tone, tone).pitchHz > 0);
        auto corrupt = tone;
        corrupt[4096] = invalid;
        const auto r = meter->measure(corrupt, tone);
        CHECK(r.pitchHz == 0);
        CHECK(r.peakHz == 0);
        meter->spectrum(db, 20, 20000);
        CHECK(std::all_of(db.begin(), db.end(), [](float level) { return level == -120; }));
    }
    CHECK(meter->measure(tone, tone).pitchHz == Catch::Approx(440.125).margin(0.001));
}
