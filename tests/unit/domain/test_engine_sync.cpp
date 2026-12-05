// domain::EngineSync: the one model → engine forwarder. A project open installs every scene, pattern and project
// parameter; an edit through the CommandBus reaches the engine as a parameter message or a rebuilt image; undo takes
// the same path back.
#include "domain/EngineSync.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "domain/MuteMemory.h"
#include "domain/PluginState.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <optional>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    domain::EngineSync sync {bridge, engine->fx()};
    edit::CommandBus bus;
    std::vector<std::pair<int, int>> sampleCalls;
    Rig()
    {
        sync.setSampleHook([this](const model::Project&, int s, int t) { sampleCalls.emplace_back(s, t); });
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }
};
} // namespace

TEST_CASE("domain.sync: a project open installs every scene, pattern and project parameter", "[domain]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[3].tracks[5].volume = 42;
    p->scenes[3].patterns[2].cells[1][0].trig = model::Trig::Full;
    p->settings.currentScene = 3;
    p->arrangement.sections.push_back({6, 0, 1, {}, {}});
    REQUIRE(params::set(*p, ParamId::ProjectTempo, base::Scope::project(), 133.0));
    r.bus.replaceProject(std::move(p)); // the hook hears Structure::Project
    for (int k = 0; k < 16 && r.bridge.applied() < r.sync.stats().params + r.sync.stats().scenes; ++k)
        r.settle();
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.sync.stats().scenes == static_cast<std::uint64_t>(base::kScenes));
    CHECK(r.sync.stats().patterns == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
    CHECK(r.sampleCalls.size() == static_cast<std::size_t>(base::kScenes * base::kTracks));
    REQUIRE(r.sampleCalls.size() >= static_cast<std::size_t>(base::kTracks + 1));
    CHECK(r.sampleCalls.front() == std::pair<int, int> {3, 0});
    CHECK(r.sampleCalls[base::kTracks] == std::pair<int, int> {6, 0});
    r.settle(8);
    CHECK(r.engine->mixer().strip(3, 5).volume == 42);
    CHECK(r.engine->transport().bpm() == Catch::Approx(133.0));
    CHECK(r.engine->sequencer().installed(3, 2) != nullptr);
}

TEST_CASE("domain.sync: an edit and its undo reach the engine as parameter messages", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, trackScope(0, 7), 64.0));
    CHECK(r.sync.stats().params == before.params + 1);
    CHECK(r.sync.stats().scenes == before.scenes); // a parameter is a message, not an image
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 64);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 100);
}

TEST_CASE("domain.sync: a step edit rebuilds only its pattern", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    const auto* old = r.engine->sequencer().installed(1, 4);
    edit::StepAt at {base::SceneIndex {1}, base::PatternIndex {4}, base::TrackIndex {2}, 3};
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    r.bus.execute(std::make_unique<edit::SetStepCell>(at, cell));
    CHECK(r.sync.stats().patterns == before.patterns + 1);
    CHECK(r.sync.stats().scenes == before.scenes);
    r.settle();
    CHECK(r.engine->sequencer().installed(1, 4) != old);
    CHECK(r.engine->sequencer().installed(1, 4) != nullptr);
}

TEST_CASE("domain.sync: a PATTERN memory mute or solo reaches the engine as the pattern's masks, not a scene install",
          "[domain][mutes]")
{
    namespace mutes = domain::mutes;
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    r.bus.execute(mutes::set(r.bus.project(), mutes::Memory::Pattern, mutes::Flag::Mute, 0, 0, 5, true));
    r.bus.execute(mutes::set(r.bus.project(), mutes::Memory::Pattern, mutes::Flag::Solo, 0, 0, 2, true));
    CHECK(r.sync.stats().scenes == before.scenes); // the playing scene's FX locks and voices go on
    CHECK(r.sync.stats().failed == 0);
    r.settle();
    CHECK(r.engine->switcher().patternMute(0, 0) == 1u << 5);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 1u << 2);
    CHECK(r.engine->mixer().audibleMask() == 1u << 2); // the playing pattern: track 2 soloed
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->switcher().patternMute(0, 0) == 0);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 0);
    CHECK(r.engine->mixer().audibleMask() == 0xFFFF);
    CHECK(r.sync.stats().scenes == before.scenes);
}

TEST_CASE("domain.sync: a frozen track's PITCH, TRIG and ENV BYPASS stay as its scene image plays the print",
          "[domain][pluginfreeze]")
{
    // The image plays a frozen track as a one-shot of its print, without the sample's playback values or envelope.
    // The model keeps the track's own for when it thaws; an edit of them reaches the engine only for a live track.
    constexpr int kFrozen = 4, kLive = 5;
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[kFrozen];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "test.synth";
    model::FrozenLoop loop;
    loop.length[0] = 1000;
    loop.tempo = 120.0;
    track.plugin.frozen = loop;
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    REQUIRE(r.engine->playback(0, kFrozen).printed);
    REQUIRE(r.engine->envelope(0, kFrozen).bypass);
    for (const int t : {kFrozen, kLive})
    {
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::PlaybackPitch, trackScope(0, t), 7.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackTriggerMode, trackScope(0, t), 1.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::EnvBypass, trackScope(0, t), 1.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::EnvBypass, trackScope(0, t), 0.0));
    }
    r.settle();
    CHECK(r.bus.project().scenes[0].tracks[kFrozen].playback.pitchCents == 700); // the model has them
    CHECK(r.engine->playback(0, kFrozen).pitchCents == 0.0f);
    CHECK(r.engine->router().settings(0, kFrozen).triggerMode == engine::notes::TriggerMode::OneShot);
    CHECK(r.engine->envelope(0, kFrozen).bypass);
    CHECK(r.engine->playback(0, kLive).pitchCents == Catch::Approx(700.0f));
    CHECK(r.engine->router().settings(0, kLive).triggerMode == engine::notes::TriggerMode::Gate);
    CHECK_FALSE(r.engine->envelope(0, kLive).bypass);
    // Thawed, the track plays with the model's own values again (the host could bring its instrument back).
    r.bus.setInstrumentCheck([](const edit::InstrumentTracks&) { return true; });
    REQUIRE(r.bus.execute(domain::plugins::setFrozenLoop(0, kFrozen, std::nullopt)));
    r.settle();
    CHECK(r.engine->playback(0, kFrozen).pitchCents == Catch::Approx(700.0f));
    CHECK(r.engine->router().settings(0, kFrozen).triggerMode == engine::notes::TriggerMode::Gate);
    CHECK_FALSE(r.engine->envelope(0, kFrozen).bypass);
}
