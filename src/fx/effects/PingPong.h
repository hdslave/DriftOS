// Ping Pong Delay ("pingpong"; ours, a variation of the stock DELAY): a stereo delay whose repeats bounce between
// left and right.
// Two delay lines of the same length cross-feed each other: what comes out of the left line is written into the right
// one and the other way round, so every repeat lands on the other side.
//
//   per sample:  yL, yR = the two lines read D samples back (linear interpolation; D glides to TIME, 50 ms time
//                         constant, so turning TIME bends the repeats like tape and never clicks)
//                yL, yR = LoCut(HiCut(y))          one-pole high-cut (1 … 20 kHz) then one-pole low-cut (20 Hz …
//                                                  1 kHz), inside the loop: every repeat is darker / thinner
//                PING PONG: lineL ← (inL + inR)/2 + sat(g·yR),  lineR ← sat(g·yL)   (mono in, the first repeat left)
//                CROSS:     lineL ← inL + sat(g·yR),            lineR ← inR + sat(g·yL) (stereo in, sides swap)
//                wet = M ± WIDTH·S of (yL, yR)     WIDTH 0 = mono repeats, 100 % = hard left / right
//   sat(x) = x(27 + x²)/(27 + 9x²) on x clamped to ±3 (a rational tanh): FEEDBACK 100 % sustains without blowing up.
//   the shell (descriptor): gate mode 1 (input fade), no wet high-pass, the delays' piecewise mix law of k5.
//
// Knobs k: 0 TIME (the Insert Delay's laws: free ms = rint(10 + 990v); SYNC 1/8 … 2 beats, clamped to 10 … 1000 ms),
// 1 FEEDBACK g = rint(100v)/100, 2 HI CUT 1000·20^v Hz, 3 LO CUT 20·50^v Hz, 4 WIDTH rint(100v) %, 5 MIX (the
// shell's). Option 0 = SYNC ("fx.pingpong.sync"), option 1 = MODE ("fx.pingpong.type1"): PING PONG 0, CROSS 1.
//
// Real time: prepare() allocates the two rings (a power of two ≥ 1 s + 4 samples each: 2 × 256 KB at 44.1/48 kHz,
// 2 × 512 KB at 96 kHz); process() is noexcept, exactly 64 frames, no allocation, no libm per sample (exp/pow only
// when a knob moved or the tempo changed). reset() and kClearState never touch the rings: a high-water count makes
// samples older than the last reset read as zero, so no pre-reset audio comes out and nothing is cleared in the
// audio thread.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <cstdint>
#include <vector>

namespace fx
{
class PingPong final : public EffectBase
{
public:
    enum Option : int
    {
        kOptSync = 0, // options[0] "fx.pingpong.sync"
        kOptMode = 1  // options[1] "fx.pingpong.type1": PING PONG 0, CROSS 1
    };
    static constexpr float kMaxMs = 1000.0f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kOptSync, kOptMode, kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;

    // The parameter laws (also the catalogue formatters' and the tests').
    static float timeMs(float v, bool sync, float bpm) noexcept; // the Insert Delay's free / SYNC laws
    static int feedbackPct(float v) noexcept;                    // 0 … 100
    static float hiCutHz(float v) noexcept;                      // 1 kHz … 20 kHz
    static float loCutHz(float v) noexcept;                      // 20 Hz … 1 kHz
    static int widthPct(float v) noexcept;                       // 0 … 100
    static float saturate(float x) noexcept;

    // Introspection (tests).
    float delaySamples() const noexcept { return static_cast<float>(d_); }
    float delayTarget() const noexcept { return dTarget_; }
    bool cross() const noexcept { return cross_; }

private:
    void init() noexcept; // the constructor state (prepare, kClearState)
    void clearHistory() noexcept;
    void applyParams(float bpm) noexcept;
    float tap(const std::vector<float>& ring, std::uint32_t age) const noexcept;

    double fs_ = 44100.0;
    float v_[base::kKnobs] = {49.0f / 99.0f, 0.45f, 0.75f, 0.25f, 1.0f, 0.45f}; // stored knob fractions
    float applied_[base::kKnobs] = {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    bool sync_ = false, cross_ = false, syncApplied_ = false, previousCross_ = false;
    float bpmApplied_ = -1.0f, bpm_ = 120.0f; // the tempo last seen (SYNC)

    std::vector<float> ringL_, ringR_;
    std::uint32_t mask_ = 0, w_ = 0, written_ = 0, maxDelay_ = 0;
    std::uint64_t lastBlock_ = 0;

    // Keep the fractional position even when a glide step falls below a float ULP.
    double d_ = 441.0, glide_ = 0.0005;
    float dTarget_ = 441.0f;
    float g_ = 0.0f, gTarget_ = 0.0f, wid_ = 1.0f, widTarget_ = 1.0f, smooth_ = 0.002f;
    float lpA_ = 1.0f, hpA_ = 0.0f;
    float lpL_ = 0.0f, lpR_ = 0.0f, hpL_ = 0.0f, hpR_ = 0.0f; // filter states (the high-cut's, the low-cut's low)
};
} // namespace fx
