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

int stepNoteVelocity(const model::Pattern& pat, const model::Track& trk, int track, int step) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    if (step < 0 || step >= base::kStepsPerPattern)
        return 0;
    const auto& c = pat.cells[t][static_cast<std::size_t>(step)];
    if (c.trig != model::Trig::Full && c.trig != model::Trig::Half)
        return 0;
    const int played = std::clamp(static_cast<int>(c.velocity), 1, 127); // the sequencer's step velocity
    if (trk.type == model::TrackType::Plugin) // MidiStage::pluginPlay: TRACK SETTING VELOCITY OFF plays full
        return trk.ampEnv.velocitySensitive ? played : 127;
    const auto* vel = pat.lock(step, static_cast<int>(t), model::LockSlot::MidiVelocity);
    const int locked = vel != nullptr ? static_cast<int>(std::lround(vel->value)) : -1;
    if (locked == 0)
        return 0;
    const int v = locked > 0 ? locked : trk.midi.velocity > 0 ? trk.midi.velocity : played; // MidiStage::notePlay
    return std::clamp(v, 1, 127);
}

int stepNoteLengthTicks(const model::Pattern& pat, const model::MidiTrack& midi, int track, int step) noexcept
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    if (step < 0 || step >= base::kStepsPerPattern)
        return 120;
    const auto* len = pat.lock(step, static_cast<int>(t), model::LockSlot::MidiLength);
    const double steps = len != nullptr ? len->value : midi.length;
    return std::max(1, static_cast<int>(std::llround(steps * 120.0)));
}
void promoteChord(model::Pattern& p, const model::Track& track, int t, int step)
{
    if (std::ranges::any_of(p.midiNotes, [&](const auto& n) { return n.track == t && n.step(p.length) == step; }))
        return;
    std::array<StepNote, base::kMidiNotesPerStep> keys {};
    const int count = stepNotes(p, track.midi, track.type, t, step, keys);
    if (!count)
        return;
    const int velocity = stepNoteVelocity(p, track, t, step);
    const int length = std::clamp(stepNoteLengthTicks(p, track.midi, t, step), 1, model::MidiNote::limit);
    const auto* offset = p.lock(step, t, model::LockSlot::Offset);
    const auto& cell = p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
    const int delta = static_cast<int>(std::lround((offset ? offset->value : cell.offset) * 2.5));
    const int tick = std::clamp(step * 120 + std::clamp(delta, -60, 59), 0, model::MidiNote::limit - 1);
    for (int k = 0; k < count; ++k)
        p.midiNotes.push_back({t, keys[static_cast<std::size_t>(k)].pitch, velocity, tick, length});
}
} // namespace domain
