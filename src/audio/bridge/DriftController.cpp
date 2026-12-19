#include "audio/bridge/DriftController.h"

#include <cmath>

namespace audio::bridge
{
namespace
{
std::int64_t periodsIn(double seconds, int period, double rate) noexcept
{
    return static_cast<std::int64_t>(seconds * rate / (period > 0 ? period : 1) + 0.5);
}
double clampTo(double x, double limit) noexcept { return x > limit ? limit : (x < -limit ? -limit : x); }
} // namespace

void DriftController::reset(int masterPeriod, double masterRate, bool seeded, double seedPpm,
                            const DriftTuning& tuning) noexcept
{
    t_ = tuning;
    if (! (t_.integralClamp > 0.0 && t_.integralClamp < t_.clamp))
        t_.integralClamp = t_.clamp;
    seeded_ = seeded;
    quietSeed_ = seeded;
    period_ = masterPeriod > 0 ? masterPeriod : 1;
    rate_ = masterRate > 0.0 ? masterRate : 44100.0;
    burst_ = t_.minBurst;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
    m_ = 0.0;
    integral_ = clampTo(seedPpm * 1e-6, t_.integralClamp);
    u_ = integral_;
    primed_ = false;
    stage_ = Stage::Acquire;
    periods_ = calmPeriods_ = pinnedPeriods_ = blendPeriods_ = observed_ = 0;
    calmRef_ = integral_;
    g_ = period_ / t_.referencePeriod;
    if (t_.scaleRate) // × 1 at the reference rate: bit-identical there
        g_ *= t_.referenceRate / rate_;
    const auto alpha = [this](double a) { return t_.scaleAlpha ? 1.0 - std::pow(1.0 - a, g_) : a; };
    alpha_ = alpha(t_.alpha);
    trackAlpha_ = t_.trackAlpha > 0.0 ? alpha(t_.trackAlpha) : alpha_;
    acquirePeriods_ = periodsIn(t_.acquireSeconds, period_, rate_);
    lockPeriods_ = periodsIn(t_.lockSeconds, period_, rate_);
    learnPeriods_ = periodsIn(t_.learnSeconds, period_, rate_);
    pinnedLimit_ = periodsIn(t_.pinnedSeconds, period_, rate_);
}

void DriftController::observeBurst(double frames) noexcept
{
    if (observed_ >= learnPeriods_)
        return;
    ++observed_;
    if (frames <= burst_)
        return;
    burst_ = frames;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
}

void DriftController::relearn() noexcept
{
    observed_ = 0;
    burst_ = t_.minBurst;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
}

void DriftController::raiseBurst(double frames, double reserve) noexcept
{
    burst_ = std::max(burst_, frames);
    target_ = period_ + burst_ + t_.jitterSeconds * rate_ + reserve;
}

double DriftController::update(double fill) noexcept
{
    const double e = fill - target_;
    m_ = primed_ ? m_ + alpha_ * (e - m_) : e;
    primed_ = true;
    ++periods_;

    if (stage_ == Stage::Acquire)
    {
        // After the initial acquisition interval, smooth the packet beat even if the integrator
        // still needs time to settle. Waiting for lock first can keep a noisy loop in acquisition
        // for the entire timeout. The existing error is continuous across the change.
        if (periods_ == acquirePeriods_)
            alpha_ = trackAlpha_;
        // Calm: the error is small and the integrator (the clock offset found so far) has stopped moving.
        // The USB integrator can also stop moving at its own limit while the output
        // is pinned. That is not a settled window.
        const bool calm = (! t_.settleAcquire || ! pinned()) && std::fabs(m_) < 0.25 * period_ &&
                          std::fabs(integral_ - calmRef_) < t_.settledPpm * 1e-6;
        if (calm)
            ++calmPeriods_;
        else
        {
            calmPeriods_ = 0;
            calmRef_ = integral_;
        }
        const bool settled = calmPeriods_ >= lockPeriods_;
        const bool over = t_.settleAcquire ? settled || periods_ >= 3 * acquirePeriods_ : true;
        // Packet jitter can briefly cancel a stale seed's error. Only fast-track a USB
        // re-plug that stayed within 50 us of target for the first three lock windows.
        // A noisier stream gets the same acquisition interval as a fresh connection.
        if (quietSeed_ && std::fabs(e) > 0.00005 * rate_)
            quietSeed_ = false;
        const bool seedReady = seeded_ && (! t_.settleAcquire || (quietSeed_ && periods_ >= 3 * lockPeriods_));
        if ((periods_ >= acquirePeriods_ && over) || (seedReady && settled))
        {
            stage_ = Stage::Track;
            alpha_ = trackAlpha_; // a seeded loop can lock before the initial interval ends
            blendPeriods_ = lockPeriods_;
        }
    }
    // The gains are stated for a 256-frame period; scaled so the loop's time constants (seconds) do not depend on P.
    // Leaving acquisition, they glide to the tracking gains over lockSeconds: a step in Kp would step the ratio by
    // ΔKp · error at once, a phase jump the converter makes audible.
    double w = stage_ == Stage::Acquire ? 1.0 : 0.0;
    if (blendPeriods_ > 0 && lockPeriods_ > 0)
        w = static_cast<double>(blendPeriods_--) / static_cast<double>(lockPeriods_);
    const double g = g_;
    const double kp = (t_.kpTrack + w * (t_.kpAcquire - t_.kpTrack)) * g;
    const double ki = (t_.kiTrack + w * (t_.kiAcquire - t_.kiTrack)) * g * g;

    const double dz = t_.deadZone * burst_;
    const double mp = m_ > dz ? m_ - dz : (m_ < -dz ? m_ + dz : 0.0);
    integral_ = clampTo(integral_ + ki * m_ / period_, t_.integralClamp);
    const double raw = kp * mp / period_ + integral_;
    u_ = clampTo(raw, t_.clamp);
    pinnedPeriods_ = std::fabs(raw) >= t_.clamp ? pinnedPeriods_ + 1 : 0;
    return u_;
}
} // namespace audio::bridge
