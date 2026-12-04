// TREMOLO and AUTO PAN — see LfoGain.h. Ported from tristantinus's SP-16 APP. The descriptors are registered in
// Tremolo.cpp and AutoPan.cpp.
#include "fx/effects/LfoGain.h"

#include "base/NearMath.h"

#include <algorithm>
#include <cmath>

namespace fx
{
using dsp::modlfo::kCtl;

void LfoGain::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    clearState();
}

void LfoGain::clearState() noexcept
{
    ph_ = 0.0f;
    gL_.snap(1.0f);
    gR_.snap(1.0f);
    bpm_ = 120.0f;
    retrig_ = false;
    dirty_ = true;
}

void LfoGain::reset() noexcept
{
    clearState();
}

void LfoGain::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    if (index == 0 && v_[0] != value01)
        dirty_ = true;
    v_[index] = value01;
}

void LfoGain::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        sync_ = value != 0;
        dirty_ = true;
    }
    else if (which == kRetrigger && value != 0)
        retrigger();
    else if (which == kClearState && value != 0)
        clearState();
}

void LfoGain::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    const auto bpm = static_cast<float>(ctx.bpm);
    if (bpm > 1.0f && bpm != bpm_)
    {
        bpm_ = bpm;
        dirty_ = true;
    }
    if (dirty_)
    {
        hz_ = dsp::modlfo::rateHz(v_[0], sync_, bpm_);
        dirty_ = false;
    }
    if (retrig_)
    {
        ph_ = 0.0f;
        retrig_ = false;
    }
    auto unit = [](float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); };
    const float depth = unit(v_[1]), shape = unit(v_[2]), spread = pan_ ? 0.5f : unit(v_[3]) * 0.5f;
    const float inc = hz_ / static_cast<float>(fs_);
    const float k = pan_ ? 1.41421356f : 1.0f;
    for (int s = 0; s < base::kBlockFrames; s += kCtl)
    {
        ph_ += inc * static_cast<float>(kCtl);
        ph_ -= base::floorExact(ph_);
        const float a = dsp::modlfo::wave(ph_, shape);
        const float b = pan_ ? -a : dsp::modlfo::wave(ph_ + spread, shape);
        if (pan_)
        {
            gL_.set(std::sqrt(std::max(0.0f, 0.5f * (1.0f - depth * a))));
            gR_.set(std::sqrt(std::max(0.0f, 0.5f * (1.0f - depth * b))));
        }
        else
        {
            gL_.set(1.0f - depth * 0.5f * (1.0f + a));
            gR_.set(1.0f - depth * 0.5f * (1.0f + b));
        }
        gL_.begin(kCtl);
        gR_.begin(kCtl);
        for (int i = s; i < s + kCtl; ++i)
        {
            left[i] *= gL_.next() * k;
            right[i] *= gR_.next() * k;
        }
        gL_.end();
        gR_.end();
    }
}
} // namespace fx
