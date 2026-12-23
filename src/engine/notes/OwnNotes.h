// The notes of a chord that play at a velocity or for a length of their own (model::kNoteVelSlots, kNoteLenSlots), by
// NOTE slot. MidiStage reads them from the step's locks; the MIDI out, the MIDI FX stage and the PLUGIN tracks' sink
// play them. A note without one plays as its trigger does.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace engine::notes
{
struct OwnNotes
{
    std::array<std::int32_t, base::kMidiNotesPerStep> lengths {};    // frames, 0 = none
    std::array<std::uint8_t, base::kMidiNotesPerStep> velocities {}; // 1–127, 0 = none
    bool any = false;

    int velocity(std::size_t slot, int trigger) const noexcept
    {
        return velocities[slot] != 0 ? velocities[slot] : trigger;
    }
    std::int64_t length(std::size_t slot, std::int64_t trigger) const noexcept // never longer than the trigger's
    {
        return lengths[slot] != 0 && lengths[slot] < trigger ? lengths[slot] : trigger;
    }
};
} // namespace engine::notes
