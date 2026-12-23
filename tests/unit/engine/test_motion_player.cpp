// The motion lanes in the engine (engine/mod/MotionPlayer): compiling a pattern's lanes, linear / stepped evaluation,
// the playhead against the pattern start, the Motion Override in the matrix and its release.
#include "base/rt/RealtimeContract.h"
#include "engine/mod/MotionPlayer.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>
#include <utility>

using engine::mod::buildMotion;
using engine::mod::destroyMotion;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::MotionPlayer;
using engine::mod::MotionSet;
using params::ParamId;

namespace
{
struct SetDeleter
{
    void operator() (const MotionSet* s) const noexcept { destroyMotion(s); }
};
using SetPtr = std::unique_ptr<const MotionSet, SetDeleter>;

model::MotionLane lane(const char* key, int pattern, std::initializer_list<model::MotionPoint> pts)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = pattern;
    l.points = pts;
    return l;
}

std::unique_ptr<model::Scene> sceneWithLanes()
{
    auto s = std::make_unique<model::Scene>();
    s->patterns[0].length = 16; // lint-ok: a 16-step pattern
    // track 2: volume 0 at step 0 → 127 at step 8 (unsorted on purpose), a lane of pattern 1, an unknown key
    s->tracks[2].motion.push_back(lane("track.volume", 0, {{8.0, 127.0, {}}, {0.0, 0.0, {}}}));
    s->tracks[2].motion.push_back(lane("track.pan", 1, {{0.0, 64.0, {}}}));
    s->tracks[2].motion.push_back(lane("no.such.key", 0, {{0.0, 1.0, {}}}));
    // track 5: an Enum lane (steps)
    s->tracks[5].motion.push_back(lane("lfo.shape", 0, {{0.0, 0.0, {}}, {4.0, 3.0, {}}}));
    return s;
}

engine::BlockContext playingAt(double ppq)
{
    engine::BlockContext c;
    c.playing = true;
    c.ppqStart = ppq;
    c.ppqEnd = ppq + 0.01;
    return c;
}
} // namespace

TEST_CASE("motion.build", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    CHECK(set->length == 16); // lint-ok: the pattern length
    REQUIRE(set->lanes.size() == 2); // the pattern-1 lane and the unknown key are not played
    const auto& vol = set->lanes[0];
    CHECK(vol.track == 2);
    CHECK(vol.dest == ParamId::TrackVolume);
    CHECK_FALSE(vol.stepped);
    REQUIRE(vol.points.size() == 2);
    CHECK(vol.points[0].step == 0.0f); // sorted
    CHECK(vol.points[1].value01 == Catch::Approx(1.0));
    CHECK(set->lanes[1].stepped); // the Enum destination

    CHECK(buildMotion(*scene, 2) == nullptr); // no lane
    model::Scene empty;
    CHECK(buildMotion(empty, 0) == nullptr);
}

TEST_CASE("motion.evaluate", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    const auto& vol = set->lanes[0];
    CHECK(engine::mod::motionValueAt(vol, -1.0) == Catch::Approx(0.0));
    CHECK(engine::mod::motionValueAt(vol, 4.0) == Catch::Approx(0.5));
    CHECK(engine::mod::motionValueAt(vol, 12.0) == Catch::Approx(1.0)); // held after the last point
    const auto& shape = set->lanes[1];
    const float at4 = engine::mod::motionValueAt(shape, 4.0);
    CHECK(engine::mod::motionValueAt(shape, 3.9) == Catch::Approx(0.0)); // stepped: no ramp
    CHECK(at4 > 0.0f);
}

TEST_CASE("motion.player", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    timing.patternStartPpq = 8.0;

    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(8.0 + 1.0), timing, matrix); // 4 steps into the pattern
    }
    CHECK(player.playheadSteps() == Catch::Approx(4.0));
    CHECK(player.published() == 2);
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5));
    CHECK(matrix.value(2, ParamId::TrackVolume).hasOverride);

    // The playhead wraps at the pattern's length: 16 + 2 steps → step 2.
    player.process(playingAt(8.0 + 4.5), timing, matrix);
    CHECK(player.playheadSteps() == Catch::Approx(2.0));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.25));

    // The strip's Override beats the recording.
    matrix.set(2, ParamId::TrackVolume, ModSource::Ribbon, engine::mod::ModKind::Override, 0.9f);
    CHECK(matrix.value(2, ParamId::TrackVolume).override01 == Catch::Approx(0.9));
    matrix.clear(2, ParamId::TrackVolume, ModSource::Ribbon);

    // Stop: everything released.
    engine::BlockContext stopped;
    player.process(stopped, timing, matrix);
    CHECK(player.published() == 0);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));
    CHECK_FALSE(matrix.modulated(5, ParamId::LfoShape));

    // Another pattern without lanes: released too.
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 2);
    timing.pattern = 3;
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 0);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));

    // Pre-count plays no motion.
    timing.pattern = 0;
    timing.preCount = true;
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 0);
}

TEST_CASE("motion.plugins: a plug-in parameter's lane plays in its own units, beside the matrix", "[engine][motion]")
{
    const auto plugin = [](const char* key, int pattern, double low, double high, bool stepped,
                           std::initializer_list<model::MotionPoint> pts) {
        auto l = lane(key, pattern, pts);
        l.low = low;
        l.high = high;
        l.stepped = stepped;
        return l;
    };
    auto scene = sceneWithLanes(); // track 2: VOLUME, track 5: LFO SHAPE
    scene->tracks[2].motion.push_back(plugin("plugin:-1:test.pad:2", 0, -5.0, 5.0, false, {{8.0, 5.0, {}}, {0.0, -5.0, {}}}));
    scene->tracks[2].motion.push_back(plugin("plugin:1:lv2:urn:x:gain", 0, 0.0, 3.0, true, {{0.0, 1.0, {}}, {4.0, 3.0, {}}}));
    scene->tracks[9].motion.push_back(plugin("plugin:-1:test.pad:2", 1, 0.0, 1.0, false, {{0.0, 1.0, {}}}));
    scene->tracks[9].motion.push_back(plugin("plugin:-1:test.pad:7", 0, 1.0, 1.0, false, {{0.0, 1.0, {}}})); // no range
    scene->tracks[9].motion.push_back(plugin("plugin:-1:test.pad", 0, 0.0, 1.0, false, {{0.0, 1.0, {}}}));   // damaged
    auto off = plugin("plugin:-1:test.pad:3", 0, 0.0, 1.0, false, {{0.0, 1.0, {}}});
    off.enabled = false;
    scene->tracks[9].motion.push_back(off);
    SetPtr set {buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    CHECK(set->lanes.size() == 2);
    REQUIRE(set->plugins.size() == 2);
    CHECK(set->plugins[0].target == base::RouteTarget {base::routeToken("test.pad"), 0, 2, -1, -5.0, 5.0});
    CHECK(set->plugins[1].target ==
          base::RouteTarget {base::routeToken("lv2:urn:x"), base::routeToken("gain"), UINT32_MAX, 1, 0.0, 3.0});

    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    const auto play = [&](double ppq) {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(ppq), timing, matrix);
    };
    CHECK(player.pluginMask() == 0);
    play(0.5); // step 2
    CHECK(player.pluginMask() == 1u << 2);
    CHECK(player.pluginLanes(9).empty());
    auto lanes = player.pluginLanes(2);
    REQUIRE(lanes.size() == 2);
    CHECK(lanes[0].target == set->plugins[0].target);
    CHECK(lanes[0].value == Catch::Approx(-2.5));
    CHECK(lanes[1].value == 1.0); // stepped: no ramp
    CHECK(player.published() == 2); // the app's own lanes, as before
    play(1.0);
    CHECK(player.pluginLanes(2)[0].value == Catch::Approx(0.0).margin(1e-6));
    CHECK(player.pluginLanes(2)[1].value == 3.0);
    play(4.25); // the next pass, step 1
    CHECK(player.pluginLanes(2)[0].value == Catch::Approx(-3.75));

    // The block after it stops still names the track, so that its plug-ins get their own values back; then nothing.
    player.process(engine::BlockContext {}, timing, matrix);
    CHECK(player.pluginMask() == 1u << 2);
    CHECK(player.pluginLanes(2).empty());
    player.process(engine::BlockContext {}, timing, matrix);
    CHECK(player.pluginMask() == 0);
    play(1.0);
    timing.pattern = 1; // a pattern without a lane of its own here
    play(1.0);
    CHECK(player.pluginMask() == 1u << 2);
    CHECK(player.pluginLanes(2).empty());
    play(1.0);
    CHECK(player.pluginMask() == 0);
    timing.pattern = 0;

    // A track exchange moves the instances before the block's lanes are played: the one to release is on track 6 now.
    play(1.0);
    player.exchangeTracks(0, 2, 5, true);
    CHECK(player.pluginMask() == 1u << 5);
    player.install(0, 0, nullptr);
}

TEST_CASE("motion.plugins: a stepped lane holds its last value until its first point", "[engine][motion]")
{
    // A button pressed at step 5 that sprang back: nothing at the pattern's start, a press at step 5.
    const std::array<engine::mod::MotionPoint, 2> press {{{5.0f, 1.0f}, {5.125f, 0.0f}}};
    CHECK(engine::mod::pluginMotionAt(press, true, 0.0) == 0.0f);
    CHECK(engine::mod::pluginMotionAt(press, true, 4.99) == 0.0f);
    CHECK(engine::mod::pluginMotionAt(press, true, 5.0) == 1.0f);
    CHECK(engine::mod::pluginMotionAt(press, true, 5.2) == 0.0f);
    CHECK(engine::mod::pluginMotionAt(press, true, 15.9) == 0.0f);
    CHECK(engine::mod::pluginMotionAt(press, false, 0.0) == 1.0f); // a knob: its first value, as every other lane
    CHECK(engine::mod::pluginMotionAt({}, true, 1.0) == 0.0f);

    auto scene = std::make_unique<model::Scene>();
    scene->patterns[0].length = 16; // lint-ok: a 16-step pattern
    auto l = lane("plugin:-1:test.pad:3", 0, {{5.0, 1.0, {}}, {5.125, 0.0, {}}});
    l.low = 0.0;
    l.high = 3.0;
    l.stepped = true;
    scene->tracks[2].motion.push_back(l);
    SetPtr set {buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    for (const auto& [ppq, value] : {std::pair {0.0, 0.0}, {1.26, 1.0}, {1.5, 0.0}, {4.0, 0.0}, {5.26, 1.0}})
    {
        CAPTURE(ppq);
        player.process(playingAt(ppq), timing, matrix);
        REQUIRE(player.pluginLanes(2).size() == 1);
        CHECK(player.pluginLanes(2)[0].value == value);
    }
    player.install(0, 0, nullptr);
}

TEST_CASE("motion.plugins: a track plays as many plug-in lanes as it records, and no more", "[engine][motion]")
{
    model::Scene scene;
    for (int t : {1, 15})
        for (int id = 0; id < base::kPluginLanes + 3; ++id) // a project written elsewhere
        {
            const auto key = "plugin:-1:test.pad:" + std::to_string(id);
            scene.tracks[static_cast<std::size_t>(t)].motion.push_back(lane(key.c_str(), 0, {{0.0, id / 100.0, {}}}));
        }
    SetPtr set {buildMotion(scene, 0)};
    REQUIRE(set != nullptr);
    CHECK(set->plugins.size() == 2 * base::kPluginLanes);
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(0.0), timing, matrix);
    }
    CHECK(player.pluginMask() == (1u << 1 | 1u << 15));
    for (int t : {1, 15})
    {
        const auto lanes = player.pluginLanes(t);
        REQUIRE(lanes.size() == base::kPluginLanes);
        for (std::size_t k = 0; k < lanes.size(); ++k)
            CHECK(lanes[k].value == Catch::Approx(static_cast<double>(k) / 100.0).margin(1e-6));
    }
    player.install(0, 0, nullptr);
}

TEST_CASE("motion.live: a lane being recorded rests while the move goes on", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;

    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix); // step 4
    }
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5));

    player.setLive(2, ParamId::TrackVolume, true, 0);
    CHECK(player.live(2, ParamId::TrackVolume, 0));
    CHECK_FALSE(player.live(3, ParamId::TrackVolume, 0));
    CHECK_FALSE(player.live(2, ParamId::TrackVolume, 1)); // another scene's
    player.process(playingAt(1.0), timing, matrix);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume)); // released: the knob is heard
    CHECK(player.published() == 1);                       // the other lane plays on
    CHECK(matrix.modulated(5, ParamId::LfoShape));

    player.setLive(2, ParamId::TrackVolume, true, 0); // twice: one slot
    player.setLive(2, ParamId::TrackVolume, false, 0);
    CHECK_FALSE(player.live(2, ParamId::TrackVolume, 0));
    player.process(playingAt(1.0), timing, matrix);
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5));
    CHECK(player.published() == 2);
}

TEST_CASE("motion.midi: a MIDI row's lane is kept for the MIDI stage, not put in the matrix", "[engine][motion]")
{
    model::Scene scene;
    scene.patterns[0].length = 16; // lint-ok: a 16-step pattern
    scene.tracks[4].motion.push_back(lane("midi.cc2.p1", 0, {{0.0, 0.0, {}}, {8.0, 100.0, {}}}));
    scene.tracks[4].motion.push_back(lane("midi.pitchBend", 0, {{0.0, -8192.0, {}}}));
    SetPtr set {buildMotion(scene, 0)};
    REQUIRE(set != nullptr);
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix); // step 4: halfway up the CC
    }
    int v = -1;
    REQUIRE(player.midiValue(4, ParamId::Cc2P1Value, v));
    CHECK(v == 50);
    REQUIRE(player.midiValue(4, ParamId::MidiPitchBend, v));
    CHECK(v == -8192);
    CHECK_FALSE(player.midiValue(4, ParamId::Cc2P2Value, v));
    CHECK_FALSE(player.midiValue(3, ParamId::Cc2P1Value, v));
    CHECK_FALSE(matrix.modulated(4, ParamId::Cc2P1Value)); // no matrix slot spent
    CHECK(player.published() == 0);

    player.setLive(4, ParamId::Cc2P1Value, true, 0); // being recorded: the knob's own value goes out
    player.process(playingAt(1.0), timing, matrix);
    CHECK_FALSE(player.midiValue(4, ParamId::Cc2P1Value, v));
    player.setLive(4, ParamId::Cc2P1Value, false, 0);
    player.process(engine::BlockContext {}, timing, matrix); // stopped: none
    CHECK_FALSE(player.midiValue(4, ParamId::MidiPitchBend, v));
    CHECK(engine::mod::midiMotionRow(ParamId::TrackVolume) == -1);
    CHECK(engine::mod::midiMotionRow(ParamId::Cc4P6Value) == engine::mod::kMidiMotionRows - 1);
}

TEST_CASE("motion.takeOver: a lane taken over with REC off rests until its pass ends", "[engine][motion]")
{
    auto scene = sceneWithLanes(); // pattern 0: 16 steps = 4 quarters a pass
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    timing.patternStartPpq = 4.0; // the second pass: [4, 8)

    player.setTaken(2, ParamId::TrackVolume, true);
    CHECK(player.taken(2, ParamId::TrackVolume));
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(5.0), timing, matrix); // step 4 of the pass it was taken in
    }
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume)); // the knob is heard
    CHECK(matrix.modulated(5, ParamId::LfoShape));          // the track's other lanes play on
    player.setTaken(2, ParamId::TrackVolume, true);          // turned again in that pass: still until its end
    player.process(playingAt(7.9), timing, matrix);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));

    timing.patternStartPpq = 8.0; // the next pass: the lane plays again
    player.process(playingAt(9.0), timing, matrix);
    CHECK_FALSE(player.taken(2, ParamId::TrackVolume));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5));

    // STOP ends it too, and so does the message thread (the pass it saw ended first).
    player.setTaken(2, ParamId::TrackVolume, true);
    player.process(playingAt(9.0), timing, matrix);
    player.process(engine::BlockContext {}, timing, matrix);
    CHECK_FALSE(player.taken(2, ParamId::TrackVolume));
    player.setTaken(2, ParamId::TrackVolume, true);
    player.setTaken(2, ParamId::TrackVolume, false);
    player.process(playingAt(9.0), timing, matrix);
    CHECK(matrix.modulated(2, ParamId::TrackVolume));

    // A MIDI row taken over sends nothing from its lane (the knob's value goes out with the next trigger).
    model::Scene midi;
    midi.tracks[4].motion.push_back(lane("midi.cc2.p1", 0, {{0.0, 64.0, {}}}));
    SetPtr midiSet {buildMotion(midi, 0)};
    player.install(0, 0, midiSet.get());
    player.setTaken(4, ParamId::Cc2P1Value, true);
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.midiRows(4) == 0u);
    player.install(0, 0, nullptr);
}

TEST_CASE("motion.midi: in the block of a pass start a MIDI row takes the lane's value at that start", "[engine][motion]")
{
    model::Scene scene;
    scene.patterns[0].length = 16; // lint-ok: a 16-step pattern (4 quarters)
    scene.tracks[4].motion.push_back(lane("midi.cc2.p1", 0, {{0.0, 0.0, {}}, {16.0, 127.0, {}}}));
    SetPtr set {buildMotion(scene, 0)};
    REQUIRE(set != nullptr);
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    const auto cc2At = [&](double ppq) {
        {
            base::rt::ScopedRealtimeThread rt;
            player.process(playingAt(ppq), timing, matrix);
        }
        int v = -1;
        REQUIRE(player.midiValue(4, ParamId::Cc2P1Value, v));
        return v;
    };
    CHECK(cc2At(3.0) == 95);  // mid-pass: the lane where the block starts
    CHECK(cc2At(3.995) == 0); // the wrap is inside the block: step 1's value, not the end's
    timing.patternStartPpq = 8.0; // a switch's boundary ahead of the block start: the new pass's first value
    CHECK(cc2At(7.995) == 0);
}

TEST_CASE("motion.midi: a seam inside the block (a frozen pattern's pass start) counts as a pass start for MIDI rows",
          "[engine][motion][freeze]")
{
    // Two passes of an 8-step lane rising 0 → 127, frozen into one 16-step pass: a seam at step 8 (127, then 0).
    model::Scene scene;
    scene.patterns[0].length = 16; // lint-ok: a 16-step pattern (4 quarters)
    scene.tracks[4].motion.push_back(
        lane("midi.cc2.p1", 0, {{0.0, 0.0, {}}, {8.0, 127.0, {}}, {8.0, 0.0, {}}, {16.0, 127.0, {}}}));
    SetPtr set {buildMotion(scene, 0)};
    REQUIRE(set != nullptr);
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    const auto cc2At = [&](double ppq) {
        {
            base::rt::ScopedRealtimeThread rt;
            player.process(playingAt(ppq), timing, matrix);
        }
        int v = -1;
        REQUIRE(player.midiValue(4, ParamId::Cc2P1Value, v));
        return v;
    };
    CHECK(cc2At(1.0) == 64);    // mid-pass: the lane where the block starts
    CHECK(cc2At(1.985) == 126); // the block ends before the seam
    CHECK(cc2At(1.995) == 0);   // the seam is inside the block: the second pass's first value, as the source's step 1
    CHECK(cc2At(2.0) == 0);     // the block starts on it
    CHECK(cc2At(3.995) == 0);   // the pattern's own wrap, as before
}

TEST_CASE("motion.exchange: a take-over that comes with the exchange, before a block placed it, moves too",
          "[engine][motion][track-exchange]")
{
    MotionPlayer player;
    player.setTaken(2, ParamId::TrackVolume, true); // the same drain as the exchange, in scene 4
    player.exchangeTracks(3, 2, 5, true);
    CHECK(player.taken(5, ParamId::TrackVolume));
    CHECK_FALSE(player.taken(2, ParamId::TrackVolume));
}

TEST_CASE("motion.exchange: a lane being recorded or taken over, and the MIDI rows, move with their track",
          "[engine][motion][track-exchange]")
{
    auto scene = sceneWithLanes(); // track 2: VOLUME, track 5: LFO SHAPE
    scene->tracks[4].motion.push_back(lane("midi.cc2.p1", 0, {{0.0, 64.0, {}}}));
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    player.setLive(2, ParamId::TrackVolume, true, 0); // recording: the knob is heard
    player.setTaken(5, ParamId::LfoShape, true);   // taken over with REC off
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix);
    }
    int v = -1;
    REQUIRE(player.midiValue(4, ParamId::Cc2P1Value, v));

    // Engine::exchangeTracks swaps tracks 2 and 5, then 4 and 1; the scene's new sets carry the lanes.
    player.exchangeTracks(0, 2, 5, true);
    matrix.exchangeTracks(2, 5);
    player.exchangeTracks(0, 4, 1, true);
    matrix.exchangeTracks(4, 1);
    CHECK(player.live(5, ParamId::TrackVolume, 0));
    CHECK_FALSE(player.live(2, ParamId::TrackVolume, 0));
    CHECK(player.taken(2, ParamId::LfoShape));
    CHECK_FALSE(player.taken(5, ParamId::LfoShape));
    REQUIRE(player.midiValue(1, ParamId::Cc2P1Value, v)); // the MIDI stage reads it on the track's new lane
    CHECK(v == 64);
    CHECK_FALSE(player.midiValue(4, ParamId::Cc2P1Value, v));

    std::swap(scene->tracks[2], scene->tracks[5]);
    std::swap(scene->tracks[4], scene->tracks[1]);
    SetPtr swapped {buildMotion(*scene, 0)};
    player.install(0, 0, swapped.get());
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.5), timing, matrix); // the same pass
    }
    CHECK_FALSE(matrix.modulated(5, ParamId::TrackVolume)); // still recording where it moved
    CHECK_FALSE(matrix.modulated(2, ParamId::LfoShape));    // still taken over where it moved
    player.setLive(5, ParamId::TrackVolume, false, 0);      // the recorder ends the move on the track's new lane
    player.process(playingAt(1.6), timing, matrix);
    CHECK(matrix.modulated(5, ParamId::TrackVolume));
    player.install(0, 0, nullptr);
}

TEST_CASE("motion.exchange: a lane being recorded rests in its own scene; an exchange moves only that scene's",
          "[engine][motion][track-exchange]")
{
    auto scene = sceneWithLanes(); // track 2: VOLUME, track 5: LFO SHAPE
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing; // scene 1 (index 0) plays
    player.setLive(2, ParamId::TrackVolume, true, 1); // a move recording in scene 2
    player.setLive(2, ParamId::TrackPan, true, 0);    // ... and one in scene 1
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix);
    }
    CHECK(matrix.modulated(2, ParamId::TrackVolume)); // scene 2's move: this scene's lane plays

    player.exchangeTracks(1, 2, 5, false); // scene 2 swaps while scene 1 plays
    CHECK(player.live(5, ParamId::TrackVolume, 1));
    CHECK_FALSE(player.live(2, ParamId::TrackVolume, 1));
    CHECK(player.live(2, ParamId::TrackPan, 0)); // scene 1's stays
    CHECK_FALSE(player.live(5, ParamId::TrackPan, 0));
    CHECK(matrix.modulated(2, ParamId::TrackVolume)); // nothing of the current scene moved
    player.setLive(5, ParamId::TrackVolume, false, 1); // the recorder ends it where it moved: nothing is left behind
    CHECK_FALSE(player.live(5, ParamId::TrackVolume, 1));
    CHECK_FALSE(player.live(2, ParamId::TrackVolume, 1));

    player.setLive(2, ParamId::TrackVolume, true, 1);
    player.exchangeTracks(0, 2, 5, true); // scene 1 swaps: scene 2's move stays where it is
    CHECK(player.live(2, ParamId::TrackVolume, 1));
    CHECK(player.live(5, ParamId::TrackPan, 0));
    CHECK_FALSE(player.live(2, ParamId::TrackPan, 0));

    for (int k = 0; k < MotionPlayer::kMaxLive; ++k) // track 7 full of scene 3's
        player.setLive(7, static_cast<ParamId>(k), true, 2);
    player.setLive(6, ParamId::TrackVolume, true, 1);
    player.exchangeTracks(1, 6, 7, false); // no room on 7: that one plays on
    CHECK_FALSE(player.live(7, ParamId::TrackVolume, 1));
    CHECK_FALSE(player.live(6, ParamId::TrackVolume, 1));
    CHECK(player.live(7, static_cast<ParamId>(0), 2));
    player.install(0, 0, nullptr);
}
