// NOTES: how a stroke of a melodic part reaches its track. The event borrows the locks WRITE STEPS would give the
// step, on top of any the step has, so every kind of track plays it as a step of its own. They last for the block. The
// line replaces the notes the step holds and their LENGTH, and a sample's PITCH: PLAY plays the same before and after
// WRITE STEPS. Where the step's own notes play instead (MY PARTS, ADD, GATE), nothing is lent (playsLine).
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
        const float gate = std::clamp(steps, kShortest, kLongest);
        e.gate = sample;
        if (whole)
        {
            e.semitones = static_cast<std::int8_t>(line.keys[0] - kSampleKey);
            if (own == nullptr || ((own->mask & kNotes[0]) | (own->maskHi & kNotes[1])) == 0)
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
            entry.set.mask = own->mask & ~kNotes[0];
            entry.set.maskHi = own->maskHi & ~kNotes[1];
            for (auto bits = entry.set.mask; bits != 0; bits &= bits - 1)
                copy(entry, *own, std::countr_zero(bits));
            for (auto bits = entry.set.maskHi; bits != 0; bits &= bits - 1)
                copy(entry, *own, notes::LockSet::kWordSlots + std::countr_zero(bits));
        }
        e.locks = &entry.set;
        if (whole)
            return gate;
        const auto lock = [&](LockSlot slot, float value)
        {
            entry.values[static_cast<std::size_t>(slot)] = value;
            entry.set.set(static_cast<int>(slot));
        };
        for (std::size_t i = 0; i < line.keys.size(); ++i) // NOTE is a note, NOTE2–8 lie from it, 0 = OFF
            lock(model::kNoteSlots[i], i >= static_cast<std::size_t>(line.count) ? 0.0f
                                       : static_cast<float>(line.keys[i] - (i ? line.keys[0] : 0)));
        lock(LockSlot::MidiLength, gate);
        if (sample)
            lock(LockSlot::Strum, 0.0f);
        else if (type != model::TrackType::Plugin && ! entry.set.has(static_cast<int>(LockSlot::MidiVelocity)))
            lock(LockSlot::MidiVelocity, static_cast<float>(e.velocity)); // else VELOCITY would level the line
        return gate;
    }

private:
    struct Entry
    {
        std::array<float, static_cast<std::size_t>(model::kLockSlotCount)> values;
        notes::LockSet set{};
    };
    // The notes a step had, with their levels, lengths and starts: they are not the line's.
    static constexpr auto kNotes = []
    {
        std::array<std::uint64_t, 2> bits{};
        const auto add = [&](model::LockSlot slot)
        {
            bits[static_cast<std::size_t>(slot) / notes::LockSet::kWordSlots] |=
                std::uint64_t{1} << (static_cast<unsigned>(slot) % notes::LockSet::kWordSlots);
        };
        for (const auto* slots :
             {&model::kNoteSlots, &model::kNoteVelSlots, &model::kNoteLenSlots, &model::kNoteDelaySlots})
            for (const auto slot : *slots)
                add(slot);
        add(model::LockSlot::MidiLength);
        add(model::LockSlot::Pitch);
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
