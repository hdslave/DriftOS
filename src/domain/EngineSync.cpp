#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"

#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "model/GenerateKit.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/ChainPlan.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <memory>

namespace domain
{
namespace
{
using edit::Structure;
using engine::bridge::InstallKind;

void destroyMotionSet(const void* p) noexcept
{
    engine::mod::destroyMotion(static_cast<const engine::mod::MotionSet*>(p));
}

} // namespace

// Source notes stay editable in the document. The sampler plays one region per
// pattern while frozen, and receives the original notes again on thaw.
static const engine::seq::PatternData* playbackPattern(const model::Scene& scene, int pattern, int maxSteps,
                                                        int printTrack = -1)
{
    const auto index = static_cast<std::size_t>(pattern);
    const auto& original = scene.patterns[index];
    const bool frozenTracks = std::any_of(scene.tracks.begin(), scene.tracks.end(), [](const auto& t) { return t.isFrozen(); });
    if (! frozenTracks && printTrack < 0)
        return engine::seq::buildPattern(original, maxSteps);
    auto playback = original;
    if (printTrack >= 0)
    {
        // Keep the pattern data and the scene's masks in agreement. Freeze never follows another pattern.
        const auto t = static_cast<std::size_t>(printTrack);
        playback.follow = {};
        playback.trackFollow = {};
        playback.trackMutes[t] = false;
        playback.trackSolos[t] = std::any_of(original.trackSolos.begin(), original.trackSolos.end(), [](bool v) { return v; });
        if (! frozenTracks)
            return engine::seq::buildPattern(playback, maxSteps);
    }
    std::uint16_t frozen = 0;
    engine::seq::PrintRegions prints{};
    for (std::size_t t = 0; t < scene.tracks.size(); ++t)
    {
        const auto& tr = scene.tracks[t];
        if (! tr.isFrozen())
            continue;
        const auto& clip = *tr.plugin.frozen;
        prints[t] = {clip.start[index], clip.length[index], static_cast<float>(clip.tempo)};
        frozen |= static_cast<std::uint16_t>(1u << t);
    }
    // Keep every real trigger, including unlocked hits that end a Revert lock. The
    // recording has already baked the synth controls. Timing and channel FX remain live.
    // Keep note locks for an Unfreeze while the sequencer still holds the trigger.
    std::erase_if(playback.locks,
                  [&](const auto& lock)
                  {
                      if (lock.track >= base::kTracks || ! (frozen & (1u << lock.track)))
                          return false;
                      using Slot = model::LockSlot;
                      const auto s = lock.slot;
                      return s != Slot::Volume && s != Slot::Pan && s != Slot::SendAmount && s != Slot::Mute &&
                             s != Slot::LfoSpeed && s != Slot::LfoDepth && s != Slot::LfoPhase &&
                             model::fxLockUnit(s) < 0 && s != Slot::Offset && s != Slot::RetriggerCount &&
                             s != Slot::RetriggerSpeed && s != Slot::MidiLength && s != Slot::Probability &&
                             s != Slot::Pitch && ! model::noteSlot(s);
                  });
    return engine::seq::buildPattern(playback, maxSteps, frozen, prints);
}

// DRUM MACHINE's own parameters reach the engine as a kit (sendDrumKit), and the kit's notes follow these others.
static bool isDrumKit(params::ParamId id) noexcept
{
    using Id = params::ParamId;
    return id == Id::SeqGenDrums || id == Id::SeqGenDrumsOff ||
           (id >= Id::SeqGenDrumNote1 && id <= Id::SeqGenDrumNote8);
}
static bool movesDrumKit(params::ParamId id) noexcept
{
    using Id = params::ParamId;
    return id == Id::SeqGenStyle || id == Id::TrackType || id == Id::MidiScaleType || id == Id::SeqTranspose ||
           (id >= Id::DrumNote1 && id <= Id::DrumNote16);
}

EngineSync::EngineSync(engine::bridge::EngineBridge& bridge, const engine::fxbank::FxSlotBank& fx) noexcept
    : bridge_(bridge), fx_(fx)
{
}

void EngineSync::sendParam(const model::Project& project, const edit::ParamChange& c)
{
    const auto& spec = params::spec(c.id);
    if (spec.has(params::kLockOnly))
        return; // a value that exists only as a step lock: the pattern carries it
    const auto v = params::get(project, c.id, c.scope);
    if (! v)
        return; // a scope that does not fit the parameter
    if (isDrumKit(c.id))
    {
        sendDrumKit(project, c.scope.scene.value(), c.scope.track.value(), c.id == params::ParamId::SeqGenDrums);
        return;
    }
    auto value = static_cast<float>(*v);
    if (c.scope.isTrack())
    {
        const auto& track = project.scenes[static_cast<std::size_t>(c.scope.scene.value())]
                                .tracks[static_cast<std::size_t>(c.scope.track.value())];
        if (engine::scene::frozenImageSets(c.id) && track.isFrozen())
            return; // the scene image supplies the printed track's value
        if (c.id == params::ParamId::SeqGenKit)
            value = static_cast<float>(model::kit::resolve(project, track));
    }
    if (bridge_.setParam(c.id, c.scope, value))
        ++stats_.params;
    else
        ++stats_.failed;
    if (c.scope.isTrack() && movesDrumKit(c.id))
        sendDrumKit(project, c.scope.scene.value(), c.scope.track.value());
    if (c.scope.isTrack() && (c.id == params::ParamId::TrackType || c.id == params::ParamId::PlaybackStretch))
        sendSounds(project, c.scope.scene.value(), c.scope.track.value());
}

void EngineSync::sendSounds(const model::Project& project, int scene, int track)
{
    const auto& t = project.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto sounds = static_cast<float>(engine::scene::soundsOf(t));
    if (bridge_.control(engine::bridge::ControlId::KitSounds, sounds, false, scene, track))
        ++stats_.controls;
    else
        ++stats_.failed;
}

void EngineSync::sendDrumKit(const model::Project& project, int scene, int track, bool switched)
{
    const auto& t = project.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    if (! t.seq.gen.drums && ! switched)
        return;
    const auto kit = engine::scene::drumKitOf(t);
    if (kit.on)
        bridge_.makeDrumMachines(static_cast<std::uint16_t>(1u << track));
    if (bridge_.post(engine::bridge::DrumKitMsg{scene, track, kit}))
        ++stats_.controls;
    else
        ++stats_.failed;
}

void EngineSync::makeDrumMachines(const engine::scene::SceneImage& image, int a, int b)
{
    unsigned tracks = 0;
    for (std::size_t t = 0; t < image.tracks.size(); ++t)
        if (image.tracks[t].drumKit.on)
            tracks |= 1u << t;
    // What a kit's track sounds with moves to the other track, which then needs a player to give back. A kit that was
    // just switched off can still sound.
    if (const auto both = 1u << a | 1u << b; a != b && ((tracks | bridge_.drumMachines()) & both) != 0)
        tracks |= both;
    bridge_.makeDrumMachines(static_cast<std::uint16_t>(tracks));
}

void EngineSync::sendMasks(const model::Project& project, int scene, int pattern)
{
    const auto& pat = project.scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)];
    std::uint16_t mute = 0, solo = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        mute = static_cast<std::uint16_t>(mute | (pat.trackMutes[static_cast<std::size_t>(t)] ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (pat.trackSolos[static_cast<std::size_t>(t)] ? 1u << t : 0u));
    }
    using engine::bridge::ControlId;
    for (const bool isSolo : {false, true})
    {
        if (bridge_.control(ControlId::PatternMasks, static_cast<float>(isSolo ? solo : mute), isSolo, scene, pattern))
            ++stats_.params;
        else
            ++stats_.failed;
    }
}

void EngineSync::sendAllParams(const model::Project& project, int printScene, double bpm)
{
    for (const auto& spec : params::catalogue())
    {
        if (spec.has(params::kLockOnly) || spec.id == params::ParamId::SceneMasterVolume)
            continue; // the pattern or scene image carries it
        switch (spec.scope)
        {
        case params::ParamScope::Project:
            if (printScene >= 0 && (spec.id == params::ParamId::ProjectTempo || spec.id == params::ParamId::ProjectPlayArrangement))
            {
                const float value = spec.id == params::ParamId::ProjectTempo ? static_cast<float>(bpm) : 0.0f;
                if (bridge_.setParam(spec.id, base::Scope::project(), value))
                    ++stats_.params;
                else
                    ++stats_.failed;
            }
            else
                sendParam(project, {spec.id, base::Scope::project()});
            break;
        case params::ParamScope::Scene:
            for (int s = 0; s < base::kScenes; ++s)
                if (printScene < 0 || printScene == s)
                    sendParam(project, {spec.id, base::Scope::ofScene(base::SceneIndex {s})});
            break;
        case params::ParamScope::Track:
            break; // the SceneImages carry the tracks' values
        }
    }
}

void EngineSync::installScene(const model::Project& project, int scene)
{
    auto image = engine::scene::buildSceneImage(project, scene, fx_, quirkMask_, maxSteps_);
    if (! image)
        return;
    bridge_.prefetchFxScene(image->fx); // D7: the instances the scene's slots need, ahead of the image
    makeDrumMachines(*image);
    if (bridge_.install(InstallKind::Scene, scene, 0, std::move(image)))
        ++stats_.scenes;
    else
        ++stats_.failed;
}

void EngineSync::installModulation(const model::Project& project, int scene, int track)
{
    const auto& t = project.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    auto mod = std::make_unique<engine::scene::TrackModulation>(engine::scene::modulationOf(t));
    if (bridge_.install(InstallKind::Modulation, scene, track, std::move(mod)))
        ++stats_.modulations;
    else
        ++stats_.failed;
}

void EngineSync::installFxSlot(const model::Project& project, int scene, int slot)
{
    int address = 0, track = 0;
    fxSlotOfEngine(slot, address, track);
    const auto kind = engine::fxbank::FxSlotBank::kindOf(slot);
    const auto settings = engine::fxbank::settingsOf(fxSlotOf(project, address, scene, track), kind, fx_.types(kind));
    if (settings.type >= 0)
        bridge_.prefetchFx(slot, settings.type, settings.params); // a new type is still prepared off the audio thread
    if (bridge_.install(InstallKind::FxSettings, scene, slot, std::make_unique<engine::fxbank::FxSlotSettings>(settings)))
        ++stats_.fxSlots;
    else
        ++stats_.failed;
}

void EngineSync::installPattern(const model::Project& project, int scene, int pattern, int printTrack, bool updateSettings)
{
    const auto* data = playbackPattern(project.scenes[static_cast<std::size_t>(scene)], pattern, maxSteps_, printTrack);
    const auto kind = updateSettings ? InstallKind::PatternEdit : InstallKind::Pattern;
    if (bridge_.installRaw(kind, scene, pattern, data, &engine::seq::destroyPattern))
        ++stats_.patterns;
    else
        ++stats_.failed; // installRaw freed it
}

void EngineSync::installPrintScene(const model::Project& project, int scene, int pattern, int track, double bpm)
{
    // Adjust the private engine's images, leaving the take's project untouched for the next pattern.
    sendAllParams(project, scene, bpm);
    auto image = engine::scene::buildSceneImage(project, scene, fx_, quirkMask_, maxSteps_);
    image->follow = {};
    image->bpm = 0.0f; // `bpm` is the tempo: no switch takes the scene's own
    image->fx.slot.fill({}); // the dry tap precedes the inserts, so no FX instance needs preparing
    auto& strip = image->tracks[static_cast<std::size_t>(track)].strip;
    strip.mute = false;
    strip.solo = std::any_of(image->tracks.begin(), image->tracks.end(), [](const auto& t) { return t.strip.solo; });
    strip.send = 0;
    makeDrumMachines(*image);
    const auto p = static_cast<std::size_t>(pattern);
    const auto bit = static_cast<std::uint16_t>(1u << track);
    image->patternMute[p] &= ~bit;
    if (image->patternSolo[p])
        image->patternSolo[p] |= bit;
    if (bridge_.install(InstallKind::Scene, scene, 0, std::move(image)))
        ++stats_.scenes;
    else
        ++stats_.failed;

    installPattern(project, scene, pattern, track);
    installMotion(project, scene, std::uint64_t{1} << pattern);
}

void EngineSync::installMotion(const model::Project& project, int scene, std::uint64_t mask)
{
    const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
    for (int p = 0; p < base::kPatterns; ++p)
    {
        if (((mask >> p) & 1u) == 0)
            continue;
        const auto* set = engine::mod::buildMotion(sc, p, maxSteps_);
        if (bridge_.installRaw(InstallKind::Motion, scene, p, set, &destroyMotionSet))
            ++stats_.motions;
        else
            ++stats_.failed;
    }
}

void EngineSync::installArrangement(const model::Project& project, std::span<const model::RowEdit> edits)
{
    rowEdits_.insert(rowEdits_.end(), edits.begin(), edits.end());
    auto plan = std::make_unique<engine::seq::ArrangementPlan>();
    engine::seq::buildArrangementPlan(project, *plan, maxSteps_);
    plan->edits = rowEdits_;
    if (bridge_.install(InstallKind::Arrangement, 0, 0, std::move(plan)))
    {
        ++stats_.arrangements;
        rowEdits_.clear();
    }
    else
        ++stats_.failed;
}

int EngineSync::addExchangeHook(ExchangeHook hook, bool unposted)
{
    exchangeHooks_.push_back({++nextHook_, unposted, std::move(hook)});
    return nextHook_;
}

void EngineSync::removeExchangeHook(int id)
{
    std::erase_if(exchangeHooks_, [id](const Hook& h) { return h.id == id; });
}

bool EngineSync::installExchange(const model::Project& project, const edit::TrackExchange& x)
{
    if (! x.scene.valid() || ! x.a.valid() || ! x.b.valid() || x.a == x.b)
        return false;
    const int s = x.scene.value();
    const auto hooks = [&](bool posted) {
        for (const auto& h : exchangeHooks_)
            if (h.run && h.unposted != posted)
                h.run(s, x.a.value(), x.b.value());
        return posted;
    };
    auto image = engine::scene::buildSceneImage(project, s, fx_, quirkMask_, maxSteps_);
    if (! image)
        return hooks(false);
    auto bundle = std::make_unique<engine::bridge::TrackExchange>();
    bundle->scene = static_cast<std::uint8_t>(s);
    bundle->a = static_cast<std::uint8_t>(x.a.value());
    bundle->b = static_cast<std::uint8_t>(x.b.value());
    bundle->image = *image;
    const auto& sc = project.scenes[static_cast<std::size_t>(s)];
    for (int p = 0; p < base::kPatterns; ++p)
    {
        bundle->patterns[static_cast<std::size_t>(p)] = playbackPattern(sc, p, maxSteps_);
        bundle->motion[static_cast<std::size_t>(p)] = engine::mod::buildMotion(sc, p, maxSteps_);
    }
    makeDrumMachines(*image, x.a.value(), x.b.value());
    bridge_.prefetchFxScene(image->fx); // D7, as for a scene image (the current scene's inserts move with their tracks)
    const bool posted = bridge_.installTrackExchange(std::move(bundle));
    if (posted)
        ++stats_.exchanges;
    else
        ++stats_.failed; // the bridge freed it
    return hooks(posted);
}

void EngineSync::startMaxPatternSteps(int steps) noexcept
{
    maxSteps_ = std::clamp(steps, base::kMinPatternSteps, base::kStepsPerPattern);
}

bool EngineSync::setMaxPatternSteps(const model::Project& project, int steps)
{
    steps = std::clamp(steps, base::kMinPatternSteps, base::kStepsPerPattern);
    if (steps == maxSteps_)
        return false;
    maxSteps_ = steps;
    for (int s = 0; s < base::kScenes; ++s)
    {
        installScene(project, s);
        for (int p = 0; p < base::kPatterns; ++p)
            installPattern(project, s, p);
        installMotion(project, s);
    }
    installArrangement(project);
    return true;
}

void EngineSync::installProject(const model::Project& project)
{
    // A switch still queued was the last project's: it would land after the parameters, with its scene's tempo.
    engine::bridge::SwitchMsg cancel;
    cancel.op = engine::bridge::SwitchOp::Cancel;
    if (! bridge_.post(cancel))
        ++stats_.failed;
    if (! bridge_.beginProjectPrograms())
        ++stats_.failed;
    sendAllParams(project);
    for (int track = 0; track < base::kTracks; ++track)
        if (! bridge_.control(engine::bridge::ControlId::MidiOutChannel,
                             static_cast<float>(project.midi.output.channels[static_cast<std::size_t>(track)]),
                             false, track))
            ++stats_.failed;
    for (int s = 0; s < base::kScenes; ++s)
    {
        installScene(project, s);
        for (int p = 0; p < base::kPatterns; ++p)
            installPattern(project, s, p);
        installMotion(project, s);
    }
    rowEdits_.clear(); // of the document before
    installArrangement(project);
    // A document starts with no pattern chain (the pattern keys' CHAIN belonged to the one that played before).
    if (! bridge_.install(InstallKind::Chain, 0, 0, std::make_unique<engine::seq::ChainPlan>()))
        ++stats_.failed;
    if (! bridge_.finishProjectPrograms(project.settings.currentScene & (base::kScenes - 1),
                                        project.settings.currentPattern & (base::kPatterns - 1),
                                        project.midi.output.programPerPattern))
        ++stats_.failed;
    if (! sampleHook_)
        return;
    // Workers begin with the visible scene and the arrangement's first uses. Every scene is still requested,
    // so direct scene switches, reverse navigation and offline render keep their existing sample availability.
    std::bitset<base::kScenes> requested;
    const auto requestScene = [&](int scene) {
        if (scene < 0 || scene >= base::kScenes || requested.test(static_cast<std::size_t>(scene)))
            return;
        requested.set(static_cast<std::size_t>(scene));
        for (int track = 0; track < base::kTracks; ++track)
        {
            sampleHook_(project, scene, track);
            ++stats_.samples;
        }
    };
    requestScene(project.settings.currentScene);
    for (const auto& row : project.arrangement.sections)
        requestScene(row.scene);
    for (int scene = 0; scene < base::kScenes; ++scene)
        requestScene(scene);
}

void EngineSync::sendMidiProgramScope(const model::Project& project)
{
    if (! bridge_.control(engine::bridge::ControlId::MidiProgramScope, 0, project.midi.output.programPerPattern))
        ++stats_.failed;
}

void EngineSync::apply(const edit::ChangeSet& changes, const model::Project& project)
{
    for (const auto& c : changes.structural())
        if (c.kind == Structure::Project)
        {
            installProject(project); // covers everything else in the set
            return;
        }
    bool changesType = false;
    for (const auto& c : changes.params())
    {
        sendParam(project, c);
        changesType |= c.id == params::ParamId::TrackType;
    }
    if (! changesType && changes.structural().empty() && changes.exchanges().empty())
        return; // ordinary knob turns are complete after the addressed parameter messages
    // Exchanges first: each moves its two tracks in the engine and the hosts in one bundle that carries the scene's
    // image, patterns and motion sets, so the scene's own installs below are covered. One that cannot be posted falls
    // back to installing the scene and loading both tracks' samples again.
    std::uint16_t exchanged = 0;
    std::array<std::uint16_t, base::kScenes> reload {};
    for (const auto& x : changes.exchanges())
    {
        if (! x.scene.valid() || ! x.a.valid() || ! x.b.valid())
            continue;
        const auto si = static_cast<std::size_t>(x.scene.value());
        if (installExchange(project, x))
            exchanged = static_cast<std::uint16_t>(exchanged | 1u << si);
        else
            reload[si] = static_cast<std::uint16_t>(reload[si] | 1u << x.a.value() | 1u << x.b.value());
    }
    // Structural changes: each scene image / pattern once per set, however many changes name it.
    std::uint16_t scenes = 0, samplesAll = 0;
    std::array<std::uint64_t, base::kScenes> patterns {}, patternSettings {}, motions {}, masks {};
    std::array<std::uint16_t, base::kScenes> sampleTracks {}, roleTracks {};
    struct Controls
    {
        std::uint16_t modulation = 0, midi = 0, midiFx = 0, order = 0, plugin = 0;
        bool analogFilter = false, busOrder = false;
    };
    std::array<Controls, base::kScenes> controls {};
    std::array<std::bitset<engine::fxbank::kFxSlots>, base::kScenes> fxSlots {};
    static_assert(base::kPatterns <= 8 * sizeof(std::uint64_t) && base::kTracks <= 8 * sizeof(std::uint16_t) &&
                  base::kScenes <= 8 * sizeof(std::uint16_t));
    for (const auto& change : changes.params())
        if (change.id == params::ParamId::TrackType && change.scope.isTrack())
        {
            const auto s = static_cast<std::size_t>(change.scope.scene.value());
            const auto t = static_cast<std::size_t>(change.scope.track.value());
            roleTracks[s] |= static_cast<std::uint16_t>(1u << t);
            if (project.scenes[s].tracks[t].plugin.frozen)
            {
                scenes |= static_cast<std::uint16_t>(1u << s);
                patterns[s] = ~0ull;
                sampleTracks[s] |= static_cast<std::uint16_t>(1u << t);
            }
        }
    bool arrangement = false;
    for (const auto& c : changes.structural())
    {
        const int s = c.scope.scene.valid() ? c.scope.scene.value() : -1;
        const auto sceneBit = static_cast<std::uint16_t>(s >= 0 ? 1u << s : 0u);
        switch (c.kind)
        {
        case Structure::Project:
            break;
        case Structure::Scene:
            if (s >= 0)
            {
                scenes |= sceneBit;
                patterns[static_cast<std::size_t>(s)] = ~0ull;
                motions[static_cast<std::size_t>(s)] = UINT64_MAX;
                samplesAll |= sceneBit;
            }
            break;
        case Structure::Track:
            scenes |= sceneBit;
            if (s >= 0 && c.scope.track.valid())
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            break;
        case Structure::Effect:
            if (s >= 0 && base::validFxSlot(c.effectSlot) &&
                (base::insertFxUnit(static_cast<base::FxSlot>(c.effectSlot)) < 0 || c.scope.track.valid()))
            {
                const int slot = fxEngineSlot(c.effectSlot, c.scope.track.valid() ? c.scope.track.value() : 0);
                fxSlots[static_cast<std::size_t>(s)].set(static_cast<std::size_t>(slot));
            }
            else
                scenes |= sceneBit; // unaddressed bulk effect edits
            break;
        case Structure::Slices:
            if (s >= 0 && c.scope.track.valid())
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            break;
        case Structure::AnalogFilter:
            if (s >= 0)
                controls[static_cast<std::size_t>(s)].analogFilter = true;
            else
                for (std::size_t i = 0; i < controls.size(); ++i)
                    if (! project.scenes[i].afs)
                        controls[i].analogFilter = true;
            break;
        case Structure::MidiControls:
        case Structure::MidiFx:
        case Structure::InsertOrder:
        case Structure::PluginState:
        case Structure::LfoTarget:
            if (s >= 0 && c.scope.track.valid())
            {
                auto& change = controls[static_cast<std::size_t>(s)];
                const auto bit = static_cast<std::uint16_t>(1u << c.scope.track.value());
                if (c.kind == Structure::MidiControls)
                    change.midi |= bit;
                else if (c.kind == Structure::MidiFx)
                    change.midiFx |= bit;
                else if (c.kind == Structure::InsertOrder)
                    change.order |= bit;
                else if (c.kind == Structure::PluginState)
                    change.plugin |= bit;
                else
                    change.modulation |= bit;
            }
            else if (s >= 0 && c.kind == Structure::InsertOrder)
                controls[static_cast<std::size_t>(s)].busOrder = true;
            else
                scenes |= sceneBit;
            break;
        case Structure::Pattern:
            if (s >= 0 && c.pattern.valid())
                patternSettings[static_cast<std::size_t>(s)] |= 1ull << c.pattern.value();
            else
                scenes |= sceneBit;
            [[fallthrough]];
        case Structure::Cells:
        case Structure::Locks:
        case Structure::PatternMidiProgram:
            if (s >= 0 && c.pattern.valid())
                patterns[static_cast<std::size_t>(s)] |= 1ull << c.pattern.value();
            break;
        case Structure::Motion:
            if (s >= 0)
                motions[static_cast<std::size_t>(s)] |= c.pattern.valid() ? 1ull << c.pattern.value() : UINT64_MAX;
            break;
        case Structure::Arrangement:
            arrangement = true;
            break;
        case Structure::Sample:
            if (s < 0)
                samplesAll = static_cast<std::uint16_t>((1u << base::kScenes) - 1); // the pool: every track that uses a sample
            else if (c.scope.track.valid())
            {
                // A sample assignment replaces the region in one structural edit. The buffer hook alone does
                // not update the voice's stored region (pads, undo and DISCARD must follow the model too).
                for (const auto id : {params::ParamId::PlaybackStart, params::ParamId::PlaybackLoopStart,
                                      params::ParamId::PlaybackLength, params::ParamId::PlaybackLoop,
                                      params::ParamId::PlaybackSourceBpm, params::ParamId::PlaybackStretch})
                    sendParam(project, {id, c.scope});
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            }
            else
                samplesAll |= sceneBit;
            break;
        case Structure::Masks:
            if (s >= 0 && c.pattern.valid())
                masks[static_cast<std::size_t>(s)] |= 1ull << c.pattern.value();
            break;
        case Structure::SamplePoolAppend: // the individual assignments identify every affected track
        case Structure::PluginHome:
        case Structure::DeckSong:
        case Structure::PluginXy:
        case Structure::Name:
        case Structure::Ribbon:
        case Structure::MidiLearn:
            break;
        case Structure::MidiSettings:
            sendMidiProgramScope(project);
            break;
        }
    }
    for (int s = 0; s < base::kScenes; ++s) // standalone mute / solo edits
        for (auto left = masks[static_cast<std::size_t>(s)]; left; left &= left - 1)
            sendMasks(project, s, std::countr_zero(left));
    for (int s = 0; s < base::kScenes; ++s)
    {
        const bool covered = (exchanged & (1u << s)) != 0 && reload[static_cast<std::size_t>(s)] == 0;
        if (! covered)
        {
            if ((scenes & (1u << s)) || reload[static_cast<std::size_t>(s)] != 0)
                installScene(project, s);
            else
            {
                const auto si = static_cast<std::size_t>(s);
                if (fxSlots[si].any())
                    for (int slot = 0; slot < engine::fxbank::kFxSlots; ++slot)
                        if (fxSlots[si].test(static_cast<std::size_t>(slot)))
                            installFxSlot(project, s, slot);
                const auto& change = controls[si];
                const auto& scene = project.scenes[si];
                const auto sent = [this](bool ok) {
                    if (ok)
                        ++stats_.controls;
                    else
                        ++stats_.failed;
                };
                if (change.analogFilter)
                {
                    const auto cfg = engine::scene::afsConfigOf(scene.afs ? *scene.afs : project.settings.afs);
                    sent(bridge_.post(engine::bridge::AnalogFilterMsg {s, cfg.active, cfg.track, cfg.postFx}));
                }
                if (change.busOrder)
                    sent(bridge_.post(engine::bridge::BusOrderMsg {s, scene.sendOrder, scene.masterOrder}));
                const unsigned changed = change.modulation | change.midi | change.midiFx | change.order | change.plugin;
                for (unsigned left = changed; left; left &= left - 1)
                {
                    const int t = std::countr_zero(left);
                    const auto& track = scene.tracks[static_cast<std::size_t>(t)];
                    const auto bit = 1u << t;
                    // A newly selected instrument can make stored links active or unavailable.
                    if ((change.modulation & bit) || ((change.plugin & bit) && ! track.lfo.links.empty()))
                        installModulation(project, s, t);
                    if (change.midi & bit)
                        sent(bridge_.install(InstallKind::MidiControls, s, t,
                            std::make_unique<engine::scene::TrackImage>(engine::scene::trackImageOf(track))));
                    if (change.midiFx & bit)
                        sent(bridge_.install(InstallKind::MidiFx, s, t,
                            std::make_unique<engine::notes::mfx::TrackImage>(engine::scene::midiFxOf(track))));
                    if (change.order & bit)
                        sent(bridge_.post(engine::bridge::InsertOrderMsg {s, t, track.insertOrder}));
                    if (change.plugin & bit)
                        sent(bridge_.post(engine::bridge::PluginKeyMsg {s, t, engine::scene::pluginKeyOf(track)}));
                    if ((change.midi | change.plugin) & bit)
                        sendDrumKit(project, s, t); // another DRUM MAP or instrument can move AUTO's notes
                    if ((change.midi & bit) && track.type == model::TrackType::As1)
                        sendSounds(project, s, t); // the AS-1 plays one note at a time, another synth chords
                }
            }
            const auto index = static_cast<std::size_t>(s);
            for (auto left = patterns[index]; left; left &= left - 1)
            {
                const int p = std::countr_zero(left);
                if (p >= base::kPatterns)
                    break; // a whole scene sets every bit
                installPattern(project, s, p, -1, (patternSettings[index] & (1ull << p)) != 0);
            }
            if (const auto mask = motions[static_cast<std::size_t>(s)]; mask != 0)
                installMotion(project, s, mask);
        }
        // Sample swaps and pool changes can change a linked role even without a sample loader.
        if (! covered && !(scenes & (1u << s)))
        {
            const auto si = static_cast<std::size_t>(s);
            unsigned changed = (samplesAll & (1u << s)) ? 0xffffu : (sampleTracks[si] | roleTracks[si]);
            for (; changed != 0; changed &= changed - 1)
            {
                const int t = std::countr_zero(changed);
                const auto& track = project.scenes[si].tracks[static_cast<std::size_t>(t)];
                if (! bridge_.control(engine::bridge::ControlId::KitSampleRole,
                                      static_cast<float>(model::kit::detect(project, track)),
                                      track.seq.gen.kitRole == model::kit::Auto, s, t))
                    ++stats_.failed;
            }
        }
        if (! sampleHook_)
            continue;
        const auto si = static_cast<std::size_t>(s);
        unsigned samples = (samplesAll & (1u << s)) ? (1u << base::kTracks) - 1u : (sampleTracks[si] | reload[si]);
        for (; samples; samples &= samples - 1)
        {
            sampleHook_(project, s, std::countr_zero(samples));
            ++stats_.samples;
        }
    }
    if (arrangement)
        installArrangement(project, changes.rowEdits());
}
} // namespace domain
