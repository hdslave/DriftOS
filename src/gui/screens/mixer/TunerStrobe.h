// Phase of the measured note relative to a reference oscillator. One turn of the fundamental
// advances one full stripe on the widest band. Timing comes from the audio, independent of UI cadence.
#pragma once

#include "gui/screens/mixer/AnalysisView.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
class TunerStrobe
{
public:
    void step(const AnalysisView& v, float target) noexcept
    {
        if (target <= 0 || v.pitchHz <= 0)
        {
            *this = {};
            return;
        }
        const double dt = v.seconds - seconds_;
        const int harmonic = std::max(1, static_cast<int>(std::lround(v.peakHz / v.pitchHz)));
        if (target != target_ || dt < 0 || dt > 0.25 || take_ != v.take)
            turns_ = 0;
        else if (dt > 0)
        {
            // Use the pitch estimate to count whole cycles between readings, then the actual change
            // in FFT phase for the fractional part. Changing partial or channel breaks phase continuity.
            double drift = static_cast<double>(v.pitchHz - target) * dt;
            if (harmonic == harmonic_ && v.right == right_)
            {
                const double measured = static_cast<double>(v.phase - phase_);
                drift += std::remainder(measured - dt * static_cast<double>(v.peakHz), 1.0) / harmonic;
            }
            // Four narrow stripes per turn. Stay below half a stripe per update so a fast drift
            // cannot appear to reverse direction.
            turns_ = std::remainder(turns_ + std::clamp(drift, -0.1, 0.1), 1.0);
        }
        take_ = v.take;
        seconds_ = v.seconds;
        phase_ = v.phase;
        harmonic_ = harmonic;
        right_ = v.right;
        target_ = target;
    }
    float turns() const noexcept { return static_cast<float>(turns_); }

private:
    std::uint64_t take_ = 0;
    double seconds_ = 0, turns_ = 0;
    float phase_ = 0, target_ = 0;
    int harmonic_ = 0;
    bool right_ = false;
};
} // namespace gui::screens
