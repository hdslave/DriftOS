// MIXER's peak readouts (freesp16): per meter (mix::MeterBlock order: 16 tracks, the send return, the master) and
// channel the recent peak — a period's peak at or above the hold raises it at once; a hold not raised for kHoldSeconds
// then falls kFallDbPerSecond, down to the period's peak. Kept in the engine and advanced once per device period
// (Engine::publishFeed): the UI only sees the last period's snapshot, so a transient between two UI frames would be
// missed there. Audio thread; no allocation, one exp() per change of the period's length (the same length gives the
// same fall, so it is kept).
#pragma once

#include "base/NearMath.h"
#include "engine/mix/Mixer.h"

#include <cmath>

namespace engine::mix
{
class PeakHold
{
public:
    static constexpr double kHoldSeconds = 2.0, kFallDbPerSecond = 20.0;

    void setSampleRate(double sampleRate) noexcept // message thread (prepare)
    {
        const double sr = sampleRate > 0 ? sampleRate : 48000.0; // lint-ok: a fallback rate, not a count
        holdFrames_ = static_cast<int>(kHoldSeconds * sr);
        lnFallPerFrame_ = -kFallDbPerSecond / 20.0 * 2.302585092994046 / sr; // ln(10^(−dB/20)) per frame
        clear();
    }
    void clear() noexcept
    {
        for (auto& m : held_)
            m = {};
    }
    // One device period of `frames` frames whose peaks (linear) were `peak`.
    void period(const float (&peak)[kMeters][2], int frames) noexcept
    {
        const int n = frames > 0 ? frames : 0;
        const float fall =
            fall_.get(lnFallPerFrame_ * n, [](double x) noexcept { return static_cast<float>(std::exp(x)); });
        for (int k = 0; k < kMeters; ++k)
            for (int ch = 0; ch < 2; ++ch)
            {
                auto& h = held_[k];
                const float in = peak[k][ch];
                if (in >= h.v[ch])
                {
                    h.v[ch] = in;
                    h.age[ch] = 0;
                    continue;
                }
                h.age[ch] = h.age[ch] < holdFrames_ ? h.age[ch] + n : h.age[ch];
                if (h.age[ch] >= holdFrames_)
                {
                    const float fallen = h.v[ch] * fall;
                    h.v[ch] = fallen > in ? fallen : in;
                    if (h.v[ch] < 1e-6f)
                        h.v[ch] = 0.0f; // below −120 dB: silent (no denormals)
                }
            }
    }
    float value(int meter, int ch) const noexcept { return held_[meter].v[ch & 1]; }

private:
    struct Held
    {
        float v[2] {};
        int age[2] {}; // frames since the hold was last raised
    };
    Held held_[kMeters] {};
    int holdFrames_ = 96000; // lint-ok: kHoldSeconds at 48 kHz until setSampleRate
    double lnFallPerFrame_ = -20.0 / 20.0 * 2.302585092994046 / 48000.0; // lint-ok: the same default
    base::Memo<double, float> fall_; // exp(key) as a float: the fall over a period, kept by its exponent
};
} // namespace engine::mix
