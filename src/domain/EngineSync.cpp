#include "domain/EngineSync.h"

#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ArrangementPlan.h"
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

// Source notes stay editable in the document. The sampler plays one region per
// pattern while frozen, and receives the original notes again on thaw.
static const engine::seq::PatternData* playbackPattern(const model::Scene& scene, int pattern)
{
    const auto index = static_cast<std::size_t>(pattern);
    const auto& original = scene.patterns[index];
    if (std::none_of(scene.tracks.begin(), scene.tracks.end(), [](const auto& t) { return t.isFrozen(); }))
        return engine::seq::buildPattern(original);
    auto playback = original;
    std::uint16_t frozen = 0;
    engine::seq::PrintRegions prints{};
    engine::seq::PrintHits hits{};
    engine::seq::PrintChokes chokes{};
    for (std::size_t t = 0; t < scene.tracks.size(); ++t)
    {
        const auto& tr = scene.tracks[t];
        if (! tr.isFrozen())
            continue;
        const auto& clip = *tr.plugin.frozen;
        prints[t] = {clip.start[index], clip.length[index], static_cast<float>(clip.tempo)};
        for (const auto& phrase : clip.phrases)
            if (phrase.start == clip.start[index] && phrase.length == clip.length[index])
            {
                hits[t] = phrase.hits;
                chokes[t] = phrase.chokes;
                break;
            }
        frozen |= static_cast<std::uint16_t>(1u << t);
    }
    // Keep every real trigger, including unlocked hits that end a Revert lock. The
    // recording has already baked the synth controls. Timing and channel FX remain live.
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
                             s != Slot::RetriggerSpeed && s != Slot::MidiLength;
                  });
    return engine::seq::buildPattern(playback, frozen, prints, hits, chokes);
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
    auto image = engine::scene::buildSceneImage(project, scene, fx_, quirkMask_);
    if (! image)
        return;
    bridge_.prefetchFxScene(image->fx); // D7: the instances the scene's slots need, ahead of the image
    if (bridge_.install(InstallKind::Scene, scene, 0, std::move(image)))
        ++stats_.scenes;
    else
        ++stats_.failed;
}

void EngineSync::installPattern(const model::Project& project, int scene, int pattern)
{
    const auto* data = playbackPattern(project.scenes[static_cast<std::size_t>(scene)], pattern);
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
        const auto* set = engine::mod::buildMotion(sc, p);
        if (bridge_.installRaw(InstallKind::Motion, scene, p, set, &destroyMotionSet))
            ++stats_.motions;
        else
            ++stats_.failed;
    }
}

void EngineSync::installArrangement(const model::Project& project)
{
    auto plan = std::make_unique<engine::seq::ArrangementPlan>();
    engine::seq::buildArrangementPlan(project, *plan);
    if (bridge_.install(InstallKind::Arrangement, 0, 0, std::move(plan)))
        ++stats_.arrangements;
    else
        ++stats_.failed;
}

int EngineSync::addExchangeHook(ExchangeHook hook)
{
    exchangeHooks_.emplace_back(++nextHook_, std::move(hook));
    return nextHook_;
}

void EngineSync::removeExchangeHook(int id)
{
    std::erase_if(exchangeHooks_, [id](const auto& h) { return h.first == id; });
}

bool EngineSync::installExchange(const model::Project& project, const edit::TrackExchange& x)
{
    if (! x.scene.valid() || ! x.a.valid() || ! x.b.valid() || x.a == x.b)
        return false;
    const int s = x.scene.value();
    auto image = engine::scene::buildSceneImage(project, s, fx_, quirkMask_);
    if (! image)
        return false;
    auto bundle = std::make_unique<engine::bridge::TrackExchange>();
    bundle->scene = static_cast<std::uint8_t>(s);
    bundle->a = static_cast<std::uint8_t>(x.a.value());
    bundle->b = static_cast<std::uint8_t>(x.b.value());
    bundle->image = *image;
    const auto& sc = project.scenes[static_cast<std::size_t>(s)];
    for (int p = 0; p < base::kPatterns; ++p)
    {
        bundle->patterns[static_cast<std::size_t>(p)] = playbackPattern(sc, p);
        bundle->motion[static_cast<std::size_t>(p)] = engine::mod::buildMotion(sc, p);
    }
    bridge_.prefetchFxScene(image->fx); // D7, as for a scene image (the current scene's inserts move with their tracks)
    if (! bridge_.installTrackExchange(std::move(bundle)))
    {
        ++stats_.failed; // the bridge freed it
        return false;
    }
    ++stats_.exchanges;
    for (const auto& [id, hook] : exchangeHooks_)
        if (hook)
            hook(s, x.a.value(), x.b.value());
    return true;
}

void EngineSync::installProject(const model::Project& project)
{
    sendAllParams(project);
    for (int s = 0; s < base::kScenes; ++s)
    {
        installScene(project, s);
        for (int p = 0; p < base::kPatterns; ++p)
            installPattern(project, s, p);
        installMotion(project, s);
    }
    installArrangement(project);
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
    static_assert(base::kPatterns <= 8 * sizeof(std::uint64_t) && base::kTracks <= 8 * sizeof(std::uint16_t) &&
                  base::kScenes <= 8 * sizeof(std::uint16_t));
    for (const auto& change : changes.params())
        if (change.id == params::ParamId::TrackType && change.scope.isTrack())
        {
            const auto s = static_cast<std::size_t>(change.scope.scene.value());
            const auto t = static_cast<std::size_t>(change.scope.track.value());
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
        case Structure::LfoTarget:
            scenes |= sceneBit;
            break;
        case Structure::Pattern:
            scenes |= sceneBit; // length and masks live in the image
            [[fallthrough]];
        case Structure::Cells:
        case Structure::Locks:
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
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            else
                samplesAll |= sceneBit;
            break;
        case Structure::Masks:
            if (s >= 0 && c.pattern.valid())
                masks[static_cast<std::size_t>(s)] |= 1ull << c.pattern.value();
            break;
        case Structure::Name:
        case Structure::Ribbon:
        case Structure::MidiSettings:
        case Structure::MidiLearn:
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
