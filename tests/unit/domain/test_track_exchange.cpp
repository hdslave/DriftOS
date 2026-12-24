// TRACK SETTING's swap (domain::scenes::exchangeTracks) and its way to the engine (domain::EngineSync): the two tracks
// exchange their settings, motion lanes and pattern columns in one undo step whose changes carry an exchange record;
// EngineSync turns the record into one bundle the engine applies in one block, and moves the hosts' records through the
// exchange hooks instead of reloading the two tracks.
#include "domain/EngineSync.h"
#include "domain/EventExchange.h"
#include "domain/SceneOps.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <tuple>
#include <vector>

using engine::Engine;
namespace sc = domain::scenes;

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

dsp::SampleBuffer* dc(float level)
{
    auto* b = dsp::allocateSampleBuffer(256, 1, base::kEngineRate);
    REQUIRE(b != nullptr);
    float* c = dsp::writableChannel(b, 0);
    for (int i = 0; i < 256; ++i)
        c[i] = level;
    return b;
}

// A command that must exist, executed.
void run(edit::CommandBus& bus, std::unique_ptr<edit::Command> cmd)
{
    REQUIRE(cmd != nullptr);
    bus.execute(std::move(cmd));
}

// Scene 2 with distinct tracks 1 and 4: settings, a motion lane, cells, a lock and a pattern mute.
std::unique_ptr<model::Project> twoTracks()
{
    auto p = model::newProject();
    auto& s = p->scenes[2];
    s.tracks[1].volume = 42;
    s.tracks[4].volume = 77;
    s.tracks[1].motion.push_back(model::MotionLane {"track.volume", 3, {}, {}});
    auto& pat = s.patterns[3];
    pat.cells[1][0].trig = model::Trig::Full;
    pat.cells[4][5].trig = model::Trig::Full;
    pat.setLock(model::StepLock {0, 1, model::LockSlot::Volume, 30.0, model::LockChange::Revert});
    pat.trackMutes[4] = true;
    return p;
}

// Two sample buffers that outlive the engine (declared before the Rig: the engine releases its references first).
struct Buffers
{
    dsp::SampleBuffer* a = dc(0.25f);
    dsp::SampleBuffer* b = dc(0.5f);
    Buffers() = default;
    Buffers(const Buffers&) = delete;
    Buffers& operator= (const Buffers&) = delete;
    ~Buffers()
    {
        dsp::freeSampleBuffer(a);
        dsp::freeSampleBuffer(b);
    }
};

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
    std::vector<std::tuple<int, int, int>> hookCalls, unpostedCalls;
    domain::EventExchange events;
    std::vector<edit::TrackExchange> records;
    Rig()
    {
        sync.setSampleHook([this](const model::Project&, int s, int t) { sampleCalls.emplace_back(s, t); });
        sync.addExchangeHook([this](int s, int a, int b) {
            hookCalls.emplace_back(s, a, b);
            events.posted(static_cast<std::uint32_t>(sync.stats().exchanges), s, a, b);
        });
        sync.addExchangeHook([this](int s, int a, int b) { unpostedCalls.emplace_back(s, a, b); }, true);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) {
            records.insert(records.end(), c.exchanges().begin(), c.exchanges().end());
            sync.apply(c, p);
        });
    }
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }
};
} // namespace

TEST_CASE("domain.scenes: exchangeTracks swaps two tracks with their lanes and columns, as one undo step",
          "[domain][track-exchange]")
{
    edit::CommandBus bus(twoTracks());
    std::vector<edit::TrackExchange> records;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) {
        records.insert(records.end(), c.exchanges().begin(), c.exchanges().end());
    });
    const auto beforeP = std::make_unique<model::Project>(bus.project()); // ≈ 1.2 MB: not on the stack
    const model::Project& before = *beforeP;
    run(bus, sc::exchangeTracks(bus.project(), 2, 1, 4));
    const auto& s = bus.project().scenes[2];
    CHECK(s.tracks[1] == before.scenes[2].tracks[4]);
    CHECK(s.tracks[4] == before.scenes[2].tracks[1]); // its colour and its motion lane included
    CHECK(s.tracks[4].motion.size() == 1);
    const auto& pat = s.patterns[3];
    CHECK(pat.cells[4][0].trig == model::Trig::Full);
    CHECK(pat.cells[1][5].trig == model::Trig::Full);
    CHECK(pat.cells[1][0].trig != model::Trig::Full);
    REQUIRE(pat.locks.size() == 1);
    CHECK(pat.locks[0].track == 4); // the lock follows its cell
    CHECK(pat.trackMutes[1]);
    CHECK_FALSE(pat.trackMutes[4]);
    CHECK(bus.project().scenes[1] == before.scenes[1]); // other scenes untouched
    REQUIRE(records.size() == 1);
    CHECK(records[0] == edit::TrackExchange {base::SceneIndex {2}, base::TrackIndex {1}, base::TrackIndex {4}});

    REQUIRE(bus.undo()); // one step, exact, and the engine hears the exchange again
    CHECK(bus.project() == before);
    CHECK(records.size() == 2);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[2].tracks[1] == before.scenes[2].tracks[4]);
    CHECK(records.size() == 3);
}

TEST_CASE("domain.scenes: exchangeTracks refuses what changes nothing", "[domain][track-exchange]")
{
    auto p = model::newProject();
    CHECK(sc::exchangeTracks(*p, 0, 3, 3) == nullptr);
    CHECK(sc::exchangeTracks(*p, 0, -1, 3) == nullptr);
    CHECK(sc::exchangeTracks(*p, 16, 0, 3) == nullptr);
    p->scenes[0].tracks[3].colour = p->scenes[0].tracks[5].colour; // two identical empty tracks
    CHECK(sc::exchangeTracks(*p, 0, 3, 5) == nullptr);
    CHECK(sc::exchangeTracks(*p, 0, 3, 6) != nullptr); // colours differ: the tiles move
}

TEST_CASE("domain.scenes: the analog filter's insert track follows its track", "[domain][track-exchange]")
{
    SECTION("a scene with its own settings is re-pointed")
    {
        auto p = twoTracks();
        p->scenes[2].afs = model::AfsSettings {true, model::AfsRouteMode::Pre, 0, 1, {}};
        edit::CommandBus bus(std::move(p));
        run(bus, sc::exchangeTracks(bus.project(), 2, 1, 4));
        REQUIRE(bus.project().scenes[2].afs);
        CHECK(bus.project().scenes[2].afs->sendTrack == 4);
        REQUIRE(bus.undo());
        CHECK(bus.project().scenes[2].afs->sendTrack == 1);
    }
    SECTION("a scene sharing the project's settings takes its own copy; the project and other scenes keep theirs")
    {
        auto p = twoTracks();
        p->settings.afs = model::AfsSettings {true, model::AfsRouteMode::Post, 0, 4, {}};
        edit::CommandBus bus(std::move(p));
        run(bus, sc::exchangeTracks(bus.project(), 2, 1, 4));
        REQUIRE(bus.project().scenes[2].afs);
        CHECK(bus.project().scenes[2].afs->sendTrack == 1);
        CHECK(bus.project().scenes[2].afs->routeMode == model::AfsRouteMode::Post);
        CHECK(bus.project().settings.afs.sendTrack == 4);
        CHECK_FALSE(bus.project().scenes[0].afs);
        REQUIRE(bus.undo());
        CHECK_FALSE(bus.project().scenes[2].afs);
    }
    SECTION("an insert on another track, on MASTER or switched off is left as it is")
    {
        for (const auto& afs : {model::AfsSettings {true, model::AfsRouteMode::Pre, 0, 7, {}},
                                model::AfsSettings {true, model::AfsRouteMode::Master, 0, 4, {}},
                                model::AfsSettings {true, model::AfsRouteMode::Off, 0, 4, {}}, // never set = MASTER
                                model::AfsSettings {false, model::AfsRouteMode::Pre, 0, 4, {}}})
        {
            auto p = twoTracks();
            p->settings.afs = afs;
            edit::CommandBus bus(std::move(p));
            run(bus, sc::exchangeTracks(bus.project(), 2, 1, 4));
            CHECK_FALSE(bus.project().scenes[2].afs);
            CHECK(bus.project().settings.afs == afs);
        }
    }
}

TEST_CASE("domain.sync: a track exchange reaches the engine as one bundle and moves the hosts' records",
          "[domain][track-exchange]")
{
    Buffers bufs;
    Rig r;
    r.bus.replaceProject(twoTracks());
    for (int k = 0; k < 16; ++k)
        r.settle();
    const auto* a = bufs.a;
    const auto* b = bufs.b;
    REQUIRE(r.bridge.installSample(2, 1, a));
    REQUIRE(r.bridge.installSample(2, 4, b));
    r.settle();
    const auto* oldPattern = r.engine->sequencer().installed(2, 3);
    const auto before = r.sync.stats();
    r.sampleCalls.clear();

    run(r.bus, sc::exchangeTracks(r.bus.project(), 2, 1, 4));
    CHECK(r.sync.stats().exchanges == before.exchanges + 1);
    CHECK(r.sync.stats().scenes == before.scenes);     // the bundle carries the image…
    CHECK(r.sync.stats().patterns == before.patterns); // …and the patterns
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.hookCalls == std::vector<std::tuple<int, int, int>> {{2, 1, 4}});
    CHECK(r.unpostedCalls.empty());

    runBlocks(*r.engine, 1); // one block applies all of it
    CHECK(r.engine->sample(2, 1) == b);
    CHECK(r.engine->sample(2, 4) == a);
    CHECK(r.engine->mixer().strip(2, 1).volume == 77);
    CHECK(r.engine->mixer().strip(2, 4).volume == 42);
    CHECK(r.engine->sequencer().installed(2, 3) != oldPattern);

    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.hookCalls.size() == 2);
    CHECK(r.engine->sample(2, 1) == a);
    CHECK(r.engine->sample(2, 4) == b);
    CHECK(r.engine->mixer().strip(2, 1).volume == 42);
}

TEST_CASE("domain.sync: an exchange that cannot be posted is counted and leaves the hosts' records alone",
          "[domain][track-exchange]")
{
    Rig r;
    r.bus.replaceProject(twoTracks());
    for (int k = 0; k < 16; ++k)
        r.settle();
    r.sampleCalls.clear();
    while (r.bridge.setParam(params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                             50.0f))
    {
    }
    const auto failed = r.sync.stats().failed;
    run(r.bus, sc::exchangeTracks(r.bus.project(), 2, 1, 4));
    CHECK(r.sync.stats().failed > failed);
    CHECK(r.hookCalls.empty()); // the hosts keep their records, so the sample hook loads both lanes from the model
    CHECK(r.unpostedCalls == std::vector<std::tuple<int, int, int>> {{2, 1, 4}}); // the recorder sends its lanes again
    const auto has = [&](int t) {
        return std::find(r.sampleCalls.begin(), r.sampleCalls.end(), std::pair {2, t}) != r.sampleCalls.end();
    };
    CHECK(has(1));
    CHECK(has(4));
    r.settle(16);
}

TEST_CASE("domain.sync: an event the engine pushed before it applied a posted exchange gets the tracks' new numbers",
          "[domain][track-exchange]")
{
    Rig r;
    r.bus.replaceProject(twoTracks());
    for (int k = 0; k < 16; ++k)
        r.settle();
    using Kind = engine::EngineEvent::Kind;
    const auto hit = [&](int track) {
        engine::EngineEvent e;
        e.kind = Kind::RecordedHit;
        e.track = static_cast<std::uint8_t>(track);
        e.scene = 2;
        e.pattern = 0;
        REQUIRE(r.engine->events().pushEvent(e)); // as a stage in the block would
    };
    engine::EngineEvent drop;
    while (r.engine->events().pop(drop))
    {
    }
    hit(1); // before the exchange reaches the engine
    run(r.bus, sc::exchangeTracks(r.bus.project(), 2, 1, 4));
    hit(1); // still before: the bundle waits for the next block
    runBlocks(*r.engine, 1);
    hit(1); // after: track 1 is the one the model has there now
    std::vector<int> tracks;
    engine::EngineEvent e;
    while (r.engine->events().pop(e))
    {
        r.events.translate(e, 0);
        if (e.kind == Kind::RecordedHit)
            tracks.push_back(e.track);
    }
    CHECK(tracks == std::vector<int> {4, 4, 1});
    CHECK(r.events.pending() == 0); // the engine has applied it: nothing left to translate
}

TEST_CASE("EventExchange: each exchange an event predates, in order, in its scene; track bits of a mute latch",
          "[domain][track-exchange]")
{
    using Kind = engine::EngineEvent::Kind;
    domain::EventExchange x;
    x.posted(5, 2, 1, 4);
    x.posted(6, 2, 4, 7);
    x.posted(7, 0, 1, 4); // another scene
    const auto event = [](Kind kind, std::uint32_t stamp, int track, int scene) {
        engine::EngineEvent e;
        e.kind = kind;
        e.exchanges = stamp;
        e.track = static_cast<std::uint8_t>(track);
        e.scene = static_cast<std::int8_t>(scene);
        return e;
    };
    auto e = event(Kind::RecordedHit, 4, 1, 2); // before all three: 1 → 4 → 7
    x.translate(e, 0);
    CHECK(e.track == 7);
    e = event(Kind::ErasedStep, 4, 1, -1); // no scene: the current one (scene 1): only the third
    x.translate(e, 0);
    CHECK(e.track == 4);
    e = event(Kind::ErasedStep, 4, 1, -1); // ... scene 3 current: the first two
    x.translate(e, 2);
    CHECK(e.track == 7);
    e = event(Kind::MidiParam, 4, 1, -1); // MIDI IN's CC: its scene is `step`
    e.step = 2;
    x.translate(e, 0);
    CHECK(e.track == 7);
    e = event(Kind::MidiActivity, 4, 1, 2); // a port, not a track
    x.translate(e, 0);
    CHECK(e.track == 1);
    e = event(Kind::MuteLatch, 4, 0, 2);
    e.value = static_cast<std::int16_t>(1 << 1 | 1 << 9);
    e.unmuted = 1 << 4;
    x.translate(e, 0);
    CHECK(e.value == static_cast<std::int16_t>(1 << 7 | 1 << 9)); // 1 → 4 → 7
    CHECK(e.unmuted == 1 << 1);                                   // 4 → 1
    CHECK(x.pending() == 3);
    e = event(Kind::RecordedLength, 5, 4, 2); // after the first: only the second
    x.translate(e, 0);
    CHECK(e.track == 7);
    CHECK(x.pending() == 2);
    e = event(Kind::RecordedHit, 7, 1, 2); // after all
    x.translate(e, 0);
    CHECK(e.track == 1);
    CHECK(x.pending() == 0);

    x.posted(0, 2, 1, 4); // the count wrapped: 0xFFFFFFFF is before 0
    e = event(Kind::RecordedHit, 0xFFFFFFFFu, 1, 2);
    x.translate(e, 0);
    CHECK(e.track == 4);
}
