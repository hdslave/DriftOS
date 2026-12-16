// How MASTER METER moves between the engine's readings. The bars, the marks and the graph glide at the display's rate;
// what they glide to is the engine's value, and MAX, the headline and the held peak settle on it exactly.
//
//   Level bars, PHASE, MOMENTARY's bar and SHORT TERM's mark follow their readings as critically damped springs: no
//   jump, no overshoot from rest, the same path at any frame rate. A peak's bar covers 95 % of a step in 70 ms, RMS in
//   120 ms, the loudness bars (a reading every 100 ms) in 190 ms.
//   The engine's peak falls as soon as it has risen, so a bar that only followed it would turn back short of a drum
//   hit's top. The peak's bar aims at the top for 80 ms, gets there, and then comes down to the falling reading.
//   The graph scrolls continuously: its NOW edge runs at 10 steps a second and is steered to stay 0.8 of a step
//   behind the engine's count on average, so it neither hops when a step arrives nor waits for a late one.
//   The readouts of values that change every frame (RMS, a stage's dB, PHASE) are refreshed 5 times a second, so they
//   can be read.
//
// step() once a frame with the view and the time; after a stall (or on the first frame) everything stands where its
// reading is.
#pragma once

#include "gui/screens/mixer/MasterMeterView.h"

#include <array>
#include <cstddef>

namespace gui::screens
{
// A critically damped spring toward a target: `rate` in 1/s, 95 % of a step from rest in 4.74 / rate seconds.
struct Glide
{
    float at = 0.0f, velocity = 0.0f;
    void snap(float target) noexcept
    {
        at = target;
        velocity = 0.0f;
    }
    void step(float target, float rate, float seconds) noexcept;
};

class MasterMeterMotion
{
public:
    using View = MasterMeterView;
    static constexpr float kFloorDb = -66.0f;  // silence: below every RANGE
    static constexpr float kFloorLufs = -80.0f;
    static constexpr float kPeakRate = 68.0f, kRmsRate = 40.0f, kLoudnessRate = 25.0f, kPhaseRate = 25.0f;
    static constexpr double kPeakAimMs = 80.0;     // a top is aimed at this long,
    static constexpr float kPeakReturnDb = 40.0f;  // then left at this many dB a second (the engine's fall is 20)
    static constexpr double kStallMs = 250.0, kReadoutMs = 200.0, kStepMs = 100.0, kScrollLag = 0.8;

    struct Tap
    {
        float peakDb[2] {kFloorDb, kFloorDb}, holdDb[2] {kFloorDb, kFloorDb}, rmsDb[2] {kFloorDb, kFloorDb};
    };

    void step(const View& v, double nowMs) noexcept;

    const Tap& tap(int i) const noexcept { return shown_[static_cast<std::size_t>(i)]; }
    float momentary() const noexcept { return momentary_.at; }
    float shortTerm() const noexcept { return shortTerm_.at; }
    float correlation() const noexcept { return correlation_.at; }
    double scroll() const noexcept { return scroll_; } // the graph's NOW edge, in history steps since RESET
    const View& readouts() const noexcept { return readouts_; }
    bool moving() const noexcept { return moving_; }   // something is still on its way

private:
    struct TapGlides
    {
        Glide peak[2], hold[2], rms[2];
        float aimDb[2] {kFloorDb, kFloorDb}; // where the peak's bar is going
        double aimAtMs[2] {-1e18, -1e18};    // since when
    };
    void scroll(const View& v, double nowMs, double elapsedMs, bool snap) noexcept;

    std::array<TapGlides, View::kTaps> taps_ {};
    std::array<Tap, View::kTaps> shown_ {};
    Glide momentary_, shortTerm_, correlation_;
    View readouts_ {};
    double lastMs_ = -1e18, readoutAtMs_ = -1e18, stepAtMs_ = -1e18;
    double scroll_ = 0.0;
    std::uint32_t total_ = 0;
    bool moving_ = false;
};
} // namespace gui::screens
