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

void LfoGain::gainsAt(float depth, float shape, float spread, float& gl, float& gr) const noexcept
{
    const float a = dsp::modlfo::wave(ph_, shape);
    const float b = pan_ ? -a : dsp::modlfo::wave(ph_ + spread, shape);
    if (pan_)
    {
        gl = std::sqrt(std::max(0.0f, 0.5f * (1.0f - depth * a)));
        gr = std::sqrt(std::max(0.0f, 0.5f * (1.0f - depth * b)));
    }
    else
    {
        gl = 1.0f - depth * 0.5f * (1.0f + a);
        gr = 1.0f - depth * 0.5f * (1.0f + b);
    }
}

void LfoGain::advance(std::int64_t frames) noexcept
{
    if (frames <= 0)
        return;
    if (dirty_) // a RATE change made while the slot slept (the tempo is the last one seen)
    {
        hz_ = dsp::modlfo::rateHz(v_[0], sync_, bpm_);
        dirty_ = false;
    }
    if (retrig_)
    {
        ph_ = 0.0f;
        retrig_ = false;
    }
    const double inc = static_cast<double>(hz_ / static_cast<float>(fs_));
    const double ph = std::fmod(static_cast<double>(ph_) + inc * static_cast<double>(frames), 1.0);
    ph_ = static_cast<float>(ph);
    if (! (ph_ < 1.0f))
        ph_ = 0.0f;
    // the gains where the last control step would have left them, so the next block ramps on from there
    auto unit = [](float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); };
    float gl, gr;
    gainsAt(unit(v_[1]), unit(v_[2]), pan_ ? 0.5f : unit(v_[3]) * 0.5f, gl, gr);
    gL_.snap(gl);
    gR_.snap(gr);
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
        float gl, gr;
        gainsAt(depth, shape, spread, gl, gr);
        gL_.set(gl);
        gR_.set(gr);
        gL_.begin(kCtl);
        gR_.begin(kCtl);
        if (k == 1.0f) // TREMOLO: the pan law's factor is exactly 1, so x·(g·1) == x·g — drop the multiply
        {
            for (int i = s; i < s + kCtl; ++i)
            {
                left[i] *= gL_.next();
                right[i] *= gR_.next();
            }
        }
        else
        {
            for (int i = s; i < s + kCtl; ++i)
            {
                left[i] *= gL_.next() * k;
                right[i] *= gR_.next() * k;
            }
        }
        gL_.end();
        gR_.end();
    }
}
} // namespace fx
