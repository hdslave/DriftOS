#include "domain/Recorder.h"
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace domain
{
namespace
{
constexpr int kMaxOffset = 23; // StepCell::offset: −23…+23 of 1/24 step
constexpr double kMaxPitch = 24.0;
constexpr double kLengthStep = 0.25; // MIDI LENGTH resolution and minimum, steps
constexpr double kMaxLength = 64.0;  // MIDI LENGTH maximum, steps
constexpr double kDefaultNote = 60.0; // NOTE when the track has none
constexpr std::array<model::LockSlot, base::kMidiNotesPerStep> kChordSlots {
    model::LockSlot::MidiNote, model::LockSlot::Note2, model::LockSlot::Note3, model::LockSlot::Note4};
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
    chords_.clear();
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind == Kind::RecordedLength)
        return recordLength(e);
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
    if (e.origin == engine::EngineEvent::kOriginMidi &&
        (track.type == model::TrackType::Midi || track.type == model::TrackType::As1))
        return recordKey(e, s.value(), p.value());
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    if (e.pitched && track.type == model::TrackType::Sample)
    {
        const auto base = params::get(bus_.project(), params::ParamId::PlaybackPitch, base::Scope::ofTrack(s, t));
        const double v = std::clamp(base.value_or(0.0) + e.semitones, -kMaxPitch, kMaxPitch);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Pitch, edit::SetStepLock::Lock {v}));
    }
    ++recorded_;
    return true;
}

bool Recorder::recordKey(const engine::EngineEvent& e, int scene, int pattern)
{
    const base::SceneIndex s {scene};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, base::PatternIndex {pattern}, t, step};
    const auto& project = bus_.project();
    const auto scope = base::Scope::ofTrack(s, t);
    const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
    const bool mono = sc.tracks[static_cast<std::size_t>(t.value())].type == model::TrackType::As1;
    // The NOTE that replays the key as heard: the track's NOTE + the key's semitones (a live key is not transposed),
    // less the TRANSPOSE that playback adds to steps.
    const double heard = params::get(project, params::ParamId::MidiNote, scope).value_or(kDefaultNote) + e.semitones;
    const auto transpose = params::get(project, params::ParamId::SeqTranspose, scope).value_or(0.0);
    const int key = static_cast<int>(heard - transpose);
    const int velocity = std::clamp<int>(e.value, 1, 127); // lint-ok: the MIDI velocity range

    auto [it, fresh] = chords_.try_emplace(StepKey {scene, pattern, t.value(), step});
    Chord& c = it->second;
    const auto first = c.keys.begin(), last = c.keys.begin() + c.count;
    if (const auto same = std::find(first, last, key); same != last)
    {
        auto& v = c.velocities[static_cast<std::size_t>(same - first)];
        v = std::max(v, velocity);
    }
    else if (mono || c.count == 0)
    {
        c.keys[0] = key; // AS-1: the latest key is the one it plays
        c.velocities[0] = velocity;
        c.count = 1;
    }
    else if (c.count < static_cast<int>(c.keys.size()))
    {
        c.keys[static_cast<std::size_t>(c.count)] = key;
        c.velocities[static_cast<std::size_t>(c.count)] = velocity;
        ++c.count;
    }
    else
    {
        const auto softest = static_cast<std::size_t>(
            std::min_element(c.velocities.begin(), c.velocities.end()) - c.velocities.begin());
        if (c.velocities[softest] >= velocity)
            return true; // four keys at least as loud already: this one is not kept
        c.keys[softest] = key;
        c.velocities[softest] = velocity;
    }
    // Lowest first: the root, then the others as offsets above it.
    std::array<int, base::kMidiNotesPerStep> sorted {};
    for (std::size_t i = 0; i < sorted.size(); ++i) // the empty slots sort last
        sorted[i] = static_cast<int>(i) < c.count ? c.keys[i] : std::numeric_limits<int>::max();
    std::sort(sorted.begin(), sorted.end());
    const int loudest = *std::max_element(c.velocities.begin(), c.velocities.begin() + c.count);

    model::StepCell cell;
    if (fresh)
        cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset)); // the first key's
    else
        cell = sc.patterns[static_cast<std::size_t>(pattern)]
                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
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
    lock(kChordSlots[0], sorted[0]);
    for (std::size_t i = 1; ! mono && i < kChordSlots.size(); ++i)
        lock(kChordSlots[i], static_cast<int>(i) < c.count ? sorted[i] - sorted[0] : 0); // 0 = OFF
    lock(model::LockSlot::MidiVelocity, loudest);
    if (fresh) // the step's old LENGTH is not this take's: the key's own comes with its release
        lock(model::LockSlot::MidiLength, std::nullopt);
    ++recorded_;
    return true;
}

bool Recorder::recordLength(const engine::EngineEvent& e)
{
    // Only a step this pass recorded a key on (a length after the pass closed has no chord left: ignored).
    const int track = e.track % base::kTracks, step = e.step % base::kStepsPerPattern;
    const auto it = chords_.find(StepKey {e.scene, e.pattern, track, step});
    if (! open_ || ! bus_.inGroup() || it == chords_.end())
        return true;
    Chord& c = it->second;
    c.length = std::max(c.length, e.amount);
    const double steps =
        std::clamp(std::round(static_cast<double>(c.length) / kLengthStep) * kLengthStep, kLengthStep, kMaxLength);
    const edit::StepAt at {base::SceneIndex {e.scene}, base::PatternIndex {e.pattern}, base::TrackIndex {track}, step};
    bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::MidiLength, edit::SetStepLock::Lock {steps}));
    return true;
}

bool Recorder::recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value)
{
    auto command = scenes::recordMotionPoint(bus_.project(), scene, pattern, track, key, step, value);
    if (! command)
        return false;
    begin();
    return bus_.execute(std::move(command));
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        chords_.clear();
        return;
    }
    if (! armed || ! running)
    {
        bus_.endGroup();
        open_ = false;
        chords_.clear();
    }
}
} // namespace domain
