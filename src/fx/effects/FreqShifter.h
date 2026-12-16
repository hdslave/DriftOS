// Freq Shifter ("freqshift"): a Bode-style frequency shifter. Every partial moves by the same number of hertz (not a
// ratio, as a pitch shifter would), so harmonic sounds turn inharmonic: bells and metal from a pad, a drum loop
// detuned into a new kit, and with FEEDBACK the endless rising (or falling) barber-pole spiral. The app's own design
// (no stock counterpart).
//
//   u      = in + FEEDBACK · softClip(y, DELAY ago)          (the loop: each pass is shifted once more)
//   I, Q   = the analytic signal of u: two chains of four 2nd-order all-passes in polyphase form
//            (y = a²·(x + y₋₂) − x₋₂) whose outputs differ by 90° within ±0.7° from 20 Hz to 20 kHz at 44.1 kHz
//            (O. Niemitalo's coefficients); I is the first chain one sample late (the reported latency: 1)
//   up     = I·cos φ + Q·sin φ,  down = I·cos φ − Q·sin φ    φ advances by 2π·SHIFT/fs per sample (Q lags I by 90°)
//   y      = (up + RING·down) / (1 + RING)                   RING 100 %: both sidebands, a ring modulator
//   right channel: SHIFT × (1 − 2·SPREAD)                    SPREAD 100 %: the right side shifts the other way
//
// Lanes: the two chains of the two channels are the four lanes of one base::simd::F32x4 ({L·a, L·b, R·a, R·b}; chain
// a is fed the input one sample late, so its output is I as it comes out), so every all-pass stage is one vector
// operation per sample; the even and odd samples run as two chains (the stages look two samples back only), which
// keeps the state in registers. The oscillators ({cos, sin} of both channels in one vector) rotate per sample (one
// complex multiply: a swapPairs, two multiplies, an add) and are brought back to unit length once per block (one
// Newton step: the absolute phase of a shifter is inaudible, only the step matters, computed when SHIFT moves); the
// products I·cos, Q·sin are mixed four samples per vector (transpose4). The loop delay is at least 2 ms (more
// than a block): a whole block of the feedback is read before the block runs; a DELAY change glides (linear read).
//
// Knobs (descriptor page order = internal index k):
//   k0 SHIFT     −2000 … +2000 Hz, hz = ±2000·(|i|/100)³ (fine near 0: ±0.002 Hz … ±2 Hz in the first ten steps)
//   k1 FEEDBACK  0 … 95 %                        k3 SPREAD  0 … 100 %
//   k2 DELAY     2 … 250 ms (log)                k4 RING    0 … 100 %
//   k5 MIX       the shell's
//
// Real time: allocation in prepare only (the loop rings, ≈ 88 KB at 44.1 kHz), no libm in the block (cos/sin of the
// step only when SHIFT or SPREAD moves). Budget 8k A9 cycles per block (tests/bench/bench_fx.cpp).
#pragma once

#include "base/Limits.h"
#include "dsp/kernels/reverb_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class FreqShifter final : public EffectBase
{
public:
    static constexpr int kStages = 4;
    static constexpr float kMaxDelayMs = 250.0f;
    static constexpr float kMinDelayMs = 2.0f;
    static constexpr float kFeedbackMax = 0.95f;
    static constexpr float kDelayGlide = 0.5f; // the loop delay moves at most this many samples per sample
    static constexpr int kLatency = 1;         // I is the first chain one sample late (at SHIFT 0: the input, 1 late)

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return kLatency; }

    // The laws (the knob texts and the tests).
    static float shiftHz(float v) noexcept; // −2000 … 2000
    static float delayMs(float v) noexcept; // 2 … 250
    static int percent(float v) noexcept;   // 0 … 100

private:
    void targets(bool snap) noexcept;
    void clearState() noexcept;

    double fs_ = 44100.0;
    float v_[base::kKnobs]{0.645f, 0.0f, 0.37f, 0.0f, 0.0f, 0.5f};
    float lastV_[5]{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    alignas(16) float osc_[4]{1.0f, 0.0f, 1.0f, 0.0f};              // {cos, sin} L, {cos, sin} R: the oscillators
    alignas(16) float rotC_[4]{1.0f, 1.0f, 1.0f, 1.0f}, rotS_[4]{}; // the step: {cd, cd, cd, cd}, {−sd, sd, −sd, sd}
    float fb_ = 0.0f, ring_ = 0.0f, fbCur_ = 0.0f, ringCur_ = 0.0f, delay_ = 88.0f, delayTgt_ = 88.0f;
    alignas(16) float coef_[kStages][4]{}; // a² per stage, lanes {L·a, L·b, R·a, R·b}
    // The history two samples back of every stage's input and of the last output (z[s] = stage s's x₋₂, z[s + 1] its
    // y₋₂): the even and the odd samples are two independent chains (the all-passes only look two samples back).
    alignas(16) float zEven_[kStages + 1][4]{}, zOdd_[kStages + 1][4]{};
    float prevIn_[2]{}; // the last input sample per channel (chain a runs one sample late)
    dsp::reverb::Ring loopL_, loopR_;
    alignas(16) float fbL_[base::kBlockFrames]{}, fbR_[base::kBlockFrames]{};
    float inL_[base::kBlockFrames + 1]{}, inR_[base::kBlockFrames + 1]{}; // [0] = the previous block's last
    alignas(16) float rows_[base::kBlockFrames][4]{}; // per sample {L·a in, L·b in, R·a in, R·b in}, then the products
};
} // namespace fx
