// What TRACK MENU's AUTOMATION bar and the AUTOMATION page know of the recorded motion (v1 ui/screens/motion/MotionLanes.h,
// which read the document's pattern): view "motion" — the selected track's locks in the current pattern. The app
// fills it from the model; null = no motion (NO AUTOMATION).
//   slots     every lock slot of the selected track with the parameter key it drives now (the track slots by their
//             parameter, FX1 / FX2 slots by the effect the FX slot holds; v1 motion::specOf): the lanes' names and
//             values, and the ADD PARAMETER list. A slot missing here has no lane.
//   lanes     bit s = lock slot s holds a lock on one of the pattern's steps
//   added     bit s = a lane added with ADD PARAMETER that holds no point yet (popup `motion.addParameter`)
//   recordedSteps  bit s = step s holds a point of an ON MOTION RECORD lane (model::Track::motion)
// The lock values themselves are read through ParamSource::lockOf(key, trackScope, step 1–128).
#pragma once

#include "base/StepMask.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
struct MotionSlot
{
    int slot = 0;           // the lock slot 0–127
    std::string_view key{}; // the parameter it locks (catalogue key)
    std::string_view group{}; // the ADD PARAMETER list's group (the parameter's group, or FX1 / FX2)
};

struct MotionView
{
    int length = 16;             // lint-ok: a default pattern length, not a count. The pattern's steps (≤ 128)
    std::uint64_t lanes = 0;     // bit s = lock slot s holds a lock on one of the pattern's steps
    base::StepMask stepsMask; // bit s = step s (0-based) holds at least one lock
    std::uint64_t added = 0;     // bit s = lane added with ADD PARAMETER, no point yet
    std::span<const MotionSlot> slots{};
    int playStep = 0; // 1–128 while the transport plays this pattern, 0 = none
    std::uint64_t lanesHi = 0, addedHi = 0; // `lanes` / `added` of the slots 64–127 (bit s − 64; the GRAIN knobs)

    static constexpr int kSlotBits = 128; // lint-ok: the slot bits of the two words, not a count
    // Slot s (0–127) is a recorded lane / an added one.
    bool lane(int s) const noexcept { return bit(lanes, lanesHi, s); }
    bool isAdded(int s) const noexcept { return bit(added, addedHi, s); }
    static bool bit(std::uint64_t lo, std::uint64_t hi, int s) noexcept
    {
        return s >= 0 && s < kSlotBits && ((s < kSlotBits / 2 ? lo : hi) >> (s % (kSlotBits / 2)) & 1u) != 0;
    }
    // MOTION RECORD (ported from tristantinus's SP-16 APP, its own design): bit s = step s (0-based) holds a point of
    // an ON recorded lane of the track in this pattern (TRACK MENU's SEQUENCE card underlines those steps).
    base::StepMask recordedSteps;
    // Bit s = lock slot s holds a recorded MOTION RECORD lane (model::Track::motion) in this pattern.
    std::uint64_t recordedSlots = 0, recordedSlotsHi = 0;
    // Recorded lanes in this pattern whose parameter is not already counted in `lanes` / `lanesHi`.
    int pluginLanes = 0;
    int recordedLanes = 0;
    bool isRecorded(int s) const noexcept { return bit(recordedSlots, recordedSlotsHi, s); }
};
} // namespace gui::screens
