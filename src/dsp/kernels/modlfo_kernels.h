// The LFO kit of RING MOD, TREMOLO and AUTO PAN (ported from tristantinus's SP-16 APP, its own designs): the RATE law
// of the knob family Family::Tremolo (fx/Knobs.cpp; dsp/ may not include fx/, so the two tables are mirrored here and
// tests/unit/fx/test_fx_modlfo.cpp checks they agree), a fast sine in cycles and a linear gain ramp over one control
// sub-block.
//
//   RATE   free: 0.05·400^v Hz (0.05 … 20 Hz; at the grid's steps v = i/100, the knob's text; continuous between
//          them so an LFO or lock on RATE glides); SYNC: i = rint(7·v) into 32, 16, 8, 4, 2, 1, 1/2, 1/4 beats per
//          cycle (8 BAR … 1/16 note), the tempo of ProcessContext every block
//   sine   the odd Taylor polynomial to y⁹ on the folded quarter wave, |error| < 2e-4 (the LFOs; the RING MOD
//          carrier uses its own interpolated sine table — see fx/effects/RingMod.cpp)
//   ramp   the control value moves linearly over one sub-block of kCtl frames (no zipper on gain changes)
//
// Block-rate maths (pow) runs only when RATE, SYNC or the tempo changed. Audio thread: no allocation.
#pragma once

#include "base/NearMath.h"
#include "dsp/kernels/chorus_params.h"

#include <cmath>

namespace dsp::modlfo
{
constexpr int kCtl = 32;             // control sub-block: LFOs, gain targets and filter coefficients move per 32 frames
constexpr float kRateMinHz = 0.05f;  // RATE 0
constexpr float kRateRatio = 400.0f; // RATE 100 = 20 Hz
constexpr int kSyncSteps = 8;        // sync grid {0, 8}
constexpr int kSyncFrac[kSyncSteps][2] = {{32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}, {1, 2}, {1, 4}};

// Free RATE in Hz of the stored fraction v (0 … 1).
inline float freeHz(float v) noexcept
{
    v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    return static_cast<float>(static_cast<double>(kRateMinHz) *
                              std::pow(static_cast<double>(kRateRatio), static_cast<double>(v)));
}

// SYNC RATE in Hz of the stored step fraction v at `bpm` (a cycle of a/b beats).
inline float syncHz(float v, float bpm) noexcept
{
    int i = mod::rintIdx(0, kSyncSteps, v);
    i = i < 0 ? 0 : (i >= kSyncSteps ? kSyncSteps - 1 : i);
    return mod::syncHz(kSyncFrac[i][0], kSyncFrac[i][1], bpm);
}

inline float rateHz(float v, bool sync, float bpm) noexcept
{
    return sync ? syncHz(v, bpm) : freeHz(v);
}

// sin(2π·x) for x in cycles (any value).
inline float sinCycle(float x) noexcept
{
    x -= base::floorExact(x); // std::floor, without the library call per sample
    float t = x < 0.5f ? x : x - 1.0f; // −0.5 … 0.5
    if (t > 0.25f)                     // fold to the quarter wave −0.25 … 0.25
        t = 0.5f - t;
    else if (t < -0.25f)
        t = -0.5f - t;
    constexpr float kTwoPi = 6.28318530717959f;
    const float y = t * kTwoPi, y2 = y * y;
    return y * (1.0f - y2 * (1.0f / 6.0f - y2 * (1.0f / 120.0f - y2 * (1.0f / 5040.0f - y2 * (1.0f / 362880.0f)))));
}

// TREMOLO / AUTO PAN wave: the sine morphing to a square as SHAPE goes 0 → 1, held to −1 … 1 (the polynomial
// overshoots 1 by a hair at its peak; a gain law 1 − depth·w would then dip below 0).
inline float wave(float phase, float shape) noexcept
{
    const float v = sinCycle(phase);
    const float sq = v >= 0.0f ? 1.0f : -1.0f;
    const float w = v + (sq - v) * shape;
    return w > 1.0f ? 1.0f : (w < -1.0f ? -1.0f : w);
}

// A value that moves linearly to its target over one control sub-block: begin(n), n × next(), end().
struct Ramp
{
    float cur = 0.0f, target = 0.0f, step = 0.0f;
    void set(float v) noexcept { target = v; }
    void snap(float v) noexcept
    {
        cur = target = v;
        step = 0.0f;
    }
    void begin(int n) noexcept { step = (target - cur) / static_cast<float>(n); }
    float next() noexcept { return cur += step; }
    void end() noexcept { cur = target; }
};
} // namespace dsp::modlfo
