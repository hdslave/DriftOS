// The dynamic EQ's saved control order and display units. Only the first six controls
// have step locks, so every band gets a range lock independent of the page on screen.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cmath>

namespace base::deq
{
inline constexpr double kMaxCycles = 0.46; // full 20 kHz at 44.1 kHz, with margin below Nyquist
inline constexpr int kBins = 128; // log-spaced display columns
inline constexpr int kBands = 4, kOutput = 4, kMix = 5;
enum Control { Frequency, Gain, Q, Threshold, Ratio, Attack, Release, Mode, Shape, Count };
enum Trigger { Off, Above, Below };
enum Filter { LowShelf, Bell, HighShelf };
constexpr int index(int band, Control control) { return kKnobs + band * Count + control; }
static_assert(index(kBands - 1, Shape) + 1 == kEffectKnobs);
constexpr std::array<int, kEffectPage> page(int band)
{
    return {index(band, Frequency), index(band, Gain), index(band, Q), index(band, Threshold), band,
            index(band, Ratio), index(band, Attack), index(band, Release), index(band, Mode),
            index(band, Shape), kOutput, kMix};
}

constexpr float gain(float v) { return 30.0f * (v - 0.5f); }
constexpr float range(float v) { return 36.0f * (v - 0.5f); }
constexpr float threshold(float v) { return 72.0f * (v - 1.0f); }
constexpr float ratio(float v) { return 1.0f + 19.0f * v; }
constexpr float q(float v) { return 0.3f + 11.7f * v; }
inline constexpr float kQSteps = 117.0f, kShelfQSteps = 17.0f; // tenths above Q 0.3
// Use the engine's bounds for values read from a project, including invalid enum indices.
constexpr float normalized(float v) { return v >= 0 ? (v <= 1 ? v : 1) : 0; }
constexpr int choice(float v) { return static_cast<int>(normalized(v) * 2.0f + 0.5f); }
inline float frequency(float v) { return 20.0f * std::pow(1000.0f, v); }
inline float attack(float v) { return 0.2f * std::pow(1000.0f, v); }
inline float release(float v) { return 10.0f * std::pow(200.0f, v); }
} // namespace base::deq
