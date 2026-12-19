// SecondaryBridge events in the simulation (plan §8.5): attach fade-in, unplug (lost flag and dry ring), routing
// change, requested stop, a stalled master (ring overflow), a stalled device thread (at start and while running), and
// an output-only device. The capture signal is DC 0.5, so every fade shows directly as the gain curve and a click as
// a step.
#include "unit/audio/BridgeSim.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

using namespace bridgesim;
using audio::bridge::BridgeState;

namespace
{
constexpr double kDc = 0.5;
constexpr long kSixMs = static_cast<long>(0.006 * kFs) + 1; // 265 samples

double maxStep(const std::vector<float>& x, long from, long to)
{
    double m = 0.0;
    for (long i = std::max(from, 1L); i < to && i < static_cast<long>(x.size()); ++i)
        m = std::max(m, std::fabs(static_cast<double>(x[static_cast<std::size_t>(i)]) -
                                  static_cast<double>(x[static_cast<std::size_t>(i - 1)])));
    return m;
}
bool atDc(float v) { return std::fabs(static_cast<double>(v) - kDc) < 2e-3; }

// The fade that starts after `from`: [last sample at full level, first sample at zero].
struct Fade
{
    long start = -1, end = -1;
};
Fade fadeAfter(const std::vector<float>& x, long from)
{
    Fade f;
    for (long i = from; i < static_cast<long>(x.size()); ++i)
    {
        if (atDc(x[static_cast<std::size_t>(i)]))
            f.start = i;
        else if (f.start >= 0 && x[static_cast<std::size_t>(i)] == 0.0f)
        {
            f.end = i;
            break;
        }
    }
    return f;
}

Scenario dcScenario()
{
    Scenario s;
    s.ppm = 200.0;
    s.period = 128;
    s.burstMs = 4.0;
    s.jitterMs = 1.0;
    s.captureHz = 0.0; // DC
    s.seconds = 20.0;
    s.lockSeconds = 12.0;
    return s;
}
} // namespace

TEST_CASE("bridge events: attach fades in over 256 samples", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.seconds = 4.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    long first = -1;
    for (long i = 0; i < static_cast<long>(r.capture.size()); ++i)
        if (r.capture[static_cast<std::size_t>(i)] != 0.0f)
        {
            first = i;
            break;
        }
    REQUIRE(first > 0);
    // The burst-learning second passes in silence, then a linear 256-sample ramp to full level.
    CHECK(first >= static_cast<long>(0.9 * kFs));
    CHECK(maxStep(r.capture, first - 1, first + 300) < kDc / 256.0 * 1.5);
    CHECK(atDc(r.capture[static_cast<std::size_t>(first + 300)]));
    CHECK(r.end.state == BridgeState::Running);
}

TEST_CASE("bridge events: unplug fades the inputs out within 6 ms, then they are absent", "[audio][bridge][events]")
{
    for (const double lostDelay : {0.0, 0.5}) // reported at once (lost flag) / later (the ring runs dry first)
    {
        Scenario s = dcScenario();
        s.unplugAt = 15.0;
        s.lostDelay = lostDelay;
        const Run r = simulate(s);
        INFO("lost delay " << lostDelay << " s");
        REQUIRE(r.rtClean);
        const Fade f = fadeAfter(r.capture, r.lockSample);
        REQUIRE(f.end > 0);
        CHECK(f.start >= r.unplugSample - static_cast<long>(0.02 * kFs)); // not before the device went quiet
        CHECK(f.end - f.start <= kSixMs);
        // A fade, not a click: the lost flag fades over what the ring holds (≤ 256); a ring that runs dry first fades
        // over what is left once the device is clearly late (≥ 16 samples here; 64 when the delay is caught earlier).
        CHECK(maxStep(r.capture, f.start, f.end + 1) < kDc / (lostDelay > 0.0 ? 16.0 : 64.0) * 1.5);
        CHECK(r.end.state == BridgeState::Lost);
        CHECK(r.present.back() == 0); // absent: the engine sees a null input
        for (long i = f.end; i < static_cast<long>(r.capture.size()); ++i)
            REQUIRE(r.capture[static_cast<std::size_t>(i)] == 0.0f);
    }
}

TEST_CASE("bridge events: a routing change fades out 64 and in 256 samples without a click", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.routeChangeAt = 14.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    const long from = static_cast<long>(14.0 * kFs) - 1024;
    const long to = from + static_cast<long>(0.1 * kFs);
    float lowest = 1.0f;
    for (long i = from; i < to; ++i)
        lowest = std::min(lowest, r.capture[static_cast<std::size_t>(i)]);
    CHECK(lowest < 0.01f); // the old route faded out before the new one came in
    CHECK(maxStep(r.capture, from, to) < kDc / 64.0 * 1.5);
    CHECK(atDc(r.capture[static_cast<std::size_t>(to)]));
    CHECK(r.end.drops == r.dropsAtLock);
}

TEST_CASE("bridge events: requestStop fades out over 256 samples and reports Quiet", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.stopAt = 14.0;
    s.seconds = 18.0; // the device runs on for 4 s, as before the device manager closes it
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    // A stop is no fault: before, the device's 4 s on counted ~1370 overflows and its ring running out one drop.
    CHECK(r.end.drops == r.dropsAtLock);
    CHECK(r.end.playDrops == r.playDropsAtLock);
    CHECK(r.end.overflows == 0);
    const Fade f = fadeAfter(r.capture, r.lockSample);
    REQUIRE(f.end > 0);
    CHECK(f.end - f.start <= kSixMs);
    CHECK(maxStep(r.capture, f.start, f.end + 1) < kDc / 256.0 * 1.5);
    CHECK(r.end.state == BridgeState::Quiet);
}

TEST_CASE("bridge events: requestStop on an output-only device fades its outputs out and reports Quiet",
          "[audio][bridge][events]")
{
    // Before: the stop ramped the capture envelope, which only the capture path moves, so the bridge stayed in
    // Stopping and the device manager never closed the device.
    Scenario s = dcScenario();
    s.deviceInputs = 0;
    s.stopAt = 14.0;
    s.seconds = 18.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    CHECK(r.end.state == BridgeState::Quiet);
    CHECK(r.end.faded);
    CHECK(r.end.playDrops == r.playDropsAtLock); // the ring running out after the stop is the stop
    // MAIN L is a 997 Hz sine of amplitude 0.5: up to 0.071 a sample. The fade adds nothing to that (a cut would add
    // up to 0.5).
    const auto stop = static_cast<long>(14.0 * kFs * (1.0 + s.ppm * 1e-6));
    const double before = maxStep(r.playback, stop - static_cast<long>(kFs), stop);
    CHECK(before > 0.06);
    CHECK(maxStep(r.playback, stop, static_cast<long>(r.playback.size())) < before + 0.002);
    double tail = 0.0;
    for (std::size_t i = r.playback.size() - 4096; i < r.playback.size(); ++i)
        tail = std::max(tail, std::fabs(static_cast<double>(r.playback[i])));
    CHECK(tail == 0.0);
}

TEST_CASE("bridge events: a stalled master overflows the ring and recovers with fades", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.stallAt = 14.0;
    s.stallMs = 100.0; // 4410 frames > the 2048-frame ring
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    CHECK(r.end.overflows >= 1);
    CHECK(r.end.drops > r.dropsAtLock);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.locked);
    CHECK(maxStep(r.capture, r.lockSample, static_cast<long>(r.capture.size())) < kDc / 64.0 * 1.5);
    CHECK(atDc(r.capture.back()));
}

TEST_CASE("bridge events: an output-only device is steered by its playback ring", "[audio][bridge][events]")
{
    for (const double ppm : {-300.0, 300.0})
    {
        Scenario s;
        s.ppm = ppm;
        s.period = 128;
        s.burstMs = 4.0;
        s.jitterMs = 1.0;
        s.deviceInputs = 0;
        s.playHz = 5000.0;
        s.seconds = 24.0;
        s.lockSeconds = 12.0;
        const Run r = simulate(s);
        INFO("ppm " << ppm << ": play drops " << r.end.playDrops - r.playDropsAtLock << " rms "
                    << r.rmsRateErrorPpm << " drift " << r.end.ppm);
        REQUIRE(r.rtClean);
        CHECK(r.end.locked);
        CHECK(r.end.playDrops == r.playDropsAtLock);
        // 15–20 ppm on the device's estimated fill; 62–71 on its raw fill, which moves in whole periods.
        CHECK(r.rmsRateErrorPpm < 40.0);
        CHECK(std::fabs(r.end.ppm - ppm) < 25.0); // the device's extrapolated position: as close as the capture side
        const double play = thdn(r.playback, r.lockDeviceSample, static_cast<long>(r.playback.size()) - 4096, 5000.0,
                                 kFs * (1.0 + ppm * 1e-6));
        INFO("playback THD+N " << play << " dB");
        CHECK(play < -84.0);
    }
}



TEST_CASE("bridge events: a device stall while the burst is learned (boot) is not learned as a burst",
          "[audio][bridge][events]")
{
    // Before: the stall became the burst, the target outgrew the 2048-frame ring and the bridge never primed (no
    // input, no output) until the device was reopened.
    for (const double at : {0.05, 0.5, 0.9})
        for (const double ms : {30.0, 60.0, 300.0})
        {
            Scenario s = dcScenario();
            s.deviceStallAt = at;
            s.deviceStallMs = ms;
            const Run r = simulate(s);
            INFO("stall " << ms << " ms at " << at << " s: target " << r.end.captureTarget << " play target "
                          << r.end.playTarget);
            REQUIRE(r.rtClean);
            CHECK(r.end.state == BridgeState::Running);
            CHECK(r.end.locked);
            CHECK(r.end.captureTarget < 600); // as without the stall (532)
            CHECK(r.end.playTarget < 600);
            CHECK(r.end.drops == r.dropsAtLock);
            CHECK(atDc(r.capture.back()));
        }
}

TEST_CASE("bridge events: a device stall while running does not raise the playback target", "[audio][bridge][events]")
{
    // Before: the device thread's catch-up run counted as a burst; past 45 ms the play target outgrew the ring and
    // the outputs stayed silent.
    Scenario s = dcScenario();
    s.deviceStallAt = 14.0;
    s.deviceStallMs = 60.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.playTarget < 600);
    CHECK(r.end.drops > r.dropsAtLock); // the stall itself: fade out, re-prime
    CHECK(atDc(r.capture.back()));
    double sum = 0.0;
    const auto n = r.playback.size();
    for (std::size_t i = n - 4096; i < n; ++i)
        sum += static_cast<double>(r.playback[i]) * static_cast<double>(r.playback[i]);
    CHECK(std::sqrt(sum / 4096.0) > 0.3); // the 0.5 sine plays again (rms 0.35)
}

TEST_CASE("bridge events: an engine whose time swings from period to period does not run the playback ring dry",
          "[audio][bridge][events]")
{
    // The master commits its playback when the engine is done with the period, 15–92 % of it after the wake here.
    // Before, the commits were stamped when done: the device's estimate took the earliest as its edge and the ring
    // ran short by the swing in the slow periods (1–51 play drops in 120 s, P 128 and 256, with or without inputs).
    for (const int inputs : {0, 2})
        for (const int period : {64, 256})
            for (const double ppm : {0.0, 1000.0})
                for (const double load : {0.15, 0.45})
                {
                    Scenario s;
                    s.ppm = ppm;
                    s.period = period;
                    s.devicePeriod = 256;
                    s.burstMs = 1.0;
                    s.jitterMs = 2.0;
                    s.deviceInputs = inputs;
                    s.engineLoad = load;
                    s.engineLoadSwing = (1.0 - load) * 0.9;
                    s.seconds = 40.0;
                    s.lockSeconds = 14.0;
                    s.record = false;
                    const Run r = simulate(s);
                    INFO("in " << inputs << ", P " << period << ", " << ppm << " ppm, load " << load << " + "
                               << s.engineLoadSwing << ": drops " << r.end.drops << ", play " << r.end.playDrops
                               << ", overflows " << r.end.overflows);
                    REQUIRE(r.rtClean);
                    CHECK(r.end.locked);
                    CHECK(r.end.drops == 0);
                    CHECK(r.end.playDrops == 0);
                    CHECK(r.end.overflows == 0);
                }
}

TEST_CASE("bridge events: every sample the bridge does not convert is silent, not left from before",
          "[audio][bridge][events]")
{
    // The bridge clears only what its converters do not write (they store their frames): the periods that return
    // before converting (priming, learning, quiet), the frames after a dry period's last, and the outputs it does not
    // play. The device's outputs hold NaN before every call, so any of those left uncleared shows; the engine's input
    // buffer is the bridge's own, so there a stale period shows as one repeated exactly (the sine never repeats).
    for (const int inputs : {0, 2})
        for (const int period : {64, 256})
        {
            Scenario s;
            s.ppm = 300.0;
            s.period = period;
            s.burstMs = 4.0;
            s.jitterMs = 2.0;
            s.deviceInputs = inputs;
            s.poisonOutputs = true;
            s.leftOnly = true;
            s.masterLoseAt = 18.0; // dry, then re-prime (both rings)
            s.masterLoseMs = 15.0;
            s.deviceLoseAt = 22.0;
            s.deviceLoseMs = 15.0;
            s.stopAt = 26.0; // fades out, then quiet
            s.seconds = 28.0;
            s.lockSeconds = 14.0;
            const Run r = simulate(s);
            INFO("in " << inputs << ", P " << period << ": unwritten " << r.unwritten << ", drops " << r.end.drops
                       << ", play " << r.end.playDrops);
            REQUIRE(r.rtClean);
            CHECK(r.unwritten == 0);
            CHECK(r.end.playDrops > 0); // positive controls: dry playback periods, and the stop's quiet ones
            CHECK(r.end.state == BridgeState::Quiet);
            long silentPlay = 0, repeated = 0, silentCapture = 0;
            for (std::size_t i = 0; i + 1 < r.playback.size(); ++i)
                silentPlay += r.playback[i] == 0.0f ? 1 : 0;
            CHECK(silentPlay > 44100); // the boot's learning second, the re-primes and the quiet end
            const auto p = static_cast<std::size_t>(period);
            for (std::size_t at = p; at + p <= r.capture.size(); at += p)
            {
                const auto from = r.capture.begin() + static_cast<std::ptrdiff_t>(at);
                const auto to = from + static_cast<std::ptrdiff_t>(p);
                const bool zero = std::all_of(from, to, [](float v) { return v == 0.0f; });
                silentCapture += zero ? 1 : 0;
                repeated += ! zero && std::equal(from, to, from - static_cast<std::ptrdiff_t>(p)) ? 1 : 0;
            }
            CHECK(repeated == 0);
            if (inputs > 0)
            {
                CHECK(r.end.drops > 0);
                CHECK(silentCapture > 44100 / period); // the learning second at least
            }
        }
}

TEST_CASE("bridge: sub-millisecond device periods leave priming and pass audio both ways", "[audio][bridge][events]")
{
    // At +300 ppm the 96-frame packets arrive just under 1 ms apart. A fixed 1 ms grouping
    // threshold mistook the whole stream for one stall. Neither drop counter caught the silence.
    for (const double rate : {96000.0, 192000.0})
        for (const int period : {64, 512})
        {
            Scenario s;
            s.deviceRate = rate;
            s.devicePeriod = 64;
            s.period = period;
            s.ppm = period == 64 ? 300.0 : 1000.0;
            s.record = false;
            const Run r = simulate(s);
            INFO("rate " << rate << ", P " << period);
            CHECK(r.rtClean);
            CHECK(r.firstAudio > 0.0);
            CHECK(r.firstAudio < 1.1);
            CHECK(r.firstCapture > 0.0);
            CHECK(r.firstCapture < 1.1);
            CHECK(r.end.state == BridgeState::Running);
            CHECK(r.end.locked);
            CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
        }
}

TEST_CASE("bridge: a new render peak leaves the clock and playback uninterrupted", "[audio][bridge][events]")
{
    for (const int period : {64, 256, 512})
        for (const bool spike : {true, false})
        {
            Scenario s;
            s.deviceInputs = 0;
            s.period = period;
            s.engineLoad = 0.1;
            s.changeAt = 20.0;
            s.newLoad = 0.9;
            s.singleSpike = spike;
            s.lockSeconds = 22.0;
            s.record = false;
            const Run r = simulate(s);
            INFO("P " << period << ", spike " << spike);
            CHECK(r.rtClean);
            CHECK(r.firstAudio > 0.0);
            CHECK(r.end.locked);
            CHECK(r.end.playDrops + r.end.overflows == 0);
            CHECK(r.rmsRateErrorPpm < 1.0);
        }
}

TEST_CASE("bridge: a quiet attach leaves room for late master wakes without buffering whole USB bursts",
          "[audio][bridge][events]")
{
    for (const int inputs : {0, 2})
        for (const double burst : {1.0, 8.0})
        {
            Scenario s;
            s.period = 64;
            s.deviceInputs = inputs;
            s.ppm = 1000.0;
            s.burstMs = burst;
            s.engineLoad = 0.9;
            s.changeAt = 2.0;
            s.newJitterMs = 3.0;
            s.record = false;
            const Run r = simulate(s);
            INFO("inputs " << inputs << ", burst " << burst);
            CHECK(r.rtClean);
            CHECK(r.firstAudio > 0.0);
            CHECK(r.end.locked);
            CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
            CHECK(r.end.playTarget <= s.period + s.devicePeriod + std::ceil(0.0045 * kFs));
        }
}

TEST_CASE("bridge: uneven USB packets survive late wakes at full load", "[audio][bridge][events]")
{
    // A wake can carry just one long period at 44.1 kHz, or several at the higher rates.
    // Begin the lateness after learning so an initially regular stream cannot hide a short reserve.
    struct Case
    {
        int masterPeriod;
        int rate;
        int devicePeriod;
        double burstMs;
        dsp::AsrcQuality quality;
    };
    constexpr Case cases[] = {
        {64, 44100, 480, 7.0, dsp::AsrcQuality::High},
        {512, 44100, 256, 7.0, dsp::AsrcQuality::High},
        {64, 96000, 256, 8.0, dsp::AsrcQuality::Standard},
        {64, 192000, 480, 5.0, dsp::AsrcQuality::Standard},
    };
    for (const int inputs : {0, 2})
        for (const auto& c : cases)
        {
            Scenario s;
            s.period = c.masterPeriod;
            s.deviceRate = c.rate;
            s.devicePeriod = c.devicePeriod;
            s.burstMs = c.burstMs;
            s.quality = c.quality;
            s.seed = 38;
            s.deviceInputs = inputs;
            s.ppm = 1000.0;
            s.engineLoad = 1.0;
            s.changeAt = 2.0;
            s.newJitterMs = 3.0;
            s.record = false;
            s.seconds = 10.0;
            const Run r = simulate(s);
            INFO("rate " << c.rate << ", master period " << c.masterPeriod << ", inputs " << inputs);
            CHECK(r.rtClean);
            CHECK(r.firstAudio > 0.0);
            if (inputs > 0)
                CHECK(r.firstCapture > 0.0);
            CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
        }
}

TEST_CASE("bridge: grouped wakes crossing a device period are not lost time", "[audio][bridge][events]")
{
    // Two 767-frame packets just miss three 512-frame periods. A slow beat can first hit
    // a boundary many seconds after attaching, with enough audio present on both sides.
    for (const int period : {64, 256})
    {
        Scenario s;
        s.period = period;
        s.deviceRate = 96000.0;
        s.devicePeriod = 512;
        s.burstMs = 8.0;
        s.ppm = -1000.0;
        s.jitterMs = 3.0;
        s.engineLoad = 0.9;
        s.seed = 13;
        s.record = false;
        s.seconds = 46.0;
        s.lockSeconds = 30.0;
        const Run r = simulate(s);
        INFO("P " << period);
        CHECK(r.rtClean);
        CHECK(r.firstAudio > 0.0);
        CHECK(r.firstCapture > 0.0);
        CHECK(r.end.locked);
        CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
        CHECK(r.rmsRateErrorPpm < 100.0);
    }
}

TEST_CASE("bridge: a full render period still leaves the selected filter its lookahead", "[audio][bridge][events]")
{
    for (const auto quality : {dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
    {
        Scenario s;
        s.period = 64;
        s.deviceInputs = 0;
        s.devicePeriod = 256;
        s.ppm = 1000.0;
        s.quality = quality;
        s.engineLoad = 1.0;
        s.changeAt = 2.0;
        s.newJitterMs = 3.0;
        s.seed = 1;
        s.record = false;
        s.seconds = 9.0;
        const Run r = simulate(s);
        CHECK(r.rtClean);
        CHECK(r.firstAudio > 0.0);
        CHECK(r.end.playDrops + r.end.overflows == 0);
        CHECK(r.end.playTarget < s.period + s.devicePeriod + 0.0045 * kFs);
    }
}

TEST_CASE("bridge: measured playback delay stays fixed across a load change at 64 frames", "[audio][bridge][events]")
{
    for (const int inputs : {0, 2})
    {
        Scenario s;
        s.period = 64;
        s.deviceInputs = inputs;
        s.playHz = 0.0;
        s.seconds = 6.0;
        s.engineLoad = 0.1;
        s.changeAt = 3.0;
        s.newLoad = 0.9;
        const Run r = simulate(s);
        REQUIRE(r.rtClean);
        REQUIRE(r.end.playDrops == 0);
        // Equal rates, no wake jitter. Measure the audio itself, in samples before the device queue.
        const auto delay = [&](int second) {
            const auto start = r.playback.begin() + second * static_cast<int>(kFs);
            const auto peak = std::max_element(start, start + 1024);
            REQUIRE(*peak > 0.4f);
            return peak - start;
        };
        const auto before = delay(2);
        CHECK(before > 0);
        CHECK(before <= 0.0072 * kFs);
        CHECK(std::abs(delay(5) - before) <= 1);
    }
}

TEST_CASE("bridge: a near-periodic USB beat settles before the acquisition timeout", "[audio][bridge][events]")
{
    Scenario s;
    s.period = 64;
    s.deviceRate = 96000.0;
    s.devicePeriod = 256;
    s.ppm = 1000.0;
    s.burstMs = 8.0;
    s.jitterMs = 2.0;
    s.engineLoad = 0.9;
    s.seconds = 48.0;
    s.lockSeconds = 20.0;
    s.record = false;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    REQUIRE(r.firstAudio > 0.0);
    CHECK(r.firstLock > 0.0);
    CHECK(r.firstLock < 24.0);
    CHECK(r.rmsRateErrorPpm < 80.0);
    CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
}

TEST_CASE("bridge: a quiet attach can take late USB wakes after learning", "[audio][bridge][events]")
{
    // The device thread starts waking late after its initial delivery pattern is frozen.
    // At 176.4 kHz a single master callback can span more than twenty device periods.
    struct Case
    {
        int period, rate, device;
        double burst, ppm, changeAt, masterJitter;
        unsigned seed;
        dsp::AsrcQuality quality;
        double prior = 0.0;
    };
    constexpr Case cases[] = {
        {64, 44100, 128, 1.0, -1000.0, 2.0, 3.0, 11, dsp::AsrcQuality::Standard},
        {256, 176400, 48, 3.0, 600.0, 1.4, 3.0, 22833, dsp::AsrcQuality::Standard, -200.0},
        {64, 192000, 256, 1.0, -1000.0, 1.1, 3.0, 202259, dsp::AsrcQuality::Standard, 200.0},
        {128, 44100, 512, 7.0, -600.0, 2.0, 0.0, 19040, dsp::AsrcQuality::LowCpu},
    };
    for (const auto& c : cases)
    {
        Scenario s;
        s.period = c.period;
        s.deviceRate = c.rate;
        s.devicePeriod = c.device;
        s.ppm = c.ppm;
        s.burstMs = c.burst;
        s.seed = c.seed;
        s.quality = c.quality;
        s.seeded = c.prior != 0.0;
        s.seedPpm = c.prior;
        s.engineLoad = c.prior > 0.0 ? 0.9 : 1.0;
        s.newLoad = 1.0;
        s.changeAt = c.changeAt;
        s.newJitterMs = c.masterJitter;
        s.newDeviceJitterMs = 3.0;
        s.record = false;
        s.seconds = 13.0;
        const Run r = simulate(s);
        INFO("rate " << c.rate << " P " << c.period << " device " << c.device);
        CHECK(r.rtClean);
        CHECK(r.firstAudio > 0.0);
        CHECK(r.firstCapture > 0.0);
        CHECK(r.end.state == BridgeState::Running);
        CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
        // The acquisition reserve goes into capture once. It cannot inflate the measured burst.
        const double base = std::round(s.period * s.deviceRate / kFs) + r.end.burst + 0.003 * s.deviceRate;
        CHECK(r.end.captureTarget <= base + 0.00125 * s.deviceRate + 1.0);
    }
}

TEST_CASE("bridge: a stale re-plug estimate cannot force an early lock", "[audio][bridge][events]")
{
    for (const int inputs : {0, 2})
        for (const double prior : {0.0, -1000.0})
        {
            Scenario s;
            s.period = 512;
            s.deviceInputs = inputs;
            s.devicePeriod = 480;
            s.ppm = 1000.0;
            s.seeded = true;
            s.seedPpm = prior;
            s.engineLoad = 0.9;
            s.jitterMs = 3.0;
            s.seconds = 38.0;
            s.lockSeconds = 22.0;
            s.record = false;
            const Run r = simulate(s);
            INFO("inputs " << inputs << " prior " << prior << " first lock " << r.firstLock);
            CHECK(r.rtClean);
            CHECK(r.firstAudio > 0.0);
            CHECK(r.firstLock >= 3.9);
            CHECK(r.firstLock < 29.0);
            CHECK(r.end.locked);
            CHECK_FALSE(r.end.pinned);
            CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
            CHECK(r.rmsRateErrorPpm < 60.0);
        }
}

TEST_CASE("bridge: sustained late wakes cannot wind up the clock after lock", "[audio][bridge][events]")
{
    // A quiet attach followed by near-full render load and both threads waking late.
    // With the correction reserve folded into the learned offset the capture ring
    // could drain tens of seconds after the controller first reported lock.
    Scenario s;
    s.deviceRate = 48000.0;
    s.devicePeriod = 96;
    s.period = 64;
    s.ppm = 1000.0;
    s.quality = dsp::AsrcQuality::High;
    s.seed = 50143;
    s.changeAt = 2.5;
    s.engineLoad = 0.9;
    s.newJitterMs = 3.0;
    s.newDeviceJitterMs = 3.0;
    s.record = false;
    s.seconds = 65.0;
    s.lockSeconds = 35.0;
    const Run r = simulate(s);
    CHECK(r.rtClean);
    CHECK(r.firstAudio > 0.0);
    CHECK(r.firstCapture > 0.0);
    CHECK(r.firstLock > 0.0);
    CHECK(r.firstLock < s.lockSeconds);
    CHECK(r.end.locked);
    CHECK_FALSE(r.end.pinned);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.drops + r.end.playDrops + r.end.overflows == 0);
    CHECK(r.rmsRateErrorPpm < 40.0);
}
