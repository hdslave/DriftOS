// ScopeSpans: how low and how high a trace goes from each sample to the next, against the signal the samples were taken
// of, however it is asked for.
#include "gui/screens/mixer/ScopeSpans.h"
#include "gui/screens/mixer/ScopeView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

using gui::screens::ScopeCurve;
using gui::screens::ScopeSpans;
using gui::screens::ScopeView;

namespace
{
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;
constexpr std::uint32_t kRing = 4096;

struct Rig
{
    std::vector<float> a = std::vector<float>(kRing), b = std::vector<float>(kRing);
    ScopeView view;
    ScopeCurve curve;
    ScopeSpans spans;
    std::function<double(double)> signal; // of the time in samples
    explicit Rig(std::function<double(double)> s) : signal(std::move(s))
    {
        view.capacity = kRing;
        view.rate = kRate;
        view.traces[0].samples = b.data();
        view.traces[1].samples = a.data();
    }
    void play(int samples)
    {
        for (int i = 0; i < samples; ++i, ++view.total)
            a[view.total % kRing] = static_cast<float>(signal(static_cast<double>(view.total)));
    }
    // How far off a step's lowest and highest are, of all from `keep` up to `to`.
    double off(std::int64_t keep, std::int64_t to, float scale)
    {
        spans.reach(curve, view, 1, keep, to, scale);
        double most = 0.0;
        for (auto n = keep; n < to; ++n)
        {
            double low = 9.0, high = -9.0;
            for (int k = 0; k <= 32; ++k)
            {
                const double v = signal(static_cast<double>(n) + k / 32.0);
                low = std::min(low, v);
                high = std::max(high, v);
            }
            const auto i = n - keep;
            most = std::max({most, std::abs(static_cast<double>(spans.low(keep)[i]) - low),
                             std::abs(static_cast<double>(spans.high(keep)[i]) - high)});
        }
        return most;
    }
};
auto sine(double hz, double amp)
{
    return [=](double n) { return amp * std::sin(kPi2 * hz * n / kRate + 0.4); };
}
} // namespace

TEST_CASE("ScopeSpans: a step's height is the signal's, with its peaks between the samples", "[gui][scope]")
{
    for (const double hz : {55.0, 997.0, 5000.0, 9000.0, 14700.0, 16000.0})
        for (const float scale : {40.0f, 115.0f, 300.0f})
        {
            CAPTURE(hz, scale);
            Rig rig(sine(hz, 0.8));
            rig.play(1000);
            // A quarter of a pixel, or what a parabola over a quarter of a step leaves of 16 kHz.
            CHECK(rig.off(ScopeCurve::kBefore, ScopeSpans::known(rig.view), scale) <
                  std::max(0.0025, 0.25 / static_cast<double>(scale)));
        }
}

TEST_CASE("ScopeSpans: pictures one after the other, and over the ring's end, hold what one alone does", "[gui][scope]")
{
    Rig rig([](double n) { return 0.5 * std::sin(0.11 * n) + 0.4 * std::sin(1.9 * n + 1.0); });
    constexpr float scale = 100.0f;
    constexpr std::int64_t shown = 2200;
    rig.play(static_cast<int>(shown) + 40);
    for (int picture = 0; picture < 40; ++picture)
    {
        CAPTURE(picture);
        const auto known = ScopeSpans::known(rig.view);
        // Its left edge is on a rise: now and then a little before the last picture's.
        const auto keep = std::max<std::int64_t>(known - shown - (picture % 5 == 4 ? 700 : 0), ScopeCurve::kBefore);
        REQUIRE(rig.off(keep, known, scale) < 0.003);
        rig.play(picture % 7 == 6 ? 1600 : 300);
    }
    // After a while in which it was not asked for, with the ring gone round.
    rig.play(5000);
    CHECK(rig.off(ScopeSpans::known(rig.view) - shown, ScopeSpans::known(rig.view), scale) < 0.003);
    // Not all of it at once.
    const auto known = ScopeSpans::known(rig.view);
    Rig other(rig.signal);
    other.play(static_cast<int>(rig.view.total));
    CHECK(other.off(known - 900, known - 700, scale) < 0.003);
    CHECK(other.off(known - 850, known - 200, scale) < 0.003);
    CHECK(other.off(known - 210, known, scale) < 0.003);
}

TEST_CASE("ScopeSpans: another take or another size begins again, and jumps do not ring", "[gui][scope]")
{
    Rig rig(sine(9000.0, 0.8));
    rig.play(1500);
    REQUIRE(rig.off(100, 1400, 100.0f) < 0.003);
    // Another signal in the same place.
    rig.signal = sine(700.0, 0.3);
    rig.view.first = 600;
    rig.view.total = 0;
    rig.play(1500);
    CHECK(rig.off(700, 1400, 100.0f) < 0.003);
    // A higher trace is as close in pixels.
    rig.signal = sine(5000.0, 0.8);
    rig.view.first = 1200;
    rig.view.total = 0;
    rig.play(1500);
    CHECK(rig.off(700, 1400, 5.0f) < 0.05);
    CHECK(rig.off(700, 1400, 300.0f) < 0.001);

    // A square: level up to its jump, and nothing beyond its levels.
    Rig square([](double n) { return static_cast<std::int64_t>(n) / 50 % 2 == 0 ? 0.5 : -0.5; });
    square.play(1200);
    const auto known = ScopeSpans::known(square.view);
    square.spans.reach(square.curve, square.view, 1, 20, known, 115.0f);
    for (std::int64_t n = 20; n < known; ++n)
    {
        CAPTURE(n);
        const float here = square.a[static_cast<std::size_t>(n)], next = square.a[static_cast<std::size_t>(n + 1)];
        REQUIRE(square.spans.low(n)[0] == Catch::Approx(std::min(here, next)).margin(1e-4));
        REQUIRE(square.spans.high(n)[0] == Catch::Approx(std::max(here, next)).margin(1e-4));
    }
    // A triangle whose points fall between samples: they are higher than any sample.
    Rig triangle([](double n) {
        const double t = std::fmod(n + 0.4, 40.0) / 20.0;
        return 0.8 * (t < 1.0 ? 2.0 * t - 1.0 : 3.0 - 2.0 * t);
    });
    triangle.play(1000);
    CHECK(triangle.off(40, 900, 115.0f) < 0.01); // it is 0.03 above them
}
