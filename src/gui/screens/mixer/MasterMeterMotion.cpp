#include "gui/screens/mixer/MasterMeterMotion.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
void Glide::step(float target, float rate, float seconds) noexcept
{
    const float off = at - target, pull = (velocity + rate * off) * seconds, left = std::exp(-rate * seconds);
    at = target + (off + pull) * left;
    velocity = (velocity - rate * pull) * left;
}

void MasterMeterMotion::step(const View& v, double nowMs) noexcept
{
    const double elapsed = nowMs - lastMs_;
    if (elapsed == 0.0)
        return; // the same frame again
    const bool snap = elapsed < 0.0 || elapsed > kStallMs;
    lastMs_ = nowMs;
    const auto seconds = static_cast<float>(elapsed * 0.001);
    moving_ = false;
    const auto glide = [&](Glide& g, float target, float rate, float settled) noexcept {
        if (snap)
            g.snap(target);
        else
            g.step(target, rate, seconds);
        moving_ = moving_ || std::abs(g.at - target) > settled;
        return g.at;
    };
    for (std::size_t t = 0; t < taps_.size(); ++t)
        for (std::size_t c = 0; c < 2; ++c)
        {
            const auto& in = v.taps[t];
            auto& g = taps_[t];
            auto& out = shown_[t];
            constexpr float settled = 0.02f;
            const float peak = std::max(in.peakDb[c], kFloorDb);
            if (snap || peak >= g.aimDb[c])
            {
                g.aimDb[c] = peak;
                g.aimAtMs[c] = nowMs;
            }
            else if (nowMs - g.aimAtMs[c] > kPeakAimMs)
                g.aimDb[c] = std::max(peak, g.aimDb[c] - kPeakReturnDb * seconds);
            out.peakDb[c] = glide(g.peak[c], g.aimDb[c], kPeakRate, settled);
            moving_ = moving_ || g.aimDb[c] > peak;
            out.holdDb[c] = std::max(out.peakDb[c], // the held line is never under its bar
                                     glide(g.hold[c], std::max(in.holdDb[c], kFloorDb), kPeakRate, settled));
            out.rmsDb[c] = glide(g.rms[c], std::max(in.rmsDb[c], kFloorDb), kRmsRate, settled);
        }
    glide(momentary_, std::max(v.momentary, kFloorLufs), kLoudnessRate, 0.02f);
    glide(shortTerm_, std::max(v.shortTerm, kFloorLufs), kLoudnessRate, 0.02f);
    glide(correlation_, v.correlationValid ? std::clamp(v.correlation, -1.0f, 1.0f) : 0.0f, kPhaseRate, 0.002f);
    scroll(v, nowMs, elapsed, snap);
    if (snap || nowMs - readoutAtMs_ >= kReadoutMs || v.live != readouts_.live || v.output != readouts_.output ||
        v.outputTrack != readouts_.outputTrack || v.outputPre != readouts_.outputPre)
    {
        readouts_ = v;
        readoutAtMs_ = nowMs;
    }
}

void MasterMeterMotion::scroll(const View& v, double nowMs, double elapsedMs, bool snap) noexcept
{
    const std::uint32_t total = v.historyTotal;
    const bool restarted = total < total_;
    if (total != total_)
        stepAtMs_ = nowMs;
    total_ = total;
    const auto end = static_cast<double>(total);
    if (snap || restarted || end - scroll_ > 5.0)
    {
        scroll_ = end;
        return;
    }
    if (nowMs - stepAtMs_ < 2.5 * kStepMs) // steps are arriving: run at their rate, steered kScrollLag behind
    {
        scroll_ += elapsedMs / kStepMs;
        scroll_ += (end - kScrollLag - scroll_) * (1.0 - std::exp(-elapsedMs / 500.0));
    }
    else // paused, or waiting for PLAY: come to rest on the last step
        scroll_ += (end - scroll_) * (1.0 - std::exp(-elapsedMs / 120.0));
    scroll_ = std::min(scroll_, end);
    moving_ = moving_ || end - scroll_ > 0.01;
}
} // namespace gui::screens
