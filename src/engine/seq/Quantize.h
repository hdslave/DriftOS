// Record quantise (SEQ-042; ported from v1 core/util/sequencer/RecordQuantize.h): where a live hit is stored when the
// sequencer records it. RT-safe, header-only, no allocation.
//
// Units: a step is a 1/16 note (SEQ-002); offsets are in 1/48 step (SEQ-005, −47…+47, model::musictime). The grid is
// in 1/48 steps, from the project's PAD QUANTIZE (model::QuantizeUnit): OFF = 1 (the exact timing), STEP = 48,
// BEAT = 192, BAR = 768, PATTERN = length × 48 (every hit on step 1), and the sub-step grids 1/32 = 24, 1/16T = 32,
// 1/8T = 64, 1/8 = 96.
#pragma once

#include "model/Enums.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace engine::seq
{
inline constexpr int kOffsetsPerStep = model::musictime::kOffsetsPerStep; // 1/48 step (SEQ-005)
inline constexpr int kMaxOffset = model::musictime::kMaxOffset;           // ±47

constexpr int gridIn48ths(model::QuantizeUnit q, int length) noexcept
{
    switch (q)
    {
        case model::QuantizeUnit::Off: return 1;
        case model::QuantizeUnit::Step: return kOffsetsPerStep;
        case model::QuantizeUnit::Beat: return model::musictime::kStepsPerBeat * kOffsetsPerStep;
        case model::QuantizeUnit::Bar: return model::musictime::kStepsPerBar * kOffsetsPerStep;
        case model::QuantizeUnit::Pattern: break;
        case model::QuantizeUnit::ThirtySecond: return kOffsetsPerStep / 2;
        case model::QuantizeUnit::SixteenthTriplet: return kOffsetsPerStep * 2 / 3;
        case model::QuantizeUnit::EighthTriplet: return kOffsetsPerStep * 4 / 3;
        case model::QuantizeUnit::Eighth: return kOffsetsPerStep * 2;
    }
    return (length < 1 ? 1 : length) * kOffsetsPerStep;
}

// Where a recorded hit is stored: step 0…length−1 of the pass the quantised point falls in, plus its offset.
struct RecordedPosition
{
    int step = 0;
    int offset48 = 0;     // −47…+47
    bool wrapped = false; // the quantised point is the next pass's step 1
};

// `pos` = the hit's position in steps from the start of the current pass, 0 ≤ pos < length. `swingSteps` = the swing
// delay of odd steps in steps (0–0.75). grid48 > 1 snaps to the straight grid; the trigger is stored on the step whose
// line is at or before the grid point, the rest as its offset. Swing is not compensated — quantised recordings swing
// like step entry. grid48 = 1 (OFF) stores the exact timing as the nearest step + offset, compensated for that step's
// swing so the playback lands on the hit (±1/96 step), within the offset's ±47.
inline RecordedPosition quantizeHit(double pos, int length, int grid48, double swingSteps) noexcept
{
    RecordedPosition r;
    if (length < 1)
        length = 1;
    if (grid48 <= 1)
    {
        int step = static_cast<int>(std::floor(pos + 0.5));
        const double swing = (step & 1) != 0 ? swingSteps : 0.0;
        int off = static_cast<int>(std::lround((pos - step - swing) * kOffsetsPerStep));
        off = off < -kMaxOffset ? -kMaxOffset : (off > kMaxOffset ? kMaxOffset : off);
        if (step >= length)
        {
            step -= length;
            r.wrapped = true;
        }
        r.step = step;
        r.offset48 = off;
        return r;
    }
    // A loop can cut the last interval short. Its downbeat is the next grid line even
    // when the subdivision does not divide the pattern length. Ties go forward.
    const double at = pos * kOffsetsPerStep;
    const int end = length * kOffsetsPerStep;
    const int left = static_cast<int>(at / grid48) * grid48;
    const int right = std::min(left + grid48, end);
    const int point = at - left < right - at ? left : right;
    if (point == end)
        return {0, 0, true};
    return {point / kOffsetsPerStep, point % kOffsetsPerStep, false};
}
} // namespace engine::seq
