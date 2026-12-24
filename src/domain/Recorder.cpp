#include "domain/Recorder.h"
#include "domain/ModelSlots.h"
#include "edit/SetValue.h"
#include "domain/NoteSteps.h"
#include "domain/PluginState.h"
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/PluginMotion.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>

namespace domain
{
namespace
{
constexpr int kMaxOffset = model::musictime::kMaxOffset; // StepCell::offset: −47…+47 of 1/48 step
constexpr double kLengthStep = 0.25; // MIDI LENGTH resolution and minimum, steps
constexpr double kMaxLength = 64.0;  // MIDI LENGTH maximum, steps

constexpr double kCentsPerSemitone = 100.0;

bool noteOut(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

double quarterSteps(float held) noexcept // a hold as a LENGTH
{
    return std::clamp(std::round(static_cast<double>(held) / kLengthStep) * kLengthStep, kLengthStep, kMaxLength);
}

bool flagOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    const auto* spec = params::find(key);
    return spec != nullptr && params::get(p, spec->id, scope).value_or(0.0) >= 0.5;
}

// A MIDI row (PITCH BEND, AFTER TOUCH, "midi.ccN.pM") that is ACTIVE on a page that is not bypassed.
bool midiRowOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    if (key == "midi.pitchBend")
        return flagOn(p, scope, "midi.pitchBendActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    if (key == "midi.aftertouch")
        return flagOn(p, scope, "midi.aftertouchActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    constexpr std::string_view kRow = "midi.ccN.pM";
    if (key.size() != kRow.size() || ! key.starts_with("midi.cc") || key.substr(8, 2) != ".p" || key[7] < '1' || key[7] > '4')
        return false;
    const std::string page = "midi.cc" + std::string(1, key[7]) + "Bypass";
    return params::find(key) != nullptr && flagOn(p, scope, std::string(key) + ".active") && ! flagOn(p, scope, page);
}

// The strip's PITCH as a MIDI / AS-1 track's pitch bend: BIPOLAR centre 64 = 0, linear to +8191 at 127 and −8192
// at 0; UP 0 at the bottom, linear to +8191 at the top.
double bendOf(int position, model::ribbon::PitchMode mode) noexcept
{
    constexpr int kTop = 8191, kBottom = 8192;
    const int p = model::ribbon::clampPosition(position);
    const int above = model::ribbon::kPositions - 1 - model::ribbon::kCentre;
    if (mode == model::ribbon::PitchMode::Up)
        return static_cast<double>(kTop * p) / (model::ribbon::kPositions - 1);
    return p >= model::ribbon::kCentre ? static_cast<double>(kTop * (p - model::ribbon::kCentre)) / above
                                       : -static_cast<double>(kBottom * (model::ribbon::kCentre - p)) / model::ribbon::kCentre;
}

// The parameter's own value on the track (what it returns to when nothing moves it).
double ownValue(const model::Project& p, int scene, int track, const params::ParamSpec& spec)
{
    return params::get(p, spec.id, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}))
        .value_or(spec.defaultValue);
}

// What the strip applies to `track` now, by our laws (model/RibbonLaw.h): fn(key, value in the parameter's units).
template <class Fn>
void stripValues(const model::Project& p, int scene, int track, const StripTake& s, Fn&& fn)
{
    using Mode = model::ribbon::Mode;
    const auto& tr = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto mode = static_cast<Mode>(s.mode);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
    if (mode == Mode::Pitch)
    {
        const auto pitchMode = model::ribbon::pitchModeOf(s.pitchMode);
        if (noteOut(tr.type))
        {
            if (midiRowOn(p, scope, "midi.pitchBend"))
                fn("midi.pitchBend", params::spec(params::ParamId::MidiPitchBend).clamp(std::round(bendOf(s.position, pitchMode))));
            return;
        }
        if (tr.type != model::TrackType::Sample)
            return;
        const auto& spec = params::spec(params::ParamId::PlaybackPitch);
        const auto cents = static_cast<double>(
            model::ribbon::pitchCents(s.position, p.ribbon.pitchBottomCents, p.ribbon.pitchTopCents, pitchMode));
        fn(spec.key, spec.clamp(ownValue(p, scene, track, spec) + cents / kCentsPerSemitone));
        return;
    }
    if (mode != Mode::User1 && mode != Mode::User2)
        return;
    const auto& items = p.ribbon.user[mode == Mode::User1 ? 0 : 1];
    std::array<const params::ParamSpec*, model::kRibbonItems> seen {};
    std::size_t n = 0;
    for (const auto& item : items)
    {
        const auto* spec = item.disabled || item.target.empty() ? nullptr : params::find(item.target);
        if (spec == nullptr || ! spec->has(params::kStripTarget) || std::find(seen.begin(), seen.begin() + n, spec) != seen.begin() + n)
            continue; // none, or a second item on one parameter (the first one acts)
        seen[n++] = spec;
        if (spec->key.starts_with("midi.") != noteOut(tr.type) || (noteOut(tr.type) && ! midiRowOn(p, scope, spec->key)))
            continue; // a MIDI row on a MIDI / AS-1 track (ACTIVE), the rest on the others
        const float v01 = static_cast<float>(
            item.bottom + (item.top - item.bottom) * static_cast<double>(model::touch::curve(
                                                         model::ribbon::userValue(s.position, 0, 1), item.curve)));
        fn(spec->key, spec->clamp(spec->fromNormalised(static_cast<double>(v01))));
    }
}
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
    recording_.clear();
    chords_.clear();
    holds_.clear();
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind == Kind::RecordedLength)
    {
        auto held = recording_.extract(e.keyId);
        if (!held)
            return recordLength(e);
        const auto& r = held.mapped();
        auto next = bus_.project().scenes[static_cast<std::size_t>(r.scene)].patterns[static_cast<std::size_t>(r.pattern)];
        if (r.index >= next.midiNotes.size() || next.midiNotes[r.index] != r.note)
            return false;
        next.midiNotes[r.index].length = std::clamp(static_cast<int>(std::lround(e.amount * 120.f)), 1, model::MidiNote::limit);
        bus_.execute(edit::makeSetValue("RECORD", patternValue(r.scene, r.pattern), std::move(next), edit::Coalesce::No));
        return true;
    }
    if (e.kind != Kind::RecordedHit && e.kind != Kind::ErasedStep)
        return false;
    if (e.scene >= 0 && e.pattern >= 0) // the pattern the engine recorded into (a hit heard before a switch)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const base::SceneIndex s {((scene % base::kScenes) + base::kScenes) % base::kScenes};
    const base::PatternIndex p {((pattern % base::kPatterns) + base::kPatterns) % base::kPatterns};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, p, t, step};
    begin();
    if (e.kind == Kind::ErasedStep)
    {
        const auto& original = bus_.project().scenes[static_cast<std::size_t>(s.value())].patterns[static_cast<std::size_t>(p.value())];
        if (!original.midiNotes.empty())
        {
            auto next = original;
            if (std::erase_if(next.midiNotes, [&](const auto& n) { return n.track == t.value() && n.step(next.length) == step; }))
            {
                next.projectNotes(t.value(), step);
                bus_.execute(edit::makeSetValue("ERASE", patternValue(s.value(), p.value()), std::move(next), edit::Coalesce::No));
                ++erased_;
                return true;
            }
        }
        const StepKey key {s.value(), p.value(), t.value(), step};
        chords_.erase(key);
        holds_.erase(key);
        model::StepCell cell = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                   .patterns[static_cast<std::size_t>(p.value())]
                                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        if (cell.trig != model::Trig::Off)
        {
            cell.trig = model::Trig::Off;
            bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
        }
        ++erased_;
        return true;
    }
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    if (track.type == model::TrackType::Midi && e.keyId && e.tick >= 0)
    {
        auto next = bus_.project().scenes[static_cast<std::size_t>(s.value())].patterns[static_cast<std::size_t>(p.value())];
        const int pitch = std::clamp(static_cast<int>(track.midi.notes[0]) + e.semitones - track.seq.transpose, 0, 127);
        model::MidiNote n {t.value(), pitch, std::clamp<int>(e.value, 1, 127), e.tick,
                           std::clamp(static_cast<int>(std::lround(track.midi.length * 120.0)), 1, model::MidiNote::limit), e.rawTick};
        n.followSwing = !e.rawTiming;
        if (!n.valid())
            return false;
        promoteChord(next, track, t.value(), n.step(next.length));
        if (e.origin != engine::EngineEvent::kOriginRepeat)
            recording_[e.keyId] = {s.value(), p.value(), next.midiNotes.size(), n};
        next.midiNotes.push_back(n);
        next.projectNotes(t.value(), n.step(next.length));
        bus_.execute(edit::makeSetValue("RECORD", patternValue(s.value(), p.value()), std::move(next), edit::Coalesce::No));
        ++recorded_;
        return true;
    }
    // A MIDI IN key on a MIDI / AS-1 / PLUGIN track (a PLUGIN track's steps play their NOTE … NOTE8 too): the keys
    // played on a step are its chord.
    const bool plugin = track.type == model::TrackType::Plugin;
    if (e.origin == engine::EngineEvent::kOriginMidi && (noteOut(track.type) || plugin))
    {
        recordKey(e, s.value(), p.value(), false);
        return true;
    }
    // … and so are the pads played at a pitch (SCALE pad mode, and the strip's REPEAT of a held SCALE pad) on such a
    // track: each pad is a key of the step's chord, the lowest its NOTE, so that the step replays the notes that were
    // heard, not the track's NOTE alone.
    if (e.pitched && (noteOut(track.type) || plugin))
    {
        recordKey(e, s.value(), p.value(), true);
        return true;
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset48, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    if ((noteOut(track.type) || plugin) && e.origin == engine::EngineEvent::kOriginLive)
        holds_.try_emplace(StepKey {s.value(), p.value(), t.value(), step}, 0.0f); // its release sets LENGTH
    if (e.pitched && track.type == model::TrackType::Sample)
    {
        const double v = stepPitchOf(bus_.project(), base::Scope::ofTrack(s, t), e.semitones);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Pitch, edit::SetStepLock::Lock {v}));
    }
    if (e.slice >= 0 && track.type == model::TrackType::Sample) // a SLICE-mode pad: the step replays that slice
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice,
                                                         edit::SetStepLock::Lock {static_cast<double>(e.slice)}));
    ++recorded_;
    return true;
}

void Recorder::recordKey(const engine::EngineEvent& e, int scene, int pattern, bool pad)
{
    const base::SceneIndex s {scene};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, base::PatternIndex {pattern}, t, step};
    const auto& project = bus_.project();
    const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
    const auto& track = sc.tracks[static_cast<std::size_t>(t.value())];
    const auto type = track.type;
    const bool mono = track.usesAs1();
    const auto replays = stepKeyOf(track, e.semitones, e.ownTranspose);
    if (! replays)
        return; // a NOTE a step cannot hold (0–119): the key played live, but a step would play another
    const int key = *replays;
    const int velocity = std::clamp<int>(e.value, 1, 127); // lint-ok: the MIDI velocity range

    const StepKey stepKey {scene, pattern, t.value(), step};
    auto [it, fresh] = chords_.try_emplace(stepKey);
    Chord& c = it->second;
    auto& longest = holds_.try_emplace(stepKey, 0.0f).first->second; // its release sets the step's LENGTH
    const auto& pat = sc.patterns[static_cast<std::size_t>(pattern)];
    if (! fresh && ! c.isOn(pat, step, t.value(), mono))
    {
        // Edited since (a pad on the held step, a NOTE turn, the step cleared): this key meets the step as it is now.
        c = {};
        longest = 0.0f;
        fresh = true;
    }
    const auto& stored = pat.cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
    if (fresh && plugins::isFoundry(track))
    {
        // A later drum take adds to the step's sounding hits. Use the pitches as stored, before track transpose.
        std::array<StepNote, base::kMidiNotesPerStep> notes {};
        c.count = keptNotes(pat, track, t.value(), step, notes);
        for (std::size_t i = 0; i < static_cast<std::size_t>(c.count); ++i)
        {
            const int slot = notes[i].slot;
            const int loudest = std::clamp<int>(stored.velocity, 1, 127); // lint-ok: the MIDI velocity range
            const auto* share = pat.lock(step, t.value(), model::kNoteVelSlots[static_cast<std::size_t>(slot)]);
            const float held = static_cast<float>(stepNoteLengthTicks(pat, track.midi, t.value(), step, slot)) / 120.0f;
            c.keys[i] = {notes[i].pitch,
                         share ? model::ownVelocity(loudest, static_cast<float>(share->value)) : loudest, held};
            longest = std::max(longest, held);
        }
    }
    const bool startsStep = fresh && c.count == 0;
    const auto kept = std::span(c.keys).first(static_cast<std::size_t>(c.count));
    if (const auto same = std::ranges::find(kept, key, &Key::note); same != kept.end())
        same->velocity = std::max(same->velocity, velocity);
    else if (mono || c.count == 0)
    {
        c.keys[0] = {key, velocity, 0.0f}; // AS-1: the latest key is the one it plays
        c.count = 1;
    }
    else if (kept.size() < c.keys.size())
        c.keys[static_cast<std::size_t>(c.count++)] = {key, velocity, 0.0f};
    else
    {
        auto& softest = *std::ranges::min_element(c.keys, {}, &Key::velocity);
        if (softest.velocity >= velocity)
            return; // eight keys at least as loud already: this one is not kept (the step stays)
        softest = {key, velocity, 0.0f};
    }
    const int loudest = std::ranges::max(c.keys, {}, &Key::velocity).velocity;

    model::StepCell cell;
    if (startsStep)
        cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset48, -kMaxOffset, kMaxOffset)); // the first key's
    else
        cell = stored;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(loudest);
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto lock = [&](model::LockSlot slot, std::optional<double> value)
    {
        std::optional<edit::SetStepLock::Lock> l;
        if (value)
            l = edit::SetStepLock::Lock {*value};
        bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, l));
    };
    std::array<int, base::kMidiNotesPerStep> notes {};
    std::ranges::transform(c.keys, notes.begin(), &Key::note);
    for (const auto& l : stepNoteLocks(track, {notes.data(), static_cast<std::size_t>(c.count)}, pad))
        lock(l.slot, l.value);
    // A MIDI IN key played at its own velocity; a pad at the track's VELOCITY (its own when VELOCITY is OFF), as the
    // step does unlocked. A PLUGIN step plays at its own velocity (the cell's): no lock over it.
    c.locksVelocity |= ! pad && type != model::TrackType::Plugin;
    if (c.locksVelocity)
        lock(model::LockSlot::MidiVelocity, loudest);
    // The step's old LENGTH is not this take's: a key's own comes with its release. A pad's comes with its release
    // too (recordLength); until then the step keeps the LENGTH it had (a fresh hit that is never released keeps it).
    if (startsStep && ! pad)
        lock(model::LockSlot::MidiLength, std::nullopt);
    if (fresh && type == model::TrackType::Plugin) // it adds to the notes: the take's would sound elsewhere
        lock(model::LockSlot::Pitch, std::nullopt);
    writeOwnValues(stepKey, c);
    ++recorded_;
}

Recorder::Chord Recorder::Chord::sorted() const
{
    Chord c = *this;
    std::ranges::sort(std::span(c.keys).first(static_cast<std::size_t>(count)), {}, &Key::note);
    return c;
}

bool Recorder::Chord::isOn(const model::Pattern& pat, int step, int track, bool mono) const
{
    if (count == 0 || pat.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].empty())
        return false;
    const Chord c = sorted();
    const int root = c.keys[0].note;
    const auto holds = [&](std::size_t i, int value) {
        const auto slot = model::kNoteSlots[i];
        const auto* lock = pat.lock(step, track, slot);
        return lock != nullptr ? lock->value == params::forLock(slot)->clamp(value) : i > 0 && value == 0; // 0 = OFF
    };
    for (std::size_t i = 1; ! mono && i < model::kNoteSlots.size(); ++i)
        if (! holds(i, i < static_cast<std::size_t>(count) ? c.keys[i].note - root : 0))
            return false;
    return holds(0, root);
}

// The softer keys' velocities and the shorter keys' lengths, over what the step's notes had before.
void Recorder::writeOwnValues(const StepKey& key, const Chord& chord)
{
    const auto [scene, pattern, t, step] = key;
    const edit::StepAt at {base::SceneIndex {scene}, base::PatternIndex {pattern}, base::TrackIndex {t}, step};
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
    // Pads sound at a MIDI track's fixed VELOCITY, a MIDI IN key at its own.
    const bool dynamics = track.type == model::TrackType::Plugin || chord.locksVelocity || track.midi.velocity == 0;
    const Chord c = chord.sorted();
    const int count = track.usesAs1() ? 0 : c.count; // the AS-1's one note is the step's
    const int loudest = std::ranges::max(c.keys, {}, &Key::velocity).velocity;
    const double longest = quarterSteps(holds_[key]);
    const auto write = [&](model::LockSlot slot, bool own, double value) {
        bus_.execute(std::make_unique<edit::SetStepLock>(
            at, slot, own ? std::optional(edit::SetStepLock::Lock {value}) : std::nullopt));
    };
    for (std::size_t i = 0; i < c.keys.size(); ++i)
    {
        const auto& note = c.keys[i];
        const bool plays = static_cast<int>(i) < count;
        write(model::kNoteVelSlots[i], plays && dynamics && note.velocity < loudest,
              static_cast<double>(note.velocity) / loudest);
        const double length = quarterSteps(note.length);
        write(model::kNoteLenSlots[i], plays && note.length > 0.0f && length < longest, length);
    }
}

void Recorder::exchangeTracks(int scene, int a, int b, bool engineMoved)
{
    if (a == b)
        return;
    const auto moved = [&](int& track) { track = track == a ? b : track == b ? a : track; };
    const auto resend = [&](bool on) {
        if (engineMoved)
            return;
        for (const auto& m : moves_)
            if (m.scene == scene && (m.track == a || m.track == b) && onLive)
                onLive(m.scene, m.track, m.key, on);
        for (const auto& o : takeOvers_)
            if (o.scene == scene && (o.track == a || o.track == b) && onTakeOver)
                onTakeOver(o.scene, o.track, o.key, on);
    };
    resend(false);
    for (auto& m : moves_)
        if (m.scene == scene)
            moved(m.track);
    for (auto& o : takeOvers_)
        if (o.scene == scene)
            moved(o.track);
    resend(true);
    for (auto& w : waiting_)
        if (w.scene == scene)
            moved(w.track);
    for (auto* lanes : {&stripLanes_, &stripNow_})
        for (auto& l : *lanes)
            if (l.scene == scene)
                moved(l.track);
    std::map<StepKey, Chord> chords;
    for (auto& [k, c] : chords_)
    {
        auto [s, p, t, step] = k;
        if (s == scene)
            moved(t);
        chords.emplace(StepKey {s, p, t, step}, c);
    }
    chords_ = std::move(chords);
    std::map<StepKey, float> holds;
    for (auto& [k, h] : holds_)
    {
        auto [s, p, t, step] = k;
        if (s == scene)
            moved(t);
        holds.emplace(StepKey {s, p, t, step}, h);
    }
    holds_ = std::move(holds);
}

bool Recorder::recordLength(const engine::EngineEvent& e)
{
    // Only a step this pass recorded a key or a pad on (a length after the pass closed, or a SAMPLE pad's, has
    // nothing left to set: ignored).
    const int track = e.track % base::kTracks, step = e.step % base::kStepsPerPattern;
    const StepKey key {e.scene, e.pattern, track, step};
    const auto hold = holds_.find(key);
    if (! open_ || ! bus_.inGroup() || hold == holds_.end())
        return true;
    hold->second = std::max(hold->second, e.amount); // the longest hold on the step this pass
    const edit::StepAt at {base::SceneIndex {e.scene}, base::PatternIndex {e.pattern}, base::TrackIndex {track}, step};
    bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::MidiLength,
                                                     edit::SetStepLock::Lock {quarterSteps(hold->second)}));
    const auto it = chords_.find(key);
    if (it == chords_.end())
        return true;
    if (e.pitched) // that key's own hold
    {
        auto& chord = it->second;
        const auto& sc = bus_.project().scenes[static_cast<std::size_t>(e.scene)];
        const int note = recordedPitch(sc.tracks[static_cast<std::size_t>(track)], e.semitones, e.ownTranspose);
        const auto keys = std::span(chord.keys).first(static_cast<std::size_t>(chord.count));
        if (const auto k = std::ranges::find(keys, note, &Key::note); k != keys.end())
            k->length = std::max(k->length, e.amount);
    }
    writeOwnValues(key, it->second);
    return true;
}

bool motionRecordable(const model::Project& p, int scene, int track, std::string_view key) noexcept
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    if (model::pluginmotion::isKey(key))
        return model::pluginmotion::parse(key).has_value();
    const auto* spec = params::find(key);
    if (spec == nullptr)
        return false;
    using params::ParamId;
    switch (spec->id)
    {
    case ParamId::TrackVolume:
    case ParamId::TrackPan:
    case ParamId::SendAmount:
    case ParamId::PlaybackPitch:
    case ParamId::EnvVelocity:
    case ParamId::EnvAttack:
    case ParamId::EnvHold:
    case ParamId::EnvDecay:
    case ParamId::EnvSustain:
    case ParamId::EnvRelease:
    case ParamId::PlaybackGrainJitter:
    case ParamId::PlaybackGrainSpeed:
    case ParamId::PlaybackGrainSize:
    case ParamId::PlaybackGrainDensity:
    case ParamId::PlaybackGrainSpray:
    case ParamId::PlaybackGrainSpread:
    case ParamId::PlaybackWavePosition:
    case ParamId::PlaybackWaveScan:
    case ParamId::PlaybackWaveMorph:
    case ParamId::PlaybackWaveDetune:
    case ParamId::PlaybackWaveTone:
        return true;
    default:
        break;
    }
    if (params::fxParamUnit(spec->id) >= 0)
        return true;
    const auto type = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].type;
    return noteOut(type) && midiRowOn(p, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), key);
}

bool Recorder::motionRecordable(int scene, int track, std::string_view key) const noexcept
{
    return domain::motionRecordable(bus_.project(), scene, track, key);
}

bool Recorder::recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value,
                            const PluginTarget& plugin)
{
    if (key.starts_with("midi.") && ! domain::motionRecordable(bus_.project(), scene, track, key))
        return false; // a move or strip hold of a MIDI row that goes on after a new TRACK TYPE (or the row's ACTIVE off)
    auto command =
        scenes::recordMotionPoint(bus_.project(), scene, pattern, track, key, step, value, offLaneOn_, plugin);
    if (! command)
        return false;
    begin();
    return bus_.execute(std::move(command));
}

bool Recorder::where(const MotionClock& c, Where& w) const
{
    if (c.scene < 0 || c.scene >= base::kScenes || c.pattern < 0 || c.pattern >= base::kPatterns ||
        ! std::isfinite(c.heardPpq) || ! std::isfinite(c.patternStartPpq) || c.heardPpq < 0.0 || c.beforeRun())
        return false;
    const int length = model::playedSteps(bus_.project().scenes[static_cast<std::size_t>(c.scene)]
                                              .patterns[static_cast<std::size_t>(c.pattern)].length,
                                          maxSteps_);
    // The step being heard in the pass, wrapped (heard trails the render: just after a pass start it is still in the
    // last pass's end).
    double steps = std::fmod((c.heardPpq - c.patternStartPpq) / model::musictime::kQuartersPerStep, length);
    if (steps < 0.0)
        steps += length;
    w.buckets = length * kMotionBuckets;
    w.rel = std::clamp(static_cast<int>(std::floor(steps * kMotionBuckets)), 0, w.buckets - 1);
    w.abs = static_cast<long long>(std::floor(c.heardPpq / model::musictime::kQuartersPerStep * kMotionBuckets));
    return true;
}

void Recorder::eraseBuckets(const Move& m, int from, long long count)
{
    if (count <= 0 || (m.key.starts_with("midi.") && ! motionRecordable(m.scene, m.track, m.key)))
        return; // a MIDI row that records nothing now (recordMotion) erases nothing either
    const auto erase = [&](int a, int b) { // buckets [a, b) of the pattern
        if (auto command = scenes::eraseMotionSpan(bus_.project(), m.scene, m.pattern, m.track, m.key,
                                                   static_cast<double>(a) / kMotionBuckets,
                                                   static_cast<double>(b) / kMotionBuckets))
        {
            begin();
            bus_.execute(std::move(command));
        }
    };
    if (count >= m.buckets)
    {
        erase(0, m.buckets); // the move went round the whole pattern
        return;
    }
    from = ((from % m.buckets) + m.buckets) % m.buckets;
    const auto end = from + static_cast<int>(count);
    erase(from, std::min(end, m.buckets));
    if (end > m.buckets)
        erase(0, end - m.buckets);
}

// A point of the move at bucket (abs, rel). The buckets between it and the last point lose their old points (the
// playback's line joins the two) when the move went on in between: `still` = they were passed holding one value;
// else when the last point is recent and near (kMotionJoinMs, kMotionJoinBuckets). A move that resumes further on
// leaves what lies between.
void Recorder::put(Move& m, long long abs, int rel, double value, double nowMs, bool still)
{
    const long long gap = abs - m.lastAbs;
    if (gap > 1 && (still || (gap <= kMotionJoinBuckets && nowMs - m.sampleMs < kMotionJoinMs)))
        eraseBuckets(m, m.lastRel + 1, gap - 1);
    recordMotion(m.scene, m.pattern, m.track, m.key, static_cast<double>(rel) / kMotionBuckets, value, m.plugin);
    m.lastAbs = abs;
    m.lastRel = rel;
    m.written = value;
    m.sampleMs = nowMs;
}

// A still stretch ends: its value is written at the last bucket it was seen at (the playback holds, then moves).
void Recorder::flushTail(Move& m)
{
    if (m.tailAbs > m.lastAbs)
        put(m, m.tailAbs, m.tailRel, m.written, m.sampleMs, true);
    m.tailAbs = -1;
}

// The move stands at m.value at bucket `w` (a report or a frame). A bucket keeps the first value it got; a value that
// stays is not written until it changes or the move ends.
void Recorder::sample(Move& m, const Where& w, double nowMs)
{
    if (w.abs <= std::max(m.lastAbs, m.tailAbs))
        return;
    if (m.value == m.written)
    {
        m.tailAbs = w.abs;
        m.tailRel = w.rel;
        m.sampleMs = nowMs;
        return;
    }
    flushTail(m);
    put(m, w.abs, w.rel, m.value, nowMs, false);
}

bool Recorder::motionMove(const MotionClock& c, int track, std::string_view key, double value, double nowMs,
                          const PluginTarget& plugin)
{
    Where w;
    const auto same = [&](const Waiting& o) {
        return o.scene == c.scene && o.pattern == c.pattern && o.track == track && o.key == key;
    };
    if (c.beforeRun() && c.scene >= 0 && c.scene < base::kScenes && track >= 0 && track < base::kTracks)
    {
        // Just after a switch the old pattern is still heard: the move begins once the new one is (startWaiting).
        const bool rec =
            bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motionRec;
        if (rec && std::isfinite(value))
        {
            const auto it = std::find_if(waiting_.begin(), waiting_.end(), same);
            if (it == waiting_.end())
                waiting_.push_back({c.scene, c.pattern, track, std::string(key), plugin, value, nowMs});
            else
            {
                it->value = value;
                it->seenMs = nowMs;
            }
        }
        return rec;
    }
    std::erase_if(waiting_, same); // a later report says where the move is
    if (track < 0 || track >= base::kTracks || ! std::isfinite(value) || ! where(c, w))
        return false;
    const auto* spec = params::find(key);
    const auto& moved = bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)];
    if ((plugin == nullptr && spec == nullptr) || ! moved.motionRec ||
        (plugin != nullptr && ! scenes::roomForPluginLane(moved, c.pattern, key)))
        return false;
    value = plugin != nullptr ? plugin->clamp(value) : spec->clamp(value);
    const auto it = std::find_if(moves_.begin(), moves_.end(), [&](const Move& m) {
        return m.scene == c.scene && m.pattern == c.pattern && m.track == track && m.key == key;
    });
    if (it == moves_.end())
    {
        Move m;
        m.scene = c.scene;
        m.pattern = c.pattern;
        m.track = track;
        m.key = std::string(key);
        m.plugin = plugin;
        m.buckets = w.buckets;
        m.lastAbs = w.abs;
        m.lastRel = w.rel;
        m.value = m.written = value;
        m.seenMs = m.sampleMs = nowMs;
        moves_.push_back(std::move(m));
        if (onLive)
            onLive(c.scene, track, key, true);
        recordMotion(c.scene, c.pattern, track, key, static_cast<double>(w.rel) / kMotionBuckets, value, plugin);
        return true;
    }
    Move& m = *it;
    m.ended = false; // a move that had ended goes on: joined by a line from where its hold ended
    m.seenMs = nowMs;
    m.value = value;
    sample(m, w, nowMs);
    return true;
}

void Recorder::forget(std::size_t index)
{
    const Move m = std::move(moves_[index]);
    moves_.erase(moves_.begin() + static_cast<std::ptrdiff_t>(index));
    const bool still = std::any_of(moves_.begin(), moves_.end(), [&m](const Move& o) {
        return o.scene == m.scene && o.track == m.track && o.key == m.key; // moved in another pattern meanwhile
    });
    if (onLive && ! still)
        onLive(m.scene, m.track, m.key, false);
}

bool Recorder::moving(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) {
        return ! m.ended && m.scene == scene && m.pattern == pattern && m.track == track && (key.empty() || m.key == key);
    });
}

void Recorder::startWaiting(const MotionClock* c, double nowMs)
{
    auto pending = std::move(waiting_);
    waiting_.clear();
    for (auto& w : pending)
    {
        const bool here =
            c != nullptr && w.scene == c->scene && w.pattern == c->pattern && nowMs - w.seenMs < kMotionHoldMs;
        if (here && c->beforeRun())
            waiting_.push_back(std::move(w)); // not heard yet
        else if (here && motionMove(*c, w.track, w.key, w.value, nowMs, w.plugin)) // else: elsewhere, stopped, held out
            for (auto& m : moves_)
                if (m.scene == w.scene && m.pattern == w.pattern && m.track == w.track && m.key == w.key)
                    m.seenMs = w.seenMs; // its hold counts from the report
    }
}

void Recorder::motionFrame(const MotionClock* c, double nowMs)
{
    if (! waiting_.empty())
        startWaiting(c, nowMs);
    for (std::size_t i = moves_.size(); i-- > 0;)
    {
        Move& m = moves_[i];
        Where w;
        const bool here = c != nullptr && m.scene == c->scene && m.pattern == c->pattern && where(*c, w) &&
                          bus_.project().scenes[static_cast<std::size_t>(m.scene)].tracks[static_cast<std::size_t>(m.track)].motionRec;
        if (! here)
        {
            if (! m.ended)
                flushTail(m); // stopped, REC off, another pattern: the move ends where it was
            forget(i);
            continue;
        }
        if (! m.ended)
        {
            sample(m, w, nowMs); // the value held while the move goes on (a change inside a bucket lands on the next)
            if (nowMs - m.seenMs >= kMotionHoldMs)
            {
                flushTail(m);
                m.ended = true;
            }
        }
        else if (nowMs - m.seenMs >= kMotionJoinMs)
            forget(i);
    }
}

void Recorder::stripFrame(const MotionClock* c, const StripTake& s, double nowMs)
{
    stripNow_.clear();
    const auto& p = bus_.project();
    Where w;
    if (c != nullptr && s.position >= 0 && s.targets != 0 && where(*c, w))
        for (int t = 0; t < base::kTracks; ++t)
        {
            if ((s.targets >> t & 1u) == 0 || ! p.scenes[static_cast<std::size_t>(c->scene)].tracks[static_cast<std::size_t>(t)].motionRec)
                continue;
            stripValues(p, c->scene, t, s, [&](std::string_view key, double value) {
                if (motionMove(*c, t, key, value, nowMs))
                    stripNow_.push_back({c->scene, c->pattern, t, std::string(key)});
            });
        }
    for (const auto& l : stripLanes_)
    {
        const bool still = std::any_of(stripNow_.begin(), stripNow_.end(), [&l](const StripLane& n) {
            return n.scene == l.scene && n.pattern == l.pattern && n.track == l.track && n.key == l.key;
        });
        if (still || c == nullptr || c->scene != l.scene || c->pattern != l.pattern)
            continue; // stopped or elsewhere: the move ends where it is
        if (const auto* spec = params::find(l.key))
            motionMove(*c, l.track, l.key, ownValue(p, l.scene, l.track, *spec), nowMs); // where the value returns
    }
    std::swap(stripLanes_, stripNow_);
}

bool Recorder::takeOver(const MotionClock& c, int track, std::string_view key)
{
    if (c.scene < 0 || c.scene >= base::kScenes || track < 0 || track >= base::kTracks || key.empty())
        return false;
    const auto& lanes = bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motion;
    if (std::none_of(lanes.begin(), lanes.end(), [&](const model::MotionLane& l) {
            return l.pattern == c.pattern && l.param == key && l.enabled && ! l.points.empty();
        }))
        return false;
    const auto same = [&](const TakeOver& o) {
        return o.scene == c.scene && o.pattern == c.pattern && o.track == track && o.key == key;
    };
    if (const auto it = std::find_if(takeOvers_.begin(), takeOvers_.end(), same); it != takeOvers_.end())
    {
        if (it->pass == c.patternStartPpq)
            return true; // taken in this pass already
        it->pass = c.patternStartPpq;
    }
    else
        takeOvers_.push_back({c.scene, c.pattern, track, std::string(key), c.patternStartPpq});
    if (onTakeOver)
        onTakeOver(c.scene, track, key, true);
    return true;
}

void Recorder::takeOverFrame(const MotionClock* c)
{
    for (std::size_t i = 0; i < takeOvers_.size();)
    {
        const auto& o = takeOvers_[i];
        if (c != nullptr && o.scene == c->scene && o.pattern == c->pattern && o.pass == c->patternStartPpq)
        {
            ++i;
            continue;
        }
        if (onTakeOver)
            onTakeOver(o.scene, o.track, o.key, false);
        takeOvers_.erase(takeOvers_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool Recorder::takenOver(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(takeOvers_.begin(), takeOvers_.end(), [&](const TakeOver& o) {
        return o.scene == scene && o.pattern == pattern && o.track == track && (key.empty() || o.key == key);
    });
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        chords_.clear();
        holds_.clear();
        waiting_.clear();
        return;
    }
    if (! armed || ! running)
    {
        // The pass ends here, a frame before the feed says so: each move ends where it was, in the pass's undo step
        // (a tail written at the next frame would open a RECORD of its own).
        for (std::size_t i = moves_.size(); i-- > 0;)
        {
            if (! moves_[i].ended)
                flushTail(moves_[i]);
            forget(i);
        }
        bus_.endGroup();
        open_ = false;
        chords_.clear();
        holds_.clear();
        waiting_.clear();
    }
}
} // namespace domain
