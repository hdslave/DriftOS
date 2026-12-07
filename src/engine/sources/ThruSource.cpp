#include "engine/sources/ThruSource.h"

#include "engine/voice/TrackVoice.h"

#include <array>
#include <cmath>
#include <cstring>

namespace engine::sources
{
void ThruSource::prepare(double sampleRate) noexcept
{
    const double rate = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    const long fade = std::lround(static_cast<double>(voice::TrackVoice::kFadeMs) * 0.001 * rate);
    fadeFrames_ = static_cast<int>(fade < 1 ? 1 : fade);
    step_ = 1.0f / static_cast<float>(fadeFrames_);
    routeFramesLeft_ = 0;
    playing_ = input_;
    lastL_ = lastR_ = 0;
    gain_ = active_ ? 1.0f : 0.0f;
}

void ThruSource::scheduleInput(int offset) noexcept
{
    if (active_ && (input_.left != playing_.left || input_.right != playing_.right || input_.special != playing_.special))
    {
        // Crossfade the two live inputs. A second switch during the fade starts at the audible blend.
        holdPrevious_ = routeFramesLeft_ != 0;
        if (holdPrevious_)
        {
            fromL_ = std::isfinite(lastL_) ? lastL_ : 0.0f;
            fromR_ = std::isfinite(lastR_) ? lastR_ : 0.0f;
        }
        previous_ = playing_;
        playing_ = input_;
        waitFrames_ = offset;
        routeFramesLeft_ = gain_ > 0 ? fadeFrames_ : 0;
    }
}

bool ThruSource::render(const float* const* in, int numIn, float* l, float* r, bool add) noexcept
{
    const float target = active_ ? 1.0f : 0.0f;
    if (gain_ == 0.0f && target == 0.0f)
        return false;
    const auto channel = [&](int i) noexcept { return in != nullptr && i >= 0 && i < numIn ? in[i] : nullptr; };
    scheduleInput(0);
    const float* srcL = channel(playing_.left);
    const float* srcR = channel(playing_.right);
    static constexpr std::array<float, kBlockFrames> silence {};
    if (srcL == nullptr || srcR == nullptr)
    {
        if (routeFramesLeft_ == 0)
        {
            gain_ = target;
            return false;
        }
        srcL = srcR = silence.data();
    }
    bool mono = playing_.special;
    if (gain_ == target && !mono && !add && routeFramesLeft_ == 0)
    {
        std::memcpy(l, srcL, sizeof(float) * kBlockFrames); // unity pass-through, bit-exact (NFR-030)
        std::memcpy(r, srcR, sizeof(float) * kBlockFrames);
        return true;
    }
    // Keep the steady mono/add path free of per-sample route checks.
    std::array<float, kBlockFrames> blendL, blendR;
    if (routeFramesLeft_ != 0)
    {
        const float* oldL = channel(previous_.left);
        const float* oldR = channel(previous_.right);
        if (oldL == nullptr || oldR == nullptr)
            oldL = oldR = silence.data();
        for (int i = 0; i < kBlockFrames; ++i)
        {
            const float a = mono ? 0.5f * (srcL[i] + srcR[i]) : srcL[i];
            const float b = mono ? a : srcR[i];
            if (routeFramesLeft_ == 0)
            {
                blendL[i] = a;
                blendR[i] = b;
                continue;
            }
            const float oldA = holdPrevious_ ? fromL_ : (previous_.special ? 0.5f * (oldL[i] + oldR[i]) : oldL[i]);
            const float oldB = holdPrevious_ ? fromR_ : (previous_.special ? oldA : oldR[i]);
            const float incoming = static_cast<float>(fadeFrames_ - routeFramesLeft_) * step_;
            blendL[i] = incoming == 0 ? oldA : oldA * (1.0f - incoming) + a * incoming;
            blendR[i] = incoming == 0 ? oldB : oldB * (1.0f - incoming) + b * incoming;
            if (i >= waitFrames_)
                --routeFramesLeft_;
        }
        lastL_ = blendL.back();
        lastR_ = blendR.back();
        waitFrames_ = 0;
        srcL = blendL.data();
        srcR = blendR.data();
        mono = false;
    }
    float g = gain_;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        if (g != target)
        {
            g += target > g ? step_ : -step_;
            g = target > 0.0f ? (g > 1.0f ? 1.0f : g) : (g < 0.0f ? 0.0f : g);
        }
        const float a = mono ? 0.5f * (srcL[i] + srcR[i]) : srcL[i];
        const float b = mono ? a : srcR[i];
        l[i] = (add ? l[i] : 0.0f) + a * g;
        r[i] = (add ? r[i] : 0.0f) + b * g;
    }
    gain_ = g;
    return true;
}
} // namespace engine::sources
