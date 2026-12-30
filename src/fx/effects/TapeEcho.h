// TAPE ECHO — ported from tristantinus's SP-16 APP (its own design and DSP): one tape loop. FX1/FX2 (the track inserts
// only, as in the SP-16 APP).
//
//   in → mono → [+ feedback] → tape saturation → tape (a ring, the record head)
//   tape --(read at the delay + wow/flutter/drift, cubic Hermite)--> TONE low-pass → wet L / R
//   wet L → 100 Hz high-pass → × FEEDBACK → back to the record head
// Two playback reads (wow in quadrature, flutter inverted) give a slightly decorrelated stereo output. TIME changes
// glide (the read head slews like varispeed tape, ~120 ms), so turning TIME repitches the repeats. FEEDBACK goes to
// 110 %: the saturator bounds the self-oscillation.
//
// Knobs k (step fractions of the knob set's grids, fx/knobs/tapeecho.cpp):
//   0 TIME     FREE 10·295^v ms (10 … 2950 ms); SYNC one of 14 note values (1/32 … 1 BAR) of the tempo
//   1 FEEDBACK 0 … 110 %        2 TONE 1.5 … 12 kHz        3 DRIVE (saturation; the wet gets sqrt(gain) make-up)
//   4 FLUTTER  wow 0.6 Hz up to 0.8 %, flutter 6.5 Hz up to 0.25 %, drift up to 0.3 %
//   5 MIX      the shell's crossfade (CrossfadeK5: dry·(1 − m) + wet·m, the original's law)
// Option 0 = SYNC ("fx.tapeecho.sync"), on by default.
//
// Changes from the original, each for hdslaveOS: the tape holds 2.9525 s + 520 samples at every sample rate (the
// original's 2^17 samples gave 2.97 s at 44.1 kHz, less at 48 kHz); it is cleared logically (a fill counter: samples
// older than the last clear read as 0, so no block memsets the tape); a fresh or reset instance starts asleep (its idle
// point: zero in gives exact zeros out); the wet signal is the effect's output and the shell mixes it; the original's
// libm-free approximations of 2^x and sqrt in the per-block derivation are exact here (the per-sample sine and soft
// clip are the original's).
//
// Real time: prepare() allocates the tape (≈ 520 KB at 44.1 kHz, 569 KB at 48 kHz); process() never allocates.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <memory>

namespace fx
{
class TapeEcho final : public EffectBase
{
public:
    enum Option : int
    {
        kOptSync = 0
    };
    static constexpr int kDivisions = 14;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kOptSync, kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    // The reference: the original's loop, one frame at a time. process() gives the same bits with the fresh
    // per-frame values computed four frames at a time (tests/unit/fx/test_fx_tapeecho.cpp).
    void processScalar(float* left, float* right, const ProcessContext&) noexcept;

    static double freeMs(float v) noexcept;     // FREE TIME: 10·295^v ms
    static float divisionBeats(int i) noexcept; // SYNC TIME: note value i (0 … 13) in beats
    static int divisionOf(float v) noexcept;    // the SYNC step of a step fraction (the knob set's 14-step grid)

    float timeMs() const noexcept { return timeMs_; } // the target delay (readout)
    float delaySamples() const noexcept { return dCur_; }
    bool asleep() const noexcept { return asleep_; }
    int tapeLength() const noexcept { return cap_; }

private:
    struct Run // the loop's running values (the members, while a block is processed)
    {
        float d, lpL, lpR, hpx, hpy, wph, fph, drift;
        unsigned rng;
        float wetPeak;
        int since;
    };
    template <bool Vector> void run(float* left, float* right, const ProcessContext& ctx) noexcept;
    void loopScalar(Run& s, float fb0, float dfb, float* left, float* right) noexcept;
    void loopVector(Run& s, float fb0, float dfb, float* left, float* right) noexcept;
    float recordSample(float rec, int i) const noexcept;
    float outputGain(int i) const noexcept;
    void frame(Run& s, int i, float fbk, float dL, float dR, float& left, float& right) noexcept;
    void deriveTime() noexcept;
    void updateHeads() noexcept;
    void deriveDrive() noexcept;
    void deriveTone() noexcept;
    void snapControls() noexcept;
    void clearTape() noexcept;
    float read(float d) const noexcept;
    float readAt(int whole, float frac, int w, int filled) const noexcept;
    void readTaps(const int* whole, const float* frac, int i, float* out) const noexcept;
    int wrapped(int i) const noexcept { return i < cap_ ? i : i - cap_; }

    float fs_ = 44100.0f, bpm_ = 120.0f;
    // TIME 1/8D (SYNC), FB 40, TONE 60, DRIVE 30, FLUTTER 30
    float v_[base::kKnobs] = {7.0f / 13.0f, 0.4f, 0.6f, 0.3f, 0.3f, 0.0f};
    bool sync_ = true;
    // derived
    float requestedDelay_ = 4.0f, dTgt_ = 4.0f, dCur_ = 4.0f, glide_ = 0.0f, timeMs_ = 0.0f;
    float fbCur_ = 0.0f, lpA_ = 0.0f, hpA_ = 0.0f, drvG_ = 1.0f, drvIg_ = 1.0f, makeUp_ = 1.0f;
    float wowA_ = 0.0f, flutA_ = 0.0f, driftA_ = 0.0f;
    // Amplitudes at the start of the next block. FLUTTER moves the heads
    // over several blocks. DRIVE crossfades both the record curve and make-up.
    float wowStart_ = 0.0f, flutStart_ = 0.0f, driftStart_ = 0.0f;
    float wowStep_ = 0.0f, flutStep_ = 0.0f, driftStep_ = 0.0f;
    int flutterLeft_ = 0;
    float oldDrive_ = 1.0f, oldInv_ = 1.0f, oldMakeUp_ = 1.0f;
    float wowPh_ = 0.0f, wowInc_ = 0.0f, flutPh_ = 0.25f, flutInc_ = 0.0f, drift_ = 0.0f, driftC_ = 0.0f;
    unsigned rng_ = 0x12345678u;
    float lpL_ = 0.0f, lpR_ = 0.0f, hpX_ = 0.0f, hpY_ = 0.0f;
    // idle gate
    bool asleep_ = true, snap_ = true;
    int lowTail_ = 0, sinceWrite_ = 0;
    // the tape
    std::unique_ptr<float[]> tape_;
    int cap_ = 0, maxD_ = 0, w_ = 0, filled_ = 0;
};
} // namespace fx
