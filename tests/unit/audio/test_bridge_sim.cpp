// audio/bridge/SecondaryBridge in the plan's §16 P9 simulation gates (BridgeSim.h drives the real code):
//   ±300 ppm, USB bursts of 1 / 4 / 8 ms, jitter 0–2 ms, P ∈ {64, 128, 256, 512} (the BUFFER SIZE choices): 0 drops
//   after lock, < 100 ppm rms rate error (an output-only device, whose playback ring steers, < 60 ppm; DRIFT within
//   25 ppm for both), the correction never at its ±1200 ppm clamp, start included; THD+N < −84 dB up to 15 kHz through
//   the converter (both directions); unplug fade ≤ 6 ms without a click; with 8 ms bursts and 2 ms of wake jitter at
//   P 64, THD+N at 10 kHz within 2 dB of the same chain without them (no fast ratio wobble reaches the audio).
#include "BridgeSim.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>

using namespace bridgesim;

namespace
{
void matrix(int period, int deviceInputs = 2)
{
    double worst = 0.0;
    for (const double ppm : {-300.0, 300.0})
        for (const double burst : {1.0, 4.0, 8.0})
            for (const double jitter : {0.0, 2.0})
            {
                Scenario s;
                s.ppm = ppm;
                s.period = period;
                s.burstMs = burst;
                s.jitterMs = jitter;
                s.seconds = 32.0;
                s.lockSeconds = 12.0;
                s.record = false;
                s.deviceInputs = deviceInputs;
                const Run r = simulate(s);
                INFO("ppm " << ppm << " P " << period << " burst " << burst << " ms jitter " << jitter
                            << " ms: drops " << r.end.drops - r.dropsAtLock << " play drops "
                            << r.end.playDrops - r.playDropsAtLock << " rms " << r.rmsRateErrorPpm << " mean "
                            << r.meanRateErrorPpm << " max correction " << r.maxCorrectionPpm << " ppm fill "
                            << (deviceInputs > 0 ? r.end.captureFill : r.end.playFill) << "/"
                            << (deviceInputs > 0 ? r.end.captureTarget : r.end.playTarget));
                CHECK(r.rtClean);
                CHECK(r.end.locked);
                CHECK(r.end.drops == r.dropsAtLock);
                CHECK(r.end.playDrops == r.playDropsAtLock);
                CHECK(r.end.overflows == 0);
                CHECK(r.rmsRateErrorPpm < (deviceInputs > 0 ? 100.0 : 60.0));
                CHECK(std::fabs(r.end.ppm - ppm) < 25.0); // DRIFT
                CHECK(r.maxCorrectionPpm < 950.0);       // no wind-up to the clamp
                worst = std::max(worst, r.rmsRateErrorPpm);
            }
    std::printf("bridge matrix P %d%s: worst rms rate error %.1f ppm\n", period, deviceInputs > 0 ? "" : " output-only",
                worst);
}
} // namespace

TEST_CASE("bridge: no drop after lock at P 64", "[audio][bridge][sim]") { matrix(64); }
TEST_CASE("bridge: no drop after lock at P 128", "[audio][bridge][sim]") { matrix(128); }
TEST_CASE("bridge: no drop after lock at P 256", "[audio][bridge][sim]") { matrix(256); }
TEST_CASE("bridge: no drop after lock at P 512", "[audio][bridge][sim]") { matrix(512); }
// An output-only device (a USB DAC): the loop starts on target and follows the device's extrapolated position, so it
// neither winds up to the ±1000 ppm clamp at the start nor follows the device's period sawtooth (before: at the clamp
// in every case, and at P 512 a mean rms rate error of about 600 ppm with ring overflows).
TEST_CASE("bridge: output-only device locks without wind-up at P 64", "[audio][bridge][sim]") { matrix(64, 0); }
TEST_CASE("bridge: output-only device locks without wind-up at P 256", "[audio][bridge][sim]") { matrix(256, 0); }
TEST_CASE("bridge: output-only device locks without wind-up at P 512", "[audio][bridge][sim]") { matrix(512, 0); }

TEST_CASE("bridge: THD+N through the bridge stays below -84 dB up to 15 kHz", "[audio][bridge][sim]")
{
    for (const double hz : {1000.0, 5000.0, 10000.0, 15000.0})
    {
        Scenario s;
        s.ppm = 300.0;
        s.period = 128;
        s.burstMs = 4.0;
        s.jitterMs = 1.0;
        s.seconds = 20.0;
        s.lockSeconds = 12.0;
        s.captureHz = hz;
        s.playHz = hz;
        const Run r = simulate(s);
        const double cap = thdn(r.capture, r.lockSample, static_cast<long>(r.capture.size()), hz, kFs);
        const double fd = kFs * (1.0 + s.ppm * 1e-6);
        const double play = thdn(r.playback, r.lockDeviceSample, static_cast<long>(r.playback.size()), hz, fd);
        INFO(hz << " Hz: capture " << cap << " dB, playback " << play << " dB");
        CHECK(cap < -84.0);
        CHECK(play < -84.0);
        std::printf("bridge THD+N %5.0f Hz: capture %.1f dB, playback %.1f dB\n", hz, cap, play);
    }
}

// Jitter: the ratio's fast wobble (USB bursts, wake jitter) is phase modulation, which shows at high frequencies. At
// the unit's P 64, with 8 ms bursts and 2 ms of wake jitter, THD+N at 10 kHz stays within 2 dB of the same chain with
// 1 ms bursts and no jitter (the converter's own floor, about −106.5 dB with Standard), in both directions, for a
// device with inputs and an output-only one; on any seed the spread is about 0.2 dB. Before the period-scaled
// prefilter and the playback step's low-pass: capture −101 to −102.5, playback about −92 (inputs) and −72.5 dB
// (output-only, whose floor was −85).
TEST_CASE("bridge: burst and wake jitter stay out of the audio at P 64", "[audio][bridge][sim]")
{
    struct Thdn
    {
        double capture = 0.0, playback = 0.0;
    };
    const auto measure = [](int inputs, double burstMs, double jitterMs)
    {
        Scenario s;
        s.ppm = 300.0;
        s.period = 64;
        s.burstMs = burstMs;
        s.jitterMs = jitterMs;
        s.seconds = 26.0;
        s.lockSeconds = 14.0;
        s.deviceInputs = inputs;
        s.captureHz = 10000.0;
        s.playHz = 10000.0;
        const Run r = simulate(s);
        const double fd = kFs * (1.0 + s.ppm * 1e-6);
        Thdn t;
        t.playback = thdn(r.playback, r.lockDeviceSample, static_cast<long>(r.playback.size()), s.playHz, fd);
        if (inputs > 0)
            t.capture = thdn(r.capture, r.lockSample, static_cast<long>(r.capture.size()), s.captureHz, kFs);
        return t;
    };
    for (const int inputs : {2, 0})
    {
        const Thdn clean = measure(inputs, 1.0, 0.0);
        const Thdn jitter = measure(inputs, 8.0, 2.0);
        INFO("inputs " << inputs << ": playback " << jitter.playback << " dB (clean chain " << clean.playback
                       << "), capture " << jitter.capture << " dB (clean chain " << clean.capture << ")");
        CHECK(clean.playback < -104.0);
        CHECK(jitter.playback < clean.playback + 2.0);
        if (inputs > 0)
        {
            CHECK(clean.capture < -104.0);
            CHECK(jitter.capture < clean.capture + 2.0);
        }
        std::printf("bridge jitter P 64 inputs %d: playback %.1f dB (clean %.1f), capture %.1f dB (clean %.1f)\n",
                    inputs, jitter.playback, clean.playback, jitter.capture, clean.capture);
    }
}

// Opt in with [clock-budget] in an optimized host build. These paired sweeps are
// deliberately separate from the short event checks. Use the actual rendered
// markers and the true clock ratio so a silent start cannot improve a result.
TEST_CASE("bridge budget: playback markers across render loads and wake patterns", "[.][audio][bridge][clock-budget]")
{
    struct Budget
    {
        int period;
        double meanMs, worstMs;
    };
    // Allow one sample for peak placement at 44.1 kHz.
    constexpr Budget budgets[] = {{64, 7.47, 8.59}, {128, 10.23, 11.27}, {256, 15.93, 16.46}, {512, 27.60, 28.34}};
    constexpr double sampleMs = 1000.0 / kFs;
    int captureFrames = 0, duplex = 0;
    for (const auto& budget : budgets)
    {
        double sum = 0.0, worst = 0.0;
        int markers = 0;
        for (const int inputs : {0, 2})
            for (const double burst : {1.0, 4.0, 8.0})
                for (const double jitter : {0.0, 2.0, 3.0})
                    for (const double load : {0.1, 0.9})
                    {
                        Scenario s;
                        s.period = budget.period;
                        s.deviceInputs = inputs;
                        s.burstMs = burst;
                        s.jitterMs = jitter;
                        s.engineLoad = load;
                        s.playHz = 0.0;
                        s.seconds = 26.0;
                        CAPTURE(s.period, inputs, burst, jitter, load);
                        const Run r = simulate(s);
                        REQUIRE(r.rtClean);
                        REQUIRE(r.end.drops + r.end.playDrops + r.end.overflows == 0);
                        if (inputs > 0)
                        {
                            REQUIRE(r.firstCapture > 0.0);
                            REQUIRE(r.end.captureTarget > 0);
                            CHECK(r.end.captureTarget <= 1239);
                            captureFrames += r.end.captureTarget;
                            ++duplex;
                        }
                        for (const int second : {15, 24})
                        {
                            const auto offset = second * static_cast<int>(kFs);
                            REQUIRE(r.playback.size() >= static_cast<std::size_t>(offset + 2048));
                            const auto start = r.playback.begin() + offset;
                            const auto peak = std::max_element(start, start + 2048);
                            REQUIRE(*peak > 0.4f);
                            REQUIRE(peak > start);
                            const double ms = static_cast<double>(peak - start) * sampleMs;
                            sum += ms;
                            worst = std::max(worst, ms);
                            ++markers;
                        }
                    }
        REQUIRE(markers == 72);
        std::printf("playback P %d: mean %.4f ms, worst %.4f ms\n", budget.period, sum / markers, worst);
        CHECK(sum / markers <= budget.meanMs + sampleMs);
        CHECK(worst <= budget.worstMs + sampleMs);
    }
    // The capture target includes the master period. Hold the reserve to the
    // measured 44.1 kHz envelope (772.75 frames on average, 1238 at most).
    REQUIRE(duplex == 72);
    CHECK(captureFrames <= 774 * duplex);
}

namespace
{
struct ClockSweep
{
    double rms = 0.0, worstRms = 0.0, variation = 0.0, worstVariation = 0.0;
    double bias = 0.0, lock = 0.0, worstLock = 0.0;
    int count = 0;

    void measure(Scenario s)
    {
        CAPTURE(s.period, s.devicePeriod, s.deviceRate, s.deviceInputs, s.burstMs, s.jitterMs, s.ppm, s.seed,
                s.engineLoad, s.engineLoadSwing);
        s.record = false;
        const Run r = simulate(s);
        REQUIRE(r.rtClean);
        REQUIRE(r.firstAudio > 0.0);
        if (s.deviceInputs > 0)
            REQUIRE(r.firstCapture > 0.0);
        REQUIRE(r.end.drops + r.end.playDrops + r.end.overflows == 0);
        REQUIRE(r.end.locked);
        REQUIRE_FALSE(r.end.pinned);
        REQUIRE(r.firstLock > 0.0);
        const double error = r.rmsRateErrorPpm;
        const double mean = r.meanRateErrorPpm;
        const double spread = std::sqrt(std::max(0.0, error * error - mean * mean));
        rms += error;
        worstRms = std::max(worstRms, error);
        variation += spread;
        worstVariation = std::max(worstVariation, spread);
        bias += std::fabs(mean);
        lock += r.firstLock;
        worstLock = std::max(worstLock, r.firstLock);
        ++count;
    }

    void report() const
    {
        std::printf("%d clocks: RMS %.4f / %.4f ppm, variation %.4f / %.4f ppm, absolute bias %.4f ppm, "
                    "lock %.4f / %.4f s\n", count, rms / count, worstRms, variation / count, worstVariation,
                    bias / count, lock / count, worstLock);
    }
};
} // namespace

TEST_CASE("bridge budget: rate stability and lock under serialized rendering", "[.][audio][bridge][clock-budget]")
{
    ClockSweep grid;
    for (const int period : {64, 128, 256})
        for (const int inputs : {0, 2})
            for (const double burst : {1.0, 8.0})
                for (const double jitter : {2.0, 3.0})
                    for (const double ppm : {-1000.0, 0.0, 1000.0})
                        for (const bool swing : {false, true})
                        {
                            Scenario s;
                            s.period = period;
                            s.deviceInputs = inputs;
                            s.burstMs = burst;
                            s.jitterMs = jitter;
                            s.ppm = ppm;
                            s.engineLoad = swing ? 0.45 : 0.9;
                            s.engineLoadSwing = swing ? 0.495 : 0.0;
                            s.seconds = 45.0;
                            s.lockSeconds = 20.0;
                            grid.measure(s);
                        }
    REQUIRE(grid.count == 144);
    grid.report();
    CHECK(grid.rms / grid.count <= 8.0);
    CHECK(grid.worstRms <= 15.81);
    CHECK(grid.variation / grid.count <= 7.63);
    CHECK(grid.worstVariation <= 15.56);
    CHECK(grid.bias / grid.count <= 2.0);
    CHECK(grid.lock / grid.count <= 12.05);
    CHECK(grid.worstLock <= 16.0);
}

TEST_CASE("bridge budget: high-rate devices at the edges of the clock range", "[.][audio][bridge][clock-budget]")
{
    ClockSweep grid;
    Scenario s;
    s.burstMs = 8.0;
    s.jitterMs = 3.0;
    s.engineLoad = 0.9;
    s.seconds = 55.0;
    s.lockSeconds = 30.0;
    for (unsigned seed = 11; seed <= 16; ++seed)
        for (const double rate : {96000.0, 192000.0})
            for (const int inputs : {0, 2})
                for (const double ppm : {-1000.0, 1000.0})
                    for (const int period : {64, 256})
                        for (const int device : {128, 256, 512})
                        {
                            s.seed = seed;
                            s.deviceRate = rate;
                            s.deviceInputs = inputs;
                            s.ppm = ppm;
                            s.period = period;
                            s.devicePeriod = device;
                            grid.measure(s);
                        }
    REQUIRE(grid.count == 288);
    grid.report();
    CHECK(grid.rms / grid.count <= 13.0);
    CHECK(grid.worstRms <= 23.0);
    CHECK(grid.variation / grid.count <= 12.2);
    CHECK(grid.worstVariation <= 21.0);
    CHECK(grid.bias / grid.count <= 3.1);
    CHECK(grid.lock / grid.count <= 11.7);
    CHECK(grid.worstLock <= 20.5);
}
