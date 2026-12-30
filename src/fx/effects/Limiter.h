// LIMITER — ported from tristantinus's SP-16 APP (its own design): a stereo-linked brick-wall peak limiter with a
// 1.5 ms look-ahead. FX1/FX2 (the track inserts only, as in the SP-16 APP).
//
//   input     GAIN 0 … +24 dB drives the signal into the limiter
//   detector  per sample the needed gain c/max(|L|, |R|) (c = CEILING, −12.0 … 0.0 dB): a new, lower need is held for
//             the look-ahead so it covers the peak's whole way through the delay line
//   gain      falls towards the held gain fast enough to arrive before the peak leaves the look-ahead, rises back with
//             the exponential RELEASE (5 … 1000 ms)
//   output    the delayed (look-ahead) signal × gain, clamped to ±CEILING: the output never exceeds the ceiling
//   latency   la = max(1, int(0.0015·fs)) samples (66 at 44.1 kHz), reported by latencySamples()
//   wet       the limited signal; WetOnly (no MIX)
//
// Knobs k: 0 GAIN, 1 CEILING, 2 RELEASE, 3 to 5 unused. No options. telemetry(kTelGainReduction) = the block's deepest
// gain reduction, 0 = none … 1 = 52 dB (the meters visual's GR bar, as the Compressor's). Ours: the release lands on
// its target once a step can no longer move the gain (the original stalled about 3e-5 below unity, −0.0002 dB), so
// a signal below the ceiling is bit-transparent again after a peak. Idle: once more than the look-ahead of zero input
// has passed and the gain rests at 1, a zero block is left as it is (exact zeros) without touching the line; the
// state is then the same as after pushing those zeros.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <cstdint>
#include <vector>

namespace fx
{
class Limiter final : public EffectBase
{
public:
    enum Telemetry : int
    {
        kTelGainReduction = 0
    };
    static constexpr float kGrFullScaleDb = 52.0f;

    void prepare(double sampleRate, int maxBlock) override; // the look-ahead line
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return la_; }
    float telemetry(int which) const noexcept override;

    float ceiling() const noexcept { return ceil_; }
    float gain() const noexcept { return g_; }
    bool needsQuietInput(float, const ProcessContext&) const noexcept override { return g_ < 0.99f; }
    float lastReductionDb() const noexcept { return grDb_; }

private:
    void clearState() noexcept;
    void derive() noexcept;
    static float release(float g, float target, float rel) noexcept { return target + (g - target) * rel; }

    double fs_ = 44100.0;
    // GAIN 0 dB, CEILING −0.3 dB, RELEASE 100 ms (the original's defaults)
    float v_[base::kKnobs] = {0.0f, 117.0f / 120.0f, 95.0f / 995.0f, 0.0f, 0.0f, 0.0f};
    // GAIN, CEILING and RELEASE are independent. Keep every edit until the next block.
    static constexpr std::uint8_t kAll = 0x07;
    std::uint8_t dirty_ = kAll;
    float in_ = 1.0f, inCur_ = 1.0f, ceil_ = 0.966f, rel_ = 0.99f;
    std::vector<float> lineL_, lineR_; // power-of-two rings, allocated in prepare()
    std::vector<float> invHold_;       // 1/h for h = 1 … la_ (built in prepare(); the fall path divides by hold)
    int mask_ = 0, w_ = 0, la_ = 66, hold_ = 0, zeroRun_ = 0;
    float g_ = 1.0f, holdGain_ = 1.0f, grDb_ = 0.0f;
};
} // namespace fx
