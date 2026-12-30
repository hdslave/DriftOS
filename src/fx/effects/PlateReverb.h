// PLATE REVERB — ported from tristantinus's SP-16 APP, its own code: J. Dattorro's published figure-8 plate ("Effect
// Design, Part 1", JAES 1997, its public delay lengths at 29761 Hz scaled to the sample rate) with the original's
// hardening. DriftOS's FDN REVERB stays as it is; this is a second, brighter and denser reverb beside it.
//
//   in → mono → PRE DELAY → TONE (input bandwidth low-pass) → four series diffusion allpasses (0.75 0.75 0.625 0.625)
//   tank, per branch: [+ the other branch × decay] → modulated allpass (0.7, ±16 samples by a 1 Hz triangle) → delay
//         → DAMPING low-pass → 60 Hz high-pass → × decay → allpass (0.5) → delay → the other branch
//   wet L / R = seven decorrelating taps on both branches (Dattorro's output network) × 0.6
//
// Knobs k (step fractions, fx/knobs/platereverb.cpp):
//   0 PRE DELAY 0 … 80 ms         1 ROOM SIZE every tank length × (0.4 + 0.8·v); it glides (full range in ≈ 1.5 s)
//   2 DECAY     tank feedback 0.25 … 0.95, ramped across each block
//   3 DAMPING   tank low-pass coefficient 1 − 0.9·v      4 TONE input low-pass coefficient 0.15 + 0.85·v
//   5 MIX       the shell's crossfade (CrossfadeK5: dry·(1 − m) + wet·m, the original's law)
// Idle gate (the original's): input below −120 dBFS for 0.5 s and the wet tail below −120 dBFS for 512 samples clear
// the tank and put the plate to sleep (exact zeros out, no tank work) until input comes back.
//
// Changes from the original, each for hdslaveOS: the delay lines are sized in prepare() for the sample rate (powers of
// two that hold the largest ROOM SIZE and PRE DELAY at that rate; the original's fixed lines cut ROOM SIZE short from
// 46 kHz and PRE DELAY from 52 kHz; at 44.1 kHz the sizes are the original's and so is the output, bit for bit); they
// are cleared logically (one write position serves every line, and a read older than the last clear gives 0, so no
// block or reset memsets the ≈ 240 KB of lines); a fresh or reset instance starts asleep (its idle point: zero in
// gives exact zeros out); while asleep (nothing in the tank) ROOM SIZE and DECAY take effect at once instead of gliding
// and ramping through the first notes after them; the wet signal is the effect's output and the shell mixes it; the
// original's stale-slot counter is gone (hdslaveOS resets an effect when it is switched in).
//
// Real time: prepare() allocates the lines (≈ 240 KB at 44.1 kHz, 304 KB at 48 kHz, 608 KB at 96 kHz); process()
// never allocates.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace fx
{
class PlateReverb final : public EffectBase
{
public:
    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    // The reference: the original's loop for every block. process() gives the same bits, four frames at a time
    // whenever the tap lengths allow it, also while ROOM SIZE glides (tests/unit/fx/test_fx_platereverb.cpp).
    void processScalar(float* left, float* right) noexcept;

    static float preDelayMs(float v) noexcept { return 80.0f * (v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v)); }
    static float feedbackOf(float decay01) noexcept; // tank feedback 0.25 … 0.95

    bool asleep() const noexcept { return asleep_; }
    float roomScale() const noexcept { return sCur_; } // the gliding ROOM SIZE scale (k·(0.4 + 0.8·size))
    int preDelaySamples() const noexcept { return preLen_; }
    std::size_t lineFloats() const noexcept { return floats_; } // usable delay capacity, excluding gaps
    std::size_t storageFloats() const noexcept { return floats_ ? floats_ + kGap * (kLines - 1) : 0; }

private:
    static constexpr std::size_t kGap = 32 / sizeof(float); // 384 extra bytes across the 13 lines
    enum Line : int
    {
        kPre,
        kIn0,
        kIn1,
        kIn2,
        kIn3,
        kMapLeft,
        kD1Left,
        kAp2Left,
        kD2Left,
        kMapRight,
        kD1Right,
        kAp2Right,
        kD2Right,
        kLines
    };
    struct Buf
    {
        float* p = nullptr;
        std::uint32_t mask = 0;
    };

    void tune() noexcept;
    void setLengths(float s) noexcept;
    void clear() noexcept;
    template <bool Guard, bool Moving>
    float runBlock(const float* inL, const float* inR, float* outL, float* outR, float fb,
                   float dfb, float sc, float ds) noexcept;
    template <bool Guard, bool Moving>
    float runBlockVector(const float* inL, const float* inR, float* outL, float* outR, float fb, float dfb, float sc,
                         float ds) noexcept;
    bool fourAtATime() const noexcept;
    bool movesFourAtATime() const noexcept;
    bool vectorLengths_ = false, vectorGlide_ = false, lengthsDirty_ = false;
    template <bool Vector> void run(float* left, float* right) noexcept;

    float fs_ = 44100.0f, k_ = 44100.0f / 29761.0f;
    float v_[base::kKnobs] = {0.0f, 0.5f, 0.5f, 0.3f, 0.8f, 0.0f}; // the original's defaults (k5 MIX is the shell's)
    // derived (the original's rv_tune)
    float dampC_ = 0.73f, bw_ = 0.83f, hpC_ = 0.0f, lfoInc_ = 0.0f;
    int preLen_ = 0, preCur_ = 0; // previous pre-delay tap, crossfaded to preLen_ on a live edit
    int inLen_[4] = {1, 1, 1, 1};
    // ROOM SIZE: the gliding scale and the integer lengths at it
    float sCur_ = 1.0f;
    int mapLen_[2] = {1, 1}, d1Len_[2] = {1, 1}, ap2Len_[2] = {1, 1}, d2Len_[2] = {1, 1};
    int tapL_[7] = {}, tapR_[7] = {};
    float fbCur_ = 0.6f;
    // state (cleared with the lines)
    float lfo_ = 0.0f;
    float band_ = 0.0f, dampL_ = 0.0f, hpL_ = 0.0f, dampR_ = 0.0f, hpR_ = 0.0f, tankL_ = 0.0f, tankR_ = 0.0f;
    // idle gate
    bool asleep_ = true;
    int quiet_ = 0, lowTail_ = 0;
    // the lines: one allocation, one write position for all of them
    std::unique_ptr<float[]> mem_;
    Buf line_[kLines];
    std::size_t floats_ = 0;
    std::uint32_t w_ = 0, guardUntil_ = 0;
    bool primed_ = false; // no read can reach data from before the last clear
};
} // namespace fx
