#include "services/interop/sp16/ProjectSidecar.h"

#include "base/Sha256.h"
#include "model/LfoLaw.h"
#include "model/MusicTime.h"
#include "params/Params.h"
#include "services/interop/sp16/StockEdits.h"
#include "services/interop/sp16/StockIR.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StepNotes.h"
#include "services/store/Bundle.h"
#include "services/store/ModelCodec.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace services::interop::sp16
{
namespace
{
namespace cbor = store::cbor;
using model::EffectSlot;
using model::EffectType;
using Bytes = std::vector<std::byte>;

constexpr std::string_view kFormat = "hdslaveOS-SP16/stock-extras/1"; // on-disk format shared with prior releases
constexpr std::string_view kPackagedTree = "base", kBesideStock = "beside", // newer parts, which earlier releases ignore
    kRetrigSpeeds = "retrigSpeeds";

template <typename S, typename T>
constexpr int tagOf(T S::* member)
{
    int tag = 0;
    model::forEachField<S>([&](const auto& field) {
        if constexpr (std::is_same_v<decltype(field.member), T S::*>)
            if (field.member == member)
                tag = field.tag;
    });
    return tag;
}

// Builds before eight-note steps wrote a track's own notes as four numbers. A stock file fills no more than those, so
// cutting the four unused ones gives the bytes such a build hashed. Returns whether it cut any.
bool cutToFourNotes(cbor::Value& project)
{
    constexpr int kScenes = tagOf(&model::Project::scenes), kTracks = tagOf(&model::Scene::tracks),
                  kMidi = tagOf(&model::Track::midi), kNotes = tagOf(&model::MidiTrack::notes);
    static_assert(kScenes > 0 && kTracks > 0 && kMidi > 0 && kNotes > 0);
    const auto visit = [](cbor::Value& map, int tag, const auto& each) { // tag 0: every entry
        if (map.isMap())
            for (auto& [key, value] : map.map())
                if (tag == 0 || (key.isInt() && key.asInt() == tag))
                    each(value);
    };
    bool cut = false;
    const auto notes = [&](cbor::Value& v) {
        if (! v.isArray() || v.asArray().size() != base::kMidiNotesPerStep)
            return;
        const auto& all = v.asArray();
        if (std::any_of(all.begin() + 4, all.end(), [](const auto& n) { return ! n.isInt() || n.asInt() != 0; }))
            return;
        v.array().resize(4);
        cut = true;
    };
    visit(project, kScenes, [&](auto& scenes) {
        visit(scenes, 0, [&](auto& scene) {
            visit(scene, kTracks, [&](auto& tracks) {
                visit(tracks, 0, [&](auto& track) {
                    visit(track, kMidi, [&](auto& midi) { visit(midi, kNotes, notes); });
                });
            });
        });
    });
    return cut;
}

// Both hashes keep the reading the earlier sidecars were written with: a track insert's "Reverb" as REVERB (the importer
// now reads it as PLATE REVERB, and nothing else in a stock project becomes a plate).
void asHashed(model::Project& project)
{
    project.origin = {}; // importer version and the file name are not stock project fields
    for (auto& scene : project.scenes)
        for (auto& track : scene.tracks)
            for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                if (track.insertFx[i].type == EffectType::PlateReverb)
                    track.insertFx[i].type = EffectType::Reverb;
}

Result<cbor::Value> stockValue(const Node& tree, model::Project& project, bool legacySwing = false)
{
    asHashed(project);
    if (legacySwing)
    {
        MigrationReport report;
        const auto data = ir::read(tree, report);
        if (! data)
            return data.error();
        const double swing = data.value().props.swingRate.value_or(0.0);
        // Schema 1's default (50) was omitted. Use the new default to reproduce that omission.
        project.settings.swing = swing >= 1.0 && swing <= 50.0
                                     ? static_cast<int>(std::lround(50.0 + swing / 2.0))
                                     : 0;
    }
    return store::toCbor(project);
}

std::string fingerprintOf(const cbor::Value& stock) { return base::Sha256::contentId(cbor::encode(stock)); }

// Whether `expected` is the hash of this reading of the stock project, as this build or a four-note one writes it.
Result<bool> matchesStock(const Node& tree, model::Project& project, const std::string& expected, bool legacySwing = false)
{
    auto value = stockValue(tree, project, legacySwing);
    if (! value)
        return value.error();
    return fingerprintOf(value.value()) == expected ||
           (cutToFourNotes(value.value()) && fingerprintOf(value.value()) == expected);
}

// The settings stock firmware replaces in a project that is opened and saved without an edit, as seen with 1.60. It
// has one LFO trigger name for PAD and STEP, no rising saw and no ONE SHOT, narrower LFO ranges, no look-ahead, no
// MIDI NOTE BYPASS, and four steps as the shortest pattern. Calls each(a's value, b's value, stock's replacement).
template <typename A, typename B, typename Each>
void forEachStockRewrite(A& a, B& b, const Each& each)
{
    using model::LfoShape, model::LfoTriggerMode, model::LfoTriggerOn;
    constexpr int kDepthMax = 64, kPhaseMax = 100;
    const auto off = [](bool) { return false; };
    for (std::size_t s = 0; s < a.scenes.size(); ++s)
    {
        auto& from = a.scenes[s]; // one of the two may be const
        auto& to = b.scenes[s];
        each(from.sendFx.lookAhead, to.sendFx.lookAhead, off);
        each(from.masterFx.lookAhead, to.masterFx.lookAhead, off);
        for (std::size_t t = 0; t < from.tracks.size(); ++t)
        {
            auto& x = from.tracks[t];
            auto& y = to.tracks[t];
            each(x.lfo.triggerOn, y.lfo.triggerOn, [](auto v) { return v == LfoTriggerOn::Pad ? LfoTriggerOn::Step : v; });
            each(x.lfo.triggerMode, y.lfo.triggerMode,
                 [](auto v) { return v == LfoTriggerMode::OneShot ? LfoTriggerMode::Retrigger : v; });
            each(x.lfo.shape, y.lfo.shape, [](auto v) { return v == LfoShape::SawUp ? LfoShape::Sine : v; });
            each(x.lfo.depth, y.lfo.depth, [](int v) { return v > kDepthMax ? model::Lfo {}.depth : v; });
            each(x.lfo.phaseOffset, y.lfo.phaseOffset, [](int v) { return v > kPhaseMax ? 0 : v; });
            each(x.midi.noteBypass, y.midi.noteBypass, off);
            for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                each(x.insertFx[i].lookAhead, y.insertFx[i].lookAhead, off);
        }
        for (std::size_t p = 0; p < from.patterns.size(); ++p)
            each(from.patterns[p].length, to.patterns[p].length, [](int v) { return std::max(v, base::kMinPatternSteps); });
    }
}

// The steps and locks a stock file can hold, both ways between a pattern and an empty one.
bool stockStepsEmpty(const model::Pattern& p)
{
    return std::all_of(p.cells.begin(), p.cells.end(), [](const auto& track) {
               return std::all_of(track.begin(), track.begin() + kStepCount, [](const auto& c) { return c.empty(); });
           }) &&
           std::none_of(p.locks.begin(), p.locks.end(), [](const auto& lock) { return lock.step < kStepCount; });
}

void clearStockSteps(model::Pattern& p)
{
    for (auto& track : p.cells)
        std::fill(track.begin(), track.begin() + kStepCount, model::StepCell {});
    std::erase_if(p.locks, [](const auto& lock) { return lock.step < kStepCount; });
}

void copyStockSteps(const model::Pattern& from, model::Pattern& to)
{
    clearStockSteps(to);
    for (std::size_t t = 0; t < from.cells.size(); ++t)
        std::copy(from.cells[t].begin(), from.cells[t].begin() + kStepCount, to.cells[t].begin());
    for (const auto& lock : from.locks)
        if (lock.step < kStepCount)
            to.setLock(lock);
}

// A pattern that looks untouched (the default LENGTH, no trig within it, no mute) is saved without its steps, those after
// LENGTH included. SOLO is taken to count as MUTE does.
bool stockDropsSteps(const model::Pattern& p)
{
    const model::Pattern fresh;
    return p.length == fresh.length && p.trackMutes == fresh.trackMutes && p.trackSolos == fresh.trackSolos &&
           std::all_of(p.cells.begin(), p.cells.end(), [&](const auto& track) {
               return std::all_of(track.begin(), track.begin() + fresh.length, [](const auto& c) { return c.empty(); });
           });
}

// Stock drops the steps of a pattern that looks unused. If they are there, it did not look so any more.
void keepUsedSteps(const model::Project& packed, model::Project& before, const model::Project& now)
{
    for (std::size_t s = 0; s < packed.scenes.size(); ++s)
        for (std::size_t p = 0; p < packed.scenes[s].patterns.size(); ++p)
            if (stockStepsEmpty(before.scenes[s].patterns[p]) && ! stockStepsEmpty(now.scenes[s].patterns[p]))
                copyStockSteps(packed.scenes[s].patterns[p], before.scenes[s].patterns[p]);
}

// Whether `stock`, the project as read from a stock file, has stock firmware's replacement for a value of `project`.
bool replacedByStock(const model::Project& project, const model::Project& stock)
{
    bool found = false;
    forEachStockRewrite(project, stock, [&found](const auto& a, const auto& b, const auto&) {
        found = found || a != b;
    });
    for (std::size_t s = 0; s < project.scenes.size() && ! found; ++s)
        for (std::size_t p = 0; p < project.scenes[s].patterns.size() && ! found; ++p)
            found = stockStepsEmpty(stock.scenes[s].patterns[p]) && ! stockStepsEmpty(project.scenes[s].patterns[p]);
    return found;
}

// A hash of the stock project that stays the same when stock firmware saves it without an edit. `read` is what the
// importer reads from the file.
std::string stockSavedFingerprint(const model::Project& read)
{
    const auto project = std::make_unique<model::Project>(read);
    asHashed(*project);
    asStockSaves(*project);
    return fingerprintOf(store::toCbor(*project));
}

bool needsNativeSlot(EffectType type, bool bus) noexcept
{
    // A track insert's REVERB is exported as Off: its stock name reads back as PLATE REVERB.
    return type >= EffectType::VintagePitch ||
           (bus ? type == EffectType::InsertDelay || type == EffectType::Ducker : type == EffectType::Reverb);
}

void copyEffectExtras(const EffectSlot& from, EffectSlot& to, bool bus)
{
    // Releases that exported a track's REVERB by its stock name left a slot that now reads as PLATE REVERB.
    if (needsNativeSlot(from.type, bus) &&
        (to.type == EffectType::Off || (from.type == EffectType::Reverb && to.type == EffectType::PlateReverb)))
    {
        to = from;
        if (to.type == EffectType::Plugin)
            to.plugin.state.clear(); // the stock package does not contain native plug-in state blobs
    }
    else if (from.shiftParams)
        to.shiftParams = from.shiftParams;
    const auto delay = [](EffectType type) { return type == EffectType::InsertDelay || type == EffectType::SendDelay; };
    if (delay(from.type) || delay(to.type)) // the sidecar's own slot repeats no type
        to.type2 = from.type2;              // KILL INPUT: the stock delays have no such option
}

// What a sidecar carries beyond the first format: a sidecar written before a part existed leaves what SP-16 APP's own
// fields in the stock file gave that part.
struct Parts
{
    bool envelopeAndPressure = true, midiMixer = true;
    bool midiFx = true;    // MIDI FX1–FX3 and every pattern's MIDI FX OFF
    bool midiRouting = true;
    bool grainWave = true; // the GRAIN and WAVE knobs
};

// Only the host extensions. Never replace the port's stock switches or hardware channels.
void copyMidiExtras(const model::MidiPortSettings& from, model::MidiPortSettings& to)
{
    to.xyChannel = from.xyChannel;
    to.xyX = from.xyX;
    to.xyY = from.xyY;
    to.xyTouch = from.xyTouch;
    to.xyInvert = from.xyInvert;
    to.padX = from.padX;
    to.padY = from.padY;
    to.padTouch = from.padTouch;
    to.padInvert = from.padInvert;
    to.pluginThru = from.pluginThru;
    to.pluginCapture = from.pluginCapture;
}

void copyTrackExtras(const model::Track& from, model::Track& to, const Parts& parts)
{
    for (std::size_t i = 0; i < ir::kStockInserts; ++i)
        copyEffectExtras(from.insertFx[i], to.insertFx[i], false);
    for (std::size_t i = ir::kStockInserts; i < from.insertFx.size(); ++i)
    {
        if (from.insertFx[i].type == EffectType::Off)
            continue;
        to.insertFx[i] = from.insertFx[i];
        if (to.insertFx[i].type == EffectType::Plugin)
            to.insertFx[i].plugin.state.clear();
    }
    to.insertOrder = base::validInsertOrder(from.insertOrder);
    to.sendB = from.sendB;
    to.synthInput = from.synthInput; // EXTERNAL MIDI AUDIO IN: the stock format has no place for it
    if (! from.name.empty())
        to.name = from.name;
    if (from.send.postFader)
        to.send.postFader = true;
    if (from.slices.gridStart != 0 || ! from.slices.grids.empty())
        to.slices = from.slices;
    else
    {
        to.slices.colours = from.slices.colours;
        to.slices.sounds = from.slices.sounds;
    }
    if (! from.motion.empty())
        to.motion = from.motion;
    to.masterKeyFollow = from.masterKeyFollow;
    if (parts.midiFx)
        to.midiFx = from.midiFx; // MIDI FX1–FX3: the stock format has no place for them
    if (model::lfo::extendedSpeed(from.lfo.speed))
        to.lfo.speed = from.lfo.speed;
    to.lfo.destination2 = from.lfo.destination2;
    to.lfo.depth2 = from.lfo.depth2;
    to.lfo.envelopeDestination = from.lfo.envelopeDestination;
    to.lfo.envelopeDepth = from.lfo.envelopeDepth;
    to.lfo.envelopeAttack = from.lfo.envelopeAttack;
    to.lfo.envelopeHold = from.lfo.envelopeHold;
    to.lfo.envelopeDecay = from.lfo.envelopeDecay;
    to.lfo.aftertouchDestination = from.lfo.aftertouchDestination;
    to.lfo.aftertouchDepth = from.lfo.aftertouchDepth;
    if (parts.envelopeAndPressure)
    {
        to.ampEnv.decay = from.ampEnv.decay;
        to.ampEnv.sustain = from.ampEnv.sustain;
        to.ampEnv.velocityToAttack = from.ampEnv.velocityToAttack;
        to.ampEnv.velocityToLevel = from.ampEnv.velocityToLevel;
        to.lfo.useAftertouchMappings = from.lfo.useAftertouchMappings;
    }
    if (! from.midi.synthPreset.empty())
    {
        to.midi.synthPreset = from.midi.synthPreset;
        if (from.type == model::TrackType::As1)
            to.type = model::TrackType::As1; // the stock file represents other synth profiles as generic MIDI
    }
    // Chords: the stock file has NOTE–NOTE4 only.
    std::copy(from.midi.notes.begin() + 4, from.midi.notes.end(), to.midi.notes.begin() + 4);
    to.midi.strum = from.midi.strum;
    to.midi.sampleChord = from.midi.sampleChord;
    if (parts.midiRouting)
    {
        to.midi.notesTo = from.midi.notesTo;
        to.midi.pluginThru = from.midi.pluginThru;
        to.midi.captureTo = from.midi.captureTo;
    }
    to.midi.guideLabels = from.midi.guideLabels;
    to.midi.padAftertouchMode = from.midi.padAftertouchMode;
    if (parts.midiMixer)
    {
        to.midi.mixCc = from.midi.mixCc;
        to.midi.mixValue = from.midi.mixValue;
    }
    to.midi.cc3 = from.midi.cc3;
    to.midi.cc4 = from.midi.cc4;
    to.midi.cc3Bypass = from.midi.cc3Bypass;
    to.midi.cc4Bypass = from.midi.cc4Bypass;
    to.midiScale.drumNotes = from.midiScale.drumNotes;
    to.midiScale.drumMapName = from.midiScale.drumMapName;
    to.midiScale.drumNames = from.midiScale.drumNames;
    if (from.midiScale.type == model::scales::kDrumMap)
        to.midiScale.type = from.midiScale.type;
    // Stock playback falls back to OFF for GRAIN and WAVE and MASTER TEMPO for TWO BAND.
    if (from.playback.stretch == model::StretchMode::Grain || from.playback.stretch == model::StretchMode::Wave ||
        from.playback.stretch == model::StretchMode::TwoBand)
        to.playback.stretch = from.playback.stretch;
    if (parts.grainWave)
    {
        to.playback.grain = from.playback.grain;
        to.playback.wave = from.playback.wave;
    }
    to.playback.sourceBpm = from.playback.sourceBpm;
    if (const auto* spec = params::find(from.lfo.destination);
        spec != nullptr && spec->has(params::kLfoTarget) && ! lfoId(from))
        to.lfo.destination = from.lfo.destination;
    to.seq.condition = from.seq.condition;
    to.seq.probability = from.seq.probability; // step chance: no stock field
    to.seq.gen = from.seq.gen;                 // GENERATE: no stock field
}

bool changedLfoLock(model::LockSlot slot)
{
    using enum model::LockSlot;
    return slot == LfoSpeed || slot == LfoDepth || slot == LfoPhase || slot == Loop || slot == TriggerMode;
}

// A verified older sidecar keeps the interpretation its exporter used when saving the project.
void restoreLegacyLocks(const model::Project& old, model::Project& project, StockProjectLayout layout)
{
    const bool lfo = layout.lfo == StockLfoLayout::Legacy;
    const bool sequencer = layout.sequencer == StockSequencerLayout::Legacy;
    const auto changed = [=](model::LockSlot slot) {
        using enum model::LockSlot;
        return (lfo && changedLfoLock(slot)) ||
               (sequencer && (slot == Offset || slot == RetriggerCount || slot == RetriggerSpeed));
    };
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
    {
        auto& scene = project.scenes[s];
        const auto& previous = old.scenes[s];
        if (sequencer)
            for (std::size_t t = 0; t < scene.tracks.size(); ++t)
                scene.tracks[t].seq.offset = previous.tracks[t].seq.offset;
        for (std::size_t p = 0; p < scene.patterns.size(); ++p)
        {
            auto& pattern = scene.patterns[p];
            std::erase_if(pattern.locks, [&](const auto& lock) { return changed(lock.slot); });
            for (const auto& lock : previous.patterns[p].locks)
                if (changed(lock.slot))
                    pattern.setLock(lock);
        }
    }
}

// POLYMETER: every pattern's track loops, RATE and RESET (not in the stock format).
void copyPatternLoops(const model::Scene& from, model::Scene& to)
{
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
        to.patterns[i].loops = from.patterns[i].loops;
}

// FOLLOW ACTIONS: the scene's, every pattern's and every track's rule (not in the stock format).
void copyFollow(const model::Scene& from, model::Scene& to)
{
    to.follow = from.follow;
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
    {
        to.patterns[i].follow = from.patterns[i].follow;
        to.patterns[i].trackFollow = from.patterns[i].trackFollow;
    }
}

// Lock end modes (LATCH, RING) have no stock field: the sidecar keeps the mode of every other lock that has one, and a
// restore gives it back to the lock the stock file holds at the same place (a lock removed or added outside hdslaveOS
// stays as the stock file has it).
void copyLockEnds(const model::Pattern& from, model::Pattern& to, bool restore)
{
    for (const auto& lock : from.locks)
    {
        if (lock.change == model::LockChange::Revert)
            continue;
        const auto* there = to.lock(lock.step, lock.track, lock.slot);
        if (! restore && there == nullptr)
            to.setLock(lock); // into the sidecar (a lock copied whole above is there already)
        else if (restore && there != nullptr)
        {
            auto kept = *there;
            kept.change = lock.change;
            to.setLock(kept);
        }
    }
}

void copySceneExtras(const model::Scene& from, model::Scene& to, const Parts& parts, bool restore = false)
{
    to.masterVolume = from.masterVolume;
    copyEffectExtras(from.sendFx, to.sendFx, true);
    copyEffectExtras(from.masterFx, to.masterFx, true);
    const auto copyDevices = [](const auto& source, auto& destination) {
        destination = source;
        for (auto& device : destination)
            if (device.type == EffectType::Plugin)
                device.plugin.state.clear();
    };
    copyDevices(from.rackFx, to.rackFx);
    copyDevices(from.sendFxExtra, to.sendFxExtra);
    copyDevices(from.sendBFx, to.sendBFx);
    copyDevices(from.masterFxExtra, to.masterFxExtra);
    to.sendOrder = base::validOrder(from.sendOrder);
    to.masterOrder = base::validOrder(from.masterOrder);
    for (std::size_t i = 0; i < from.tracks.size(); ++i)
        copyTrackExtras(from.tracks[i], to.tracks[i], parts);
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
    {
        auto& pattern = to.patterns[i];
        const auto& source = from.patterns[i];
        // Only the first 64 steps belong to the stock matrix. A short loop can still have later steps.
        if (source.length > kStepCount)
            pattern.length = source.length;
        for (std::size_t track = 0; track < source.cells.size(); ++track)
            std::copy(source.cells[track].begin() + kStepCount, source.cells[track].end(),
                      pattern.cells[track].begin() + kStepCount);
        pattern.xfadeB = source.xfadeB;
        pattern.midiPrograms = source.midiPrograms;
        if (parts.midiFx)
        {
            pattern.midiFxOff = source.midiFxOff;
            pattern.printedGenerator = source.printedGenerator;
            pattern.printedStepLfo = source.printedStepLfo;
        }
        // Every lock the stock file has no word for on its track's kind, and a LENGTH it has only a quarter step for.
        // The sidecar's own tracks do not repeat the kind, so a restore takes it from the project read from the stock
        // file.
        const auto& kinds = restore ? to.tracks : from.tracks;
        for (auto lock : source.locks)
        {
            const bool exact = exactLength(lock);
            if (exact || model::ownNoteSlot(lock.slot) || model::programSlot(lock.slot))
                lock.value = params::clampLock(lock.slot, lock.value);
            if (lock.track < kinds.size() &&
                (lock.step >= kStepCount || ! stockHoldsLock(kinds[lock.track].type, lock.slot) || exact ||
                 (lock.slot == model::LockSlot::LfoSpeed &&
                  (model::lfo::extendedSpeed(lock.value) || lock.value != std::round(lock.value)))))
                pattern.setLock(lock);
        }
        copyLockEnds(source, pattern, restore);
    }
}

// Stock settings that EMBER16 keeps a second value of: the mutes and solos of each pattern, and which buses effects use.
// They are only stored when the project does not play what the stock file says.
void copyBesideStock(const model::Project& from, model::Project& to)
{
    for (std::size_t s = 0; s < from.scenes.size(); ++s)
    {
        const auto& a = from.scenes[s];
        auto& b = to.scenes[s];
        b.routing.fxMode = a.routing.fxMode;
        for (std::size_t t = 0; t < a.tracks.size(); ++t)
        {
            b.tracks[t].mute = a.tracks[t].mute;
            b.tracks[t].solo = a.tracks[t].solo;
        }
        for (std::size_t p = 0; p < a.patterns.size(); ++p)
        {
            b.patterns[p].trackMutes = a.patterns[p].trackMutes;
            b.patterns[p].trackSolos = a.patterns[p].trackSolos;
        }
    }
}

// RETRIGGER SPEED, the tracks' and the stock steps' locks. Those locks go where `to` has one.
void copyRetrigSpeeds(const model::Project& from, model::Project& to)
{
    constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
    for (std::size_t s = 0; s < from.scenes.size(); ++s)
    {
        for (std::size_t t = 0; t < from.scenes[s].tracks.size(); ++t)
            to.scenes[s].tracks[t].seq.retriggerSpeed =
                std::clamp(from.scenes[s].tracks[t].seq.retriggerSpeed, 0, base::retrig::kCount - 1);
        for (std::size_t p = 0; p < from.scenes[s].patterns.size(); ++p)
            for (const auto& lock : from.scenes[s].patterns[p].locks)
                if (lock.slot == kSpeed && lock.step < kStepCount)
                    if (const auto* there = to.scenes[s].patterns[p].lock(lock.step, lock.track, kSpeed); there != nullptr)
                    {
                        auto kept = *there;
                        kept.value = params::clampLock(kSpeed, lock.value);
                        to.scenes[s].patterns[p].setLock(kept);
                    }
    }
}

// The project's RETRIGGER SPEEDs, when the stock file says something else: a speed the unit does not have, or one of a
// project whose file an earlier release read as steps. Nothing: the file has them all.
std::unique_ptr<model::Project> ownRetrigSpeeds(const model::Project& project, const model::Project& stock)
{
    constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
    auto own = std::make_unique<model::Project>();
    bool differs = false;
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
    {
        for (std::size_t t = 0; t < project.scenes[s].tracks.size(); ++t)
        {
            const int speed = own->scenes[s].tracks[t].seq.retriggerSpeed = project.scenes[s].tracks[t].seq.retriggerSpeed;
            differs = differs || speed != stock.scenes[s].tracks[t].seq.retriggerSpeed;
        }
        for (std::size_t p = 0; p < project.scenes[s].patterns.size(); ++p)
            for (const auto& lock : stock.scenes[s].patterns[p].locks)
                if (lock.slot == kSpeed && lock.step < kStepCount)
                    if (const auto* ours = project.scenes[s].patterns[p].lock(lock.step, lock.track, kSpeed);
                        ours != nullptr && ours->value != lock.value)
                    {
                        own->scenes[s].patterns[p].setLock({lock.step, lock.track, kSpeed, ours->value, model::LockChange::Revert});
                        differs = true;
                    }
    }
    return differs ? std::move(own) : nullptr;
}

bool validPatterns(const model::Project& extras)
{
    for (const auto& scene : extras.scenes)
        for (const auto& pattern : scene.patterns)
        {
            if (pattern.length < 1 || pattern.length > base::kStepsPerPattern)
                return false;
            for (const auto& track : pattern.cells)
                for (const auto& cell : track)
                    if (cell.trig > model::Trig::Param || cell.velocity > 127 ||
                        std::abs(cell.offset) > model::musictime::kMaxOffset)
                        return false;
            for (const auto& lock : pattern.locks)
                if (lock.step >= base::kStepsPerPattern || lock.track >= base::kTracks ||
                    lock.slot >= model::LockSlot::Count_ || lock.change > model::LockChange::Ring ||
                    ! std::isfinite(lock.value))
                    return false;
        }
    return true;
}

enum class SidecarKind { Foreign, Native, Repacked };

SidecarKind sidecarKind(std::span<const std::byte> bytes)
{
    if (bytes.empty() || bytes.size() > kMaxProjectSidecarBytes || hasContainerMagic(bytes))
        return SidecarKind::Foreign;
    const auto decoded = cbor::decode(bytes);
    const auto* format = decoded ? decoded->find("format") : nullptr;
    if (! format || format->asText() != kFormat)
        return SidecarKind::Foreign;
    const auto* repacked = decoded->find("repacked");
    return repacked && repacked->asBool() ? SidecarKind::Repacked : SidecarKind::Native;
}

Result<StockProjectLayout> restoreSettings(std::span<const std::byte> bytes, const Node& stock,
                                           model::Project& project, MigrationReport* notes, const char* source);

// The notes' own values from a sidecar of another state of the stock project (StepNotes.h): how many steps got theirs.
int restoreUneditedSteps(std::span<const std::byte> bytes, model::Project& project)
{
    if (sidecarKind(bytes) == SidecarKind::Foreign)
        return 0;
    const auto decoded = cbor::decode(bytes);
    const auto* data = decoded->find("extras");
    const auto* steps = decoded->find("noteSteps");
    if (data == nullptr || ! data->isMap() || steps == nullptr)
        return 0;
    const auto kept = std::make_unique<model::Project>();
    store::DecodeReport report;
    store::fromCbor(*data, *kept, report);
    return report.damaged == 0 && validPatterns(*kept) ? restoreNoteSteps(*steps, *kept, project) : 0;
}
} // namespace

// What differs between two saves of one project without an edit, in whichever app: a package's samples move from the
// temporary folder to one of their own, a knob may be kept in single precision, and the selected scene and pattern are
// no edit either.
namespace
{
void asComparable(model::Project& project)
{
    const auto single = [](EffectSlot& slot) {
        for (auto& v : slot.params)
            v = static_cast<double>(static_cast<float>(v));
    };
    const auto leaf = [](std::string& url) {
        if (url.find("/%Tmp/") != std::string::npos || url.find("/%Smp/[Imported]/") != std::string::npos)
            url.erase(0, url.find_last_of('/') + 1);
    };
    project.settings.currentScene = project.settings.currentPattern = 0;
    for (auto& sample : project.samples)
    {
        leaf(sample.id);
        leaf(sample.path);
    }
    for (auto& scene : project.scenes)
    {
        single(scene.sendFx);
        single(scene.masterFx);
        if (scene.afs) // earlier exports say OFF: stock changes it in scenes selected in the first project after power-on
            scene.afs->routeMode = scene.afs->route();
        for (auto& track : scene.tracks)
        {
            leaf(track.playback.sample);
            for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                single(track.insertFx[i]);
        }
    }
}
} // namespace

void asStockSaves(model::Project& project)
{
    forEachStockRewrite(project, project, [](auto& value, auto&, const auto& stock) { value = stock(value); });
    for (auto& scene : project.scenes)
        for (auto& pattern : scene.patterns)
            if (stockDropsSteps(pattern))
                clearStockSteps(pattern);
    asComparable(project);
}

bool isDriftSidecar(std::span<const std::byte> bytes)
{
    return sidecarKind(bytes) != SidecarKind::Foreign;
}

namespace
{
constexpr double kSameProject = 0.25; // less than this left of a project: another one was saved over it

// The stock project that a package's settings were made for (withPackagedTree).
std::optional<Node> packagedTree(std::span<const std::byte> settings)
{
    const auto decoded = cbor::decode(settings);
    const auto* base = decoded ? decoded->find(kPackagedTree) : nullptr;
    if (base == nullptr || ! base->isBytes())
        return {};
    auto tree = readContainer(base->asBytes());
    return tree ? std::optional(std::move(tree.value())) : std::nullopt;
}

// Whether a project is still as it was packaged, apart from what every save changes.
bool unchanged(const Node& package, const Node& saved, bool root = true)
{
    const auto free = [root](std::string_view name) {
        return root && (name == kInlineExtras || name == "sceneIndex" || name == "patternIndex" || name == "projectFilePath");
    };
    const auto covers = [&](const Node& a, const Node& b) {
        return std::ranges::all_of(a.props, [&](const auto& p) {
            const auto* there = free(p.first) ? &p.second : b.prop(p.first);
            return there != nullptr && *there == p.second;
        });
    };
    return package.type == saved.type && covers(package, saved) && covers(saved, package) &&
           std::ranges::equal(package.children, saved.children,
                              [](const Node& a, const Node& b) { return unchanged(a, b, false); });
}

// Whether stock firmware saved `now`: it replaces each of these values in every scene, and no other app does.
bool savedByStock(const model::Project& before, const model::Project& now)
{
    std::size_t had = 0, left = 0;
    forEachStockRewrite(before, now, [&](const auto& a, const auto& b, const auto& stock) {
        had += stock(a) != a;
        left += stock(b) != b;
    });
    return had > 1 && left == 0;
}

struct Edited // a project that another app saved from a DriftOS package
{
    const Node& package; // as it was packaged
    const Node& saved;   // the saved stock project
    const Node& read;    // the same with EMBER16's settings, wherever they were kept
    bool byStock = false; // stock firmware saved it last
};

// The settings of a DriftOS package as they apply to the project EMBER16 saved from it. What was not edited there stays,
// what was edited has the newest value: EMBER16's own settings and the stock ones alike.
Result<Bytes> mergedSettings(std::span<const std::byte> settings, const Edited& e)
{
    auto full = importTree(e.package), before = importTree(e.package), now = importTree(e.read);
    for (const auto* read : {&full, &before, &now})
        if (! *read)
            return read->error();
    const auto layout = restoreProjectSidecar(settings, e.package, *full->project);
    if (! layout)
        return layout.error();
    const bool stock = e.byStock || savedByStock(*before->project, *now->project);
    if (stock) // what stock removed from an edited track or pattern is not something the user switched off
    {
        auto given = e.package;
        dropMissingExtras(given, e.read);
        restoreTristanInline(given, *before->project);
    }
    else
        restoreTristanInline(e.package, *before->project);
    restoreTristanInline(e.read, *now->project);
    if (stock)
    {
        const auto packed = std::make_unique<const model::Project>(*before->project);
        asStockSaves(*before->project);
        asStockSaves(*now->project);
        keepUsedSteps(*packed, *before->project, *now->project);
        // Only a share: a project with four steps in it is worth as much. The settings came with this very project.
        if (contentOf(*before->project) > 0 && inCommon(*before->project, *now->project).share < kSameProject)
            return Result<Bytes>::failure("The project has too little in common with its package");
    }
    else
    {
        asComparable(*before->project);
        asComparable(*now->project);
    }
    takeStockEdits(*full->project, *before->project, *now->project);
    return makeProjectSidecar(*full->project, e.saved, -1, layout.value(), true);
}
} // namespace

Bytes withPackagedTree(Bytes settings, const Node& package)
{
    auto decoded = cbor::decode(settings);
    if (! decoded || ! decoded->isMap())
        return settings;
    auto tree = package;
    std::erase_if(tree.props, [](const auto& prop) { return prop.first == kInlineExtras; });
    decoded->set(kPackagedTree, cbor::Value(writeContainer(tree)));
    auto bytes = cbor::encode(decoded.value());
    return bytes.size() > kMaxProjectSidecarBytes ? settings : bytes;
}

bool hasPackagedTree(std::span<const std::byte> settings)
{
    const auto decoded = cbor::decode(settings);
    return decoded && decoded->find(kPackagedTree) != nullptr;
}

namespace
{
ProjectExtras restoreExtras(const Node& stock, std::span<const std::byte> sidecar, model::Project& project,
                            MigrationReport& report, bool sameProject)
{
    ProjectExtras result;
    noteTristanSettings(stock, project, report); // also of a project whose DriftOS settings are used below
    const auto apply = [&](std::span<const std::byte> bytes, const char* where) {
        const auto applied = restoreSettings(bytes, stock, project, &report, where);
        report.add(Severity::Info, where, "extra settings", applied ? "restored" : "ignored",
                   applied ? "verified against the stock project" : applied.error().message, Evidence::Observed);
        if (applied)
        {
            result.layout = applied.value();
            result.restored = true;
        }
        return applied.ok();
    };
    // Merged with what was changed since, the settings apply again. Without the packaged project, or when it is still
    // the same, they apply as they are or not at all.
    const auto merge = [&](std::span<const std::byte> settings, const Node& read, bool byStock, const char* where) {
        const auto package = packagedTree(settings);
        if (! package || (! byStock && unchanged(*package, stock)))
            return false;
        const auto merged = mergedSettings(settings, {*package, stock, read, byStock});
        if (! merged)
        {
            report.add(Severity::Info, where, "extra settings", "not merged", merged.error().message, Evidence::Observed);
            return false;
        }
        if (! apply(merged.value(), where))
            return false;
        report.add(Severity::Info, where, "changes made in another app", "merged", "compared with the project as it was packaged",
                   Evidence::Observed);
        return true;
    };
    const auto left = [&](const char* where) { // nothing of them could be used
        report.add(Severity::Lost, where, "DriftOS settings", "—", "they belong to an earlier state of the project",
                   Evidence::Observed);
        report.notice("DriftOS settings could not be matched with the changes made in the other app. They were left out.");
    };
    const auto keepSteps = [&](std::span<const std::byte> bytes, const char* where) {
        result.noteSteps = restoreUneditedSteps(bytes, project);
        if (result.noteSteps > 0)
            report.add(Severity::Info, where, "notes' own velocity, length and start",
                       "restored in " + std::to_string(result.noteSteps) + " steps", "their notes are unchanged",
                       Evidence::Observed);
        return result.noteSteps > 0;
    };
    // A repacked project still has the other app's original settings. Replaying them before the verified
    // DriftOS copy would turn cleared settings back on. Older projects without that copy layer both as before.
    const auto* extra = stock.prop(kInlineExtras);
    const auto kind = sidecarKind(sidecar);
    result.keepSidecar = ! sidecar.empty() && kind == SidecarKind::Foreign;
    const bool nativeFirst = kind == SidecarKind::Repacked || (kind == SidecarKind::Native && extra != nullptr);
    constexpr auto kInline = "DriftOS inline settings";
    const bool usable = extra != nullptr && extra->t == Var::T::Binary && ! hasContainerMagic(extra->bin);
    if (usable && merge(extra->bin, stock, false, kInline))
        return result;
    if (nativeFirst && apply(sidecar, "Project sidecar"))
        return result;
    if (extra != nullptr)
    {
        if (usable)
        {
            if (apply(extra->bin, kInline))
                return result;
            left(kInline);
        }
        else
            report.add(Severity::Info, kInline, "extra settings", "ignored", "invalid inline settings", Evidence::Observed);
    }
    else if (kind == SidecarKind::Foreign && ! sidecar.empty())
        // EMBER16 saved a DriftOS project, then stock firmware removed what it does not know. EMBER16's sidecar still has both.
        if (const auto read = withTristanExtras(sidecar, stock, project); read)
            if (const auto* kept = read->prop(kInlineExtras); kept != nullptr && kept->t == Var::T::Binary && isDriftSidecar(kept->bin))
            {
                constexpr auto kKept = "DriftOS settings in the EMBER16 sidecar";
                if (merge(kept->bin, read.value(), true, kKept))
                    return result;
                left(kKept);
            }
    result.restored = restoreTristanInline(stock, project, &report) > 0;
    if (! sidecar.empty() && ! nativeFirst && apply(sidecar, "Project sidecar"))
        return result;
    if (! (sameProject && keepSteps(sidecar, "Project sidecar")) && extra != nullptr && extra->t == Var::T::Binary)
        keepSteps(extra->bin, "DriftOS inline settings");
    return result;
}
} // namespace

ProjectExtras restoreProjectExtras(const Node& stock, std::span<const std::byte> sidecar, model::Project& project,
                                   MigrationReport& report, bool sameProject)
{
    // EMBER16's sidecar belongs to the project as it was read, so it is compared before any setting is restored.
    std::optional<Node> kept;
    if (! sidecar.empty() && sidecarKind(sidecar) == SidecarKind::Foreign)
        if (auto read = withTristanExtras(sidecar, stock, project); read)
            kept = std::move(read.value());
    auto result = restoreExtras(stock, sidecar, project, report, sameProject);
    restoreTristanPlugins(kept ? *kept : stock, project, &report);
    return result;
}

Result<Bytes> makeProjectSidecar(const model::Project& project, const Node& stock, int sourceScene,
                                 StockProjectLayout layout, bool repacked)
{
    auto extras = std::make_unique<model::Project>();
    extras->ribbon.aftertouch = project.ribbon.aftertouch;
    extras->ribbon.aftertouchRelease = project.ribbon.aftertouchRelease;
    const bool oneScene = sourceScene >= 0 && sourceScene < base::kScenes;
    const bool stockTiming = oneScene ? project.stockEnvelopeTiming(sourceScene) : project.origin.usesStockTiming();
    if (oneScene)
    {
        copySceneExtras(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front(), Parts {});
        // A standalone scene cannot inherit destinations from the project it left.
        for (std::size_t i = 0; i < base::kTracks; ++i)
        {
            auto& midi = extras->scenes.front().tracks[i].midi;
            if (midi.pluginThru == -1 && project.midi.output.pluginThru[i] != 0)
                midi.pluginThru = project.midi.output.pluginThru[i];
            if (midi.captureTo == -1 && project.midi.output.pluginCapture[i] != 0)
                midi.captureTo = project.midi.output.pluginCapture[i];
        }
        copyPatternLoops(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front());
        copyFollow(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front());
    }
    else
    {
        extras->ribbon.user = project.ribbon.user;
        extras->ribbon.arp = project.ribbon.arp;
        extras->ribbon.arpRoot = project.ribbon.arpRoot;
        extras->ribbon.arpLinkPads = project.ribbon.arpLinkPads;
        extras->settings.masterVolumePerScene = project.settings.masterVolumePerScene;
        extras->settings.masterKey = project.settings.masterKey;
        extras->settings.sendIntoMaster = project.settings.sendIntoMaster;
        // SWING past the unit's 100 % (a third of a step): the file holds 100 %, the sidecar this app's value.
        if (project.settings.swing > model::musictime::kStockMaxSwing)
            extras->settings.swing = project.settings.swing;
        extras->settings.mode2000 = project.settings.mode2000;
        extras->settings.stockPlayback = project.settings.stockPlayback;
        extras->settings.retriggerSwing = project.settings.retriggerSwing;
        copyMidiExtras(project.midi.output, extras->midi.output);
        extras->midi.output.programPerPattern = project.midi.output.programPerPattern;
        for (std::size_t i = 0; i < project.scenes.size(); ++i)
        {
            copySceneExtras(project.scenes[i], extras->scenes[i], Parts {});
            copyPatternLoops(project.scenes[i], extras->scenes[i]);
            copyFollow(project.scenes[i], extras->scenes[i]);
            extras->scenes[i].stockEnvelopeTiming = project.scenes[i].stockEnvelopeTiming;
        }
    }

    auto data = store::toCbor(*extras);
    auto reading = layout; // the hash keeps the reading that earlier releases verify
    reading.delayOption = true;
    if (layout.retrig == StockRetrigLayout::Stock)
        reading.retrig = StockRetrigLayout::Steps;
    auto read = importTree(stock, {.layout = reading});
    if (! read)
        return read.error();
    std::unique_ptr<model::Project> alone;
    if (oneScene)
    {
        alone = std::make_unique<model::Project>();
        alone->scenes.front() = project.scenes[static_cast<std::size_t>(sourceScene)];
    }
    const auto& ours = alone ? *alone : project;
    auto beside = std::make_unique<model::Project>(), said = std::make_unique<model::Project>();
    copyBesideStock(ours, *beside);
    copyBesideStock(*read->project, *said);
    const bool differs = ! oneScene && *beside != *said;
    std::unique_ptr<model::Project> speeds;
    if (layout.retrig == StockRetrigLayout::Stock)
    {
        const auto played = importTree(stock, {.layout = layout});
        if (! played)
            return played.error();
        speeds = ownRetrigSpeeds(ours, *played->project);
    }
    if (! repacked && ! differs && layout.lfo == StockLfoLayout::Stock && layout.sequencer == StockSequencerLayout::Stock &&
        layout.mixer == StockMixerLockLayout::Stock && layout.offsets == StockOffsetLayout::Stock &&
        layout.transport == StockTransportLayout::Stock && layout.retrig == StockRetrigLayout::Stock && ! speeds &&
        stockTiming && data.asMap().empty() &&
        ! replacedByStock(ours, *read->project))
        return Bytes {};
    const auto hashed = stockValue(stock, *read.value().project);
    if (! hashed)
        return hashed.error();
    // This app's values of the settings a stock save replaces. Earlier releases ignore them and the second hash.
    auto own = std::make_unique<model::Project>();
    forEachStockRewrite(ours, *own, [](const auto& value, auto& kept, const auto&) { kept = value; });
    for (std::size_t s = 0; s < ours.scenes.size(); ++s)
        for (std::size_t p = 0; p < ours.scenes[s].patterns.size(); ++p)
            if (const auto& pattern = ours.scenes[s].patterns[p]; stockDropsSteps(pattern))
                copyStockSteps(pattern, own->scenes[s].patterns[p]);
    cbor::Value value(cbor::Map {});
    value.set("format", kFormat);
    value.set("stock", fingerprintOf(hashed.value()));
    value.set("stockSaved", stockSavedFingerprint(*read.value().project));
    value.set("own", store::toCbor(*own));
    if (differs)
        value.set(kBesideStock, store::toCbor(*beside));
    if (speeds)
        value.set(kRetrigSpeeds, store::toCbor(*speeds));
    if (project.origin.format.empty() || ! project.origin.contentId.empty())
        value.set("from", project.origin.contentId);
    value.set("extras", std::move(data));
    if (repacked)
        value.set("repacked", cbor::Value(true)); // stock may later strip the inline copy
    value.set("midiRouting", cbor::Value(true));
    if (! oneScene)
        value.set("midiPads", cbor::Value(true));
    value.set("midiMixer", cbor::Value(true));
    value.set("envelopeAndPressure", cbor::Value(true));
    value.set("stockEnvelopeTiming", cbor::Value(stockTiming));
    value.set("polymeter", cbor::Value(true));
    value.set("follow", cbor::Value(true));
    value.set("stripBanks", cbor::Value(! oneScene));
    value.set("midiFx", cbor::Value(true));
    value.set("grainWave", cbor::Value(true));
    value.set("plateReverb", cbor::Value(true));
    value.set("loopVelocity", cbor::Value(true));
    value.set("laterSteps", cbor::Value(true));
    value.set("allRetrigRates", cbor::Value(layout.retrig != StockRetrigLayout::SixSteps));
    value.set("compressorOptions", cbor::Value(! layout.legacyCompressorOptions));
    if (layout.lfo == StockLfoLayout::Stock)
        value.set("stockLfoLayout", cbor::Value(true));
    if (layout.sequencer == StockSequencerLayout::Stock)
        value.set("stockSequencerLayout", cbor::Value(true));
    if (layout.mixer == StockMixerLockLayout::Stock)
        value.set("stockMixerLockLayout", cbor::Value(true));
    if (layout.offsets == StockOffsetLayout::Stock)
        value.set("stockOffsetUnits", cbor::Value(true));
    if (layout.transport == StockTransportLayout::Stock)
        value.set("stockTransportUnits", cbor::Value(true));
    if (layout.retrig == StockRetrigLayout::Stock)
        value.set("stockRetrigUnits", cbor::Value(true));
    auto steps = noteSteps(*extras, *read.value().project);
    const bool marks = ! steps.empty();
    if (marks)
        value.set("noteSteps", std::move(steps));
    auto bytes = cbor::encode(value);
    if (marks && bytes.size() > kMaxProjectSidecarBytes) // a very full project goes without them
    {
        value.map().pop_back();
        bytes = cbor::encode(value);
    }
    if (bytes.size() > kMaxProjectSidecarBytes)
        return Result<Bytes>::failure("The stock project sidecar exceeds its size limit");
    return bytes;
}

namespace
{
// Earlier releases wrote the falling saw under a name stock firmware does not know. It reads such an LFO as a sine, the
// way it reads the rising saw.
void asStockReads(Node& node)
{
    if (node.type == "LfoData")
        for (auto& [name, value] : node.props)
            if (name == "type" && value.t == Var::T::String && value.s == "SawDown")
                value.s = "SawUp";
    for (auto& child : node.children)
        asStockReads(child);
}
} // namespace

Result<Bytes> packageSidecar(std::span<const std::byte> bytes, const Node& package)
{
    const auto decoded = cbor::decode(bytes);
    if (! decoded)
        return decoded.error();
    if (decoded->find("stockSaved") != nullptr)
        return Bytes(bytes.begin(), bytes.end());
    auto read = importTree(package);
    if (! read)
        return read.error();
    const auto layout = restoreProjectSidecar(bytes, package, *read->project);
    if (! layout)
        return layout.error();
    auto stock = package;
    asStockReads(stock);
    return makeProjectSidecar(*read->project, stock, -1, layout.value(), sidecarKind(bytes) == SidecarKind::Repacked);
}

Result<Bytes> editedSidecar(std::span<const std::byte> bytes, const Node& package, const Node& saved, const InCommon& least,
                            InCommon* found)
{
    auto given = package;
    asStockReads(given);
    auto full = importTree(package), before = importTree(given), now = importTree(saved);
    for (const auto* read : {&full, &before, &now})
        if (! *read)
            return read->error();
    if (auto restored = restoreProjectSidecar(bytes, package, *full->project); ! restored)
        return restored.error();
    const auto packed = std::make_unique<const model::Project>(*before->project);
    asStockSaves(*before->project);
    asStockSaves(*now->project);
    keepUsedSteps(*packed, *before->project, *now->project);
    const auto common = inCommon(*before->project, *now->project);
    if (found != nullptr)
        *found = common;
    if (! common.atLeast(least))
        return Result<Bytes>::failure("The project has too little in common with its package");
    takeStockEdits(*full->project, *before->project, *now->project);
    copyBesideStock(*now->project, *full->project);
    return makeProjectSidecar(*full->project, saved);
}

Result<std::string> stockSaveId(const Node& stock)
{
    const auto read = importTree(stock, {.layout = {.retrig = StockRetrigLayout::Steps, .delayOption = true}});
    if (! read)
        return read.error();
    return stockSavedFingerprint(*read->project);
}

std::string stockSaveId(std::span<const std::byte> sidecar)
{
    const auto decoded = cbor::decode(sidecar);
    const auto* id = decoded ? decoded->find("stockSaved") : nullptr;
    return id != nullptr && id->isText() ? id->asText() : std::string {};
}

std::optional<std::string> sidecarSource(std::span<const std::byte> sidecar)
{
    const auto decoded = cbor::decode(sidecar);
    const auto* from = decoded ? decoded->find("from") : nullptr;
    return from != nullptr && from->isText() ? std::optional(from->asText()) : std::nullopt;
}

Result<StockProjectLayout> restoreProjectSidecar(std::span<const std::byte> bytes, const Node& stock,
                                                 model::Project& project, MigrationReport* notes)
{
    return restoreSettings(bytes, stock, project, notes, "Project sidecar");
}

namespace
{
Result<StockProjectLayout> restoreSettings(std::span<const std::byte> bytes, const Node& stock,
                                           model::Project& project, MigrationReport* notes, const char* source)
{
    using Outcome = Result<StockProjectLayout>;
    if (bytes.empty() || bytes.size() > kMaxProjectSidecarBytes)
        return Outcome::failure("The stock project sidecar has an invalid size");
    if (hasContainerMagic(bytes))
    {
        const auto restored = restoreTristanSidecar(bytes, stock, project, notes);
        if (! restored)
            return restored.error();
        if (restored.value() == 0)
            return Outcome::failure("The EMBER16 sidecar contains no supported extensions for the matching tracks");
        return StockProjectLayout {};
    }
    auto decoded = cbor::decode(bytes);
    if (! decoded)
        return decoded.error();
    const auto* format = decoded.value().find("format");
    const auto* expected = decoded.value().find("stock");
    const auto* data = decoded.value().find("extras");
    const auto* timing = decoded.value().find("stockEnvelopeTiming");
    if (format == nullptr || format->asText() != kFormat || expected == nullptr || ! expected->isText() ||
        data == nullptr || ! data->isMap() || (timing != nullptr && ! timing->isBool()))
        return Outcome::failure("The stock project sidecar has an unknown format");
    const auto flag = [&decoded](std::string_view key) {
        const auto* v = decoded.value().find(key);
        return v != nullptr && v->asBool();
    };
    StockProjectLayout layout {
        flag("stockLfoLayout") ? StockLfoLayout::Stock : StockLfoLayout::Legacy,
        flag("stockSequencerLayout") ? StockSequencerLayout::Stock : StockSequencerLayout::Legacy,
        flag("stockMixerLockLayout") ? StockMixerLockLayout::Stock : StockMixerLockLayout::Legacy,
        flag("stockOffsetUnits") ? StockOffsetLayout::Stock : StockOffsetLayout::Halved,
        flag("stockTransportUnits") ? StockTransportLayout::Stock : StockTransportLayout::Legacy,
    };
    // Some writers already followed LOOP before they marked that convention. Try the current reading first.
    // The older default is only for checking an unmarked file's hash, never for playback.
    auto verification = layout;
    verification.retrig = flag("allRetrigRates") ? StockRetrigLayout::Steps : StockRetrigLayout::SixSteps;
    verification.legacyCompressorOptions = ! flag("compressorOptions");
    verification.delayOption = true;
    auto read = importTree(stock, {.layout = verification});
    if (! read)
        return read.error();
    auto matches = matchesStock(stock, *read.value().project, expected->asText());
    if (! matches)
        return matches.error();
    const auto* saved = decoded->find("stockSaved");
    if (! matches.value() && saved != nullptr) // stock firmware may have saved it since
        matches = saved->isText() && stockSavedFingerprint(*read->project) == saved->asText();
    if (! matches.value())
    {
        if (! decoded->find("loopVelocity"))
        {
            read = importTree(stock, {.layout = verification, .legacyLoopVelocity = true});
            if (! read)
                return read.error();
            matches = matchesStock(stock, *read->project, expected->asText());
            // The old swing conversion maps every rate above 50 to zero. The first new marker after
            // the swing correction was midiMixer. Later writers must never match through that conversion.
            if (matches && ! matches.value() && ! decoded->find("midiMixer") &&
                ! decoded->find("plateReverb") && ! decoded->find("stockOffsetUnits"))
                matches = matchesStock(stock, *read->project, expected->asText(), true);
        }
        else if (saved == nullptr) // builds between 0.0.7 and the second hash read a delay's option as 0
        {
            verification.delayOption = false;
            read = importTree(stock, {.layout = verification});
            if (! read)
                return read.error();
            matches = matchesStock(stock, *read->project, expected->asText());
        }
        if (! matches || ! matches.value())
            return Outcome::failure("The sidecar belongs to a different stock project state");
    }

    auto extras = std::make_unique<model::Project>();
    store::DecodeReport report;
    store::fromCbor(*data, *extras, report);
    std::unique_ptr<model::Project> own;
    if (const auto* kept = decoded->find("own"); kept != nullptr)
    {
        own = std::make_unique<model::Project>();
        store::fromCbor(*kept, *own, report);
    }
    std::unique_ptr<model::Project> beside;
    if (const auto* kept = decoded->find(kBesideStock); kept != nullptr)
    {
        beside = std::make_unique<model::Project>();
        store::fromCbor(*kept, *beside, report);
    }
    std::unique_ptr<model::Project> speeds;
    if (const auto* kept = decoded->find(kRetrigSpeeds); kept != nullptr)
    {
        speeds = std::make_unique<model::Project>();
        store::fromCbor(*kept, *speeds, report);
    }
    // An earlier release's project was made with the file's RETRIGGER SPEEDs read as steps: it keeps what it played.
    if (! flag("stockRetrigUnits"))
    {
        auto steps = importTree(stock, {.layout = {.sequencer = layout.sequencer, .retrig = StockRetrigLayout::Steps}});
        if (! steps)
            return steps.error();
        speeds = std::move(steps->project);
    }
    // A newer enum value can fall back without rejecting the other, verified settings.
    if (report.damaged > 0 || ! validPatterns(*extras) || (own && ! validPatterns(*own)) || (speeds && ! validPatterns(*speeds)))
        return Outcome::failure("The stock project sidecar has invalid settings");
    if (own) // before the extras: they hold the pattern lengths over 64
    {
        forEachStockRewrite(std::as_const(*own), project, [](const auto& ours, auto& value, const auto& replaced) {
            if (replaced(ours) != ours && value == replaced(ours))
                value = ours;
        });
        for (std::size_t s = 0; s < project.scenes.size(); ++s) // an older package's falling saw, see asStockReads
            for (std::size_t t = 0; t < project.scenes[s].tracks.size(); ++t)
                if (auto& shape = project.scenes[s].tracks[t].lfo.shape;
                    shape == model::LfoShape::Sine && own->scenes[s].tracks[t].lfo.shape == model::LfoShape::SawDown)
                    shape = model::LfoShape::SawDown;
        for (std::size_t s = 0; s < project.scenes.size(); ++s)
            for (std::size_t p = 0; p < project.scenes[s].patterns.size(); ++p)
                if (auto& pattern = project.scenes[s].patterns[p];
                    stockStepsEmpty(pattern) && ! stockStepsEmpty(own->scenes[s].patterns[p]))
                    copyStockSteps(own->scenes[s].patterns[p], pattern);
    }
    if (beside)
        copyBesideStock(*beside, project);
    // A sidecar written before 13 is checked against that importer's halved OFF SET, but the project keeps 1/48 step,
    // as a new import reads it (an earlier release's 1/24-step export values doubled); a rebased sidecar says Stock.
    if (layout.lfo == StockLfoLayout::Legacy || layout.sequencer == StockSequencerLayout::Legacy)
    {
        std::unique_ptr<model::Project> reread; // the same reading with OFF SET in 1/48 step
        if (layout.offsets == StockOffsetLayout::Halved)
        {
            auto r = importTree(stock, {.layout = {layout.lfo, layout.sequencer, layout.mixer,
                                                   StockOffsetLayout::Stock, layout.transport}});
            if (! r)
                return r.error();
            reread = std::move(r.value().project);
        }
        restoreLegacyLocks(reread ? *reread : *read.value().project, project, layout);
    }
    if (speeds)
        copyRetrigSpeeds(*speeds, project);
    layout.offsets = StockOffsetLayout::Stock;
    // An earlier release's sidecar is checked against its reading of slots 13 and 15, but the project keeps the unit's
    // (VOLUME, SEND AMOUNT), as an older import does when it opens (store::openBundle): the end modes the sidecar keeps
    // for those locks move with them (its tracks' types are the stock file's), and a rebased sidecar says Stock.
    if (layout.mixer == StockMixerLockLayout::Legacy)
        for (std::size_t i = 0; i < extras->scenes.size(); ++i)
            store::swapStockMixerLocks(extras->scenes[i], read.value().project->scenes[i]);
    layout.mixer = StockMixerLockLayout::Stock;
    // A sidecar written before 14 is checked against that importer's SWING and QUANTIZE (StockTransportLayout::Legacy),
    // but the project keeps the unit's reading of the file: without the mark, a sidecar cannot say whether its file
    // holds the unit's values (an imported project's, written back unchanged) or this app's (a project made here), and
    // the unit plays them as its own. A rebased sidecar says Stock.
    layout.transport = StockTransportLayout::Stock;
    project.settings.masterVolumePerScene = extras->settings.masterVolumePerScene;
    project.settings.masterKey = extras->settings.masterKey;
    if (extras->settings.swing > model::musictime::kStockMaxSwing) // the file's 100 % stood for more here
        project.settings.swing = std::min(extras->settings.swing, model::musictime::kMaxSwing);
    if (extras->settings.sendIntoMaster)
        project.settings.sendIntoMaster = true;
    project.settings.mode2000 = extras->settings.mode2000; // missing sound settings default to OFF
    project.settings.stockPlayback = extras->settings.stockPlayback;
    project.settings.retriggerSwing = extras->settings.retriggerSwing;
    project.midi.output.programPerPattern = extras->midi.output.programPerPattern;
    // Sidecars written before the port do not override newly readable Tristan fields.
    if (flag("stripBanks"))
    {
        project.ribbon.user = extras->ribbon.user;
        project.ribbon.arp = extras->ribbon.arp;
        project.ribbon.arpRoot = extras->ribbon.arpRoot;
        project.ribbon.arpLinkPads = extras->ribbon.arpLinkPads;
    }
    if (flag("midiPads"))
        copyMidiExtras(extras->midi.output, project.midi.output);
    const Parts parts {flag("envelopeAndPressure"), flag("midiMixer"), flag("midiFx"), flag("midiRouting"),
                       flag("grainWave")};
    if (parts.envelopeAndPressure)
    {
        project.ribbon.aftertouch = extras->ribbon.aftertouch;
        project.ribbon.aftertouchRelease = extras->ribbon.aftertouchRelease;
    }
    // Older hdslaveOS sidecars were written when every project used native timing.
    project.origin.nativeEnvelopeTiming = timing == nullptr || ! timing->asBool();
    const auto* poly = decoded.value().find("polymeter"); // older sidecars leave the Tristan fields read
    const bool polymeter = poly != nullptr && poly->asBool();
    const auto* follow = decoded.value().find("follow");
    const bool follows = follow != nullptr && follow->asBool();
    for (std::size_t i = 0; i < project.scenes.size(); ++i)
    {
        copySceneExtras(extras->scenes[i], project.scenes[i], parts, true);
        if (polymeter)
            copyPatternLoops(extras->scenes[i], project.scenes[i]);
        if (follows)
            copyFollow(extras->scenes[i], project.scenes[i]);
        project.scenes[i].stockEnvelopeTiming = extras->scenes[i].stockEnvelopeTiming;
    }
    if (! flag("laterSteps")) // written before EMBER16's patterns of more than 64 steps were read
        restoreTristanSequence(stock, project);
    if (! flag("plateReverb"))
    {
        // Written before a track insert's "Reverb" was read as the SP-16 APP plate: such an insert in the stock file
        // is this app's own REVERB, as it was exported.
        auto plain = importTree(stock);
        if (! plain)
            return plain.error();
        for (std::size_t s = 0; s < project.scenes.size(); ++s)
            for (std::size_t t = 0; t < project.scenes[s].tracks.size(); ++t)
                for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                {
                    auto& slot = project.scenes[s].tracks[t].insertFx[i];
                    if (slot.type == EffectType::PlateReverb &&
                        plain.value().project->scenes[s].tracks[t].insertFx[i].type == EffectType::PlateReverb)
                        slot.type = EffectType::Reverb;
                }
    }
    if (notes != nullptr)
        for (const auto& w : report.warnings)
        {
            const auto colon = w.find(": ");
            const auto what = colon == std::string::npos ? w : w.substr(colon + 2);
            notes->add(Severity::Lost, std::string(source) + " › " + w.substr(0, colon), what,
                       what.starts_with("unknown value") ? "the default" : "—",
                       "a value this version does not know (a newer version's)", Evidence::Observed);
        }
    return layout;
}
} // namespace
} // namespace services::interop::sp16
