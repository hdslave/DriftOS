// The track LFO's value laws (LFO-002/003/004/008; ported from v1 core/util/lfo/LfoLaw), shared by the engine
// (engine/mod/Lfo*), the LFO screen's captions and the view-models. Pure, header-only, RT-safe (speedHz is called on
// parameter changes only, never per sample).
//
//   lfo.speed        knob 0–127 (fine 0.1). Free: stock 1.60's law, measured from outside (tristantinus's SP-16 APP
//                    notes: SPEED 0 / 21 / 49 / 80 / 105 / 127 within 0.5 %): one cycle lasts 1/16 s + 15.9375 s ·
//                    (v/127)², so a higher value is slower — 0 = 16 Hz, 21 (the default) ≈ 2 Hz, 127 = 1/16 Hz. SYNC
//                    (not measured on stock): the knob picks one division of the active table in equal zones, slow →
//                    fast. The default table counts steps as the manual does (A p.42: 128 … 1/2 step, plan §5.5); v1's
//                    musical table (16 BARS … 1/32T) is kept as an option.
//   lfo.depth        0–127 → depth/127 of the destination's normalised range, bipolar (LFO-003)
//   lfo.phase        0–127 → v/128 of a cycle (every value a distinct start phase) (LFO-004)
//   lfo.randomSeeds  0–127 → the xorshift32 seed of the Random shape (LFO-008): the same number, the same sequence
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace model::lfo
{
constexpr float kMinHz = 0.01f, kMaxHz = 40.0f; // the oscillator's range (Lfo::setSpeedHz); the free knob stays inside
constexpr float kShortestCycle = 0.0625f, kCycleSpan = 15.9375f; // seconds: the free knob's cycle at 0, and 0 → 127
constexpr float kKnobMax = 127.0f;
// Reserved native values keep every existing 0–127 project's tempo division intact.
constexpr int kSteps256 = 128, kSteps512 = 129;
template <typename Speed> constexpr bool extendedSpeed(Speed value) noexcept
{
    return value == static_cast<Speed>(kSteps256) || value == static_cast<Speed>(kSteps512);
}
constexpr float clampSpeed(float knob) noexcept
{
    return extendedSpeed(knob) ? knob : (!(knob >= 0.0f) ? 0.0f : (knob > kKnobMax ? kKnobMax : knob));
}
constexpr float stockSpeed(float knob) noexcept { return extendedSpeed(knob) ? 0.0f : clampSpeed(knob); }
// The free knob 0–127 a SPEED value plays at with SYNC off: SYNC's longest (128 / 129) are its slow end, 127.
constexpr float freeSpeed(float knob) noexcept { return extendedSpeed(knob) ? kKnobMax : clampSpeed(knob); }

constexpr float speedHz(float knob) noexcept
{
    const float x = freeSpeed(knob) / kKnobMax;
    return 1.0f / (kShortestCycle + kCycleSpan * x * x); // 0 → 16 Hz, 127 → 0.0625 Hz
}

// One SYNC division: quarters per LFO cycle and its caption.
struct SyncDivision
{
    double quarters;
    std::string_view label;
};
enum class SyncTable : std::uint8_t { Steps, Musical };

// The manual's step counts, longest first (a step = 1/16 note = 0.25 quarter).
inline constexpr std::array<SyncDivision, 14> kStepDivisions {{
    {128.0, "512"}, {64.0, "256"}, {32.0, "128"}, {16.0, "64"}, {12.0, "48"}, {8.0, "32"}, {4.0, "16"}, {3.0, "12"},
    {2.0, "8"},    {1.0, "4"},   {0.75, "3"},  {0.5, "2"},  {0.25, "1"}, {0.125, "1/2"},
}};
// v1's musical divisions, longest first (03-ui/enumerations.md "Speed, sync"; ours).
inline constexpr std::array<SyncDivision, 17> kMusicalDivisions {{
    {64.0, "16 BARS"}, {32.0, "8 BARS"}, {16.0, "4 BARS"},    {8.0, "2 BARS"},      {4.0, "1 BAR"},
    {2.0, "1/2"},      {1.5, "1/4."},    {1.0, "1/4"},        {0.75, "1/8."},       {2.0 / 3.0, "1/4T"},
    {0.5, "1/8"},      {0.375, "1/16."}, {1.0 / 3.0, "1/8T"}, {0.25, "1/16"},       {1.0 / 6.0, "1/16T"},
    {0.125, "1/32"},   {1.0 / 12.0, "1/32T"},
}};

constexpr std::span<const SyncDivision> divisions(SyncTable t) noexcept
{
    return t == SyncTable::Musical ? std::span<const SyncDivision> {kMusicalDivisions}
                                   : std::span<const SyncDivision> {kStepDivisions};
}

// The division a SPEED knob value selects in SYNC.
constexpr int syncDivisionIndex(float knob, SyncTable t = SyncTable::Steps) noexcept
{
    const int extension = t == SyncTable::Steps ? 2 : 0;
    if (extension != 0 && extendedSpeed(knob))
        return knob == kSteps512 ? 0 : 1;
    const int n = static_cast<int>(divisions(t).size()) - extension;
    const float v = stockSpeed(knob);
    const int i = static_cast<int>(v * static_cast<float>(n) / (kKnobMax + 1.0f));
    return extension + (i < n ? i : n - 1);
}
// The lowest knob value of a division (the value the UI writes when it steps through the divisions).
constexpr float syncDivisionKnob(int index, SyncTable t = SyncTable::Steps) noexcept
{
    const int extension = t == SyncTable::Steps ? 2 : 0;
    if (extension != 0 && index < extension)
        return index <= 0 ? kSteps512 : kSteps256;
    const int n = static_cast<int>(divisions(t).size()) - extension;
    const int legacyIndex = index - extension;
    const int i = legacyIndex < 0 ? 0 : (legacyIndex >= n ? n - 1 : legacyIndex);
    const int k = (i * 128 + n - 1) / n; // ceil(i · 128 / n)
    return static_cast<float>(k);
}
constexpr double syncQuarters(float knob, SyncTable t = SyncTable::Steps) noexcept
{
    return divisions(t)[static_cast<std::size_t>(syncDivisionIndex(knob, t))].quarters;
}

constexpr float depth01(float v) noexcept { return (! (v >= 0.0f) ? 0.0f : (v > kKnobMax ? kKnobMax : v)) / kKnobMax; }
constexpr float phase01(float v) noexcept { return (! (v >= 0.0f) ? 0.0f : (v > kKnobMax ? kKnobMax : v)) / 128.0f; }

// A non-zero xorshift32 state for a Random Start number (splitmix-style scramble, so neighbouring numbers differ).
constexpr std::uint32_t seedOf(int randomStart) noexcept
{
    std::uint32_t x = static_cast<std::uint32_t>(randomStart) * 0x9E3779B9u + 0x7F4A7C15u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    x ^= x >> 16;
    return x != 0 ? x : 0x6D2B79F5u;
}
// One xorshift32 step (Marsaglia 13/17/5): the Random shape's sequence.
constexpr std::uint32_t xorshift32(std::uint32_t x) noexcept
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}
// A state as a value in [−1, 1] (24 significant bits, exact in float).
constexpr float bipolar(std::uint32_t x) noexcept
{
    return static_cast<float>(static_cast<std::int32_t>(x >> 8) - 0x800000) / 8388608.0f;
}
} // namespace model::lfo
