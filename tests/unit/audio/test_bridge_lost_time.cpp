// SecondaryBridge and lost time (an xrun: ALSA restarts a device after a gap whose frames are never captured or
// played; nothing catches up) in the simulation: the ring the lost time hits re-primes once at its target and the
// bridge runs clean after it, with the device's or the master's xrun, with or without inputs; the silence it leaves is
// about as long as the time lost; lost time while the burst is learned does not become latency; a device at 96 or
// 192 kHz running 900 ppm slow is followed without drops, as closely as one at 44.1 kHz.
// Before, in these scenarios: a 10–30 ms device xrun dried the capture ring in fragments for 4–16 s (177–635 drops), a
// master xrun the playback ring for 3–18 s (68–290 drops); 18–22 s after any xrun, 5 ms ones included, the loop stood
// 47–700 ppm off; an xrun while learning added its length to the latency for good (P 64, 20 ms: a 1328-frame target
// for 470); the slow 96/192 kHz devices dropped 322–3552 times in 30 s. Then, with those fixed, a ring that lost time
// waited for its estimate's cut: a 5 ms device xrun silenced the engine's inputs for 0.3 s, a 15 ms master xrun an
// output-only device for 0.5 s (three drops); and a 192 kHz device's loop ran 128–166 ppm rms off.
#include "unit/audio/BridgeSim.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

using namespace bridgesim;
using audio::bridge::BridgeState;

namespace
{
// The longest silence (|x| < 1e-4 for 1 ms or more) in `x` from sample `from` on, in ms.
double longestSilenceMs(const std::vector<float>& x, double rate, long from)
{
    long run = 0, longest = 0;
    for (std::size_t i = static_cast<std::size_t>(std::max(0L, from)); i < x.size(); ++i)
    {
        run = std::fabs(x[i]) < 1e-4f ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    return longest >= rate * 1e-3 ? static_cast<double>(longest) * 1e3 / rate : 0.0;
}

// The time (s) of the last drop in a drop trace (per master period), −1 if none after `from` seconds.
double lastDrop(const std::vector<int>& trace, int period, double from)
{
    double last = -1.0;
    for (std::size_t i = 1; i < trace.size(); ++i)
    {
        const double t = static_cast<double>(i) * period / kFs;
        if (t > from && trace[i] != trace[i - 1])
            last = t;
    }
    return last;
}

// The loop's mean error (correction − the clocks' true offset, ppm) over the run's last 4 s: 18–22 s after the xrun.
// Without one, 3–12 ppm in these scenarios.
double settledError(const Run& r, const Scenario& s)
{
    double sum = 0.0;
    int n = 0;
    for (std::size_t i = 0; i < r.ratios.size(); ++i)
        if (static_cast<double>(i) * s.period / kFs > s.seconds - 4.0)
        {
            sum += (r.ratios[i] - 1.0) * 1e6 - s.ppm;
            ++n;
        }
    return n > 0 ? sum / n : 1e9;
}

Scenario lossScenario(int period, int inputs)
{
    Scenario s;
    s.ppm = 300.0;
    s.period = period;
    s.burstMs = 8.0;
    s.jitterMs = 2.0;
    s.deviceInputs = inputs;
    s.seconds = 40.0;
    s.lockSeconds = 14.0;
    s.record = true;
    return s;
}
} // namespace

TEST_CASE("bridge lost time: a device xrun re-primes the capture ring once or twice, then runs clean",
          "[audio][bridge][lost]")
{
    for (const int period : {64, 256})
        for (const double ms : {5.0, 10.0, 15.0, 30.0})
        {
            Scenario s = lossScenario(period, 2);
            s.deviceLoseAt = 18.0;
            s.deviceLoseMs = ms;
            const Run r = simulate(s);
            const double last = lastDrop(r.dropTrace, period, s.lockSeconds);
            INFO("P " << period << ", " << ms << " ms lost: capture drops " << r.end.drops - r.dropsAtLock
                      << " (last at " << last << " s), playback drops " << r.end.playDrops - r.playDropsAtLock
                      << ", loop " << settledError(r, s) << " ppm off");
            REQUIRE(r.rtClean);
            CHECK(r.end.drops - r.dropsAtLock >= 1); // the positive control: the xrun reached the bridge
            CHECK(r.end.drops - r.dropsAtLock <= 2);
            CHECK(r.end.playDrops - r.playDropsAtLock <= 1);
            CHECK(last < 18.0 + 0.4);
            CHECK(r.end.state == BridgeState::Running);
            CHECK(std::fabs(settledError(r, s)) < 30.0);
        }
}

TEST_CASE("bridge lost time: an output-only device's xrun re-primes its playback once", "[audio][bridge][lost]")
{
    for (const int period : {64, 256})
        for (const double ms : {5.0, 15.0, 30.0})
        {
            Scenario s = lossScenario(period, 0);
            s.deviceLoseAt = 18.0;
            s.deviceLoseMs = ms;
            const Run r = simulate(s);
            INFO("P " << period << ", " << ms << " ms lost: playback drops " << r.end.playDrops - r.playDropsAtLock
                      << ", loop " << settledError(r, s) << " ppm off");
            REQUIRE(r.rtClean);
            CHECK(r.end.playDrops - r.playDropsAtLock == 1);
            CHECK(std::fabs(settledError(r, s)) < 30.0);
        }
}

TEST_CASE("bridge lost time: a master xrun re-primes each ring once or a few times, and the loop settles",
          "[audio][bridge][lost]")
{
    for (const int inputs : {0, 2})
        for (const int period : {64, 256})
            for (const double ms : {5.0, 10.0, 30.0})
            {
                Scenario s = lossScenario(period, inputs);
                s.burstMs = 4.0;
                s.jitterMs = 1.0;
                s.masterLoseAt = 18.0;
                s.masterLoseMs = ms;
                const Run r = simulate(s);
                INFO("in " << inputs << ", P " << period << ", " << ms << " ms lost: capture drops "
                           << r.end.drops - r.dropsAtLock << ", playback drops " << r.end.playDrops - r.playDropsAtLock
                           << " (last at " << lastDrop(r.playDropTrace, period, s.lockSeconds) << " s), loop "
                           << settledError(r, s) << " ppm off");
                REQUIRE(r.rtClean);
                CHECK(r.end.drops - r.dropsAtLock <= (inputs > 0 ? 1u : 0u));
                CHECK(r.end.playDrops - r.playDropsAtLock >= 1); // the positive control
                CHECK(r.end.playDrops - r.playDropsAtLock <= 3);
                CHECK(lastDrop(r.playDropTrace, period, s.lockSeconds) < 18.0 + 0.6);
                CHECK(std::fabs(settledError(r, s)) < 30.0);
            }
}

TEST_CASE("bridge lost time: an xrun leaves a silence about as long as the time lost", "[audio][bridge][lost]")
{
    for (const int inputs : {0, 2})
        for (const int period : {64, 256})
            for (const bool master : {false, true})
                for (const double ms : {5.0, 15.0, 30.0})
                {
                    if (! master && inputs == 0 && ms == 15.0)
                        continue; // the device's own output: nothing to hear (its ring is too full, not short)
                    Scenario s = lossScenario(period, inputs);
                    s.seconds = 22.0;
                    (master ? s.masterLoseAt : s.deviceLoseAt) = 20.0;
                    (master ? s.masterLoseMs : s.deviceLoseMs) = ms;
                    const Run r = simulate(s);
                    const double fd = kFs * (1.0 + s.ppm * 1e-6);
                    const double out = longestSilenceMs(r.playback, fd, static_cast<long>(19.9 * fd));
                    const double in =
                        inputs > 0 ? longestSilenceMs(r.capture, kFs, static_cast<long>(19.9 * kFs)) : 0.0;
                    INFO((master ? "master" : "device")
                         << " xrun, in " << inputs << ", P " << period << ", " << ms << " ms lost: silence out " << out
                         << " ms, in " << in << " ms; drops " << r.end.drops << ", play " << r.end.playDrops);
                    REQUIRE(r.rtClean);
                    // The lost audio is gone (the positive control): the master's from the device's output, the
                    // device's from the engine's input. The bridge adds at most a master period and its fades.
                    CHECK((master ? out : (inputs > 0 ? in : ms)) >= ms - 1.0);
                    CHECK(std::max(out, in) <= ms + period / kFs * 1e3 + 3.0);
                    CHECK(r.end.state == BridgeState::Running);
                }
}

TEST_CASE("bridge lost time: an xrun while the burst is learned does not raise the latency", "[audio][bridge][lost]")
{
    for (const int period : {64, 256})
    {
        Scenario s = lossScenario(period, 2);
        s.burstMs = 4.0;
        s.jitterMs = 1.0;
        s.seconds = 20.0;
        s.record = false;
        const Run clean = simulate(s);
        for (const double at : {0.1, 0.6, 0.9})
            for (const double ms : {5.0, 10.0, 20.0})
            {
                Scenario l = s;
                l.deviceLoseAt = at;
                l.deviceLoseMs = ms;
                const Run r = simulate(l);
                INFO("P " << period << ", " << ms << " ms lost at " << at << " s: target " << r.end.captureTarget
                          << " (" << clean.end.captureTarget << " without), play target " << r.end.playTarget << " ("
                          << clean.end.playTarget << ")");
                REQUIRE(r.rtClean);
                CHECK(r.end.locked);
                CHECK(r.end.captureTarget < clean.end.captureTarget + 0.0015 * kFs); // before: + the lost time
                CHECK(r.end.playTarget < clean.end.playTarget + 0.0015 * kFs);
                CHECK(r.end.drops == r.dropsAtLock);
            }
    }
}

TEST_CASE("bridge: a 96 or 192 kHz device running 900 ppm slow is followed without drops", "[audio][bridge][lost]")
{
    for (const double rate : {96000.0, 192000.0})
        for (const int period : {64, 256})
        {
            Scenario s;
            s.deviceRate = rate;
            s.ppm = -900.0;
            s.period = period;
            s.burstMs = 4.0;
            s.jitterMs = 1.0;
            s.seconds = 30.0;
            s.lockSeconds = 14.0;
            s.record = false;
            const Run r = simulate(s);
            INFO(rate << " Hz, P " << period << ": capture drops " << r.end.drops - r.dropsAtLock << ", rms "
                      << r.rmsRateErrorPpm << " ppm");
            REQUIRE(r.rtClean);
            CHECK(r.end.locked);
            CHECK(r.end.drops == r.dropsAtLock);
            CHECK(r.end.playDrops == r.playDropsAtLock);
            CHECK(r.rmsRateErrorPpm < 50.0);
        }
}

TEST_CASE("bridge: a device at the edge of the ±1000 ppm range keeps headroom, never pinned, no drops",
          "[audio][bridge][lost]")
{
    // Before, the correction was clamped at ±1000 ppm: such a device sat on the clamp, reported as pinned (a fault),
    // and what its fill lost while the loop acquired never came back (96 kHz, −1000 ppm: 1–4 drops in 40 s).
    for (const double rate : {44100.0, 96000.0})
        for (const double ppm : {-1000.0, 1000.0})
            for (const int period : {128, 512})
            {
                Scenario s;
                s.deviceRate = rate;
                s.ppm = ppm;
                s.period = period;
                s.devicePeriod = 256;
                s.burstMs = 8.0;
                s.jitterMs = 2.0;
                s.seconds = 40.0;
                s.lockSeconds = 14.0;
                s.record = false;
                const Run r = simulate(s);
                INFO(rate << " Hz, " << ppm << " ppm, P " << period << ": capture drops " << r.end.drops
                          << ", playback drops " << r.end.playDrops << ", pinned " << r.end.pinned);
                REQUIRE(r.rtClean);
                CHECK(r.end.locked);
                CHECK_FALSE(r.end.pinned);
                CHECK(r.end.drops == 0);
                CHECK(r.end.playDrops == 0);
            }
}

TEST_CASE("bridge: sparse USB wakes distinguish packet phase from a real gap", "[audio][bridge][events]")
{
    // At 512 frames and 7 ms packets the best stamp in a window can move by
    // slightly over 3 ms when the load rises, even though no samples were lost.
    for (const bool gap : {false, true})
    {
        Scenario s;
        s.period = 64;
        s.devicePeriod = 512;
        s.burstMs = 7.0;
        s.ppm = -1000.0;
        s.seeded = true;
        s.seedPpm = 200.0;
        s.seed = 54617;
        s.engineLoad = 0.1;
        s.changeAt = 41.0;
        s.newLoad = 1.0;
        s.newDeviceJitterMs = s.newJitterMs = 3.0;
        s.deviceLoseAt = gap ? 17.0 : -1.0;
        s.deviceLoseMs = 4.0;
        s.seconds = 46.0;
        s.record = false;
        const Run r = simulate(s);
        CAPTURE(gap);
        CHECK(r.rtClean);
        CHECK(r.firstAudio > 0.0);
        CHECK(r.firstCapture > 0.0);
        CHECK(r.end.state == BridgeState::Running);
        CHECK(r.end.locked);
        CHECK(r.end.overflows == 0);
        CHECK(r.end.drops == (gap ? 1u : 0u));
        CHECK(r.end.playDrops == (gap ? 1u : 0u));
    }
}

TEST_CASE("bridge: a late packet crossing the loss window is not a capture xrun", "[audio][bridge][lost]")
{
    // At 19.76 s the best observed capture stamp trails the prediction by 3.57 ms.
    // The next observation catches up. Dropping here would interrupt a full ring.
    Scenario s;
    s.period = 512;
    s.deviceRate = 96000.0;
    s.devicePeriod = 480;
    s.burstMs = 7.0;
    s.ppm = -1000.0;
    s.seed = 77;
    s.engineLoad = 1.0;
    s.changeAt = 2.0;
    s.newDeviceJitterMs = s.newJitterMs = 3.0;
    s.seconds = 25.0;
    s.record = false;
    const Run r = simulate(s);
    CHECK(r.rtClean);
    CHECK(r.firstCapture > 0.0);
    CHECK(r.firstAudio > 0.0);
    CHECK(r.end.locked);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
}
