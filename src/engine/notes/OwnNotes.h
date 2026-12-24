// The notes of a chord that play at a velocity, for a length or from a time of their own (model::kNoteVelSlots,
// kNoteLenSlots, kNoteDelaySlots), by NOTE slot. MidiStage reads them from the step's locks; the MIDI out, the MIDI FX
// stage and the PLUGIN tracks' sink play them. A note without one plays as its trigger does.
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "model/Enums.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace engine::notes
{
struct OwnNotes
{
    std::array<std::int32_t, base::kMidiNotesPerStep> lengths {};    // frames, 0 = none
    std::array<std::int32_t, base::kMidiNotesPerStep> delays {};     // frames after the trigger, 0 = with it
    std::array<std::uint8_t, base::kMidiNotesPerStep> velocities {}; // 1–127, 0 = none
    bool any = false;
    bool delayed = false; // a delay is set
    bool apart = false;   // … and not the same one for every note: this leaves no room for a STRUM

    int velocity(std::size_t slot, int trigger) const noexcept
    {
        return velocities[slot] != 0 ? velocities[slot] : trigger;
    }
    std::int64_t length(std::size_t slot, std::int64_t trigger) const noexcept // never longer than the trigger's
    {
        return lengths[slot] != 0 && lengths[slot] < trigger ? lengths[slot] : trigger;
    }
    // Drops the starts of the notes that do not sound (NOTE2–8 turned OFF, or out of range): they move nothing.
    void startOnly(const std::array<int, base::kMidiNotesPerStep>& keys) noexcept
    {
        delayed = apart = false;
        std::int32_t first = -1;
        for (std::size_t i = 0; i < keys.size(); ++i)
        {
            delays[i] = keys[i] >= 0 ? delays[i] : 0;
            delayed |= delays[i] > 0;
            if (keys[i] < 0)
                continue;
            apart |= first >= 0 && delays[i] != first;
            first = delays[i];
        }
    }
    // A synth of one voice plays them one by one: each ends a frame before the next start.
    void endAtNext(const std::array<int, base::kMidiNotesPerStep>& keys, std::int32_t trigger) noexcept
    {
        for (std::size_t i = 0; i < keys.size(); ++i)
        {
            auto end = static_cast<std::int32_t>(length(i, trigger));
            for (std::size_t k = 0; k < keys.size(); ++k)
                if (keys[k] >= 0 && delays[k] > delays[i])
                    end = std::min(end, delays[k] - delays[i] - 1);
            lengths[i] = std::max(1, end);
        }
    }
};

// The bits in LockSet::maskHi of an array of note slots.
constexpr std::uint64_t highBits(const std::array<model::LockSlot, base::kMidiNotesPerStep>& slots) noexcept
{
    std::uint64_t bits = 0;
    for (const auto slot : slots)
        bits |= std::uint64_t {1} << (static_cast<int>(slot) - LockSet::kWordSlots);
    return bits;
}
inline constexpr std::uint64_t kDelayLocks = highBits(model::kNoteDelaySlots);
inline bool hasOwnStarts(const LockSet* locks) noexcept
{
    return locks != nullptr && locks->values != nullptr && (locks->maskHi & kDelayLocks) != 0;
}
} // namespace engine::notes
