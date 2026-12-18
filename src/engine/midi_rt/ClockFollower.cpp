#include "engine/midi_rt/ClockFollower.h"

#include <cmath>

namespace engine::midi_rt
{
void ClockFollower::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    reset();
}

void ClockFollower::reset() noexcept
{
    head_ = count_ = run_ = 0;
    index_ = origin_ = 0;
    lastRaw_ = last_ = period_ = 0.0;
    residualAvg_ = 0.0;
    residualVar_ = 1.0e-6 * sampleRate_ * sampleRate_; // (1 ms)²: no jitter measured yet
    sxx_ = 0.0;
    sigmaFrom_ = -1.0;
    ticks_ = 0;
    display_ = 0.0;
    outsideSince_ = -1;
    posBase_ = pendingPpq_ = 0.0;
    posIndex_ = 0;
    hasPosition_ = pending_ = false;
    reacquire_ = 0;
    holding_ = false;
    held_ = spaced_ = recorded_ = folded_ = 0;
    provisional_ = 0.0;
    provisionalTicks_ = 0;
    prior_ = priorWeight_ = 0.0;
    lastJitterHold_ = -1;
    lossHold_ = false;
    holdFrom_ = 0.0;
}

void ClockFollower::restart(double t) noexcept
{
    // A new line from this tick on (first tick, or after a gap): the index and the position run on.
    head_ = 0;
    count_ = 1;
    run_ = 1;
    origin_ = index_;
    t_[0] = t;
    x_[0] = 0.0;
    residualAvg_ = 0.0;
    lastRaw_ = last_ = t;
    period_ = prior_ = priorWeight_ = provisional_ = sxx_ = 0.0;
    holding_ = hasOld_ = lossHold_ = false;
}

void ClockFollower::keepPrior(double weight, bool lock) noexcept
{
    // Weighed like the old line's own slope, but no more than a line of kPriorSeconds of ticks: its own ticks outweigh
    // it within that time (a tempo that drifts, a ramp), whatever the old line's length. Locked on it at once only if
    // the old line was (else from kLockTicks ticks on, as any line).
    const double n = period_ > 0.0 ? kPriorSeconds * sampleRate_ / period_ : 1.0;
    const double cap = n * (n * n - 1.0) / 12.0;
    prior_ = period_;
    priorWeight_ = std::fmax(1.0, std::fmin(weight, cap));
    run_ = lock ? kLockTicks : (count_ < kLockTicks ? count_ : kLockTicks);
}

void ClockFollower::restartKeepingTempo(double t, bool remember) noexcept
{
    const double p = period_, w = sxx_ + priorWeight_;
    const bool lock = locked();
    const double at = last_;
    restart(t);
    period_ = p;
    keepPrior(w, lock);
    if (remember)
    {
        oldAt_ = at;
        oldIndex_ = index_;
        oldLimit_ = limit();
        oldWeight_ = w;
        hasOld_ = true;
    }
}

void ClockFollower::restartOnHeld(int n, bool withPrior, bool remember) noexcept
{
    // The newest n recorded held ticks agree on a line: the clock goes on there. Near the old period, the period it had
    // is their prior (fit()): the same (a phase step, ticks gone astray) keeps it, another (a new tempo) is taken. Far
    // off, their own period at once.
    const double p = period_, w = sxx_ + priorWeight_;
    const bool lock = locked();
    const double at = last_;
    const int o = recorded_ - n;
    head_ = 0;
    count_ = n;
    origin_ = recX_[static_cast<std::size_t>(o)];
    for (int i = 0; i < n; ++i)
    {
        t_[static_cast<std::size_t>(i)] = recT_[static_cast<std::size_t>(o + i)];
        x_[static_cast<std::size_t>(i)] = static_cast<double>(recX_[static_cast<std::size_t>(o + i)] - origin_);
    }
    residualAvg_ = 0.0;
    lastRaw_ = recT_[static_cast<std::size_t>(recorded_ - 1)];
    holding_ = lossHold_ = false;
    provisional_ = 0.0;
    period_ = p;
    if (withPrior)
    {
        keepPrior(w, lock);
        oldAt_ = at;
        oldIndex_ = index_;
        oldLimit_ = limit();
        oldWeight_ = w;
        hasOld_ = remember; // a return to the old line keeps the tempo (not after a pause: the old line is gone)
    }
    else
    {
        prior_ = priorWeight_ = 0.0;
        hasOld_ = false;
        run_ = n < kLockTicks ? n : kLockTicks;
    }
    ++reacquire_;
    fit();
}

double ClockFollower::limit() const noexcept
{
    return std::fmax(0.002 * sampleRate_, 3.0 * std::sqrt(residualVar_));
}

double ClockFollower::breakGap() const noexcept
{
    const double sigma = std::sqrt(residualVar_);
    return period_ + std::fmax(0.9 * period_, std::fmax(6.0 * sigma, 0.002 * sampleRate_));
}

bool ClockFollower::mature(double t) const noexcept
{
    return locked() && sigmaFrom_ >= 0.0 && t - sigmaFrom_ >= kWindowSeconds * sampleRate_ && count_ >= kBreakTicks;
}

void ClockFollower::learn(double r, double rate) noexcept
{
    const double rc = std::fmin(std::fabs(r), kJitterCap * period_); // one wild tick does not blow up the jitter
    residualVar_ += (rc * rc - residualVar_) * rate;
}

void ClockFollower::adoptPosition(double quarters) noexcept
{
    posBase_ = std::nearbyint(quarters * 24.0) / 24.0;
    posIndex_ = index_;
    hasPosition_ = true;
}

void ClockFollower::fit() noexcept
{
    // Least squares through (x_i, t_i), centred (doubles: sums of a few hundred values, no cancellation trouble).
    double mx = 0.0, mt = 0.0;
    for (int i = 0; i < count_; ++i)
    {
        mx += x_[slot(i)];
        mt += t_[slot(i)];
    }
    mx /= count_;
    mt /= count_;
    double sxx = 0.0, sxt = 0.0;
    for (int i = 0; i < count_; ++i)
    {
        const double dx = x_[slot(i)] - mx;
        sxx += dx * dx;
        sxt += dx * (t_[slot(i)] - mt);
    }
    sxx_ = sxx;
    if (priorWeight_ > 0.0 && count_ >= kLockTicks && sxx > 0.0)
    {
        // The line's own ticks against its prior: a slope off by more than kDropSe standard errors is another tempo.
        const double own = sxt / sxx;
        double s = std::fmax(std::sqrt(residualVar_), 1.0e-4 * sampleRate_);
        {
            // The line's own scatter, if larger (the estimate lags a clock whose jitter just grew).
            double see = 0.0;
            for (int i = 0; i < count_; ++i)
            {
                const double e = t_[slot(i)] - mt - own * (x_[slot(i)] - mx);
                see += e * e;
            }
            s = std::fmax(s, std::sqrt(see / static_cast<double>(count_ - 2)));
        }
        // A line restarted on held ticks that its own slope carries back to the old line is a return (late ticks
        // coming back gradually): it keeps the tempo until it has crossed the old line.
        bool back = false;
        if (hasOld_)
        {
            const double at = mt + prior_ * (static_cast<double>(index_ - origin_) - mx);
            const double off = at - (oldAt_ + prior_ * static_cast<double>(index_ - oldIndex_));
            if (count_ >= kBreakTicks)
                hasOld_ = false; // long enough a line of its own
            else
                back = (own - prior_) * off < 0.0;
        }
        if (! back && std::fabs(own - prior_) > kDropSe * s / std::sqrt(sxx))
        {
            priorWeight_ = 0.0;
            hasOld_ = false;
            run_ = count_ < kLockTicks ? count_ : kLockTicks; // its tempo is used from kLockTicks ticks on
        }
    }
    const double minPeriod = 60.0 * sampleRate_ / (24.0 * kMaxBpm), maxPeriod = 60.0 * sampleRate_ / (24.0 * kMinBpm);
    if (priorWeight_ > 0.0)
        period_ = (sxt + priorWeight_ * prior_) / (sxx + priorWeight_);
    else if (sxx > 0.0)
    {
        const double p = sxt / sxx;
        if (p >= minPeriod && p <= maxPeriod)
            period_ = p;
    }
    if (period_ > 0.0)
        last_ = mt + period_ * (static_cast<double>(index_ - origin_) - mx);
    else
        last_ = lastRaw_;
    if (priorWeight_ <= 0.0 && count_ >= kBreakTicks && period_ > 0.0)
        bend(mx, mt, sxx, sxt);
}

void ClockFollower::bend(double mx, double mt, double sxx, double sxt) noexcept
{
    // A tempo ramp: a straight line through 2 s of ticks lags it (its slope is the window's mean tempo, its end the
    // window's middle bent forward). A curvature the ticks show clearly (kBendSe standard errors, so a steady clock's
    // jitter almost never does) is fitted too: the period and the newest tick are then the curve's at its end.
    double m2 = 0.0;
    for (int i = 0; i < count_; ++i)
    {
        const double dx = x_[slot(i)] - mx;
        m2 += dx * dx;
    }
    m2 /= count_;
    double sxu = 0.0, suu = 0.0, sut = 0.0;
    for (int i = 0; i < count_; ++i)
    {
        const double dx = x_[slot(i)] - mx, u = dx * dx - m2;
        sxu += dx * u;
        suu += u * u;
        sut += u * (t_[slot(i)] - mt);
    }
    const double det = sxx * suu - sxu * sxu;
    if (! (det > 0.0))
        return;
    const double b = (sxt * suu - sut * sxu) / det, c = (sut * sxx - sxt * sxu) / det;
    double see = 0.0;
    for (int i = 0; i < count_; ++i)
    {
        const double dx = x_[slot(i)] - mx;
        const double e = t_[slot(i)] - mt - b * dx - c * (dx * dx - m2);
        see += e * e;
    }
    const double s = std::sqrt(see / static_cast<double>(count_ - 3));
    const double seC = s * std::sqrt(sxx / det);
    if (! (std::fabs(c) > kBendSe * seC))
        return;
    const double xn = static_cast<double>(index_ - origin_) - mx;
    const double p = b + 2.0 * c * xn;
    const double minPeriod = 60.0 * sampleRate_ / (24.0 * kMaxBpm), maxPeriod = 60.0 * sampleRate_ / (24.0 * kMinBpm);
    if (! (p >= minPeriod && p <= maxPeriod) || std::fabs(p - period_) > kMaxBend * period_)
        return;
    period_ = p;
    last_ = mt + b * xn + c * (xn * xn - m2);
}

int ClockFollower::settles(int n, double lo, double hi) const noexcept
{
    // The newest n recorded held ticks: on one line (their distances from the old line, a + b·index, within the
    // jitter, scattered less than they are off the old line), their period between lo and hi periods? −1: their line
    // heads back to the old one, clearly and soon (a return, not a course).
    if (recorded_ < n)
        return 0;
    const int o = recorded_ - n;
    const auto at = [&](int i) { return static_cast<std::size_t>(o + i); };
    double mx = 0.0, mr = 0.0;
    for (int i = 0; i < n; ++i)
    {
        mx += static_cast<double>(recX_[at(i)] - recX_[at(0)]);
        mr += recR_[at(i)];
    }
    mx /= n;
    mr /= n;
    double sxx = 0.0, sxr = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double dx = static_cast<double>(recX_[at(i)] - recX_[at(0)]) - mx;
        sxx += dx * dx;
        sxr += dx * (recR_[at(i)] - mr);
    }
    const double b = sxx > 0.0 ? sxr / sxx : 0.0;
    const double s = std::fmax(std::sqrt(residualVar_), 1.0e-4 * sampleRate_);
    const double newest = mr + b * (static_cast<double>(recX_[at(n - 1)] - recX_[at(0)]) - mx);
    if (b * newest < 0.0 && std::fabs(b) > 2.0 * s / std::sqrt(sxx) && std::fabs(newest / b) <= kReturnTicks)
        return -1;
    double worst = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double dx = static_cast<double>(recX_[at(i)] - recX_[at(0)]) - mx;
        worst = std::fmax(worst, std::fabs(recR_[at(i)] - mr - b * dx));
    }
    const double tol = std::fmax(3.0 * std::sqrt(residualVar_), 0.0005 * sampleRate_);
    if (worst > tol || 3.0 * worst > std::fabs(mr) + std::fabs(b) * mx)
        return 0; // not on one line, or scattered as much as they are off the old one (jitter that grew)
    const double step = (recT_[at(n - 1)] - recT_[at(0)]) / static_cast<double>(recX_[at(n - 1)] - recX_[at(0)]);
    const double minPeriod = 60.0 * sampleRate_ / (24.0 * kMaxBpm);
    if (step < lo * period_ || step > hi * period_ || step < minPeriod)
        return 0;
    return 1;
}

bool ClockFollower::hold(double t, double spacing, bool first, bool settled, bool loss) noexcept
{
    // A break (see the header): the ticks are held out of the line, and counted, until the clock settles.
    const double lim = limit();
    const double r = t - (last_ + period_); // from the line (last_: the line at the previous tick)
    if (first)
    {
        holding_ = true;
        lossHold_ = loss;
        held_ = spaced_ = recorded_ = folded_ = heldSides_ = 0;
        holdFrom_ = t;
        holdFar_ = std::fabs(r) > std::fmax(kFarPeriods * period_, kFarSeconds * sampleRate_);
        heldOff_ = holdOff0_ = std::fabs(r);
        farSteps_ = 0;
    }
    ++held_;
    const bool bunched = spacing < kMinStep * period_;
    const bool ahead = r < -lim;                        // early: extra ticks, or a faster clock
    const bool catchUp = ! first && bunched && ! ahead; // a burst of the ticks a stall held back
    const double onLine = settled ? lim : std::fmax(lim, 0.25 * period_);
    if (! first && ! catchUp && std::fabs(r) <= onLine)
    {
        holding_ = lossHold_ = false; // back on the line: it goes on, this tick joins it
        lastJitterHold_ = index_;
        // A short hold was jitter after all (a late tick): its ticks are learnt.
        if (settled && held_ <= kDecideTicks)
            for (int i = 0; i < folded_; ++i)
                learn(fold_[static_cast<std::size_t>(i)], 1.0 / 16.0);
        return false;
    }
    const double margin = std::fmax(0.5 * lim, 0.001 * sampleRate_);
    // On its way back to the line: nearer than the tick before it, or than the oldest recorded one. After a stall or
    // a pause (the hold began far off the line) only at a burst's pace: a clock that went on at another tempo nears
    // the line slowly too.
    // (The pace since the hold began, from its third step on: a DAW renders a burst with its blocks, one step of it
    // can be slow, even away from the line.)
    if (holdFar_ && ! first && ! bunched)
        ++farSteps_;
    const bool returning = ! first && ! catchUp && ! bunched &&
                           (holdFar_ ? farSteps_ < 3 || holdOff0_ - std::fabs(r) >= kBurstPace * period_ * (held_ - 1)
                                     : (std::fabs(r) < heldOff_ - margin ||
                                        (recorded_ > 0 && std::fabs(r) < std::fabs(recR_[0]) - margin)));
    if (lossHold_ && ! first && ! catchUp && ! returning)
    {
        // After a loss, only the ticks owed (a burst, on its way back) put the clock back on its line; else it went on
        // elsewhere: a fresh line from this tick, as from any loss (its tempo from kLockTicks ticks on).
        restart(t);
        ++reacquire_;
        return true;
    }
    if (! catchUp)
        heldOff_ = std::fabs(r); // the bunched ticks of a burst say nothing of the course
    lastRaw_ = t;
    last_ += period_; // on the line meanwhile: the position and the transport keep their course
    if (held_ > kMaxHeldTotal || (catchUp && t - holdFrom_ > kMaxBurstSeconds * sampleRate_))
    {
        restartKeepingTempo(t, false); // no burst lasts so long (a bound only)
        ++reacquire_;
        return true;
    }
    if (catchUp || (bunched && ! ahead))
        return true; // a burst (also the tick a hold starts on): no course to read from it
    if (bunched)
    {
        // Bunched and early: extra ticks, or a clock more than twice as fast. No course to read from them, but they
        // count: a faster clock ends the hold within kMaxHeldTicks, on a fresh line that finds its tempo.
        if (++spaced_ > kMaxHeldTicks)
        {
            restartKeepingTempo(t, false);
            ++reacquire_;
        }
        return true;
    }
    if (recorded_ == kRecordTicks)
    {
        for (int i = 1; i < kRecordTicks; ++i)
        {
            recX_[static_cast<std::size_t>(i - 1)] = recX_[static_cast<std::size_t>(i)];
            recT_[static_cast<std::size_t>(i - 1)] = recT_[static_cast<std::size_t>(i)];
            recR_[static_cast<std::size_t>(i - 1)] = recR_[static_cast<std::size_t>(i)];
        }
        --recorded_;
    }
    recX_[static_cast<std::size_t>(recorded_)] = index_;
    recT_[static_cast<std::size_t>(recorded_)] = t;
    recR_[static_cast<std::size_t>(recorded_)] = r;
    ++recorded_;
    if (folded_ < kFoldTicks && std::fabs(r) <= 4.0 * lim)
        fold_[static_cast<std::size_t>(folded_++)] = r;
    heldSides_ |= r > 0.0 ? 1 : 2;
    if (heldSides_ == 3 && settled)
    {
        // Held ticks on both sides of the line: no course (a step, a stall, a return, a new tempo all keep to one
        // side) but jitter that grew past the estimate. It is learnt, and this tick joins the line.
        for (int i = 0; i < folded_; ++i)
            learn(fold_[static_cast<std::size_t>(i)], 0.125);
        holding_ = false;
        lastJitterHold_ = index_;
        lastRaw_ = t - spacing; // the line takes this tick in below, from where it was
        last_ -= period_;
        return false;
    }
    if (returning)
        return true; // waits (no spaced tick, no decision)
    ++spaced_;
    {
        // The newest held ticks agree on a new course: three at a period near the old one (a phase step, ticks gone
        // astray, a tempo change; five within 2 quarters of a hold that was jitter: the clock is jittery now), five
        // at a slower one, kRecordTicks at a faster one (a burst of extra ticks looks like a faster clock for a few
        // ticks).
        const bool jittery = lastJitterHold_ >= 0 && index_ - lastJitterHold_ < 2 * kBreakTicks;
        const int nearTicks = jittery ? kSlowTicks : kDecideTicks;
        const int near = settles(nearTicks, 1.0 / kNearStep, kNearStep);
        if (near < 0)
        {
            --spaced_; // heading back to the old line, reaching it soon: a return, it waits
            return true;
        }
        if (near > 0)
        {
            restartOnHeld(nearTicks, true, ! holdFar_);
            return true;
        }
        if (near == 0 && settles(kSlowTicks, kNearStep, kMaxStep) > 0)
        {
            restartOnHeld(kSlowTicks, false, false);
            return true;
        }
        if (near == 0 && settles(kRecordTicks, 1.0 / kMaxFaster, 1.0 / kNearStep) > 0)
        {
            restartOnHeld(kRecordTicks, false, false);
            return true;
        }
    }
    if (spaced_ > kMaxHeldTicks)
    {
        restartKeepingTempo(t, ! holdFar_); // it settled neither way: a fresh line, the tempo it had
        ++reacquire_;
    }
    return true;
}

void ClockFollower::onTick(double t) noexcept
{
    ++ticks_;
    ++index_;
    if (sigmaFrom_ < 0.0)
        sigmaFrom_ = t;
    const double lostGap = kLostSeconds * sampleRate_;
    const double since = t - lastRaw_;
    const bool jumped = count_ == 0 || t < lastRaw_ - lostGap || since > kHoldAcrossSeconds * sampleRate_;
    const bool lostNow = ! jumped && since > lostGap;
    if ((jumped || lostNow) && count_ > 0)
        hasPosition_ = false; // ticks went missing: the count no longer says where the clock is (re-adopted)
    const bool placed = pending_; // a Start / Continue / SPP gives this tick its position
    if (pending_)
    {
        posBase_ = pendingPpq_;
        posIndex_ = index_;
        hasPosition_ = true;
        pending_ = false;
    }
    if (jumped || (lostNow && ! locked()))
    {
        // First tick, a long pause of the clock (a shorter loss of a locked line is held: below), or the timeline
        // jumped (device restart). A stalled master may follow with a burst of the ticks it owes: the line begins on
        // the first tick spaced like the clock (provisional_).
        const double p = period_;
        const bool had = count_ > 0;
        restart(t);
        provisional_ = had && p > 0.0 && ! placed ? p : 0.0;
        provisionalTicks_ = 0;
        return;
    }
    if (t < lastRaw_)
        t = lastRaw_; // never before the previous tick (two ticks in one read, an anchor re-sync)
    const double spacing = t - lastRaw_;
    if (provisional_ > 0.0)
    {
        // A fresh line that began on a bunched tick (the re-lock below): it begins on the first tick spaced like the
        // clock instead.
        const double p = provisional_;
        const bool bunched = spacing < 0.5 * p && ++provisionalTicks_ < kMaxHeldTotal / 16; // two beats at most
        restart(t);
        provisional_ = bunched ? p : 0.0;
        return;
    }
    const bool settled = mature(t);
    const double lim = limit();
    const bool gapped =
        period_ > 0.0 &&
        (lostNow || spacing > (settled ? breakGap() : std::fmax(breakGap(), period_ + kEarlyGapSeconds * sampleRate_)));
    if (placed && gapped)
    {
        // A Start / Continue / SPP after a gap (the master stopped and went on, or looped): its position is given, the
        // line starts afresh on this tick, on the tempo it had once it was locked.
        if (locked())
            restartKeepingTempo(t);
        else
            restart(t);
        return;
    }
    if (period_ > 0.0 && (holding_ || gapped || (settled && std::fabs(t - (last_ + period_)) > lim)))
    {
        if (hold(t, spacing, ! holding_, settled, lostNow))
            return;
    }
    if (period_ > 0.0)
    {
        // Deviation from the line; only a sustained one is a tempo change (a late tick is jitter: it is counted once).
        const double r = t - (last_ + period_);
        const double cap = kResidualCap * lim; // one tick moves the average by at most half the limit
        residualAvg_ += ((r > cap ? cap : (r < -cap ? -cap : r)) - residualAvg_) * 0.125;
        if (std::fabs(residualAvg_) > lim && priorWeight_ <= 0.0) // a line on a prior: its own slope decides (fit())
        {
            ++reacquire_;
            const double p = period_, w = sxx_;
            const bool lock = locked();
            while (count_ > kRefitTicks - 1)
            {
                head_ = (head_ + 1) & (kMaxTicks - 1);
                --count_;
            }
            residualAvg_ = 0.0;
            // Kept ticks bunched up (the master jumped ahead): no line through them, a fresh one from this tick.
            const double newest = t_[slot(count_ - 1)], before = count_ > 1 ? t_[slot(count_ - 2)] : newest - period_;
            if (t - newest < 0.5 * period_ || newest - before < 0.5 * period_)
            {
                restart(t);
                provisional_ = t - newest < 0.5 * p ? p : 0.0; // this tick bunched too: the next one starts the line
                provisionalTicks_ = 0;
                return;
            }
            period_ = p;
            keepPrior(w, lock); // the tempo it had, until the kept ticks and the next show another (fit())
        }
        else if (! hasOld_)
            learn(r); // (a line on its way back to the old one takes in a course, not jitter)
    }
    // Append; drop what is older than the window (or beyond the ring).
    if (count_ == kMaxTicks)
    {
        head_ = (head_ + 1) & (kMaxTicks - 1);
        --count_;
    }
    t_[slot(count_)] = t;
    x_[slot(count_)] = static_cast<double>(index_ - origin_);
    ++count_;
    while (count_ > kBreakTicks && t - t_[slot(0)] > kWindowSeconds * sampleRate_) // a quarter at least (a long hold)
    {
        head_ = (head_ + 1) & (kMaxTicks - 1);
        --count_;
    }
    lastRaw_ = t;
    if (run_ < kLockTicks)
        ++run_;
    fit();
    if (hasOld_ && std::fabs(last_ - (oldAt_ + prior_ * static_cast<double>(index_ - oldIndex_))) <= oldLimit_)
    {
        // A line restarted on held ticks is back on the old line: what it began on was no course (late ticks that came
        // back). The old line goes on: its tempo, from this tick (the ticks of the detour are dropped).
        const double p = prior_, w = oldWeight_;
        restart(t);
        period_ = p;
        keepPrior(w, true);
    }
}

double ClockFollower::tempo() const noexcept
{
    return locked() ? 60.0 * sampleRate_ / (24.0 * period_) : 0.0;
}

double ClockFollower::earlyTempo() const noexcept
{
    if (locked() || run_ < 3 || count_ < 3 || holding_ || lossHold_ || provisional_ > 0.0 || ! (period_ > 0.0))
        return 0.0;
    const int n = count_ < run_ ? count_ : run_;
    double lo = 0.0, hi = 0.0;
    for (int i = count_ - n + 1; i < count_; ++i)
    {
        const double g = t_[slot(i)] - t_[slot(i - 1)];
        lo = i == count_ - n + 1 ? g : std::fmin(lo, g);
        hi = i == count_ - n + 1 ? g : std::fmax(hi, g);
    }
    if (! (lo > 0.0) || hi > lo * (1.0 + kEarlyAgree) || period_ < lo || period_ > hi)
        return 0.0;
    return 60.0 * sampleRate_ / (24.0 * period_);
}

double ClockFollower::jitterFrames() const noexcept { return std::sqrt(residualVar_); }

bool ClockFollower::lost(std::int64_t now) const noexcept
{
    return count_ == 0 || static_cast<double>(now) - lastRaw_ > kLostSeconds * sampleRate_;
}

void ClockFollower::updateDisplay(std::int64_t now) noexcept
{
    const double est = tempo();
    if (est <= 0.0 || ticks_ < 24)
    {
        if (ticks_ == 0)
            display_ = 0.0;
        outsideSince_ = -1;
        return;
    }
    const double rounded = std::nearbyint(est * 10.0) / 10.0;
    if (display_ <= 0.0)
    {
        display_ = rounded;
        outsideSince_ = -1;
        return;
    }
    if (std::fabs(est - display_) <= kHysteresisBpm)
    {
        outsideSince_ = -1;
        return;
    }
    if (outsideSince_ < 0)
        outsideSince_ = now;
    else if (static_cast<double>(now - outsideSince_) >= kHysteresisSeconds * sampleRate_)
    {
        display_ = rounded;
        outsideSince_ = -1;
    }
}
} // namespace engine::midi_rt
