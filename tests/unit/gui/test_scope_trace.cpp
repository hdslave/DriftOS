// ScopeTrace's columns in OSCILLOSCOPE's short windows, against the signals the samples were taken of.
#include "gui/screens/mixer/ScopeTrace.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

using gui::screens::ScopeCurve;
using gui::screens::ScopeTrace;
using gui::screens::ScopeView;

namespace
{
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;
constexpr int kColumns = 750;
using Way = std::function<double(double)>; // of the time in samples

struct Rig
{
    static constexpr std::size_t kRing = 16384;
    std::vector<float> a = std::vector<float>(kRing), b = std::vector<float>(kRing);
    ScopeView view;
    ScopeTrace trace;
    Rig()
    {
        view.capacity = kRing;
        view.rate = kRate;
        view.traces[0].samples = a.data();
        view.traces[1].samples = b.data();
    }
    void play(const Way& first, const Way& second, int samples)
    {
        for (int i = 0; i < samples; ++i, ++view.total)
        {
            a[view.total % kRing] = static_cast<float>(first(static_cast<double>(view.total)));
            b[view.total % kRing] = static_cast<float>(second(static_cast<double>(view.total)));
        }
    }
};
Way sine(double hz, double amp, double turns)
{
    return [=](double n) { return amp * std::sin(kPi2 * (hz * n / kRate + turns)); };
}
} // namespace

TEST_CASE("ScopeTrace: a high tone has its own height and shape and stands on its rise", "[gui][scope]")
{
    for (const double ms : {2.0, 5.0, 20.0, 36.0, 50.0, 100.0})
        for (const double hz : {440.0, 5000.0, 10000.0, 15000.0})
        {
            CAPTURE(ms, hz);
            Rig rig;
            const auto first = sine(hz, 0.8, 0.05), second = sine(hz / 3, 0.5, 0.3);
            const double seconds = ms * 0.001, per = seconds * kRate / kColumns;
            double off = 0.0, wander = 0.0;
            rig.play(first, second, 9000); // over the ring's end
            for (int f = 0; f < 20; ++f)
            {
                rig.play(first, second, 735);
                rig.trace.step(rig.view, {seconds, kColumns, 0});
                REQUIRE(rig.trace.triggered());
                REQUIRE(rig.trace.begin() == 0);
                const double rise = hz * rig.trace.triggerSample() / kRate + 0.05;
                wander = std::max(wander, std::abs(rise - std::round(rise)) * kRate / hz / per);
                const double left = rig.trace.triggerSample() - 0.1 * seconds * kRate;
                for (int c = f; c < kColumns; c += 7)
                    for (int t = 0; t < 2; ++t)
                    {
                        const auto& s = t == 0 ? first : second;
                        double low = 9.0, high = -9.0;
                        for (int q = 0; q <= 48; ++q)
                        {
                            const double at = s(left + (c + q / 48.0) * per);
                            low = std::min(low, at);
                            high = std::max(high, at);
                        }
                        const auto& k = rig.trace.at(t, c);
                        off = std::max({off, std::abs(static_cast<double>(k.from) - s(left + c * per)),
                                        std::abs(static_cast<double>(k.to) - s(left + (c + 1) * per)),
                                        std::abs(static_cast<double>(k.low) - low),
                                        std::abs(static_cast<double>(k.high) - high)});
                    }
            }
            // Of full scale, 100 pixels here: a third of a pixel, or half of one where a column is two samples or more.
            CHECK(off < (ms * 44.1 / kColumns < 2.0 ? 0.003 : 0.0055));
            CHECK(wander < 0.05); // columns
        }
}

TEST_CASE("ScopeTrace: a ripple over zero is no rise of its own", "[gui][scope]")
{
    // A slow wave with a small fast one on it goes through zero many times, on its way up and on its way down.
    const auto slow = sine(110.0, 0.8, 0.0), fast = sine(9000.0, 0.035, 0.0);
    const Way both = [&](double n) { return slow(n) + fast(n); };
    for (int samples = 6000; samples < 6800; samples += 13)
    {
        CAPTURE(samples);
        Rig rig; // a first picture: later ones are held by the one before as well
        rig.play(both, both, samples);
        rig.trace.step(rig.view, {0.02, kColumns, 0});
        REQUIRE(rig.trace.triggered());
        const double turns = 110.0 * rig.trace.triggerSample() / kRate;
        REQUIRE(std::abs(turns - std::round(turns)) < 0.02); // on the way up: down is at a half
    }
}

TEST_CASE("ScopeTrace: a picture does not depend on where in the ring its samples lie", "[gui][scope]")
{
    // Tones that never repeat together: every rise has a picture of its own.
    const Way music = [](double n) {
        return 0.3 * std::sin(0.0137 * n) + 0.25 * std::sin(0.0521 * n + 1.0) + 0.2 * std::sin(0.231 * n + 2.0) +
               0.1 * std::sin(1.13 * n);
    };
    constexpr int from = 5003; // the other's samples go around the ring's end at other times …
    const Way later = [&](double n) { return music(n - from); };
    const Way loud = [](double n) { return std::sin(n * n); };
    for (const double seconds : {0.005, 0.02, 0.1})
    {
        CAPTURE(seconds);
        Rig one, other;
        other.play(loud, loud, from); // … after a take that has nothing to do with it
        other.view.first = other.view.total;
        for (int f = 0; f < 80; ++f)
        {
            CAPTURE(f);
            const int samples = f < 6 ? 150 : 735;
            one.play(music, sine(300.0, 0.5, 0.0), samples);
            other.play(later, sine(170.0, 0.4, 0.0), samples); // another second trace
            one.trace.step(one.view, {seconds, kColumns, 0});
            other.trace.step(other.view, {seconds, kColumns, 0});
            REQUIRE(one.trace.triggered() == other.trace.triggered());
            REQUIRE(other.trace.triggerSample() - from == Catch::Approx(one.trace.triggerSample()).margin(1e-6));
            REQUIRE(one.trace.begin() == other.trace.begin());
            for (int c = one.trace.begin(); c < kColumns; c += 31)
                REQUIRE(other.trace.at(0, c).high == Catch::Approx(one.trace.at(0, c).high).margin(1e-5));
        }
    }
}

TEST_CASE("ScopeTrace: the peak is the furthest any column goes", "[gui][scope]")
{
    for (const double hz : {3.0, 200.0, 7000.0, 13000.0}) // 3 Hz: at the screen's edge, without a turn
        for (const auto& [trace, seconds] : {std::pair {0, 0.01}, {1, 0.01}, {0, 0.1}, {1, 0.1}})
        {
            CAPTURE(hz, trace, seconds);
            Rig rig;
            const auto tone = sine(hz, 0.9, 0.1), silence = sine(hz, 0.0, 0.0);
            const Way loud = [&tone](double n) { return tone(n) * n / 9000.0; }; // ever louder: the last columns' is it
            rig.play(trace == 0 ? loud : silence, trace == 0 ? silence : loud, 9000);
            rig.trace.step(rig.view, {seconds, kColumns, -1});
            float most = 0.0f;
            for (int c = rig.trace.begin(); c < kColumns; ++c)
                most = std::max({most, rig.trace.at(trace, c).high, -rig.trace.at(trace, c).low});
            CHECK(most > 0.0f);
            CHECK(rig.trace.peak() == most);
        }
}

TEST_CASE("ScopeTrace: a few columns for a long window are worked out from what they can hold", "[gui][scope]")
{
    for (const int columns : {1, 2, 40})
    {
        CAPTURE(columns);
        Rig rig;
        rig.view.rate = 70000.0; // up to 13,300 samples a column
        rig.play(sine(700.0, 0.8, 0.0), sine(700.0, 0.8, 90.0), 60000);
        rig.trace.step(rig.view, {0.19, columns, 0});
        CHECK(rig.trace.begin() == 0);
        for (int c = 0; c < columns; ++c)
        {
            CHECK(rig.trace.at(0, c).high == Catch::Approx(0.8f).margin(0.01));
            CHECK(rig.trace.at(0, c).low == Catch::Approx(-0.8f).margin(0.01));
        }
    }
}

TEST_CASE("ScopeTrace: a square is level up to its jumps and a triangle comes to a point", "[gui][scope]")
{
    const Way square = [](double n) { return std::fmod(n, 97.0) < 48.0 ? 0.8 : -0.8; };
    const Way triangle = [](double n) {
        const double t = std::fmod(n + 0.15, 40.0) / 20.0; // its points fall between samples
        return 0.8 * (t < 1.0 ? 2.0 * t - 1.0 : 3.0 - 2.0 * t);
    };
    for (const double ms : {5.0, 10.0, 20.0, 40.0, 100.0})
    {
        CAPTURE(ms);
        Rig rig;
        rig.play(square, triangle, 9000);
        rig.trace.step(rig.view, {ms * 0.001, kColumns, 0});
        const double per = ms * 0.001 * kRate / kColumns;
        const double left = rig.trace.triggerSample() - 0.1 * ms * 0.001 * kRate;
        float highest = 0.0f, tip = 0.0f;
        int between = 0;
        double off = 0.0;
        for (int c = 0; c < kColumns; ++c)
        {
            const auto &s = rig.trace.at(0, c), &t = rig.trace.at(1, c);
            highest = std::max({highest, s.high, -s.low});
            between += std::abs(s.from) < 0.79f ? 1 : 0;
            tip = std::max(tip, t.high);
            off = std::max(off, std::abs(static_cast<double>(t.from) - triangle(left + c * per)));
        }
        CHECK(highest < 0.801f); // no ripple beside a jump
        CHECK(between <= static_cast<int>((ms * 0.001 * kRate / 48.0 + 1) * std::ceil(1.0 / per)));
        CHECK(tip > 0.79f);
        CHECK(off < 0.012);
    }
}

TEST_CASE("ScopeTrace: a short window shows nothing of the take before", "[gui][scope]")
{
    Rig rig;
    const auto loud = sine(8000.0, 1.0, 0.0), quiet = sine(8000.0, 0.05, 0.0);
    rig.play(loud, loud, 9000);
    rig.view.first = rig.view.total;
    for (int f = 0; f < 6; ++f)
    {
        rig.play(quiet, quiet, 100);
        rig.trace.step(rig.view, {0.01, kColumns, -1});
        CHECK(rig.trace.peak() < 0.051f);
        // It begins with the first column the curve has all its samples of this take for.
        const double per = 441.0 / kColumns, left = rig.trace.triggerSample() - 44.1;
        const double whole = static_cast<double>(rig.view.first) + ScopeCurve::kBefore;
        CHECK(left + rig.trace.begin() * per >= whole - 1e-6);
        if (rig.trace.begin() > 0)
            CHECK(left + (rig.trace.begin() - 1) * per < whole);
    }
    CHECK(rig.trace.peak() > 0.0495f);
}

TEST_CASE("ScopeTrace: a sample that is no number puts the trigger nowhere odd", "[gui][scope]")
{
    const float none = std::numeric_limits<float>::quiet_NaN(), endless = std::numeric_limits<float>::infinity();
    for (const float odd : {none, -none, endless, -endless})
        for (int at = 0; at < 210; at += 7) // the newest rise there can be is among these
        {
            CAPTURE(odd, at);
            Rig rig;
            rig.play(sine(441.0, 0.5, 0.0), sine(441.0, 0.5, 0.0), 6000);
            for (int pictures = 0; pictures < 3; ++pictures)
            {
                rig.play(sine(441.0, 0.5, 0.0), sine(441.0, 0.5, 0.0), 735);
                rig.a[(rig.view.total - 400 + static_cast<std::uint64_t>(at)) % Rig::kRing] = odd;
                rig.trace.step(rig.view, {0.005, kColumns, 0});
                REQUIRE(rig.trace.triggerSample() > 0.0);
                REQUIRE(rig.trace.triggerSample() < static_cast<double>(rig.view.total));
            }
        }
}
