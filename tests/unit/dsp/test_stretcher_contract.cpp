// Every TimeStretcher in dsp::stretch::backends() keeps the same contract:
//   - consumption: Σ framesNeeded(n) / Σ n → 1 / timeRatio (steady state within 0.1 %), for time ratios 0.5–2
//   - length: a finite input comes out timeRatio times as long, within 1 %
//   - pitch: a 440 Hz sine stays at 440 Hz ± 1 Hz at every time ratio, and moves to 440·pitchScale ± 1 Hz
//     ("none" resamples: its pitch follows the speed, 440 / timeRatio)
//   - latency: an onset at input frame k sounds at output frame k·timeRatio + latencySamples() (± 10 ms)
//   - level: a steady sine keeps its RMS within 1 dB; no NaN/Inf; reset() returns to silence
//   - real time: framesNeeded() and process() never allocate (run on a real-time-marked thread)
#include "dsp/stretch/TimeStretcher.h"
#include "unit/dsp/StretchHarness.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>
#include <string_view>

namespace
{
using namespace stretchtest;
bool preservesPitch(std::string_view name) { return name != "none"; }

template <typename F> void forEachBackend(F&& f)
{
    int n = 0;
    for (const auto& e : dsp::stretch::backends())
    {
        INFO("backend " << std::string(e.name));
        auto s = e.create();
        REQUIRE(s != nullptr);
        s->prepare(kRate, 64, 2);
        f(std::string(e.name), *s);
        ++n;
    }
    CHECK(n >= 4); // pvoc, wsola, none, two-band
}
} // namespace

TEST_CASE("test_stretcher_contract: the own backends and none are listed", "[contracts][stretch]")
{
    for (const char* name : {"pvoc", "wsola", "none", "two-band"})
    {
        INFO(name);
        CHECK(dsp::stretch::findBackend(name) != nullptr);
    }
}

TEST_CASE("test_stretcher_contract: consumption follows the time ratio", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(200000, 440.0);
        for (const double t : {0.5, 0.8, 1.0, 1.25, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const int out = 44100;
            const auto o = run(s, in, in, out);
            CHECK_FALSE(o.allocated);
            // Steady state: between output blocks 200 and the last.
            const long c0 = o.consumedAt[200], c1 = o.consumedAt.back();
            const double outSpan = static_cast<double>(out - 201 * 64);
            const double rate = static_cast<double>(c1 - c0) / outSpan; // input frames per output frame
            CHECK(std::fabs(rate * t - 1.0) < 1.0e-3);
        }
    });
}

TEST_CASE("test_stretcher_contract: length within 1 % for time ratios 0.5-2", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const int frames = 88200; // 2 s of 440 Hz, then silence
        const auto in = sine(frames, 440.0);
        for (const double t : {0.5, 0.8, 1.25, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const int out = static_cast<int>(frames * t) + 22050;
            const auto o = run(s, in, in, out);
            CHECK_FALSE(o.allocated);
            const long end = endOf(o.l, 0.5 * 0.5 / std::sqrt(2.0)); // half the steady RMS
            const double expected = frames * t;
            INFO("end " << end << " expected " << expected);
            CHECK(std::fabs(static_cast<double>(end) - expected) <= 0.01 * expected);
        }
    });
}

TEST_CASE("test_stretcher_contract: 440 Hz stays 440 Hz +-1 Hz, pitch scale moves it", "[contracts][stretch]")
{
    forEachBackend([](const std::string& name, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(250000, 440.0);
        struct Case
        {
            double t, p;
        };
        for (const Case c : {Case {0.5, 1.0}, Case {0.8, 1.0}, Case {1.0, 1.0}, Case {1.25, 1.0}, Case {2.0, 1.0},
                             Case {1.0, std::exp2(7.0 / 12.0)}, Case {1.25, std::exp2(7.0 / 12.0)},
                             Case {0.8, std::exp2(-12.0 / 12.0)}, Case {2.0, std::exp2(12.0 / 12.0)}})
        {
            INFO("timeRatio " << c.t << " pitch " << c.p);
            s.setRatios(c.t, c.p);
            s.reset();
            const auto o = run(s, in, in, 66150);
            CHECK_FALSE(o.allocated);
            CHECK(finite(o.l));
            const double expected = preservesPitch(name) ? 440.0 * c.p : 440.0 / c.t;
            const double f = frequency(o.l, 11025, 66150);
            INFO("measured " << f << " expected " << expected);
            CHECK(std::fabs(f - expected) <= 1.0);
            const double fr = frequency(o.r, 11025, 66150);
            CHECK(std::fabs(fr - expected) <= 1.0);
        }
    });
}

TEST_CASE("test_stretcher_contract: the onset sounds at the declared latency", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const int start = 22050;
        const auto in = sine(start + 66150, 440.0, 0.5f, start);
        for (const double t : {0.5, 1.0, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const auto o = run(s, in, in, static_cast<int>(start * t) + 22050);
            const long on = onset(o.l, 0.5 * 0.5 / std::sqrt(2.0));
            const double expected = start * t + s.latencySamples();
            INFO("onset " << on << " expected " << expected);
            CHECK(std::fabs(static_cast<double>(on) - expected) <= 441.0);
        }
    });
}

TEST_CASE("test_stretcher_contract: level kept within 1 dB, reset returns to silence", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(200000, 440.0);
        const double ref = 0.5 / std::sqrt(2.0);
        for (const double t : {0.5, 1.0, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const auto o = run(s, in, in, 44100);
            const double db = 20.0 * std::log10(rms(o.l, 11025, 44100) / ref);
            INFO("level " << db << " dB");
            CHECK(std::fabs(db) <= 1.0);
        }
        s.reset();
        const std::vector<float> silence;
        const auto o = run(s, silence, silence, 8192);
        CHECK(rms(o.l, 0, 8192) == 0.0);
        CHECK(rms(o.r, 0, 8192) == 0.0);
    });
}

TEST_CASE("test_stretcher_contract: ratio changes every block stay finite and in step", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(400000, 330.0);
        s.setRatios(1.0, 1.0);
        s.reset();
        double expected = 0.0;
        double t = 1.0;
        const auto o = run(s, in, in, 88200, 64, [&](int b, dsp::stretch::TimeStretcher& st) {
            t = 0.5 + 1.5 * (0.5 + 0.5 * std::sin(b * 0.05)); // 0.5…2, a slow sweep
            const double p = std::exp2((b % 97 - 48) / 48.0);  // −12…+12 st
            st.setRatios(t, p);
            expected += 64.0 / t;
        });
        CHECK_FALSE(o.allocated);
        CHECK(finite(o.l));
        CHECK(finite(o.r));
        CHECK(rms(o.l, 22050, 88200) > 0.1);
        // Total consumption against Σ n / t: the only difference is the look-ahead, which depends on the current ratio
        // (≤ W/2·(1 + 1/R) + search + one analysis hop, a few thousand frames; 8192 bounds it for every backend).
        CHECK(std::fabs(static_cast<double>(o.consumed) - expected) <= 8192.0);
    });
}

TEST_CASE("test_stretcher_contract: wsola at 1.0x plays the input frame for frame", "[contracts][stretch]")
{
    // At time ratio 1 and pitch 1 each grain starts where the previous one continues, so the Hann grains add back up
    // to the input. Decaying stereo bursts (100 Hz left, 103 Hz right) used to pull the search a few frames off the
    // natural continuation at each new burst, so the output slipped against the input.
    const int frames = 6 * 24000;
    std::vector<float> l(static_cast<std::size_t>(frames)), r(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i)
    {
        const int p = i % 24000;
        const double e = std::exp(-p / 3000.0);
        l[static_cast<std::size_t>(i)] = static_cast<float>(e * std::sin(2.0 * M_PI * 100.0 * p / kRate));
        r[static_cast<std::size_t>(i)] = static_cast<float>(e * std::sin(2.0 * M_PI * 103.0 * p / kRate));
    }
    auto s = dsp::stretch::findBackend("wsola")();
    s->prepare(kRate, 64, 2);
    for (const int tier : {0, 1})
    {
        INFO("tier " << tier);
        s->setQuality(tier);
        s->setRatios(1.0, 1.0);
        s->reset();
        const int out = frames - 8192;
        const auto o = run(*s, l, r, out);
        CHECK_FALSE(o.allocated);
        const int lag = s->latencySamples();
        float worst = 0.0f;
        for (int i = 4096 + lag; i < out; ++i)
        {
            const auto k = static_cast<std::size_t>(i - lag), j = static_cast<std::size_t>(i);
            worst = std::max({worst, std::fabs(o.l[j] - l[k]), std::fabs(o.r[j] - r[k])});
        }
        CHECK(worst < 1.0e-6f);
    }
}

TEST_CASE("TWO BAND: bass stays in tune and the crossover keeps its level", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (const double hz : {55.0, 110.0})
    {
        const auto in = sine(88200, hz);
        const double pitch = std::exp2(7.0 / 12.0);
        s->setRatios(1.25, pitch);
        s->reset();
        const auto o = run(*s, in, in, 88200);
        CHECK_FALSE(o.allocated);
        CHECK(std::abs(frequency(o.l, 5000, 83000) - hz * pitch) < 0.5);
        CHECK(std::abs(20.0 * std::log10(rms(o.l, 5000, 83000) * std::sqrt(8.0))) < 1.0);
    }
}

TEST_CASE("TWO BAND: the bass overlap keeps its level at maximum stretch and pitch", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    s->setRatios(4.0, 2.0);
    s->reset();
    const auto in = sine(44100, 55.0);
    const auto o = run(*s, in, in, 54000);
    double quietest = 1.0;
    for (std::size_t i = 6000; i < 52000; i += 128)
        quietest = std::min(quietest, rms(o.l, i, i + 401)); // one 110 Hz cycle
    CHECK(quietest > 0.34);
}

TEST_CASE("TWO BAND: pitched stereo hits stay on the timeline across block and ring boundaries", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const int hits[] = {0, 4999, 12113, 18757, 32580, 46080, 54321, 65536, 87777, 99123};
    constexpr int frames = 110000;
    std::vector<float> l(frames), r(frames);
    for (const int hit : hits)
    {
        l[static_cast<std::size_t>(hit)] = 1.0f;
        r[static_cast<std::size_t>(hit)] = -0.25f;
    }
    for (const auto time : {0.5, 1.0, 1.25, 2.0})
    {
        INFO(time);
        s->setRatios(time, time == 1.0 ? 1.0 : 2.0);
        s->reset();
        const int length = static_cast<int>(frames * time);
        const auto a = run(*s, l, r, length, 64);
        s->reset();
        const auto b = run(*s, l, r, length, 37);
        CHECK_FALSE(a.allocated);
        CHECK((a.l == b.l));
        CHECK((a.r == b.r));
        int loud = 0;
        for (std::size_t i = 0; i < a.l.size(); ++i)
            loud += std::abs(a.l[i]) > 0.5f ? 1 : 0;
        CHECK(loud == static_cast<int>(std::size(hits)));
        for (const int hit : hits)
        {
            const auto at = static_cast<std::size_t>(std::lround(hit * time));
            const auto peak = a.l[at] > 0.5f ? at : at + 1;
            CHECK(a.l[peak] == Catch::Approx(1.0f));
            CHECK(a.r[peak] == Catch::Approx(-0.25f));
        }
        if (time == 1.0)
        {
            CHECK(a.l == l);
            CHECK(a.r == r);
        }
    }
}

TEST_CASE("TWO BAND: mono and stereo agree after reset, including the cheaper tier", "[stretch][two-band]")
{
    auto mono = dsp::stretch::makeTwoBand();
    auto stereo = dsp::stretch::makeTwoBand();
    mono->prepare(48000, 64, 1);
    stereo->prepare(48000, 64, 2);
    const auto in = sine(96000, 200.0);
    for (const int tier : {0, 1})
    {
        for (auto* s : {mono.get(), stereo.get()})
        {
            s->setQuality(tier);
            s->reset();
            s->setRatios(0.25, 0.5);
        }
        const auto a = run(*mono, in, {}, 22050);
        const auto b = run(*stereo, in, in, 22050);
        CHECK((a.l == b.l));
        CHECK(a.l == b.r);
        CHECK(rms(a.r, 0, 22050) == 0.0);
        CHECK(finite(a.l));
    }
}

TEST_CASE("TWO BAND: stereo cancellation does not lose pitch or collapse the side signal", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (double hz : {55.0, 110.0, 440.0})
    {
        INFO(hz);
        const auto left = sine(88200, hz);
        auto right = left;
        for (auto& x : right)
            x = -x;
        s->setRatios(1.25, 1.0);
        s->reset();
        const auto out = run(*s, left, right, 88200);
        CHECK(std::abs(frequency(out.l, 5000, 83000) - hz) < 0.5);
        CHECK(std::abs(20.0 * std::log10(rms(out.l, 5000, 83000) * std::sqrt(8.0))) < 1.0);
        float mid = 0.0f;
        for (std::size_t i = 0; i < out.l.size(); ++i)
            mid = std::max(mid, std::abs(out.l[i] + out.r[i]));
        CHECK(mid < 1.0e-6f);
    }
}

TEST_CASE("TWO BAND: an attack after a short silent lead-in stays on time", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (const int hit : {1, 73, 256, 511, 707})
    {
        std::vector<float> in(4096);
        in[static_cast<std::size_t>(hit)] = 1.0f;
        for (const double time : {0.25, 1.25, 4.0})
        {
            CAPTURE(hit, time);
            s->setRatios(time, 2.0);
            s->reset();
            const auto out = run(*s, in, in, 8192);
            const auto pos = static_cast<std::size_t>(hit * time);
            CHECK(std::max(out.l[pos], out.l[pos + 1]) == Catch::Approx(1.0f));
            CHECK(std::count_if(out.l.begin(), out.l.end(), [](float x) { return x > 0.5f; }) == 1);
        }
    }
}
