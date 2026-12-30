// Resonator ("resonator"): four tuned strings on the signal, a chord the input rings. Drums turn into tuned
// percussion, noise into a pad, a vocal into a harp; with a step-locked NOTE the chord follows the sequence. The app's
// own design (no stock counterpart).
//
//   per channel and voice v (four voices = the four lanes of one base::simd::F32x4):
//     x      = the input, DC-blocked (one pole at 20 Hz)
//     y_v    = the loop read P_v ago (linear interpolation between the two neighbours)
//     l_v   += (y_v − l_v)·BRIGHT                   (a one-pole low-pass in the loop: the string's damping)
//     w_v    = x·√(1 − g_v²) + g_v·l_v              (g_v = 10^(−3·P_v/(fs·DECAY)): −60 dB after DECAY)
//     out    = softClip(½·Σ w_v)                    (the excitation is part of the output: no latency;
//                                                    the sums four samples per vector, transpose4)
//   P_v      = fs / f(NOTE + CHORD_v ± SPREAD), minus the low-pass's phase delay at f, so the string is in tune
//   NOTE/CHORD/SPREAD changes glide (≈ 5 ms per step, portamento), DECAY/BRIGHT change at the next block.
//
// The four voices' rings are interleaved (buf[4·pos + v]): one vector store writes all four voices. The read positions
// are plain integers (no NEON → core transfers, slow on the A9), one load per voice and sample: the older neighbour at
// sample i is the newer one read at i − 1 (the write never lands between them), so it is carried over. After a clear
// the ring is not zeroed (O(1)): until it has been written once through, reads older than the clear return 0.
//
// Knobs (descriptor page order = internal index k):
//   k0 NOTE    C1 … C7 (MIDI 24 … 96)                    k3 BRIGHT  0 … 100 %: loop low-pass 500 Hz … 16 kHz
//   k1 CHORD   UNISON OCTAVES FIFTHS MAJOR MINOR SUS4 MAJ7 MIN7
//   k2 DECAY   0.05 … 10 s, 0.05·200^(i/100)             k4 SPREAD  0 … 100 %: L/R detune (±15 cents)
//   k5 MIX     the shell's
//
// Real time: allocation in prepare only (the rings, 2 × 4 × 2048 floats at 44.1/48 kHz); libm only per block and only
// while a pitch glides or a knob moved. Budget 10k A9 cycles per block (tests/bench/bench_fx.cpp).
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <memory>

namespace fx
{
class Resonator final : public EffectBase
{
public:
    static constexpr int kVoices = 4;
    static constexpr int kChords = 8;
    static constexpr int kMinNote = 24, kMaxNote = 96;
    static constexpr float kLowestHz = 30.0f;    // the ring holds one period of this (below C1 minus the spread)
    static constexpr float kSpreadSemis = 0.15f; // SPREAD 100 %: ±15 cents
    static constexpr float kGlide = 0.3f;        // per block, toward the new period
    static constexpr float kDcHz = 20.0f;
    static constexpr float kOutGain = 0.5f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    void processScalar(float* left, float* right) noexcept; // the strings sample by sample: the tests' reference

    // The laws (the knob texts and the tests).
    static int note(float v) noexcept;       // 24 … 96
    static int chord(float v) noexcept;      // 0 … 7
    static float decaySec(float v) noexcept; // 0.05 … 10
    static float brightHz(float v) noexcept; // 500 … 16000
    static int percent(float v) noexcept;    // 0 … 100
    static float chordSemis(int chord, int voice) noexcept;
    static const char* chordName(int chord) noexcept;

    // Introspection (tests): the loop period of channel `ch`, voice `v`, in samples.
    double period(int ch, int v) const noexcept { return period_[ch][v]; }

private:
    void render(float* left, float* right, bool reference) noexcept;
    void targets(bool snap) noexcept;
    void tune() noexcept;
    void clearState() noexcept;
    template <bool Fresh> void run(const float* left, const float* right) noexcept; // into rows_
    void strings(int ch, float* io) noexcept; // the same for one channel of a full ring, every age ≥ 4; to its sums

    double fs_ = 44100.0;
    float v_[base::kKnobs]{1.0f / 3.0f, 2.0f / 7.0f, 0.5f, 0.7f, 0.3f, 0.4f};
    float lastV_[5]{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    double periodTgt_[2][kVoices]{}, period_[2][kVoices]{};
    double decay_ = 0.7, bright_ = 0.5; // s; the loop low-pass coefficient
    bool ageDirty_ = true, gainDirty_ = true, gliding_ = false;
    int lastNote_ = -1, lastChord_ = -1, lastSpread_ = -1, lastDecay_ = -1, lastBrightness_ = -1;

    int len_ = 0, w_ = 0;
    int fill_ = 0;                    // samples written since the last clear (capped at len_): older reads return 0
    std::unique_ptr<float[]> buf_[2]; // 4·len_ floats
    int age_[2][kVoices]{};           // ⌊the read age⌋ (≥ 1)
    alignas(16) float frac_[2][kVoices]{}, gain_[2][kVoices]{}, inGain_[2][kVoices]{};
    alignas(16) float lp_[2][kVoices]{};
    alignas(16) float rows_[2][base::kBlockFrames][kVoices]{}; // the block's voice outputs w_v, summed four at a time
    float dcX_[2]{}, dcY_[2]{}, dcR_ = 0.997f;
};
} // namespace fx
