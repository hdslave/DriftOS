#include "SeqRig.h"
#include "engine/notes/PluginNotes.h"
#include "engine/midi_rt/PerformanceMidi.h"
#include <catch_amalgamated.hpp>
#include <vector>

TEST_CASE("XY sends one gate per gesture, throttles motion and releases the old controller on remap", "[midi]")
{
    engine::midi_rt::XyMidi xy;
    using Message = std::array<int, 4>;
    std::vector<Message> output;
    const auto tick = [&](bool down, float x, unsigned ports = 3) {
        xy.process(ports, down, x, 1, 64, 128, [&](auto mask, int ch, int cc, int v) {
            output.push_back({static_cast<int>(mask), ch, cc, v});
        });
    };
    tick(true, 0);
    CHECK(output.empty());
    xy.map = {16, 70, 71, 72, 2};
    tick(false, 0);
    CHECK(output.empty());
    tick(true, 0);
    REQUIRE(output.size() == 3);
    CHECK(output[0] == Message{3, 15, 72, 127});
    CHECK(output[1] == Message{3, 15, 70, 0});
    CHECK(output[2] == Message{3, 15, 71, 0});
    tick(true, 0.5f);
    CHECK(output.size() == 3);
    tick(true, 0.5f);
    REQUIRE(output.size() == 4);
    CHECK(output.back() == Message{3, 15, 70, 64});
    tick(true, 0.5f);
    tick(true, 0.5f);
    CHECK(output.size() == 4);
    xy.map = {2, 28, -1, 29, 1};
    tick(true, 1);
    REQUIRE(output.size() == 7);
    CHECK(output[4] == Message{3, 15, 72, 0});
    CHECK(output[5] == Message{3, 1, 29, 127});
    CHECK(output.back() == Message{3, 1, 28, 0});
    tick(false, 1);
    CHECK(output.back() == Message{3, 1, 29, 0});
    tick(false, 0);
    CHECK(output.size() == 8);
}

TEST_CASE("Plugin routes are cycle free and capture can split by source channel", "[midi]")
{
    engine::midi_rt::PluginRouting r;
    CHECK(r.route(0) == 0);
    r.thru[0] = 1;
    CHECK(r.route(0) == 0);
    r.thru[0] = 2;
    r.thru[1] = 16;
    r.thru[15] = 1;
    CHECK(r.route(1) == 0);
    CHECK(r.route(0) == 0);
    r.thru[15] = 32;
    CHECK(r.route(0) == 2);
    CHECK(r.route(15) == 32);
    CHECK(r.destination(0, 11) == -1);
    r.capture[0] = 3;
    CHECK(r.destination(0, 11) == 2);
    r.capture[0] = 17;
    CHECK(r.destination(0, 11) == 11);
}

TEST_CASE("Plugin output plays a different track while REC captures notes and durations only once", "[midi][seq]")
{
    seqtest::Rig r;
    r.setPattern(0, 0, seqtest::pattern(16, 0, {})); // lint-ok: one bar
    r.seq.setGateSteps(0, 5, 1.0f); // note tracks have LENGTH, one-shot sample tracks do not
    r.seq.setRecordArmed(true);
    r.clock.play();
    r.step();
    engine::midi_rt::PluginRouting routing;
    routing.thru[0] = 3;
    routing.capture[0] = 17;
    routing.windows[0].arm(0, 1);
    engine::notes::PluginNotes notes;
    const auto block = [&] {
        auto ctx = r.clock.next();
        ctx.blockIndex = notes.block + 1;
        r.sw.process(ctx, r.timing, r.transport, r.mixer, r.switchEvents);
        r.seq.collect(ctx, r.timing, r.router);
        routing.collect(0, &notes, &notes, ctx, r.router, r.seq);
        for (const auto& e : r.router.pendingEvents())
            r.hits.push_back({e.frame, e});
        r.router.process();
        ++notes.block;
        notes.count = 0;
    };
    REQUIRE(notes.add({13, 5, 67, 97, true, 22}));
    REQUIRE(notes.add({28, 5, 69, 87, false, 23}));
    block();
    const auto ons = r.of(seqtest::NoteKind::On, 2);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].e.frame == 13);
    CHECK(ons[0].e.velocity == 97);
    const auto hits = r.events.of(engine::EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].track == 5);
    CHECK(hits[0].semitones == 7);
    for (int i = 0; i < 90; ++i)
        block();
    REQUIRE(notes.add({13, 5, 67, 0, true, 22}));
    block();
    const auto lengths = r.events.of(engine::EngineEvent::Kind::RecordedLength);
    REQUIRE(lengths.size() == 1);
    CHECK(lengths[0].track == 5);
    CHECK(lengths[0].amount > 1.0f);
    CHECK(lengths[0].amount < 1.1f);
    CHECK(r.of(seqtest::NoteKind::Off, 2).size() == 1);
    routing.thru[0] = 0;
    block();
    CHECK(r.of(seqtest::NoteKind::Off, 2).size() == 2);
}

TEST_CASE("Track XY follows the external channel and releases its touch gate", "[midi]")
{
    using namespace engine::midi_rt;
    XyMidi midi;
    TrackPad pad {10, 91, 80, 74, 71, 85, 2, 0};
    std::vector<std::array<int, 3>> messages;
    const auto send = [&](auto, int ch, int cc, int v) { messages.push_back({ch + 1, cc, v}); };
    pad.process(midi, 1, 3, 64, 480, send);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0] == std::array<int, 3>{3, 85, 127});
    CHECK(messages[1] == std::array<int, 3>{3, 74, 91});
    CHECK(messages[2] == std::array<int, 3>{3, 71, 47});
    pad.process(midi, 1, 3, 64, 480, send);
    CHECK(messages.size() == 3);
    pad.process(midi, 1, 8, 64, 480, send);
    REQUIRE(messages.size() == 7);
    CHECK(messages[3] == std::array<int, 3>{3, 85, 0});
    CHECK(messages[4] == std::array<int, 3>{8, 85, 127});
    TrackPad {}.process(midi, 1, 0, 64, 480, send);
    CHECK(messages.back() == std::array<int, 3>{8, 85, 0});
    pad.process(midi, 0, 8, 64, 480, send);
    CHECK(messages.size() == 8);
}

TEST_CASE("Default XY mappings emit axes only and never send touch down or up", "[midi]")
{
    using namespace engine::midi_rt;
    XyMidi xy;
    xy.map[0] = 1;
    std::vector<int> controllers;
    const auto send = [&](auto, int, int cc, int) { controllers.push_back(cc); };
    xy.process(1, true, 0.25f, 0.75f, 64, 480, send);
    xy.process(1, false, 0.25f, 0.75f, 64, 480, send);
    CHECK(controllers == std::vector<int>{85, 86});
    controllers.clear();
    TrackPad pad {1, 64, 32, 85, 86};
    pad.process(xy, 1, 1, 64, 480, send);
    TrackPad {}.process(xy, 1, 0, 64, 480, send);
    CHECK(controllers == std::vector<int>{85, 86});
}

TEST_CASE("Note Thru follows only plug-in sources in the active scene", "[midi]")
{
    engine::midi_rt::PluginRouting routing;
    routing.thru[0] = 2;
    routing.thru[1] = 3;
    routing.thru[2] = 1;
    CHECK(routing.route(0) == 0);
    routing.pluginMask = 1u; // Track 2 is now a sample. Its other scene's sends are dormant.
    CHECK(routing.route(0) == 2);
    routing.pluginMask = 7u;
    CHECK(routing.route(0) == 0);
    routing.thru[1] = base::kTracks + 1;
    CHECK(routing.route(0) == 2);
    CHECK(routing.route(1) == base::kTracks + 1);
}

TEST_CASE("Split Parts picks the first connected part by channel and never follows a feedback path", "[midi][parts]")
{
    engine::midi_rt::PluginRouting routes;
    routes.capture[0] = base::kSplitParts;
    routes.pluginMask = routes.loaded = 1;
    routes.partMask = (1u << 3) | (1u << 8);
    routes.parts[3] = routes.parts[8] = base::part(1, 6);
    routes.thru[3] = routes.thru[8] = 1;
    CHECK(routes.destination(0, 5) == 3);
    CHECK(routes.destination(0, 6) == 0);
    routes.thru[0] = 4;
    CHECK(routes.route(0) == 0);
    CHECK(routes.partDestination(3) == -1);
    CHECK(routes.destination(0, 5) == 0);
    routes.thru[0] = 0;
    routes.loaded = 0;
    CHECK(routes.partDestination(8) == -1);
    CHECK(routes.destination(0, 5) == 0);
}

TEST_CASE("Timed plug-in capture counts bars from the first note, releases a silent tail and keeps monitoring",
          "[midi][seq][parts]")
{
    const int mode = GENERATE(2, 3, 4);
    seqtest::Rig r;
    r.setPattern(0, 0, seqtest::pattern(16, 0, {})); // lint-ok: one bar
    r.seq.setRecordArmed(true);
    r.seq.setGateSteps(0, 3, 1.0f);
    r.clock.play();
    r.step();
    engine::midi_rt::PluginRouting routes;
    routes.thru[0] = 3;
    routes.capture[0] = 4;
    auto& take = routes.windows[0];
    take.arm(0, mode);
    engine::notes::PluginNotes notes;
    const auto tick = [&] {
        auto ctx = r.clock.next();
        notes.block = ctx.blockIndex - 1;
        r.sw.process(ctx, r.timing, r.transport, r.mixer, r.switchEvents);
        r.seq.collect(ctx, r.timing, r.router);
        routes.collect(0, &notes, &notes, ctx, r.router, r.seq);
        r.router.process();
        notes.count = 0;
    };
    while (r.clock.ppqAt(r.clock.block) < 5.0)
        tick();
    CHECK(take.mode == mode);
    CHECK_FALSE(take.running);
    REQUIRE(notes.add({2, 5, 63, 84, true, 41}));
    tick();
    REQUIRE(take.running);
    const double end = 4.0 * (1 + (1 << (mode - 2)));
    CHECK(take.end == end);
    while (r.clock.ppqAt(r.clock.block) < end - 0.01)
        tick();
    CHECK(take.mode == mode);
    while (r.clock.ppqAt(r.clock.block) < end + 0.02)
        tick();
    CHECK(take.mode == 0);
    CHECK(r.seq.armed());
    REQUIRE(notes.add({2, 5, 65, 98, true, 42}));
    tick();
    CHECK(routes.generated_[0].route == 3);
    CHECK(r.events.of(engine::EngineEvent::Kind::RecordedHit).size() == 1);
    CHECK(r.events.of(engine::EngineEvent::Kind::RecordedLength).size() == 1);
}
