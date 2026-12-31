// NOTES: how a stroke of a melodic part reaches its track. The event borrows the locks WRITE STEPS would give the
// step, on top of any the step has, so every kind of track plays it as a step of its own. They last for the block. A
// NOTE or LENGTH the player locked on the step wins, and the PITCH of a sample that moves as a whole.
#pragma once

#include "engine/notes/NoteEvent.h"
#include "engine/seq/GenNotes.h"
#include "model/Enums.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace engine::seq
{
inline bool sliced(const notes::LockSet* locks) noexcept
{
    float slice = -1.0f;
    return locks != nullptr && locks->get(static_cast<int>(model::LockSlot::Slice), slice) && slice >= 0.0f;
}

class LentNotes
{
public:
    static constexpr float kShortest = static_cast<float>(model::kShortestNote), kLongest = 64.0f; // LENGTH, sixteenths

    void begin() noexcept { used_ = 0; }

    // `steps`: how long the notes last, in sixteenths. Returns the gate, or 0 when there is no room left.
    float lend(notes::NoteEvent& e, const GenNotes& line, float steps, model::TrackType type) noexcept
    {
        using model::LockSlot;
        const auto* own = e.locks;
        const bool sample = type == model::TrackType::Sample;
        const bool whole = sample && line.whole;
        const bool pitched = own != nullptr && own->has(static_cast<int>(whole ? LockSlot::Pitch : LockSlot::MidiNote));
        float gate = std::clamp(steps, kShortest, kLongest);
        if (float locked = 0.0f; own != nullptr && own->get(static_cast<int>(LockSlot::MidiLength), locked))
            gate = std::clamp(locked, kShortest, kLongest);
        e.gate = sample;
        if (whole || (sample && pitched))
        {
            e.semitones = pitched ? std::int8_t{0} : static_cast<std::int8_t>(line.keys[0] - kSampleKey);
            return gate;
        }
        if (used_ == pool_.size())
            return 0.0f;
        auto& entry = pool_[used_++];
        entry.set = {};
        entry.set.values = entry.values.data();
        if (own != nullptr)
        {
            entry.set.change = own->change;
            entry.set.mask = own->mask;
            entry.set.maskHi = own->maskHi;
            for (auto bits = own->mask; bits != 0; bits &= bits - 1)
                copy(entry, *own, std::countr_zero(bits));
            for (auto bits = own->maskHi; bits != 0; bits &= bits - 1)
                copy(entry, *own, notes::LockSet::kWordSlots + std::countr_zero(bits));
        }
        const auto lock = [&](LockSlot slot, float value)
        {
            entry.values[static_cast<std::size_t>(slot)] = value;
            entry.set.set(static_cast<int>(slot));
        };
        if (! pitched)
        {
            entry.set.mask &= ~kOwnValues[0];
            entry.set.maskHi &= ~kOwnValues[1];
            for (std::size_t i = 0; i < line.keys.size(); ++i) // NOTE is a note, NOTE2–8 lie from it, 0 = OFF
                lock(model::kNoteSlots[i], i >= static_cast<std::size_t>(line.count) ? 0.0f
                                           : static_cast<float>(line.keys[i] - (i ? line.keys[0] : 0)));
        }
        lock(LockSlot::MidiLength, gate);
        if (sample)
            lock(LockSlot::Strum, 0.0f);
        else if (type != model::TrackType::Plugin && ! entry.set.has(static_cast<int>(LockSlot::MidiVelocity)))
            lock(LockSlot::MidiVelocity, static_cast<float>(e.velocity)); // else VELOCITY would level the line
        e.locks = &entry.set;
        return gate;
    }

private:
    struct Entry
    {
        std::array<float, static_cast<std::size_t>(model::kLockSlotCount)> values;
        notes::LockSet set{};
    };
    // The levels, lengths and starts of the notes a step had: they are not the line's.
    static constexpr auto kOwnValues = []
    {
        std::array<std::uint64_t, 2> bits{};
        for (const auto* slots : {&model::kNoteVelSlots, &model::kNoteLenSlots, &model::kNoteDelaySlots})
            for (const auto slot : *slots)
                bits[static_cast<std::size_t>(slot) / notes::LockSet::kWordSlots] |=
                    std::uint64_t{1} << (static_cast<unsigned>(slot) % notes::LockSet::kWordSlots);
        return bits;
    }();
    static void copy(Entry& to, const notes::LockSet& from, int slot) noexcept
    {
        to.values[static_cast<std::size_t>(slot)] = from.values[slot];
    }

    std::array<Entry, 2 * base::kTracks> pool_; // a stroke per track, and one that crosses it
    std::size_t used_ = 0;
};
} // namespace engine::seq
