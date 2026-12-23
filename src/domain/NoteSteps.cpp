// The piano roll's per-step notes (NoteSteps.h).
#include "domain/NoteSteps.h"

#include "model/Pattern.h"
#include "model/Track.h"

#include <algorithm>
#include <cmath>

namespace domain
{
namespace
{
constexpr auto& kNoteLocks = model::kNoteSlots;

int lockPitch(const model::Pattern& pat, int step, int track, model::LockSlot slot, int fallback) noexcept
{
    const auto* l = pat.lock(step, track, slot);
    return l != nullptr ? static_cast<int>(std::lround(l->value)) : fallback;
}

// The lock of one note's own value (model::kNoteVelSlots, kNoteLenSlots); slot −1 = the step: none.
const model::StepLock* ownLock(const model::Pattern& pat, int step, std::size_t track,
                               const std::array<model::LockSlot, base::kMidiNotesPerStep>& slots, int slot) noexcept
{
    return slot >= 0 && slot < static_cast<int>(slots.size())
               ? pat.lock(step, static_cast<int>(track), slots[static_cast<std::size_t>(slot)])
               : nullptr;
}
} // namespace

int stepNotes(const model::Pattern& pat, const model::MidiTrack& midi, model::TrackType type, int track, int step,
              std::array<StepNote, base::kMidiNotesPerStep>& out) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    if (step < 0 || step >= base::kStepsPerPattern)
        return 0;
    const auto& c = pat.cells[t][static_cast<std::size_t>(step)];
    if (c.trig != model::Trig::Full && c.trig != model::Trig::Half)
        return 0;
    // Locked OFF plays no keys on a MIDI / AS-1 track (MidiStage::notePlay); a PLUGIN track's notes ignore the lock
    // (MidiStage::pluginPlay).
    const auto* vel = pat.lock(step, static_cast<int>(t), model::LockSlot::MidiVelocity);
    if (type != model::TrackType::Plugin && vel != nullptr && std::lround(vel->value) == 0)
        return 0;
    const int root = lockPitch(pat, step, static_cast<int>(t), model::LockSlot::MidiNote, midi.notes[0]);
    // Mono only where the engine sends the AS-1 profile (MidiStage: as1Profile, the AS-1 synth preset); an AS-1 track
    // set to another synth plays its chords.
    const bool mono = type == model::TrackType::As1 && model::isAs1SynthPreset(midi.synthPreset) &&
                      lockPitch(pat, step, track, model::LockSlot::Strum, midi.strum) == 0;
    const int count = mono ? 1 : static_cast<int>(base::kMidiNotesPerStep);
    int n = 0;
    for (int i = 0; i < count; ++i)
    {
        const auto index = static_cast<std::size_t>(i);
        const int offset = i == 0 ? 0 : lockPitch(pat, step, static_cast<int>(t), kNoteLocks[index], midi.notes[index]);
        if (i > 0 && offset == 0)
            continue; // NOTE2–8 OFF
        const int pitch = root + offset;
        if (pitch < 0 || pitch > 127)
            continue;
        bool dup = false;
        for (int k = 0; k < n; ++k)
            dup |= out[static_cast<std::size_t>(k)].pitch == pitch;
        if (dup)
            continue;
        out[static_cast<std::size_t>(n)] = StepNote {pitch, i};
        ++n;
    }
    return n;
}

int recordedPitch(const model::Track& trk, int semitones, bool ownTranspose) noexcept
{
    return trk.midi.notes[0] + semitones - (ownTranspose ? 0 : trk.seq.transpose);
}

int stepNoteVelocity(const model::Pattern& pat, const model::Track& trk, int track, int step, int slot) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    if (step < 0 || step >= base::kStepsPerPattern)
        return 0;
    const auto& c = pat.cells[t][static_cast<std::size_t>(step)];
    if (c.trig != model::Trig::Full && c.trig != model::Trig::Half)
        return 0;
    const auto* own = ownLock(pat, step, t, model::kNoteVelSlots, slot);
    const auto noteOf = [own](int v) { return own ? model::ownVelocity(v, static_cast<float>(own->value)) : v; };
    const int played = std::clamp(static_cast<int>(c.velocity), 1, 127); // the sequencer's step velocity
    if (trk.type == model::TrackType::Plugin) // MidiStage::pluginPlay: TRACK SETTING VELOCITY OFF plays full
        return trk.ampEnv.velocitySensitive ? noteOf(played) : 127;
    const auto* vel = pat.lock(step, static_cast<int>(t), model::LockSlot::MidiVelocity);
    const int locked = vel != nullptr ? static_cast<int>(std::lround(vel->value)) : -1;
    if (locked == 0)
        return 0;
    const int v = locked > 0 ? locked : trk.midi.velocity > 0 ? trk.midi.velocity : played; // MidiStage::notePlay
    return noteOf(std::clamp(v, 1, 127));
}

int stepNoteLengthTicks(const model::Pattern& pat, const model::MidiTrack& midi, int track, int step, int slot) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    if (step < 0 || step >= base::kStepsPerPattern)
        return 120;
    const auto* len = pat.lock(step, static_cast<int>(t), model::LockSlot::MidiLength);
    double steps = len != nullptr ? len->value : midi.length;
    if (const auto* own = ownLock(pat, step, t, model::kNoteLenSlots, slot))
        steps = std::min(steps, own->value);
    return std::max(1, static_cast<int>(std::llround(steps * 120.0)));
}
} // namespace domain
