// audio/bridge FillEstimator and ReaderClock: the two clock models the bridge's loops are fed through.
//   FillEstimator  a writer that delivers in bursts, read at a steady rate: the estimate is smooth (no burst sawtooth),
//                  follows a writer clock off its nominal rate (1000 ppm slow at 44.1–192 kHz), survives skipped
//                  (dropped) frames, and cuts the phantom that a writer's lost time (an xrun) leaves, within three
//                  windows; bursts and jitter alone never cut.
//   ReaderClock    a reader woken late by up to 2 ms finds its ideal time; a stall re-anchors it; a few ms of lost
//                  time are found within three windows (lostNs), jitter never.
#include "audio/bridge/DriftController.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

using audio::bridge::FillEstimator;
using audio::bridge::ReaderClock;

namespace
{
constexpr double kFs = 44100.0;

std::int64_t ns(double seconds) { return static_cast<std::int64_t>(seconds * 1e9); }

// A writer at nominal rate `fs`, `ppm` off it, delivering 8 ms bursts stamped up to 2 ms late; from `loseAt`
// seconds every burst completes `loseMs` later (an xrun: the frames of the gap are never produced). Read every 128
// nominal frames. Records the estimate's undelivered frames (estimate − raw fill, independent of the reader's base)
// and what was truly undelivered at that moment (produced by the reader's time − written).
struct Writer
{
    double fs = kFs, ppm = 0.0, loseAt = -1.0, loseMs = 0.0;
    double seconds = 20.0;
};
struct Trace
{
    std::vector<double> t, undelivered, truth;
    std::vector<std::uint32_t> cuts;
};
Trace runWriter(const Writer& w)
{
    const double fw = w.fs * (1.0 + w.ppm * 1e-6);
    const int urb = static_cast<int>(std::lround(0.008 * w.fs));
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> late(0.0, 2e-3);
    FillEstimator est;
    std::uint64_t written = 0;
    std::int64_t stamp = 0;
    double nextUrb = urb / fw;
    const auto lost = [&w](double at) { return w.loseAt >= 0.0 && at > w.loseAt ? w.loseMs * 1e-3 : 0.0; };
    Trace tr;
    const int periods = static_cast<int>(w.seconds * w.fs / 128.0);
    for (int p = 1; p <= periods; ++p)
    {
        const double t = p * 128.0 / w.fs;
        while (nextUrb + lost(nextUrb) <= t)
        {
            written += static_cast<std::uint64_t>(urb);
            stamp = ns(nextUrb + lost(nextUrb) + late(rng));
            nextUrb += urb / fw;
        }
        const double raw = static_cast<double>(written) - (fw * t - 600.0);
        const double e = est.update(raw, written, std::min(stamp, ns(t)), ns(t), w.fs);
        tr.t.push_back(t);
        tr.undelivered.push_back(e - raw);
        tr.truth.push_back(fw * (t - lost(t)) - static_cast<double>(written));
        tr.cuts.push_back(est.cuts());
    }
    return tr;
}
} // namespace

TEST_CASE("fill estimator: bursts do not reach the estimate", "[audio][drift][estimator]")
{
    for (const double ppm : {-300.0, 0.0, 300.0})
    {
        const double fw = kFs * (1.0 + ppm * 1e-6); // the writer's true rate
        const int urb = 353;                        // 8 ms bursts
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> late(0.0, 2e-3);
        FillEstimator est;
        std::uint64_t written = 0;
        std::int64_t stamp = 0;
        double nextUrb = urb / fw;
        double lo = 1e9, hi = -1e9;
        for (int p = 1; p < 20000; ++p) // reader: 128 frames per period, base advancing at the true rate
        {
            const double t = p * 128.0 / kFs;
            while (nextUrb + 0.0 <= t)
            {
                written += urb;
                stamp = static_cast<std::int64_t>((nextUrb + late(rng)) * 1e9);
                nextUrb += urb / fw;
            }
            const double base = fw * t - 600.0; // the reader keeps 600 frames behind the writer's true position
            const double raw = static_cast<double>(written) - base;
            const double e = est.update(raw, written, std::min<std::int64_t>(stamp, static_cast<std::int64_t>(t * 1e9)),
                                        static_cast<std::int64_t>(t * 1e9), kFs);
            if (p > 2000)
            {
                lo = std::min(lo, e);
                hi = std::max(hi, e);
            }
        }
        INFO("ppm " << ppm << ": estimate " << lo << " … " << hi);
        CHECK(hi - lo < 40.0); // the raw fill swings by a whole burst (353) plus the lateness
        CHECK(lo > 600.0 - 40.0);
        CHECK(hi < 600.0 + 10.0);
    }
}

TEST_CASE("fill estimator: skipped frames keep the model on the delivered count", "[audio][drift][estimator]")
{
    FillEstimator est;
    std::uint64_t written = 0, skipped = 0;
    double e = 0.0;
    for (int p = 1; p <= 2000; ++p)
    {
        const double t = p * 128.0 / kFs;
        if (p > 1000 && p <= 1100)
            skipped += 128; // the ring was full: the writer dropped these
        else
            written += 128;
        e = est.update(300.0, written, static_cast<std::int64_t>(t * 1e9), static_cast<std::int64_t>(t * 1e9), kFs,
                       skipped);
    }
    CHECK(e == Catch::Approx(300.0).margin(2.0)); // without the skip count the estimate would be 12800 frames high
}

TEST_CASE("fill estimator: the decay follows a writer 1000 ppm slow at every rate", "[audio][drift][estimator]")
{
    // Before: 60 frames/s at every rate, 625 ppm at 96 kHz and 312 at 192: the estimate ran up to 3 ms ahead of a
    // slow writer, and the bridge dried its ring over and over.
    for (const double fs : {44100.0, 48000.0, 96000.0, 192000.0})
    {
        Writer w;
        w.fs = fs;
        w.ppm = -1000.0;
        const Trace tr = runWriter(w);
        double worst = 0.0;
        for (std::size_t i = tr.t.size() / 4; i < tr.t.size(); ++i)
            worst = std::max(worst, tr.undelivered[i] - tr.truth[i]);
        INFO(fs << " Hz: the estimate stands up to " << worst << " frames above the truth");
        CHECK(tr.cuts.back() == 0);
        CHECK(worst < 0.0025 * fs); // the stamps' 2 ms of lateness, plus the decay's lag
    }
}

TEST_CASE("fill estimator: a writer's lost time is cut within three windows; bursts alone never cut",
          "[audio][drift][estimator]")
{
    for (const double ppm : {-300.0, 300.0})
        for (const double loseMs : {5.0, 10.0, 15.0})
        {
            Writer w;
            w.ppm = ppm;
            w.loseAt = 10.0;
            w.loseMs = loseMs;
            const Trace tr = runWriter(w);
            double phantom = 0.0, after = 0.0, cutAt = -1.0;
            std::uint32_t cutsBefore = 0;
            for (std::size_t i = 0; i < tr.t.size(); ++i)
            {
                const double err = tr.undelivered[i] - tr.truth[i];
                if (tr.t[i] <= 10.0)
                    cutsBefore = tr.cuts[i];
                else if (tr.t[i] < 10.05)
                    phantom = std::max(phantom, err); // the positive control: the lost time shows as a phantom
                if (cutAt < 0.0 && tr.cuts[i] > cutsBefore)
                    cutAt = tr.t[i];
                if (tr.t[i] > 10.4)
                    after = std::max(after, err);
            }
            INFO(ppm << " ppm, " << loseMs << " ms lost: phantom " << phantom << ", cut at " << cutAt << " s, then "
                     << after << " frames above the truth");
            CHECK(cutsBefore == 0);
            CHECK(phantom > 0.8 * loseMs * 1e-3 * kFs);
            CHECK(cutAt > 10.0);
            CHECK(cutAt < 10.0 + 3 * FillEstimator::kWindowNs * 1e-9 + 0.01);
            CHECK(tr.cuts.back() == 1);
            CHECK(after < 0.0025 * kFs); // as without the loss (2 ms of lateness)
        }
}

TEST_CASE("reader clock: finds the ideal time under jitter, re-anchors after a stall", "[audio][drift][estimator]")
{
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> late(0.0, 2e-3);
    ReaderClock clock;
    double worst = 0.0;
    std::uint64_t pos = 0;
    for (int p = 0; p < 5000; ++p, pos += 256)
    {
        const double ideal = static_cast<double>(pos) / kFs;
        const auto now = clock.update(pos, static_cast<std::int64_t>((ideal + late(rng)) * 1e9), kFs);
        if (p > 100)
            worst = std::max(worst, std::fabs(static_cast<double>(now) * 1e-9 - ideal));
    }
    CHECK(worst < 6e-4); // the 1500 ppm rise between rare on-time wakes, against 2 ms of wake-up jitter
    // A 100 ms stall: the next wake is far later than its position says; the clock follows it at once.
    const double ideal = static_cast<double>(pos) / kFs + 0.1;
    const auto now = clock.update(pos, static_cast<std::int64_t>(ideal * 1e9), kFs);
    CHECK(std::fabs(static_cast<double>(now) * 1e-9 - ideal) < 1e-6);
}

TEST_CASE("reader clock: a few ms of lost time are found within three windows, jitter never",
          "[audio][drift][estimator]")
{
    // Below the 20 ms stall rule the clock used to rise into the lost time at 1.5 ms/s (10 ms: 6.7 s behind).
    for (const double lostMs : {4.0, 10.0, 15.0})
    {
        std::mt19937 rng(5);
        std::uniform_real_distribution<double> late(0.0, 2e-3);
        ReaderClock clock;
        std::uint64_t pos = 0;
        double jumpAt = -1.0, offsetBefore = 0.0;
        bool jitterJumped = false;
        for (int p = 0; p < 8000; ++p, pos += 256)
        {
            const double ideal = static_cast<double>(pos) / kFs;
            const double lost = ideal > 10.0 ? lostMs * 1e-3 : 0.0;
            clock.update(pos, ns(ideal + lost + late(rng)), kFs);
            if (ideal <= 10.0)
            {
                jitterJumped = jitterJumped || clock.lostNs() > 0;
                offsetBefore = clock.offsetNs();
            }
            else if (jumpAt < 0.0 && clock.lostNs() > 0)
                jumpAt = ideal;
        }
        INFO(lostMs << " ms lost: found at " << jumpAt << " s; the clock moved by "
                    << (clock.offsetNs() - offsetBefore) * 1e-6 << " ms");
        CHECK_FALSE(jitterJumped);
        CHECK(jumpAt > 10.0);
        CHECK(jumpAt < 10.0 + 3 * FillEstimator::kWindowNs * 1e-9 + 0.01);
        CHECK(std::fabs((clock.offsetNs() - offsetBefore) * 1e-6 - lostMs) < 0.6);
    }
}
