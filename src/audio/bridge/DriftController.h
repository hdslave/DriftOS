// The drift controller of one secondary device (plan §8.3): keeps the capture ring's fill at its target by steering
// the converter's ratio (device frames per master frame) — a two-stage PI loop on a low-passed fill error.
//
//   target   P_master + B_burst + J: B_burst = max(what the bridge reports, 45 frames), learned during the first
//            second (USB delivers in URB bursts of 1–8 ms), J = 3 ms of scheduling jitter (132 frames at 44.1 kHz).
//            The bridge reports the largest of the largest delivery and the most frames ever undelivered (see
//            FillEstimator), and starts the loop only after the learning second.
//   error    e = (fill − target) / P_master, sampled once per master period, low-passed by an EMA α = 1/32 (τ ≈ 186 ms
//            at P = 256; with scaleAlpha, scaled with the period like the gains). The fill is FillEstimator's
//            extrapolated one, not the raw count.
//            SecondaryBridge uses 1/48 during acquisition and 1/160 after 9 s or early lock.
//   acquire  Defaults Kp 4e-3, Ki 4e-6. SecondaryBridge uses 5e-3 and 6.25e-6 (Ki = Kp² / 4, τ ≈ 2.3 s).
//            A seeded device can lock once the error stays below P/4 and the integrator moves < 10 ppm for 1 s.
//            USB allows early lock after three windows only when the raw fill stayed within 50 us of target.
//            SecondaryBridge waits for the same stability on an unseeded device after 9 s, up to 27 s total.
//            At 9 s the default gains still have ~20 % of the offset to integrate (1 − 4e⁻³), which the
//            track gains take minutes over: an output-only device 1000 ppm fast tracked from 715 ppm with its fill
//            ~25 frames under target. Waiting for calm cut the rms rate error 20–60 s after the start from 12.7 to
//            9.6 ppm (96 simulated devices ±300 and ±600 ppm off). DriftNet keeps the 9 s, as before.
//   track    Kp 5e-4, Ki 6.25e-8 (τ ≈ 23 s); the integrator carries over; the gains glide from the acquisition ones
//            over 1 s (a Kp step would step the ratio, an audible phase jump).
//   gains    stated for P = 256 and scaled with the period (Kp · P/256, Ki · (P/256)²), so the loop's time constants
//            are the same at every BUFFER SIZE. With scaleAlpha the prefilter uses 1 − (1 − α)^(P/256).
//            SecondaryBridge sets it because with a fixed α per period its prefilter at P = 64 (the unit's)
//            was 4× faster, with 2–3× the fast ratio wobble from USB bursts and wake jitter of P = 256. DriftNet keeps
//            α per period, as before. The period is counted in the loop's frames, so at a higher rate the same
//            master period scales both up: unless scaleRate, which counts it in frames at 44.1 kHz (the factor is
//            exactly 1 there). SecondaryBridge sets it, because a 192 kHz device's loop ran 4.35× faster than at
//            44.1 kHz and fed 4.35× the fill noise (bursts and wake jitter are milliseconds) into the ratio: 128–166
//            ppm rms 14–30 s after the start, still in acquisition at 27 s (it never settled to 10 ppm), against
//            4–28 with the period in time (simulated, ±900 ppm, P 64 and 256).
//   priming  the owner starts (and re-primes) with the estimated fill at exactly the target, discarding the excess: a
//            start-up error of a whole burst would wind the integrator up by hundreds of ppm.
//   clamp    ±1000 ppm by default, ±1200 ppm for the USB bridge. The GUI reports a fault after 2 s at the limit.
//            USB keeps the integrator within ±1000 ppm so the remaining ±200 ppm is transient fill correction.
//   seed     a trusted stored offset can shorten acquisition. USB checks it against the new stream first.
//
// Deviations from the plan's §8.3 sketch, found in tests/unit/audio/test_drift_controller.cpp and test_bridge_sim.cpp:
// acquisition ends on a settled integrator or after 9 s, not after 3 s (which left 30–50 ppm of bias for the slow
// track loop); no dead zone on the P term (with it the loop is integral-only near the target and oscillates with a
// 25 s period); gains scaled with P; the burst is learned before the loop runs (a target rising under a running loop
// is an error step the acquisition overshoots on by hundreds of ppm); the loop sees an extrapolated fill.
//
// The playback direction reuses this ratio; its own trim (PlaybackTrim) is a P-only correction on the play ring.
// Plain arithmetic, no state shared between threads: the owner (the master side of the bridge) calls update().
#pragma once

#include "base/IntMath.h"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace audio::bridge
{
struct DriftTuning
{
    double alpha = 1.0 / 32.0;
    double trackAlpha = 0.0;      // after acquireSeconds or early lock. Zero keeps the acquisition filter
    bool scaleAlpha = false;      // alpha is per referencePeriod frames, not per period
    double acquireSeconds = 9.0;  // at most (≈ 3 τ of the acquire loop)
    bool settleAcquire = false;   // unseeded: past acquireSeconds only once settled (at most 3 × acquireSeconds)
    double lockSeconds = 1.0;     // |m| < P/4 with the integrator settled for this long ends acquisition early
    double settledPpm = 10.0;     // "settled": the integrator moved less than this over the calm window
    double kpAcquire = 4e-3, kiAcquire = 4e-6;
    double kpTrack = 5e-4, kiTrack = 6.25e-8;
    double clamp = 1e-3;          // ±1000 ppm
    double pinnedSeconds = 2.0;
    double minBurst = 45.0;       // frames: one 1 ms URB at 44.1 kHz
    double jitterSeconds = 0.003; // J
    double learnSeconds = 1.0;    // B_burst learning window
    double deadZone = 0.0;        // P-term dead zone as a fraction of B_burst (0: see the note above)
    double referencePeriod = 256.0; // the period the gains are stated for
    bool scaleRate = false;         // the period counted in frames at referenceRate, not at the loop's rate
    double referenceRate = 44100.0; // the rate the gains are stated for (with scaleRate)
    double integralClamp = 0.0;     // limit on the learned offset. Zero uses the full correction range
};

class DriftController
{
public:
    enum class Stage : std::uint8_t
    {
        Acquire,
        Track,
    };

    // `masterPeriod` frames per master period at `masterRate`; `seeded`: `seedPpm` is the device's stored offset.
    void reset(int masterPeriod, double masterRate, bool seeded = false, double seedPpm = 0.0,
               const DriftTuning& tuning = {}) noexcept;
    // Restarts the error filter after a re-prime (the integrator, stage and learned burst are kept).
    void rearm() noexcept { primed_ = false; }

    // Reports the largest burst (frames) seen so far, once per master period; the first learnSeconds of calls set the
    // target. The bridge makes these calls while it primes and starts the loop only once the target is learned: a
    // target that rises under a running loop is an error step the acquisition integrator overshoots on, and the track
    // stage takes tens of seconds to bleed that overshoot off.
    void observeBurst(double frames) noexcept;
    // Starts the learning window again (a stall seen while learning is not a burst; before the loop runs only).
    void relearn() noexcept;
    // Raises the learned burst to `frames` if that is more: a bound the owner can state only once the window is over
    // (SecondaryBridge::pullCapture). Before the loop runs only, as the burst it learned.
    // The optional acquisition reserve increases the target only, never the reported USB burst.
    void raiseBurst(double frames, double reserve = 0.0) noexcept;
    bool learned() const noexcept { return observed_ >= learnPeriods_; }
    double target() const noexcept { return target_; }
    double burst() const noexcept { return burst_; }

    // One master period: `fill` frames in the ring (signed sense: more fill than target = raise the ratio). Returns the
    // correction u; the ratio is nominal · (1 + u).
    double update(double fill) noexcept;

    double correction() const noexcept { return u_; }
    double ppm() const noexcept { return integral_ * 1e6; } // the other clock's offset as the loop has found it
    Stage stage() const noexcept { return stage_; }
    bool locked() const noexcept { return stage_ == Stage::Track; }
    bool pinned() const noexcept { return pinnedPeriods_ >= pinnedLimit_; }
    double filteredError() const noexcept { return m_; } // frames

private:
    DriftTuning t_ {};
    int period_ = 256;
    double rate_ = 44100.0;
    double target_ = 433.0, burst_ = 45.0;
    double m_ = 0.0, integral_ = 0.0, u_ = 0.0, calmRef_ = 0.0, alpha_ = 1.0 / 32.0;
    double trackAlpha_ = 1.0 / 32.0;
    double g_ = 1.0; // the period in referencePeriod units (the gains' scale)
    bool primed_ = false, seeded_ = false, quietSeed_ = false;
    Stage stage_ = Stage::Acquire;
    std::int64_t periods_ = 0, calmPeriods_ = 0, pinnedPeriods_ = 0, blendPeriods_ = 0, observed_ = 0;
    std::int64_t acquirePeriods_ = 0, lockPeriods_ = 0, learnPeriods_ = 0, pinnedLimit_ = 0;
};

// The fill a loop sees. The raw fill jumps by whole bursts (a 4 ms URB = 176 frames) and, sampled by a reader whose
// period differs from the writer's, beats slowly (the phase between the two walks through a whole writer period every
// period / offset: 128 frames at 300 ppm = every 10 s, well inside the loop's bandwidth). Fed to the loop, both become
// ratio ripple, i.e. phase modulation in the converter. So the loop is fed the writer's position extrapolated to the
// reader's time instead: P(t) = r·t + c with the writer's nominal rate r; data committed at stamp s cannot have been
// produced after s, so c ≥ written − r·s for every commit and the tightest bound wins: c = max(c − decay, written −
// r·s); late wake-ups only lower the bound. The returned fill is P(now) − base: the frames the writer has produced
// by now, committed or not. It can be below the raw fill on a late wake. Undelivered frames are what
// the target P + B + J leaves room for: regulated to the target, the raw fill never falls below about P. Every commit
// gives a valid bound (a backlog delivered late is still data produced before its stamp), so the envelope needs no
// warm-up; only a writer clock off its nominal rate moves it, which the decay follows.
//
// Lost time (the writer's xrun: its device restarted after a gap, the frames of the gap were never produced) drops
// every later bound by the gap, and the max would hold the old edge for gap / decay (5 ms at 44.1 kHz: 3.7 s), the
// estimate a phantom gap above the truth: the loop runs the ring that much too low and it dries in fragments. So the
// bounds are also kept per 100 ms window. When the envelope stands more than 3 ms above the best bound of the
// last two windows, it is cut down to it. For grouped or sparse wakes the threshold is 3.5 ms and a suspect
// window stays open for another 20 ms to confirm the gap. cuts() counts confirmed changes.
//
// A reader whose ring ran dry (the writer stalled or lost time) reseeds the envelope instead of waiting for the cut:
// it restarts from the first commit made after the drop, which is past the event, so the ring primes on where the
// writer is now. Primed on the old envelope, a ring 5 ms short dried again within a window and then waited 300 ms for
// the cut. A restarted envelope can only be low (a bound from a late commit): the ring primes a little fuller, never
// short, and the max finds the edge again within a few commits.
class FillEstimator
{
public:
    // Several periods delivered in one wake can walk across a packet boundary. Their best
    // stamp over two windows can move by slightly more than the 3 ms wake jitter alone.
    static constexpr double kLostSeconds = 0.003;
    static constexpr double kGroupedLostSeconds = 0.0035;
    static constexpr std::int64_t kWindowNs = 100'000'000;
    static constexpr std::int64_t kSettleNs = 20'000'000;
    void reset() noexcept { *this = FillEstimator {}; }
    // Restart from the first commit after `produced` (written + skipped, as the writer counts them now). Until then
    // update() returns the raw fill: no frames are taken as produced but undelivered.
    void reseed(std::uint64_t produced) noexcept
    {
        primed_ = false;
        waiting_ = true;
        seedAfter_ = produced;
    }
    std::uint32_t cuts() const noexcept { return cuts_; }
    // `rawFill`: written − the reader's base; `written`/`stampNs`: the ring's last commit; `nowNs`: the reader's time;
    // `framesPerSecond`: the writer's NOMINAL rate (never the loop's own estimate: fed back, the loop would only see
    // what it already believes). A real rate up to 1000 ppm off shows as a slow drift of c, which the max follows
    // upward and the decay downward.
    // `skipped`: frames the writer dropped for want of room (MirroredRing::skip) — produced, never delivered.
    double update(double rawFill, std::uint64_t written, std::int64_t stampNs, std::int64_t nowNs,
                  double framesPerSecond, std::uint64_t skipped = 0, bool grouped = false) noexcept
    {
        if (! primed_)
        {
            if (waiting_ && written + skipped <= seedAfter_)
                return rawFill;
            waiting_ = false;
            originNs_ = stampNs;
            lastNs_ = nowNs;
        }
        const double r = framesPerSecond * 1e-9;
        r_ = r;
        // The 64-bit conversions as base::IntMath's: the same doubles, without the unit's library routines (a dozen
        // of these per period on each side cost ~400 instructions, 4 % of a master period at P 64).
        const double k = base::unsignedToDouble(skipped);
        const double delivered = base::unsignedToDouble(written);
        // The envelope lives in produced frames (delivered + skipped), where the writer's position is continuous.
        const double v = delivered + k - r * base::toDouble(stampNs - originNs_);
        const double dt = base::toDouble(nowNs - lastNs_) * 1e-9;
        lastNs_ = nowNs;
        // The decay in frames per second scales with the writer's rate (60 at 44.1 kHz = 1361 ppm, exactly as before
        // there): a fixed 60 frames/s was 625 ppm at 96 kHz and 312 at 192, slower than the clock it must follow.
        c_ = primed_ ? std::max(c_ - kDecayPerSecond * (framesPerSecond / 44100.0) * (dt > 0.0 ? dt : 0.0), v) : v;
        if (! primed_)
        {
            windowNs_ = nowNs;
            best_ = previous_ = v;
        }
        primed_ = true;
        best_ = std::max(best_, v);
        if (nowNs - windowNs_ >= kWindowNs)
        {
            const double recent = std::max(best_, previous_);
            const bool lost = c_ - recent > (grouped ? kGroupedLostSeconds : kLostSeconds) * framesPerSecond;
            // A long reader period can miss the best stamp of several USB packets.
            // Leave a suspect window open for catch-up, as for the reader clock.
            // A dry ring still re-primes immediately, independently of this check.
            if (! lost || ! grouped || nowNs - windowNs_ >= kWindowNs + kSettleNs)
            {
                if (lost)
                {
                    c_ = recent;
                    ++cuts_;
                }
                previous_ = best_;
                best_ = std::numeric_limits<double>::lowest();
                windowNs_ = nowNs;
            }
        }
        const double position = r * base::toDouble(nowNs - originNs_) + c_ - k; // back in delivered frames
        // Not clamped to the raw fill: a reader that woke late sees commits made after its own clock's `now`, and
        // counting them would put its lateness back into the fill.
        return position - (delivered - rawFill);
    }
    // The frames the writer held back just before a commit: produced by then, by the envelope, but not yet delivered.
    // `bound` = the frames it had produced (delivered + skipped) before that commit − framesPerSecond · its stamp (ns),
    // as the writer works it out at the commit (the lowest of those since the last update: the most held back). Valid
    // after an update. A reader that samples the fill once per period sees only where its own boundaries fall in the
    // writer's pattern of late commits, which at a few hundred ppm walk across it for seconds: a 256-frame device with
    // 4 ms URBs held back up to 416 frames, its fill sampled every 256 showed 262 for the whole learning second.
    double heldBack(double bound) const noexcept
    {
        return primed_ ? c_ - (bound + r_ * base::toDouble(originNs_)) : 0.0; // 0: reseeded, no envelope yet
    }

private:
    static constexpr double kDecayPerSecond = 60.0; // frames/s at 44.1 kHz: > 1000 ppm (scaled with the rate)
    std::uint32_t cuts_ = 0;
    std::uint64_t seedAfter_ = 0;        // reseeded: the envelope restarts from a commit past this
    std::int64_t originNs_ = 0, lastNs_ = 0, windowNs_ = 0;
    double c_ = 0.0, r_ = 0.0;
    double best_ = 0.0, previous_ = 0.0; // the best bound of this window and of the one before
    bool primed_ = false, waiting_ = false;
};

// The time a reader's position belongs to, for a reader that runs in bursts (a USB device thread handling several
// periods at one wake): the wake time is the same for all of them although each period plays later than the one
// before, which would show the burst as a sawtooth in the fill. The reader's position is linear in its own clock:
// T(pos) = pos / rate + c, and every period runs at or after its time, so c is the lower envelope of wake − pos / rate
// (rising by 1500 ppm of elapsed time between hits, more than any real clock offset). A wake more than 20 ms later
// than its position says is a lost stretch of time, not jitter: the clock re-anchors there. A shorter lost stretch (an
// xrun of a few ms) would take the rise seconds to follow (10 ms: 6.7 s, the clock as far behind), so, as in
// FillEstimator, the envelope also jumps up to the best of the last two 100 ms windows when that is more than 3 ms
// above it. lostNs() is how far the last update moved the clock up beyond the rise (0 for an ordinary one); a reader
// that only stalled and caught up comes back down within its catch-up, so the owner judges lost time by where the clock
// stands once that is over (SecondaryBridge: kSettleNs later), against offsetNs() before the jump.
class ReaderClock
{
public:
    static constexpr double kLostNs = FillEstimator::kLostSeconds * 1e9;
    void reset() noexcept { *this = ReaderClock {}; }
    std::int64_t lostNs() const noexcept { return lostNs_; }
    double offsetNs() const noexcept { return c_; }
    std::int64_t update(std::uint64_t position, std::int64_t wakeNs, double framesPerSecond,
                        bool grouped = false) noexcept
    {
        const double p = base::unsignedToDouble(position) * 1e9 / framesPerSecond;
        const double off = base::toDouble(wakeNs) - p;
        if (! primed_)
        {
            c_ = off;
            lastNs_ = wakeNs;
            windowNs_ = wakeNs;
            best_ = previous_ = off;
            primed_ = true;
        }
        const double dt = base::toDouble(wakeNs - lastNs_);
        lastNs_ = wakeNs;
        const double before = c_;
        c_ = std::min(c_ + kRise * (dt > 0.0 ? dt : 0.0), off);
        // Far later than any jitter: the reader lost time (an xrun, a stall); its position no longer tells the time.
        if (off - c_ > kStallNs)
            c_ = off;
        best_ = std::min(best_, off);
        if (wakeNs - windowNs_ >= kWindowNs)
        {
            const double recent = std::min(best_, previous_);
            if (recent - c_ > (grouped ? FillEstimator::kGroupedLostSeconds * 1e9 : kLostNs))
                c_ = recent;
            previous_ = best_;
            best_ = std::numeric_limits<double>::max();
            windowNs_ = wakeNs;
        }
        lostNs_ = c_ - before > kLostNs ? base::truncToSigned(c_ - before) : 0;
        return base::truncToSigned(c_ + p);
    }

private:
    static constexpr double kRise = 1.5e-3;
    static constexpr double kStallNs = 20e6;
    static constexpr std::int64_t kWindowNs = FillEstimator::kWindowNs;
    double c_ = 0.0;
    double best_ = 0.0, previous_ = 0.0; // the lowest offset of this window and of the one before
    std::int64_t lastNs_ = 0, windowNs_ = 0, lostNs_ = 0;
    bool primed_ = false;
};

// The playback ring's trim (plan §8.3): P-only on its low-passed fill error, ±50 ppm, on top of the capture ratio.
class PlaybackTrim
{
public:
    void reset(double target, double scale, double kp = 2e-4, double clamp = 50e-6) noexcept
    {
        target_ = target;
        scale_ = scale > 1.0 ? scale : 1.0;
        kp_ = kp;
        clamp_ = clamp;
        m_ = 0.0;
        primed_ = false;
    }
    void setTarget(double target) noexcept { target_ = target; }
    double target() const noexcept { return target_; }
    // More fill than target = the device should consume faster: positive trim.
    double update(double fill) noexcept
    {
        const double e = fill - target_;
        m_ = primed_ ? m_ + (e - m_) * (1.0 / 32.0) : e;
        primed_ = true;
        const double u = kp_ * m_ / scale_;
        return u > clamp_ ? clamp_ : (u < -clamp_ ? -clamp_ : u);
    }

private:
    double target_ = 0.0, scale_ = 256.0, kp_ = 2e-4, clamp_ = 50e-6, m_ = 0.0;
    bool primed_ = false;
};
} // namespace audio::bridge
