#include "dsp/stretch/ScratchScrubber.h"

#include "base/IntMath.h"
#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dsp::stretch
{
namespace
{
constexpr float kMaxRate = 4.0f;
constexpr float kDeadband = 0.002f;
constexpr float kVelocityRateScale = 0.5f;
constexpr double kDirectDeadbandFrames = 0.5;
constexpr double kDirectKp = 1.0 / (4.0 * static_cast<double>(base::kBlockFrames));
constexpr double kPlatterTauSec = 0.020;
constexpr double kMuteFadeSec = 0.002;
constexpr float kMuteRateThreshold = 0.01f;
constexpr float kSubnormalThreshold = 1e-20f;

inline float flushSubnormal(float v) noexcept
{
    return (! std::isfinite(v) || std::fabs(v) < kSubnormalThreshold) ? 0.0f : v;
}

inline double wrapLoopPos(double p, double regStart, double regEnd, double loopLen) noexcept
{
    if (loopLen <= 0.0)
        return regStart;
    if (p >= regEnd || p < regStart)
    {
        p = regStart + std::fmod(p - regStart, loopLen);
        if (p < regStart)
            p += loopLen;
        if (p >= regEnd || p < regStart)
            p = regStart;
    }
    return p;
}
} // namespace

void ScratchScrubber::prepare(double sampleRate) noexcept
{
    sampleRate_ = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : base::kEngineRate;
    const double dt = static_cast<double>(base::kBlockFrames) / sampleRate_;
    smoothAlpha_ = static_cast<float>(1.0 - std::exp(-dt / kPlatterTauSec));
    const double fadeSamples = std::max(1.0, kMuteFadeSec * sampleRate_);
    muteStep_ = static_cast<float>(1.0 / fadeSamples);
    deactivate();
}

void ScratchScrubber::setRegion(double start, double end, bool loop) noexcept
{
    regionStart_ = (std::isfinite(start) && start > 0.0) ? start : 0.0;
    regionEnd_ = (std::isfinite(end) && end > regionStart_) ? end : regionStart_ + 1.0;
    loop_ = loop;
}

void ScratchScrubber::reset(double startFrame, double regionStart, double regionEnd, bool loop) noexcept
{
    setRegion(regionStart, regionEnd, loop);
    const double maxFrame = loop_ ? regionEnd_ : std::max(regionStart_, regionEnd_ - 1.0);
    double start = std::isfinite(startFrame) ? startFrame : regionStart_;
    if (loop_)
        start = wrapLoopPos(start, regionStart_, regionEnd_, regionEnd_ - regionStart_);
    else
        start = std::clamp(start, regionStart_, maxFrame);
    positionFrames_ = start;
    prevPos01_ = 0.0f;
    rate_ = 0.0f;
    targetRate_ = 0.0f;
    muteGain_ = 0.0f;
    hasPrevPos_ = false;
    active_ = true;
}

void ScratchScrubber::deactivate() noexcept
{
    active_ = false;
    hasPrevPos_ = false;
    rate_ = 0.0f;
    targetRate_ = 0.0f;
}

void ScratchScrubber::updateStrip(float pos01, bool contact, bool hold, ScrubLaw law) noexcept
{
    if (! active_)
        return;
    const float p = std::isfinite(pos01) ? std::clamp(pos01, 0.0f, 1.0f) : 0.0f;
    if (contact)
    {
        if (law == ScrubLaw::Velocity)
        {
            if (hasPrevPos_)
            {
                const float dPos = p - prevPos01_;
                if (std::fabs(dPos) < kDeadband)
                {
                    targetRate_ = 0.0f;
                }
                else
                {
                    const double dtSeconds = static_cast<double>(base::kBlockFrames) / sampleRate_;
                    const float inst =
                        static_cast<float>((static_cast<double>(kVelocityRateScale) * static_cast<double>(dPos)) / dtSeconds);
                    targetRate_ = std::clamp(inst, -kMaxRate, kMaxRate);
                }
            }
            else
            {
                targetRate_ = 0.0f;
            }
        }
        else
        {
            const double targetFrame = regionStart_ + static_cast<double>(p) * (regionEnd_ - regionStart_ - 1.0);
            const double err = targetFrame - positionFrames_;
            if (std::fabs(err) < kDirectDeadbandFrames)
            {
                targetRate_ = 0.0f;
            }
            else
            {
                const float prop = static_cast<float>(err * kDirectKp);
                targetRate_ = std::clamp(prop, -kMaxRate, kMaxRate);
            }
        }
        prevPos01_ = p;
        hasPrevPos_ = true;
    }
    else
    {
        hasPrevPos_ = false;
        targetRate_ = hold ? 0.0f : 1.0f;
    }
    rate_ += smoothAlpha_ * (targetRate_ - rate_);
    rate_ = std::clamp(rate_, -kMaxRate, kMaxRate);
    rate_ = flushSubnormal(rate_);
}

int ScratchScrubber::render(const dsp::SampleBuffer& buf, float* outL, float* outR, int frames) noexcept
{
    if (frames <= 0 || outL == nullptr || outR == nullptr)
        return 0;
    if (! active_ || buf.frames <= 0 || buf.data[0] == nullptr)
    {
        std::memset(outL, 0, static_cast<std::size_t>(frames) * sizeof(float));
        std::memset(outR, 0, static_cast<std::size_t>(frames) * sizeof(float));
        return frames;
    }

    const std::int64_t maxIdx = buf.frames - 1;
    const double regStart = std::clamp(regionStart_, 0.0, base::toDouble(maxIdx));
    const double regEnd = std::clamp(regionEnd_, regStart, base::toDouble(buf.frames));
    const double loopLen = regEnd - regStart;
    const double maxNonLoop = std::max(regStart, regEnd - 1.0);
    const auto first = static_cast<std::int64_t>(regStart);
    const auto last = static_cast<std::int64_t>(maxNonLoop);
    const bool moving = std::fabs(rate_) >= kMuteRateThreshold;

    auto wrapOrClamp = [&](double p) noexcept -> double {
        if (loop_)
            return wrapLoopPos(p, regStart, regEnd, loopLen);
        return std::clamp(p, regStart, maxNonLoop);
    };

    double pos = wrapOrClamp(positionFrames_);
    const double step = static_cast<double>(rate_);
    float mute = muteGain_;

    // value(c, frame): one value of channel c.
    const auto play = [&](const auto& value) noexcept
    {
        for (int i = 0; i < frames; ++i)
        {
            const double next = wrapOrClamp(pos + step);
            const float targetMute = moving && next != pos ? 1.0f : 0.0f;
            if (mute < targetMute)
                mute = std::min(targetMute, mute + muteStep_);
            else if (mute > targetMute)
                mute = std::max(targetMute, mute - muteStep_);

            const auto idx = static_cast<std::int64_t>(pos);
            const float x = static_cast<float>(pos - base::toDouble(idx));
            const float x2 = x * x;
            const float wm1 = ((-0.5f * x + 1.0f) * x - 0.5f) * x;
            const float w0 = (1.5f * x - 2.5f) * x2 + 1.0f;
            const float w1 = ((-1.5f * x + 2.0f) * x + 0.5f) * x;
            const float w2 = (0.5f * x - 0.5f) * x2;

            // The taps stay in the played region, including at the edges of a slice.
            const auto im1 = std::max(idx - 1, first);
            const auto i1 = std::min(idx + 1, last);
            const auto i2 = std::min(idx + 2, last);
            const auto mix = [&](int c) noexcept
            { return wm1 * value(c, im1) + w0 * value(c, idx) + w1 * value(c, i1) + w2 * value(c, i2); };

            outL[i] = flushSubnormal(mix(0) * mute);
            outR[i] = buf.data[0] == buf.data[1] ? outL[i] : flushSubnormal(mix(1) * mute);
            pos = next;
        }
    };
    if (buf.streamed())
        play([&](int c, std::int64_t frame) noexcept { return dsp::sampleAt(buf, c, frame); });
    else
        dsp::visitChannels(buf, [&](const auto* left, const auto* right) noexcept
        {
            const decltype(left) channel[] = {left, right};
            play([&](int c, std::int64_t frame) noexcept { return dsp::toFloat(channel[c][frame]); });
        });

    positionFrames_ = pos;
    muteGain_ = flushSubnormal(mute);
    return frames;
}
} // namespace dsp::stretch
