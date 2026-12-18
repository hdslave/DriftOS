// External MIDI clock follower (plan §9.3; ported from v1 PR #13 engine/midi/ClockFollower; spec SYN-011/012/013;
// NFR-004). Audio thread only, no allocation; doubles per tick / per
// block, never per sample.
//
// Input: the engine sample time of every incoming 24-PPQN tick (the tick's arrival mapped through the audio clock and
// scheduled at arrival + the fixed input latency — the same timeline as incoming notes, engine/midi/MidiInQueue.h).
//
// Counting: every F8 is exactly one tick. MIDI does not lose bytes, but it delivers them late and in bursts (a DAW
// renders its clock with its audio blocks, USB polls every few ms, the master's scheduler hiccups), so a tick is never
// inferred from a gap: the tick index is the count of F8s, and the song position follows it exactly
// (position = the position given at Start / Continue / SPP + ticks since then / 24). Timing noise moves the estimate
// of *when* a tick was, never *which* tick it was — the position cannot drift.
//
// Estimator (ours, OQ-18; the spec's "second-order PLL, ~1 s time constant"): a least-squares line through the ticks of
// the last 2 s (≤ 256 ticks, a quarter at least) — tick index → sample time. Its slope is the period P (tempo =
// 60·rate/(24·P)), its value at the newest tick the filtered tick time: the loop filter a type-2 PLL approximates,
// without the PLL's settling transient. ±1 ms random jitter: tempo within ±0.02 BPM (σ) after 2 s, phase within ≈ 0.1
// ms; burst jitter of 0…16 ms is averaged the same way (its mean is a constant latency). The jitter σ is learnt from
// the ticks the line takes in, each tick's share capped at ¾ of a period (a DAW block can be longer than a tick, a wild
// tick counts no more); the deviation limit is L = max(2 ms, 3 σ).
//
// Holds: a tick that the clock's jitter does not explain is held out of the line — still counted, assumed on the line
// meanwhile, so the position and the transport keep their course — until the clock shows where it went on:
// - a gap longer than one period plus max(0.9 period, 6 σ, 2 ms); before the jitter is measured, plus kEarlyGapSeconds
//   at least (past a DAW block and a USB poll);
// - a loss (no tick for 0.5 s, SYN-013) of a locked line shorter than kHoldAcrossSeconds: a master that stalled and
//   catches up puts its ticks back on the line; meanwhile the line is not locked (the transport keeps its rate), and if
//   they do not come back as a burst the clock went on elsewhere: a fresh line, as after any loss;
// - once the jitter is measured (2 s since the first tick, a quarter of ticks in the line): a tick off the line by more
//   than L.
// A late tick, a stall and its burst of catch-up ticks, a step in the clock's phase, ticks gone astray, extra ticks
// (the master jumping ahead), a pause, a new tempo. Bunched held ticks (under 0.45 period after the previous one) that
// are late or on the line are a burst: they only wait (up to kMaxBurstSeconds); early ones are extra ticks or a clock
// over twice as fast: they wait and count toward kMaxHeldTicks. Ticks on their way back to the line wait too; after a
// stall or a pause (the hold began kFarPeriods and kFarSeconds off the line) only those that come back at a burst's
// pace, kBurstPace a tick on average from the third step on (a clock that went on at another tempo nears the line
// slowly too). A tick back on the line (within L; max(L, ¼ period) before the jitter is measured) ends the hold and the
// line goes on as if nothing happened; a short hold was jitter, and its ticks teach the jitter estimate. Held ticks on
// both sides of the line end the hold too: no course keeps to both sides, it is jitter that grew past the estimate,
// learnt fast.
//
// The newest held ticks that lie on one line, scattered less than they are off the old one, start a fresh line on them:
// three at a period within 1.5× of the old one (a phase step, ticks gone astray, a tempo change; five within 2 quarters
// of a hold that was jitter), with the old tempo as their prior (below); five at a slower one up to kMaxStep periods,
// ten at a faster one down to 1 / kMaxFaster (a burst of extra ticks looks like a faster clock for a few ticks), on
// their own period at once. Held ticks whose line heads back clearly to the old one and reaches it within kReturnTicks
// wait: a return, not a new course. A hold that settles neither way within kMaxHeldTicks spaced ticks starts afresh on
// the newest tick with the tempo it had. A lost tick (or a phase step of about a period) is thus a tick less on the
// count, as with any receiver that counts the clock: the transport moves onto it with the new line.
//
// Fresh lines keep the tempo: a line started afresh after a hold, after a sustained deviation (below) or on a tick that
// a Start / Continue / SPP places after a gap under kHoldAcrossSeconds (the master stopped and went on, a DAW loop) has
// the period the line had as its prior, weighted like the old line's own slope but no more than kPriorSeconds of its
// own ticks, and is locked on it at once if the old line was (the transport starts and jumps on it). From kLockTicks
// ticks on, its own slope takes over when it is off the prior by more than kDropSe standard errors (of the measured
// jitter, floored at 0.1 ms, or of its own scatter if larger: the estimate lags a clock whose jitter just grew):
// another tempo. A line started on held ticks near the old line remembers it: while its own slope carries it back there
// (late ticks that come back gradually) it keeps the prior and does not teach the jitter estimate, and once it is back
// on the old line the old line goes on, its tempo from that tick.
//
// Before the jitter is measured, ticks off the line go into it (a DAW clock's spread is learnt from them), and a tempo
// change is a *sustained* deviation: the residual averaged over ~8 ticks beyond L, each tick's share capped at 4 L, so
// a single late tick moves the average by at most half the limit. The line is then refitted on its newest ticks (a
// fresh line on the next spaced tick if they bunch up: the index and the position run on), the old tempo as their
// prior.
//
// Lock: the tempo (and with it the engine's phase steering) is used from the 6th tick of a run on (kLockTicks; a run
// starts at the first tick and after a gap). The slope of a least-squares line through N evenly spaced ticks has
// σ_t·√(12 / (N(N² − 1))) of error: 1.41 σ_t for 2 ticks, 0.24 σ_t for 6. A DAW over USB (ticks 0…16 ms late, σ ≈ 3 ms)
// gives a 2-tick tempo up to 3× off at 174 BPM, a 6-tick one ≈ 5 %. Six ticks are a sixteenth: the lock comes before
// the second step. Until then the transport keeps its rate (the project tempo, or the tempo it followed before a gap).
//
// Display (SYN-012): the estimate rounded to 0.1 BPM with hysteresis — it changes only after the estimate has left
// ±0.07 BPM of the shown value for 500 ms, so a steady 160.0 shows 160.0. Nothing is shown before one quarter
// (24 ticks) of clock.
//
// Position (SYN-012 "phase locks to ticks"): setNextTickPosition(q) after Start (q = 0), Continue or SPP; without one
// (sync switched on mid-song while the unit plays, the clock back after a loss) the transport's position is adopted
// onto the tick grid (adoptPosition). ppqAt(frame) extrapolates from the fitted newest tick, so the transport is
// steered onto the clock without drift. lost(now): no tick for more than 500 ms (SYN-013).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>

namespace engine::midi_rt
{
class ClockFollower
{
public:
    static constexpr double kLostSeconds = 0.5;     // SYN-013
    static constexpr double kHysteresisBpm = 0.07;  // display
    static constexpr double kHysteresisSeconds = 0.5;
    static constexpr double kWindowSeconds = 2.0;
    static constexpr int kMaxTicks = 256;           // power of two
    static constexpr int kRefitTicks = 3;           // the newest ticks kept when the tempo changed (all deviating)
    static constexpr int kLockTicks = 6;            // ticks of a run before its tempo is used (above)
    static constexpr double kResidualCap = 4.0;     // × the deviation limit: one tick's share of the average (above)
    static constexpr int kBreakTicks = 24;          // ticks of a line before its deviations are held (and kept)
    static constexpr int kMaxHeldTicks = 10;        // spaced ticks held after a break before a fresh line
    static constexpr double kHoldAcrossSeconds = 2.0; // a loss shorter than this is held too (the line may go on)
    static constexpr double kEarlyGapSeconds = 0.055; // a break before the jitter is measured: past a DAW block
    static constexpr int kMaxHeldTotal = 1024;        // all ticks held, catch-up bursts included (a bound only)
    static constexpr double kMinBpm = 10.0, kMaxBpm = 999.0; // a fitted period outside is noise (two ticks in a burst)

    void prepare(double sampleRate) noexcept;
    void reset() noexcept; // forget the clock (source change, port change)

    // ---- audio thread ----
    void onTick(double sampleTime) noexcept;
    void onTick(std::int64_t sampleTime) noexcept { onTick(static_cast<double>(sampleTime)); }
    // Per block: the display hysteresis runs on block time.
    void updateDisplay(std::int64_t now) noexcept;
    // The position (quarters) of the next tick: Start (0), Continue (where the transport paused), SPP.
    void setNextTickPosition(double quarters) noexcept
    {
        pendingPpq_ = quarters;
        pending_ = true;
    }
    // Forget the position (Stop, or the transport stopped by the unit itself); a pending one is kept unless `all`.
    void clearPosition(bool all = true) noexcept
    {
        hasPosition_ = false;
        if (all)
            pending_ = false;
    }
    // No Start / SPP told us where the clock is: the newest tick is at `quarters` (the transport's own position there,
    // rounded to the tick grid), so from now on the transport keeps its bars and is phase-locked to the ticks.
    void adoptPosition(double quarters) noexcept;

    // ---- reads ----
    double tempo() const noexcept;        // BPM of the estimate, 0 = none yet
    // Before the lock: the tempo of a run's first ticks (3 at least) when they agree, every gap within kEarlyAgree of
    // the others (a clean clock, DIN). 0 when they do not (a jittery clock waits for the lock), and once locked.
    double earlyTempo() const noexcept;
    static constexpr double kEarlyAgree = 0.06;
    double displayTempo() const noexcept { return display_; } // 0.1 BPM grid, 0 = nothing to show yet
    bool lost(std::int64_t now) const noexcept;               // > 500 ms without a tick (or never a tick)
    bool locked() const noexcept { return run_ >= kLockTicks && period_ > 0.0 && ! lossHold_; }
    // The line still rests mostly on the previous run's tempo: a fresh line after a restart, until its own ticks show
    // another tempo (the prior is dropped) or outweigh it (within kPriorSeconds of ticks).
    bool onPrior() const noexcept { return priorWeight_ > 0.0 && sxx_ < priorWeight_; }
    double framesPerTick() const noexcept { return period_; }
    double lastTickTime() const noexcept { return last_; }    // fitted
    std::int64_t ticks() const noexcept { return ticks_; }
    std::uint64_t reacquisitions() const noexcept { return reacquire_; }
    double pendingPosition() const noexcept { return pendingPpq_; } // the next tick's, while positionPending()
    double jitterFrames() const noexcept;                     // RMS deviation of the ticks from the line
    bool hasPosition() const noexcept { return hasPosition_ && locked(); } // and ppqAt() can extrapolate
    // The clock's position is known (counted since a Start / Continue / SPP, or adopted), locked or not: lastTickPpq()
    // is valid. A gap in the ticks, clearPosition() or reset() ends it.
    bool positionKnown() const noexcept { return hasPosition_ && count_ > 0; }
    bool positionPending() const noexcept { return pending_; }
    // The clock's position (quarters) of the newest tick, and at engine frame `frame` (extrapolated from the fitted
    // newest tick).
    double lastTickPpq() const noexcept { return posBase_ + static_cast<double>(index_ - posIndex_) / 24.0; }
    double ppqAt(double frame) const noexcept { return lastTickPpq() + (frame - last_) / (24.0 * period_); }

private:
    static constexpr int kDecideTicks = 3;   // held ticks on one line at a period near the old one: a new course
    static constexpr int kSlowTicks = 5;     // ... at a slower one further off
    static constexpr int kRecordTicks = 10;  // ... at a faster one (the held ticks recorded)
    static constexpr double kNearStep = 1.5; // × the period either way: near the old one
    static constexpr double kMaxStep = 6.0, kMaxFaster = 4.0; // the furthest courses: 6 periods, a quarter of one
    static constexpr double kMinStep = 0.45; // × the period: a held tick this soon after the previous one is bunched
    static constexpr int kReturnTicks = 192; // held ticks heading back to the line wait if they reach it this soon
    static constexpr double kMaxBurstSeconds = 1.0; // a burst of owed ticks lasts no longer (a bound only)
    static constexpr double kFarPeriods = 4.0, kFarSeconds = 0.25; // a hold that begins this far off: a stall, a pause
    static constexpr double kBurstPace = 0.4;    // × the period a tick: held ticks of one coming back as a burst does
    static constexpr int kFoldTicks = 8;         // held residuals learnt as jitter when the hold ends on the line
    static constexpr double kPriorSeconds = 0.5; // a fresh line's prior weighs at most this much of its own ticks
    static constexpr double kDropSe = 4.0;       // standard errors: its own slope off the prior is another tempo
    static constexpr double kJitterCap = 0.75;   // × the period: one tick's share of the jitter estimate

    void restart(double t) noexcept;
    // A fresh line at `t` on the current period (above); `remember`: the old line too (a return keeps the tempo).
    void restartKeepingTempo(double t, bool remember = false) noexcept;
    void restartOnHeld(int n, bool withPrior, bool remember) noexcept; // through the newest n recorded held ticks
    // The newest n held ticks agree on a new course of lo…hi periods (above): 1; they head back to the old line: −1.
    int settles(int n, double lo, double hi) const noexcept;
    void keepPrior(double weight, bool lock) noexcept; // the period so far is the fresh line's prior (above)
    double breakGap() const noexcept;                  // frames: a gap longer than this is a break (above)
    double limit() const noexcept;                     // frames: the deviation limit (above)
    void bend(double mx, double mt, double sxx, double sxt) noexcept; // a ramp's curvature, when clear (fit())
    static constexpr double kBendSe = 5.0;  // standard errors: a curvature this clear is a ramp, not jitter
    static constexpr double kMaxBend = 0.1; // × the period: the most a ramp's end may differ from the window's mean
    bool mature(double t) const noexcept;              // the jitter is measured and the line predicts (above)
    bool hold(double t, double spacing, bool first, bool settled, bool loss) noexcept; // false: back on the line
    void learn(double r, double rate = 1.0 / 32.0) noexcept;                           // the jitter estimate
    void fit() noexcept;
    std::size_t slot(int i) const noexcept { return static_cast<std::size_t>((head_ + i) & (kMaxTicks - 1)); }

    double sampleRate_ = base::kEngineRate;
    std::array<double, kMaxTicks> t_ {}; // tick times (frames), ring, oldest at head_
    std::array<double, kMaxTicks> x_ {}; // tick index relative to origin_
    int head_ = 0, count_ = 0;
    int run_ = 0;                         // ticks since the run started (restart()), saturating at kLockTicks
    std::int64_t index_ = 0, origin_ = 0; // newest tick's index (= ticks counted); index of the fit's x = 0
    double lastRaw_ = 0.0, last_ = 0.0, period_ = 0.0;
    double residualAvg_ = 0.0, residualVar_ = 0.0;
    double sxx_ = 0.0;        // the fit's Σ(x − x̄)²: the information of its slope
    double sigmaFrom_ = -1.0; // the first tick's time since reset(): the jitter is learnt from then on
    std::int64_t ticks_ = 0;
    double display_ = 0.0;
    std::int64_t outsideSince_ = -1;
    double posBase_ = 0.0, pendingPpq_ = 0.0; // position of tick posIndex_; of the next tick when pending_
    std::int64_t posIndex_ = 0;
    bool hasPosition_ = false, pending_ = false;
    std::uint64_t reacquire_ = 0;
    // A break (above): the ticks since it are held out of the line until the clock settles.
    bool holding_ = false;
    int held_ = 0, spaced_ = 0; // ticks held since the break; of them, the ones not bunched up
    double heldOff_ = 0.0;      // the previous held tick's distance from the line
    int recorded_ = 0;          // the newest spaced held ticks (≤ kRecordTicks)
    std::array<double, kRecordTicks> recT_ {}, recR_ {};
    std::array<std::int64_t, kRecordTicks> recX_ {};
    int folded_ = 0;                   // held residuals to learn as jitter if the hold ends on the line
    int heldSides_ = 0;                // the held ticks were late (1), early (2), both (3)
    std::int64_t lastJitterHold_ = -1; // the tick a hold last ended back on the line (−1: none since reset)
    bool lossHold_ = false;            // the hold began after a loss: only a burst of owed ticks goes back on the line
    double holdFrom_ = 0.0;            // the time of the hold's first tick
    bool holdFar_ = false;             // it began far off the line (kFarPeriods)
    double holdOff0_ = 0.0;            // its first tick's distance from the line
    int farSteps_ = 0;                 // its held ticks not bunched up
    std::array<double, kFoldTicks> fold_ {};
    double provisional_ = 0.0; // > 0: the line began on a bunched tick; the next spaced one begins it (its period)
    int provisionalTicks_ = 0; // bunched ticks skipped so (bounded: a clock that is simply faster now)
    double prior_ = 0.0;       // a fresh line's prior period (the tempo it had), weighted priorWeight_ in the fit
    double priorWeight_ = 0.0; // 0: none (dropped once the line's own ticks show another tempo)
    bool hasOld_ = false;      // the line restarted on held ticks: the old line, for a return (fit())
    double oldAt_ = 0.0;       // the old line's time of tick oldIndex_
    double oldLimit_ = 0.0;    // the deviation limit then
    double oldWeight_ = 0.0;   // the old line's slope weight then
    std::int64_t oldIndex_ = 0;
};
} // namespace engine::midi_rt
