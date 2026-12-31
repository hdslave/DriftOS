// The piano roll's per-step notes (NoteSteps.h).
#include "domain/NoteSteps.h"

#include "model/DrumPads.h"
#include "model/Pattern.h"
#include "model/Project.h"
#include "model/Scales.h"
#include "model/Track.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace domain
{
namespace
{
constexpr auto& kNoteLocks = model::kNoteSlots;
constexpr double kMaxPitch = 24.0; // a step's PITCH, semitones either way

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

bool oneVoice(const model::Pattern& pat, const model::MidiTrack& midi, model::TrackType type, int track,
              int step) noexcept
{
    // Mono only where the engine sends the AS-1 profile (MidiStage: as1Profile, the AS-1 synth preset); an AS-1 track
    // set to another synth plays its chords.
    return type == model::TrackType::As1 && model::isAs1SynthPreset(midi.synthPreset) &&
           lockPitch(pat, step, track, model::LockSlot::Strum, midi.strum) == 0;
}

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
    const bool deck = type == model::TrackType::Deck;
    const int root = lockPitch(pat, step, static_cast<int>(t), model::LockSlot::MidiNote, deck ? -1 : midi.notes[0]);
    if (deck && (c.trig != model::Trig::Full || ! model::isDeckCueKey(root)))
        return 0;
    const int count =
        oneVoice(pat, midi, type, static_cast<int>(t), step) ? 1 : static_cast<int>(base::kMidiNotesPerStep);
    int n = 0;
    for (int i = 0; i < count; ++i)
    {
        const auto index = static_cast<std::size_t>(i);
        const int offset = i == 0 ? 0 : lockPitch(pat, step, static_cast<int>(t), kNoteLocks[index],
                                                 deck ? 0 : midi.notes[index]);
        if (i > 0 && offset == 0)
            continue; // NOTE2–8 OFF
        const int pitch = root + offset;
        if (pitch < 0 || pitch > 127 || (deck && ! model::isDeckCueKey(pitch)))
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

int keptNotes(const model::Pattern& pat, const model::Track& trk, int track, int step,
              std::array<StepNote, base::kMidiNotesPerStep>& out) noexcept
{
    const auto notes = std::span(out).first(
        static_cast<std::size_t>(stepNotes(pat, trk.midi, trk.type, track, step, out)));
    if (trk.type == model::TrackType::Deck)
        return static_cast<int>(notes.size());
    const int shift = lockPitch(pat, step, track, model::LockSlot::Pitch, 0);
    for (auto& n : notes)
        n.pitch += shift;
    const auto& note = params::spec(params::ParamId::MidiNote);
    const auto lost = std::ranges::remove_if(notes, [&](int p) { return p < note.minValue || p > note.maxValue; },
                                             &StepNote::pitch);
    return static_cast<int>(notes.size() - lost.size());
}

bool noteStays(const NoteKeeper& keeper, const model::Track& trk, int scene, int track, int played, int held)
{
    return model::drums::isFoundry(trk) ||
           (keeper && trk.type == model::TrackType::Plugin && keeper(scene, track, played, held));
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

std::optional<int> stepKeyOf(const model::Track& track, int semitones, bool ownTranspose)
{
    const int key = recordedPitch(track, semitones, ownTranspose);
    const auto& note = params::spec(params::ParamId::MidiNote);
    if (key < note.minValue || key > note.maxValue)
        return std::nullopt;
    return key;
}

double stepPitchOf(const model::Project& project, base::Scope track, int semitones, bool ofStep)
{
    const auto of = [&](params::ParamId id) { return params::get(project, id, track).value_or(0.0); };
    const double transpose = ofStep ? 0.0 : of(params::ParamId::SeqTranspose);
    return std::clamp(of(params::ParamId::PlaybackPitch) + semitones - transpose, -kMaxPitch, kMaxPitch);
}

NoteLocks stepNoteLocks(const model::Track& track, std::span<const int> keys, bool pads) noexcept
{
    NoteLocks out;
    const auto lock = [&](model::LockSlot slot, std::optional<double> value) { out.locks[out.count++] = {slot, value}; };
    // Lowest first: the root, then the others as offsets above it. The empty slots sort last.
    std::array<int, base::kMidiNotesPerStep> sorted {};
    sorted.fill(std::numeric_limits<int>::max());
    const auto n = std::min(keys.size(), sorted.size());
    if (n == 0)
        return out;
    std::copy_n(keys.begin(), n, sorted.begin());
    std::sort(sorted.begin(), sorted.end());
    lock(kNoteLocks[0], sorted[0]);
    const bool trackChord = pads && n == 1 && track.midiScale.type != model::scales::kDrumMap;
    lock(model::LockSlot::Strum, trackChord || track.type == model::TrackType::Deck ? std::optional<double> {} : 0.0);
    for (std::size_t i = 1; ! track.usesAs1() && i < kNoteLocks.size(); ++i)
    {
        std::optional<double> offset; // none: the track's own
        if (! trackChord)
        {
            if (i < n)
                offset = sorted[i] - sorted[0];
            else if (track.type != model::TrackType::Deck)
                offset = 0; // suppress the track's own chord
        }
        lock(kNoteLocks[i], offset);
    }
    return out;
}
} // namespace domain
