#include "domain/StepChord.h"

#include "domain/NoteSteps.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace domain
{
namespace
{
constexpr double kPerStep = model::musictime::kOffsetsPerStep;
constexpr int kMaxOffset = model::musictime::kMaxOffset;
constexpr int kMaxNote = 119;      // NOTE's highest key
// A note's own delay, 1/16 notes: from an early OFF SET to the end of a 1/4 note step that SWING makes longer.
constexpr double kMaxDelay = 8.0;

void lock(model::Pattern& p, int step, int track, model::LockSlot slot, double value)
{
    p.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, value,
               model::LockChange::Revert});
}

// The step's own velocity, before a PLUGIN track's VELOCITY OFF.
int storedVelocity(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    const auto& cell = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)];
    return trk.type == model::TrackType::Plugin ? std::clamp(static_cast<int>(cell.velocity), 1, 127)
                                                : stepNoteVelocity(p, trk, track, step);
}

void clearOwnLevels(model::Pattern& p, int step, int track, std::size_t slot)
{
    p.clearLock(step, track, model::kNoteVelSlots[slot]);
    p.clearLock(step, track, model::kNoteLenSlots[slot]);
}

// The step's OFF SET is its first note's start, rounded down to 1/48, and each note holds the rest as its delay.
void storeStarts(model::Pattern& p, int track, int step, std::span<const ChordNote> notes, int trackOffset)
{
    const auto grain = [](double at) { return std::round(at * kStartGrain); };
    const double first = std::ranges::min(notes, {}, &ChordNote::at).at;
    const int offset = std::clamp(static_cast<int>(std::floor(first * kPerStep + 1e-6)), -kMaxOffset, kMaxOffset);
    if (offset != playedOffset(p, track, step, trackOffset))
    {
        const bool inherits = offset == 0 && trackOffset != 0; // a plain 0 would play at the track's OFF SET
        p.clearLock(step, track, model::LockSlot::Offset);
        p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].offset =
            static_cast<std::int8_t>(offset);
        if (inherits)
            lock(p, step, track, model::LockSlot::Offset, 0.0);
    }
    for (const auto slot : model::kNoteDelaySlots)
        p.clearLock(step, track, slot);
    for (const auto& n : notes)
    {
        const double delay = std::clamp(grain(n.at - offset / kPerStep) / kStartGrain, 0.0, kMaxDelay);
        const bool moved = n.take && (n.take->step != 0 || grain(n.take->at) != grain(n.at));
        if (delay == 0.0 && ! moved)
            continue;
        model::StepLock own{static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track),
                            model::kNoteDelaySlots[static_cast<std::size_t>(n.slot)], delay, model::LockChange::Revert};
        if (moved)
        {
            own.takeAt = static_cast<std::int16_t>(grain(n.take->at));
            own.takeStep = static_cast<std::int16_t>(n.take->step);
        }
        p.setLock(own);
    }
}
} // namespace

int playedOffset(const model::Pattern& p, int track, int step, int trackOffset) noexcept
{
    const auto* own = p.lock(step, track, model::LockSlot::Offset);
    const int cell = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].offset;
    return std::clamp(own != nullptr ? static_cast<int>(std::lround(own->value)) : cell != 0 ? cell : trackOffset,
                      -kMaxOffset, kMaxOffset);
}

bool opensLoop(const model::Pattern& p, int track, int step) noexcept
{
    const auto t = static_cast<std::size_t>(track);
    return step == p.loops.grid(p.length, t).stepOf(0);
}

void clearOwnValues(model::Pattern& p, int step, int track, std::size_t slot)
{
    clearOwnLevels(p, step, track, slot);
    p.clearLock(step, track, model::kNoteDelaySlots[slot]);
}

double storedLength(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    const auto* own = p.lock(step, track, model::LockSlot::MidiLength);
    return own != nullptr ? own->value : trk.midi.length;
}

StepLevels levelsOf(const model::Pattern& p, const model::Track& trk, int track, int step) noexcept
{
    std::array<StepNote, base::kMidiNotesPerStep> notes {};
    const int n = stepNotes(p, trk.midi, trk.type, track, step, notes);
    const double loudest = storedVelocity(p, trk, track, step), longest = storedLength(p, trk, track, step);
    StepLevels levels;
    for (int k = 0; k < n; ++k)
    {
        const auto slot = static_cast<std::size_t>(notes[static_cast<std::size_t>(k)].slot);
        const auto* share = p.lock(step, track, model::kNoteVelSlots[slot]);
        const auto* own = p.lock(step, track, model::kNoteLenSlots[slot]);
        levels.velocity[slot] = share != nullptr ? loudest * std::min(share->value, 1.0) : loudest;
        levels.length[slot] = own != nullptr ? std::min(own->value, longest) : longest;
    }
    return levels;
}

void storeLevels(model::Pattern& p, const model::Track& trk, int track, int step, const StepLevels& levels)
{
    const double loudest = std::ranges::max(levels.velocity), longest = std::ranges::max(levels.length);
    if (loudest <= 0.0 || longest <= 0.0)
        return; // nothing sounds
    const int velocity = std::clamp(static_cast<int>(std::lround(loudest)), 1, 127);
    if (velocity != storedVelocity(p, trk, track, step))
    {
        p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].velocity =
            static_cast<std::uint8_t>(velocity);
        if (trk.type != model::TrackType::Plugin)
            lock(p, step, track, model::LockSlot::MidiVelocity, velocity);
    }
    if (longest != storedLength(p, trk, track, step))
        lock(p, step, track, model::LockSlot::MidiLength, longest);
    for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
    {
        clearOwnLevels(p, step, track, i);
        const double share = levels.velocity[i] / velocity;
        if (share > 0.0 && share < 1.0 - 1e-9)
            lock(p, step, track, model::kNoteVelSlots[i], share);
        if (levels.length[i] > 0.0 && levels.length[i] < longest)
            lock(p, step, track, model::kNoteLenSlots[i], levels.length[i]);
    }
}

const ChordNote* StepChord::find(int pitch) const noexcept
{
    const auto* end = notes.data() + count;
    const auto* at = std::find_if(notes.data(), end, [pitch](const ChordNote& n) { return n.pitch == pitch; });
    return at != end ? at : nullptr;
}

ChordNote* StepChord::bySlot(int slot) noexcept
{
    return const_cast<ChordNote*>(static_cast<const StepChord*>(this)->bySlot(slot));
}

const ChordNote* StepChord::bySlot(int slot) const noexcept
{
    const auto* end = notes.data() + count;
    const auto* at = std::find_if(notes.data(), end, [slot](const ChordNote& n) { return n.slot == slot; });
    return at != end ? at : nullptr;
}

void StepChord::remove(int pitch) noexcept
{
    auto* end = notes.data() + count;
    count = static_cast<int>(
        std::remove_if(notes.data(), end, [pitch](const ChordNote& n) { return n.pitch == pitch; }) - notes.data());
}

bool StepChord::add(const ChordNote& n) noexcept
{
    if (count == static_cast<int>(notes.size()) || find(n.pitch) != nullptr)
        return false;
    notes[static_cast<std::size_t>(count++)] = n;
    return true;
}

StepChord chordOf(const model::Pattern& p, const model::Track& trk, int track, int step, int trackOffset) noexcept
{
    std::array<StepNote, base::kMidiNotesPerStep> sounding {};
    const int n = stepNotes(p, trk.midi, trk.type, track, step, sounding);
    StepChord chord;
    if (n == 0)
        return chord;
    const auto levels = levelsOf(p, trk, track, step);
    const double offset = playedOffset(p, track, step, trackOffset) / kPerStep;
    for (int k = 0; k < n; ++k)
    {
        const auto& s = sounding[static_cast<std::size_t>(k)];
        const auto slot = static_cast<std::size_t>(s.slot);
        const auto* delay = p.lock(step, track, model::kNoteDelaySlots[slot]);
        ChordNote note {s.pitch, s.slot, offset, levels.velocity[slot], levels.length[slot]};
        if (delay != nullptr)
        {
            note.at += std::max(0.0, delay->value);
            if (delay->takeAt != model::StepLock::kNoTake)
                note.take = Take {delay->takeStep, static_cast<double>(delay->takeAt) / kStartGrain};
        }
        chord.add(note);
    }
    return chord;
}

bool storeChord(model::Pattern& p, const model::Track& trk, int track, int step, const StepChord& wanted,
                int trackOffset)
{
    if (wanted.count == 0)
        return false;
    StepChord chord = wanted;
    const auto notes = std::span(chord.notes).first(static_cast<std::size_t>(chord.count));
    if (trk.type == model::TrackType::Deck &&
        ! std::ranges::all_of(notes, model::isDeckCueKey, &ChordNote::pitch))
        return false;
    // The note that is NOTE already stays it, else the lowest is: the others keep their slots.
    auto root = std::ranges::find(notes, 0, &ChordNote::slot);
    if (root == notes.end() || root->pitch > kMaxNote)
    {
        if (root != notes.end())
            root->slot = -1;
        root = std::ranges::min_element(notes, {}, &ChordNote::pitch);
        root->slot = 0;
    }
    if (root->pitch > kMaxNote)
        return false;
    unsigned used = 0;
    for (auto& n : notes)
    {
        const bool taken = n.slot < 0 || (used >> n.slot & 1u) != 0;
        n.slot = taken ? -1 : n.slot;
        used |= taken ? 0u : 1u << n.slot;
    }
    for (auto& n : notes)
        if (n.slot < 0)
        {
            int slot = 1;
            while ((used >> slot & 1u) != 0)
                ++slot;
            n.slot = slot;
            used |= 1u << slot;
        }
    const auto held = [&](std::size_t i) {
        const auto* own = p.lock(step, track, model::kNoteSlots[i]);
        if (own)
            return static_cast<int>(std::lround(own->value));
        return trk.type == model::TrackType::Deck ? (i == 0 ? -1 : 0) : trk.midi.notes[i];
    };
    const int base = root->pitch;
    if (held(0) != base)
        lock(p, step, track, model::kNoteSlots[0], base);
    StepLevels levels;
    const bool alone = oneVoice(p, trk.midi, trk.type, track, step);
    for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
    {
        const auto* n = chord.bySlot(static_cast<int>(i));
        if (n != nullptr)
        {
            levels.velocity[i] = n->velocity;
            levels.length[i] = n->length;
        }
        // A synth of one voice plays NOTE alone: its NOTE2–8 stay as they are.
        if (i > 0 && (n != nullptr || ! alone))
            if (const int offset = n != nullptr ? n->pitch - base : 0; held(i) != offset)
                lock(p, step, track, model::kNoteSlots[i], offset);
    }
    storeLevels(p, trk, track, step, levels);
    storeStarts(p, track, step, notes, trackOffset);
    return true;
}
} // namespace domain
