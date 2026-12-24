// dsp::RelationFinder: how much later one signal is than another that resembles it, and the angle between them at the
// strongest frequency they share.
#include "dsp/SignalRelation.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace
{
constexpr int kN = dsp::RelationFinder::kSamples;
using Span = dsp::RelationFinder::Span;
using Signal = std::function<double(double)>;

// x(t) for t in samples, at whole and broken places.
dsp::SignalRelation relationOf(const Signal& first, const Signal& second, double rate = 44100.0)
{
    std::vector<float> a(kN), b(kN);
    for (int i = 0; i < kN; ++i)
    {
        a[static_cast<std::size_t>(i)] = static_cast<float>(first(i));
        b[static_cast<std::size_t>(i)] = static_cast<float>(second(i));
    }
    const auto finder = std::make_unique<dsp::RelationFinder>();
    finder->prepare();
    return finder->find(Span(a.data(), kN), Span(b.data(), kN), rate);
}
dsp::SignalOffset offsetOf(const Signal& first, const Signal& second) { return relationOf(first, second).offset; }
Signal tone(double hz, double amp, double degrees = 0.0, double rate = 44100.0)
{
    return [=](double t) { return amp * std::sin(6.283185307179586 * (hz * t / rate - degrees / 360.0)); };
}
// A few tones that are no multiples of each other: it fits itself at one place only.
double chord(double t)
{
    double x = 0.0;
    for (const double hz : {61.0, 147.3, 338.1, 911.7, 1733.9, 3121.3})
        x += 0.12 * std::sin(6.283185307179586 * hz * t / 44100.0 + hz);
    return x;
}
} // namespace

TEST_CASE("signal offset: later and earlier, to a small part of a sample", "[dsp][offset]")
{
    for (const double late : {0.0, 1.0, 44.1, 61.74, 400.25, 860.0, -3.5, -132.3, -700.0})
    {
        CAPTURE(late);
        const auto r = offsetOf(chord, [late](double t) { return 0.3 * chord(t - late); }); // its level does not matter
        REQUIRE(r.valid);
        CHECK_FALSE(r.inverted);
        CHECK(r.samples == Catch::Approx(late).margin(0.1));
        CHECK(r.likeness > 0.98f);
    }
}

TEST_CASE("signal offset: upside down is said, and a tone's is the smallest there is", "[dsp][offset]")
{
    const auto r = offsetOf(chord, [](double t) { return -chord(t - 20.0); });
    REQUIRE(r.valid);
    CHECK(r.inverted);
    CHECK(r.samples == Catch::Approx(20.0).margin(0.1));
    // 220.5 samples a turn: 60 later is also 160.5 earlier, and as good there.
    const auto t = offsetOf(tone(200.0, 0.5), [](double x) { return tone(200.0, 0.5)(x - 60.0); });
    REQUIRE(t.valid);
    CHECK(t.samples == Catch::Approx(60.0).margin(0.2));
}

TEST_CASE("signal offset: nothing to say of silence, of strangers, or of what is too far apart", "[dsp][offset]")
{
    CHECK_FALSE(offsetOf(chord, [](double) { return 0.0; }).valid);
    CHECK_FALSE(offsetOf([](double) { return 0.0; }, [](double) { return 0.0; }).valid);
    std::uint32_t seed = 5u;
    const auto noise = [&seed](double)
    {
        seed = seed * 1664525u + 1013904223u;
        return 0.3 * (static_cast<double>(seed >> 8) / 8388608.0 - 1.0);
    };
    CHECK_FALSE(offsetOf(noise, noise).valid);
    // The same noise (a low one, which the thinning keeps) 10 ms apart, and 68 ms apart.
    std::vector<double> table(kN + 4000);
    double low = 0.0;
    for (auto& v : table)
        v = low += 0.1 * (noise(0.0) - low);
    const auto from = [&table](int late)
    { return [&table, late](double t) { return table[static_cast<std::size_t>(t + 4000 - late - 1)]; }; };
    const auto near = offsetOf(from(0), from(441));
    REQUIRE(near.valid);
    CHECK(near.samples == Catch::Approx(441.0).margin(0.2));
    CHECK_FALSE(offsetOf(from(0), from(3000)).valid);
}

TEST_CASE("signal relation: the angle of two tones, whatever their levels", "[dsp][offset]")
{
    for (const double hz : {31.0, 55.0, 110.0, 997.0, 3500.0})
        for (const double degrees : {0.0, 1.0, 45.0, 90.0, 135.0, 178.0, -30.0, -90.0, -150.0})
        {
            CAPTURE(hz, degrees);
            const auto p = relationOf(tone(hz, 0.5), tone(hz, 0.02, degrees)).phase; // behind by so much
            REQUIRE(p.valid);
            CHECK(p.degrees == Catch::Approx(degrees).margin(0.7));
            CHECK(p.hz == Catch::Approx(hz).margin(0.6));
        }
}

TEST_CASE("signal relation: the angle is of the strongest they share, and of nothing that folds down", "[dsp][offset]")
{
    const auto both = [](double t) { return tone(80.0, 0.3)(t) + tone(700.0, 0.1)(t); };
    const auto other = [](double t) { return tone(80.0, 0.3, 60.0)(t) + tone(700.0, 0.1, -20.0)(t); };
    auto p = relationOf(both, other).phase;
    REQUIRE(p.valid);
    CHECK(p.hz == Catch::Approx(80.0).margin(0.6));
    CHECK(p.degrees == Catch::Approx(60.0).margin(1.0));
    // What only one of them has does not count.
    p = relationOf([&](double t) { return both(t) + tone(300.0, 0.6)(t); }, other).phase;
    REQUIRE(p.valid);
    CHECK(p.hz == Catch::Approx(80.0).margin(0.6));
    // 8 kHz would be 3 kHz after the thinning, the other way round.
    p = relationOf([](double t) { return tone(8000.0, 0.8)(t) + tone(440.0, 0.05)(t); },
                   [](double t) { return tone(8000.0, 0.8, 90.0)(t) + tone(440.0, 0.05, 30.0)(t); })
            .phase;
    REQUIRE(p.valid);
    CHECK(p.hz == Catch::Approx(440.0).margin(0.6));
    CHECK(p.degrees == Catch::Approx(30.0).margin(1.0));
    // Two tones a few hertz apart turn past each other: there is no angle between them.
    CHECK_FALSE(relationOf(tone(200.0, 0.5), tone(203.0, 0.5)).phase.valid);
    CHECK_FALSE(relationOf(tone(200.0, 0.5), [](double) { return 0.0; }).phase.valid);
}

TEST_CASE("signal relation: a tone's offset is its own, the nearest, at any frequency and either rate", "[dsp][offset]")
{
    // A high tone has few points a turn on the coarse grid the search starts from: the nearest turn must still win.
    for (const double rate : {44100.0, 48000.0})
        for (const double hz : {300.0, 900.0, 1234.567, 2000.0, 2750.0, 3333.0, 3900.0})
        {
            int wrong = 0;
            for (int k = -9; k <= 9; ++k)
            {
                const double turn = 0.05 * k, late = turn * rate / hz;
                const auto r = relationOf(tone(hz, 0.5, 0.0, rate), tone(hz, 0.3, 360.0 * turn, rate), rate);
                const bool right = r.offset.valid && std::abs(r.offset.samples - late) < 0.1 && r.phase.valid &&
                                   std::abs(static_cast<double>(r.phase.degrees) - 360.0 * turn) < 0.5;
                wrong += right ? 0 : 1;
            }
            CAPTURE(rate, hz);
            CHECK(wrong == 0);
        }
}

TEST_CASE("signal relation: no angle of what lies above 4 kHz, nor of what folds down from it", "[dsp][offset]")
{
    for (const double rate : {44100.0, 48000.0})
        for (const double hz : {4500.0, 6000.0, 8000.0, 12000.0})
        {
            CAPTURE(rate, hz);
            CHECK_FALSE(relationOf(tone(hz, 0.5, 0.0, rate), tone(hz, 0.5, 30.0, rate), rate).phase.valid);
        }
}

TEST_CASE("signal relation: a DC offset resembles nothing", "[dsp][offset]")
{
    std::uint32_t seed = 9u;
    std::vector<double> a(kN + 1000), b(kN + 1000);
    double la = 0.0, lb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        la += 0.2 * (static_cast<double>(seed >> 8) / 16777216.0 - 0.5 - la);
        seed = seed * 1664525u + 1013904223u;
        lb += 0.2 * (static_cast<double>(seed >> 8) / 16777216.0 - 0.5 - lb);
        a[i] = la;
        b[i] = lb;
    }
    const auto at = [](const std::vector<double>& x, double dc, int late)
    { return [&x, dc, late](double t) { return dc + x[static_cast<std::size_t>(t) + 500 - static_cast<std::size_t>(late)]; }; };
    CHECK_FALSE(offsetOf(at(a, 0.1, 0), at(b, 0.1, 0)).valid); // unrelated, the same DC
    const auto r = offsetOf(at(a, 0.2, 0), at(a, -0.1, 37)); // related, other DCs
    REQUIRE(r.valid);
    CHECK(r.samples == Catch::Approx(37.0).margin(0.1));
}

TEST_CASE("signal relation: a silent input clears both readings without affecting the next window", "[dsp][offset]")
{
    auto finder = std::make_unique<dsp::RelationFinder>();
    finder->prepare();
    std::vector<float> x(kN), zero(kN);
    const auto wave = tone(997.0, 0.5);
    for (int i = 0; i < kN; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(wave(i));
    const Span signal(x.data(), kN), silence(zero.data(), kN);
    const auto before = finder->find(signal, signal, 44100.0);
    REQUIRE(before.offset.valid);
    REQUIRE(before.phase.valid);
    for (bool left : {true, false})
    {
        const auto quiet = finder->find(left ? silence : signal, left ? signal : silence, 44100.0);
        CHECK_FALSE(quiet.offset.valid);
        CHECK_FALSE(quiet.phase.valid);
        const auto after = finder->find(signal, signal, 44100.0);
        REQUIRE(after.offset.valid);
        REQUIRE(after.phase.valid);
        CHECK(after.offset.samples == before.offset.samples);
        CHECK(after.phase.hz == before.phase.hz);
        CHECK(after.phase.degrees == before.phase.degrees);
    }
}

TEST_CASE("signal relation: done in pieces it is the same to the bit, and no piece is left over", "[dsp][offset]")
{
    const auto noise = [](double t) { return 0.4 * std::sin(t * t * 0.37 + 11.0 * std::sin(t)); };
    const std::vector<std::pair<Signal, Signal>> pairs {
        {chord, [](double t) { return 0.3 * chord(t - 61.74); }},
        {chord, [](double t) { return -chord(t + 132.3); }},
        {tone(997.0, 0.5), tone(997.0, 0.2, 73.0)},
        {tone(3900.0, 0.5), tone(3900.0, 0.5, 10.0)}, // the most candidates
        {tone(41.0, 0.5), tone(41.0, 0.5, -90.0)},
        {tone(9000.0, 0.5), tone(9000.0, 0.5, 40.0)}, // over the low-pass
        {noise, chord},                              // nothing alike
        {tone(440.0, 1e-5), tone(440.0, 0.5)},       // too quiet
        {tone(440.0, 0.5), [](double) { return 0.0; }}};
    auto parts = std::make_unique<dsp::RelationFinder>();
    parts->prepare();
    std::vector<float> a(kN), b(kN);
    const Span first(a.data(), kN), second(b.data(), kN);
    int most = 0;
    for (const double rate : {44100.0, 48000.0})
        for (std::size_t k = 0; k < pairs.size(); ++k)
        {
            CAPTURE(rate, k);
            // Another one, left in the middle: nothing of it is in what comes after.
            for (int i = 0; i < kN; ++i)
                a[static_cast<std::size_t>(i)] = b[static_cast<std::size_t>(i)] = static_cast<float>(chord(i));
            parts->begin(first, second, rate);
            for (std::size_t n = 0; n < 1 + 2 * k; ++n)
                parts->work();
            for (int i = 0; i < kN; ++i)
            {
                a[static_cast<std::size_t>(i)] = static_cast<float>(pairs[k].first(i));
                b[static_cast<std::size_t>(i)] = static_cast<float>(pairs[k].second(i));
            }
            auto whole = std::make_unique<dsp::RelationFinder>(); // one that never measured anything
            whole->prepare();
            const auto want = whole->find(first, second, rate);
            CHECK_FALSE(whole->working());
            parts->begin(first, second, rate);
            std::fill(a.begin(), a.end(), 0.7f); // the samples were copied: the ring goes on
            std::fill(b.begin(), b.end(), -0.7f);
            int pieces = 0;
            for (; parts->working() && pieces < 100; ++pieces)
                parts->work();
            most = std::max(most, pieces);
            const auto& got = parts->result();
            CHECK(got.offset.valid == want.offset.valid);
            CHECK(got.offset.inverted == want.offset.inverted);
            CHECK(got.offset.samples == want.offset.samples);
            CHECK(got.offset.likeness == want.offset.likeness);
            CHECK(got.phase.valid == want.phase.valid);
            CHECK(got.phase.degrees == want.phase.degrees);
            CHECK(got.phase.hz == want.phase.hz);
            parts->work(); // nothing left to do
            CHECK_FALSE(parts->working());
        }
    CHECK(most >= 20);
    CHECK(most <= 29);
    parts->begin(first, second, 44100.0);
    CHECK(parts->working());
    parts->drop();
    CHECK_FALSE(parts->working());
}

TEST_CASE("signal relation: whatever was left in the middle, the next is as if there had been none", "[dsp][offset]")
{
    const auto sampled = [](Signal f)
    {
        std::vector<float> x(kN);
        for (int i = 0; i < kN; ++i)
            x[static_cast<std::size_t>(i)] = static_cast<float>(f(i));
        return x;
    };
    const auto high = sampled(tone(3900.0, 0.5)), highLater = sampled(tone(3900.0, 0.5, 10.0));
    const auto mix = sampled(chord), mixLater = sampled([](double t) { return 0.6 * chord(t - 41.5); });
    const auto pair = [](const std::vector<float>& x) { return Span(x.data(), kN); };
    const std::array tones {sampled(tone(1990.0, 0.5)), sampled(tone(997.0, 0.4)), sampled(tone(3301.0, 0.4))};
    auto finder = std::make_unique<dsp::RelationFinder>();
    finder->prepare();
    const auto same = finder->find(pair(mix), pair(mix), 44100.0);
    const auto later = finder->find(pair(mix), pair(mixLater), 44100.0);
    REQUIRE(same.offset.valid);
    REQUIRE(std::abs(same.offset.samples) < 0.01);
    REQUIRE(std::abs(later.offset.samples - 41.5) < 0.05);
    for (int pieces = 0; pieces <= 29; ++pieces)
        for (const bool dropped : {false, true})
        {
            CAPTURE(pieces, dropped);
            finder->begin(pair(high), pair(highLater), 44100.0);
            for (int n = 0; n < pieces; ++n)
                finder->work();
            if (dropped)
                finder->drop();
            const auto a = finder->find(pair(mix), pair(mix), 44100.0);
            CHECK(a.offset.samples == same.offset.samples);
            CHECK(a.offset.likeness == same.offset.likeness);
            CHECK(a.phase.degrees == same.phase.degrees);
            finder->begin(pair(high), pair(highLater), 44100.0);
            for (int n = 0; n < pieces; ++n)
                finder->work();
            const auto b = finder->find(pair(mix), pair(mixLater), 44100.0);
            CHECK(b.offset.samples == later.offset.samples);
            CHECK(b.offset.likeness == later.offset.likeness);
            CHECK(b.phase.degrees == later.phase.degrees);
            // A tone and itself: each of its periods fits, and 0 is the nearest.
            for (const auto& x : tones)
            {
                finder->begin(pair(high), pair(highLater), 44100.0);
                for (int n = 0; n < pieces; ++n)
                    finder->work();
                const auto c = finder->find(pair(x), pair(x), 44100.0);
                CHECK(c.offset.valid);
                CHECK(std::abs(c.offset.samples) < 0.01);
            }
        }
}

TEST_CASE("signal relation: an angle that changes within the window is none", "[dsp][offset]")
{
    std::vector<float> a(kN), b(kN);
    const auto angle = [&](double turned) // degrees
    {
        for (int i = 0; i < kN; ++i)
        {
            a[static_cast<std::size_t>(i)] = static_cast<float>(tone(440.0, 0.5)(i));
            b[static_cast<std::size_t>(i)] = static_cast<float>(tone(440.0, 0.5, i < kN / 2 ? 0.0 : turned)(i));
        }
        auto finder = std::make_unique<dsp::RelationFinder>();
        finder->prepare();
        return finder->find(Span(a.data(), kN), Span(b.data(), kN), 44100.0).phase;
    };
    CHECK(angle(0.0).valid);
    CHECK_FALSE(angle(90.0).valid);
}

TEST_CASE("signal relation: under -70 dB there is nothing to compare", "[dsp][offset]")
{
    const auto at = [](double level, double other)
    {
        std::vector<float> a(kN), b(kN);
        for (int i = 0; i < kN; ++i)
        {
            a[static_cast<std::size_t>(i)] = static_cast<float>(tone(440.0, level)(i));
            b[static_cast<std::size_t>(i)] = static_cast<float>(tone(440.0, other, 9.0)(i));
        }
        auto finder = std::make_unique<dsp::RelationFinder>();
        finder->prepare();
        return finder->find(Span(a.data(), kN), Span(b.data(), kN), 44100.0);
    };
    CHECK(at(1e-3, 1e-3).offset.valid);
    CHECK(at(1e-3, 1e-3).phase.valid);
    for (const auto& r : {at(3e-4, 3e-4), at(3e-4, 0.5), at(0.5, 3e-4)})
    {
        CHECK_FALSE(r.offset.valid);
        CHECK_FALSE(r.phase.valid);
    }
}
