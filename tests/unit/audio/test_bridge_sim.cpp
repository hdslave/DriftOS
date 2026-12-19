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
