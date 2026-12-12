#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"

#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/ChainPlan.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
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
    if (bridge_.setParam(c.id, c.scope, static_cast<float>(*v)))
        ++stats_.params;
    else
        ++stats_.failed;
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

void EngineSync::sendAllParams(const model::Project& project)
{
    for (const auto& spec : params::catalogue())
    {
        if (spec.has(params::kLockOnly))
            continue;
        switch (spec.scope)
        {
        case params::ParamScope::Project:
            sendParam(project, {spec.id, base::Scope::project()});
            break;
        case params::ParamScope::Scene:
            for (int s = 0; s < base::kScenes; ++s)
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
    if (bridge_.install(InstallKind::Scene, scene, 0, std::move(image)))
        ++stats_.scenes;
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
        bridge_.prefetchFx(slot, settings.type); // a new type is still prepared off the audio thread
    if (bridge_.install(InstallKind::FxSettings, scene, slot, std::make_unique<engine::fxbank::FxSlotSettings>(settings)))
        ++stats_.fxSlots;
    else
        ++stats_.failed;
}

void EngineSync::installPattern(const model::Project& project, int scene, int pattern)
{
    const auto& p = project.scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)];
    const auto* data = engine::seq::buildPattern(p, maxSteps_);
    if (bridge_.installRaw(InstallKind::Pattern, scene, pattern, data, &engine::seq::destroyPattern))
        ++stats_.patterns;
    else
        ++stats_.failed; // installRaw freed it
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

void EngineSync::installArrangement(const model::Project& project)
{
    auto plan = std::make_unique<engine::seq::ArrangementPlan>();
    engine::seq::buildArrangementPlan(project, *plan, maxSteps_);
    if (bridge_.install(InstallKind::Arrangement, 0, 0, std::move(plan)))
        ++stats_.arrangements;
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
        bundle->patterns[static_cast<std::size_t>(p)] =
            engine::seq::buildPattern(sc.patterns[static_cast<std::size_t>(p)], maxSteps_);
        bundle->motion[static_cast<std::size_t>(p)] = engine::mod::buildMotion(sc, p, maxSteps_);
    }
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
    for (const auto& c : changes.params())
        sendParam(project, c);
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
    std::array<std::uint64_t, base::kScenes> patterns {}, motions {}, masks {};
    std::array<std::uint16_t, base::kScenes> sampleTracks {};
    std::array<std::bitset<engine::fxbank::kFxSlots>, base::kScenes> fxSlots {};
    static_assert(base::kPatterns <= 8 * sizeof(std::uint64_t) && base::kTracks <= 8 * sizeof(std::uint16_t) &&
                  base::kScenes <= 8 * sizeof(std::uint16_t));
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
                scenes |= sceneBit; // unaddressed structural edits (MIDI FX, device order, etc.)
            break;
        case Structure::MidiControls:
        case Structure::LfoTarget:
            scenes |= sceneBit;
            break;
        case Structure::Pattern:
            scenes |= sceneBit; // length and masks live in the image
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
                                      params::ParamId::PlaybackLength})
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
    for (int s = 0; s < base::kScenes; ++s) // a pattern's mute / solo masks alone: no scene install (a Pattern change
        for (int p = 0; p < base::kPatterns; ++p) // of the same scene installs them with the image too)
            if ((masks[static_cast<std::size_t>(s)] >> p & 1u) != 0)
                sendMasks(project, s, p);
    for (int s = 0; s < base::kScenes; ++s)
    {
        const bool covered = (exchanged & (1u << s)) != 0 && reload[static_cast<std::size_t>(s)] == 0;
        if (! covered)
        {
            if ((scenes & (1u << s)) || reload[static_cast<std::size_t>(s)] != 0)
                installScene(project, s);
            else if (fxSlots[static_cast<std::size_t>(s)].any())
                for (int slot = 0; slot < engine::fxbank::kFxSlots; ++slot)
                    if (fxSlots[static_cast<std::size_t>(s)].test(static_cast<std::size_t>(slot)))
                        installFxSlot(project, s, slot);
            for (int p = 0; p < base::kPatterns; ++p)
                if (patterns[static_cast<std::size_t>(s)] & (1ull << p))
                    installPattern(project, s, p);
            if (const auto mask = motions[static_cast<std::size_t>(s)]; mask != 0)
                installMotion(project, s, mask);
        }
        if (! sampleHook_)
            continue;
        sampleTracks[static_cast<std::size_t>(s)] |= reload[static_cast<std::size_t>(s)];
        for (int t = 0; t < base::kTracks; ++t)
            if ((samplesAll & (1u << s)) || (sampleTracks[static_cast<std::size_t>(s)] & (1u << t)))
            {
                sampleHook_(project, s, t);
                ++stats_.samples;
            }
    }
    if (arrangement)
        installArrangement(project);
}
} // namespace domain
