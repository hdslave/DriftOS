// domain/FxEdits and domain/SampleEdits: effect type changes remember and restore the settings per type (FX-006/007),
// take the slot kind's defaults (FX-092), refuse types the slot cannot hold; SYNC converts the time knobs (FX-073);
// a sample load adds the pool entry and sets the region in one undo step, unload clears the id.
#include "domain/FrameOps.h"
#include "domain/FxEdits.h"
#include "domain/Performer.h"
#include "domain/SampleEdits.h"
#include "domain/SceneOps.h"
#include "domain/SliceEdits.h"

#include "base/FxSlot.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/EnvTime.h"
#include "model/Mode2000.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <optional>

using model::EffectType;

TEST_CASE("domain: FX type changes keep per-type memory, defaults and the slot kind's rules", "[domain]")
{
    edit::CommandBus bus;
    const auto& fx1 = bus.project().scenes[2].tracks[4].insertFx[0];
    REQUIRE(domain::selectFxType(bus, 0, 2, 4, EffectType::InsertDelay));
    CHECK(fx1.type == EffectType::InsertDelay);
    CHECK(fx1.params[1] == Catch::Approx(0.7)); // the delay's FEEDBACK default (FX-092)
    REQUIRE(domain::setFxKnob(bus, 0, 2, 4, 1, 0.3));
    REQUIRE(domain::selectFxType(bus, 0, 2, 4, EffectType::Chorus));
    CHECK(fx1.memory.size() == 1);
    REQUIRE(domain::selectFxType(bus, 0, 2, 4, EffectType::InsertDelay));
    CHECK(fx1.params[1] == Catch::Approx(0.3)); // FX-006
    CHECK_FALSE(domain::selectFxType(bus, 0, 2, 4, EffectType::SendDelay)); // a bus effect on an insert
    constexpr int send = static_cast<int>(base::FxSlot::Send), master = static_cast<int>(base::FxSlot::Master);
    REQUIRE(domain::selectFxType(bus, send, 2, 0, EffectType::InsertDelay));
    CHECK(bus.project().scenes[2].sendFx.type == EffectType::InsertDelay);
    REQUIRE(domain::selectFxType(bus, 0, 2, 4, EffectType::Ducker));
    CHECK(fx1.type1 == 4); // FX-1262: the new Ducker's SOURCE is its own track

    REQUIRE(domain::setFxBypass(bus, master, 2, 0, true));
    CHECK(bus.project().scenes[2].masterFx.bypass);
    const auto before = bus.project().scenes[2].tracks[4].insertFx[0];
    REQUIRE(domain::selectFxType(bus, 0, 2, 4, EffectType::Off));
    CHECK(fx1.params == std::array<double, 6> {}); // FX-091
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[2].tracks[4].insertFx[0] == before);
}

TEST_CASE("domain: SYNC converts at the tempo the scene plays at", "[domain][scene-bpm]")
{
    const auto synced = [](std::optional<double> own, bool ignoreSceneBpm)
    {
        auto p = model::newProject();
        p->settings.tempo = 120.0;
        p->scenes[0].bpm = own;
        edit::CommandBus bus(std::move(p));
        REQUIRE(domain::selectFxType(bus, 1, 0, 0, EffectType::InsertDelay));
        REQUIRE(domain::setFxOption(bus, 1, 0, 0, "sync", 1, ignoreSceneBpm));
        return bus.project().scenes[0].tracks[0].insertFx[1].params;
    };
    const auto at120 = synced({}, false);
    CHECK(synced(60.0, true) == at120);
    CHECK_FALSE(synced(60.0, false) == at120);
}

TEST_CASE("domain: SYNC moves the delay time to the sync grid and back", "[domain]")
{
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 1, 0, 0, EffectType::InsertDelay));
    const auto& fx2 = bus.project().scenes[0].tracks[0].insertFx[1];
    const double free = fx2.params[0];
    REQUIRE(domain::setFxOption(bus, 1, 0, 0, "sync", 1));
    CHECK(fx2.sync);
    CHECK(fx2.params[0] != Catch::Approx(free));
    CHECK(domain::fxOptionValue(fx2, "sync") == 1);
    CHECK_FALSE(domain::setFxOption(bus, 1, 0, 0, "unknownOption", 1));
}

TEST_CASE("a device can move in the rack while keeping its stable parameter address", "[device-rack]")
{
    edit::CommandBus bus;
    constexpr int fx1 = static_cast<int>(base::FxSlot::Fx1), fx6 = static_cast<int>(base::FxSlot::Fx6);
    REQUIRE(domain::selectFxType(bus, fx1, 0, 0, EffectType::Chorus));
    REQUIRE(domain::selectFxType(bus, fx6, 0, 0, EffectType::InsertDelay));
    REQUIRE(domain::setFxKnob(bus, fx6, 0, 0, 1, 0.3));
    const auto& track = bus.project().scenes[0].tracks[0];
    // Empty places between the two devices are skipped: FX6 trades places with FX1, and the chain closes up.
    REQUIRE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx6, -1));
    CHECK(track.insertOrder == base::InsertOrder{5, 0, 1, 2, 3, 4});
    CHECK(track.insertFx[5].params[1] == Catch::Approx(0.3));
    CHECK(track.insertFx[4].type == EffectType::Off);
    CHECK_FALSE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx6, -1)); // already first
    CHECK_FALSE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx1, 1));  // last device: nothing but empty places behind it
    CHECK_FALSE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx3, -1)); // an empty place does not move
    REQUIRE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx6, 1));
    CHECK(track.insertOrder == base::InsertOrder{0, 5, 1, 2, 3, 4});
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(track.insertOrder == base::kDefaultInsertOrder);
    CHECK(track.insertFx[5].type == EffectType::InsertDelay);
}

TEST_CASE("a placed device closes up the empty places it passes", "[device-rack]")
{
    edit::CommandBus bus;
    // An SP-16 APP project with FX1 OFF and FX2, FX3 set: the empty first place stays until a device moves.
    REQUIRE(domain::selectFxType(bus, static_cast<int>(base::FxSlot::Fx2), 0, 0, EffectType::Chorus));
    REQUIRE(domain::selectFxType(bus, static_cast<int>(base::FxSlot::Fx3), 0, 0, EffectType::InsertDelay));
    const auto& track = bus.project().scenes[0].tracks[0];
    CHECK(track.insertOrder == base::kDefaultInsertOrder);
    REQUIRE(domain::placeFxDevice(bus, 0, 0, base::FxSlot::Fx3, base::FxSlot::Fx1)); // FX3 dropped on the empty first place
    CHECK(track.insertOrder == base::InsertOrder{2, 1, 0, 3, 4, 5});
    CHECK_FALSE(domain::placeFxDevice(bus, 0, 0, base::FxSlot::Fx1, base::FxSlot::Fx2)); // an empty place is not a device
    REQUIRE(domain::placeFxDevice(bus, 0, 0, base::FxSlot::Fx2, base::FxSlot::Fx3));
    CHECK(track.insertOrder == base::InsertOrder{1, 2, 0, 3, 4, 5});
    CHECK_FALSE(domain::placeFxDevice(bus, 0, 0, base::FxSlot::Fx2, base::FxSlot::Fx2));
    // FX3 dropped on the empty place after it: the chain closes up as it was, so no edit (and no undo step) is made.
    CHECK_FALSE(domain::placeFxDevice(bus, 0, 0, base::FxSlot::Fx3, base::FxSlot::Fx1));
    CHECK(track.insertOrder == base::InsertOrder{1, 2, 0, 3, 4, 5});
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(track.insertOrder == base::kDefaultInsertOrder);
}

TEST_CASE("a DECK track's chain takes three devices", "[device-rack][deck]")
{
    edit::CommandBus bus;
    const auto slot = [](int unit) { return static_cast<int>(base::insertFxSlot(unit)); };
    const auto type = [&](int unit) { return domain::fxSlotOf(bus.project(), slot(unit), 0, 1).type; };
    for (int unit = 1; unit < 6; ++unit) // FX1 stays empty: five devices
        REQUIRE(domain::selectFxType(bus, slot(unit), 0, 1, model::EffectType::Reverb));
    const auto before = bus.project().scenes[0].tracks[1].insertOrder;

    int lanes = 0, devices = 0;
    REQUIRE(bus.execute(domain::scenes::changeTrackType(bus.project(), 0, 1, static_cast<double>(model::TrackType::Deck),
                                                        lanes, &devices)));
    CHECK(devices == 2);
    const auto& t = bus.project().scenes[0].tracks[1];
    CHECK(t.type == model::TrackType::Deck);
    for (int unit = 1; unit < 4; ++unit)
        CHECK(type(unit) == model::EffectType::Reverb);
    CHECK(type(4) == model::EffectType::Off);
    CHECK(type(5) == model::EffectType::Off);
    CHECK_FALSE(domain::selectFxType(bus, slot(0), 0, 1, model::EffectType::Reverb)); // it is behind the three
    CHECK_FALSE(domain::selectFxType(bus, slot(4), 0, 1, model::EffectType::Reverb));
    REQUIRE(domain::selectFxType(bus, slot(2), 0, 1, model::EffectType::Off));
    CHECK(domain::selectFxType(bus, slot(2), 0, 1, model::EffectType::Reverb)); // one out, one in

    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo()); // the type: every device is back
    CHECK(bus.project().scenes[0].tracks[1].type == model::TrackType::Sample);
    CHECK(bus.project().scenes[0].tracks[1].insertOrder == before);
    for (int unit = 1; unit < 6; ++unit)
        CHECK(type(unit) == model::EffectType::Reverb);
}

TEST_CASE("SEND's and MASTER's devices move as a track's do, each on its own chain", "[device-rack][bus-order]")
{
    using base::FxSlot;
    edit::CommandBus bus;
    const auto device = [&](FxSlot slot, EffectType type) {
        REQUIRE(domain::selectFxType(bus, static_cast<int>(slot), 2, 0, type));
    };
    device(FxSlot::Send, EffectType::Reverb);
    device(FxSlot::Send2, EffectType::SendDelay);
    device(FxSlot::Master, EffectType::Compressor);
    device(FxSlot::Master3, EffectType::Distortion); // MASTER 2 stays empty
    device(FxSlot::Master6, EffectType::Limiter);
    device(FxSlot::Fx1, EffectType::Chorus);
    REQUIRE(domain::setFxKnob(bus, static_cast<int>(FxSlot::Master3), 2, 0, 1, 0.3));
    const auto before = bus.project();
    const auto& scene = bus.project().scenes[2];
    const auto sameDevices = [&] {
        return scene.sendFx == before.scenes[2].sendFx && scene.sendFxExtra == before.scenes[2].sendFxExtra &&
               scene.masterFx == before.scenes[2].masterFx && scene.masterFxExtra == before.scenes[2].masterFxExtra;
    };

    REQUIRE(domain::moveFxDevice(bus, 2, 0, FxSlot::Send, 1));
    CHECK(scene.sendOrder == base::SendOrder{1, 0, 2, 3});
    CHECK(scene.masterOrder == base::kDefaultMasterOrder);
    CHECK_FALSE(domain::moveFxDevice(bus, 2, 0, FxSlot::Send, 1)); // last: only empty places behind it

    CHECK_FALSE(domain::placeFxDevice(bus, 2, 0, FxSlot::Master3, FxSlot::Master3)); // its own place: the gap stays too
    // Past the empty MASTER 2, which goes behind the devices.
    REQUIRE(domain::moveFxDevice(bus, 2, 0, FxSlot::Master3, -1));
    CHECK(scene.masterOrder == base::MasterOrder{2, 0, 5, 1, 3, 4});
    REQUIRE(domain::placeFxDevice(bus, 2, 0, FxSlot::Master6, FxSlot::Master3));
    CHECK(scene.masterOrder == base::MasterOrder{5, 2, 0, 1, 3, 4});
    CHECK(sameDevices());
    CHECK(scene.tracks[0].insertOrder == base::kDefaultInsertOrder);
    CHECK(bus.project().scenes[0].masterOrder == base::kDefaultMasterOrder);

    CHECK_FALSE(domain::placeFxDevice(bus, 2, 0, FxSlot::Master, FxSlot::Send));
    CHECK_FALSE(domain::placeFxDevice(bus, 2, 0, FxSlot::Fx1, FxSlot::Master));
    CHECK_FALSE(domain::placeFxDevice(bus, 2, 0, FxSlot::Send, FxSlot::Fx2));
    CHECK_FALSE(domain::moveFxDevice(bus, 2, 0, FxSlot::Master2, -1)); // an empty place does not move

    REQUIRE(bus.undo());
    CHECK(scene.masterOrder == base::MasterOrder{2, 0, 5, 1, 3, 4});
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == before);
    REQUIRE(bus.redo());
    REQUIRE(bus.redo());
    CHECK(scene.sendOrder == base::SendOrder{1, 0, 2, 3});
    CHECK(scene.masterOrder == base::MasterOrder{2, 0, 5, 1, 3, 4});
}

TEST_CASE("domain: a sample load and unload are one undo step each", "[domain]")
{
    edit::CommandBus bus;
    domain::SampleLoad load;
    load.ref = {"sha256:abc", "$Lib/Samples/kick.wav", "kick", {}};
    load.frames = 1000;
    load.loopStart = 200;
    load.resetSlices = true;
    const_cast<model::Project&>(bus.project()).scenes[0].tracks[1].slices.gridCount = 4;
    const_cast<model::Project&>(bus.project()).scenes[0].tracks[1].slices.sounds = {{.reverse = true}};
    REQUIRE(domain::assignSample(bus, 0, 1, load));
    CHECK(bus.project().scenes[0].tracks[1].slices.sounds.empty()); // new material
    const auto& pb = bus.project().scenes[0].tracks[1].playback;
    CHECK(pb.sample == "sha256:abc");
    CHECK(pb.length == 1000);
    CHECK(pb.loopStart == 200);
    CHECK(bus.project().samples.size() == 1);
    CHECK(bus.project().scenes[0].tracks[1].slices.gridCount == 16);
    CHECK_FALSE(domain::assignSample(bus, 0, 1, load)); // already so
    REQUIRE(domain::assignSample(bus, 0, 2, load));      // a second track: the pool keeps one entry
    CHECK(bus.project().samples.size() == 1);
    REQUIRE(domain::unloadSample(bus, 0, 1));
    CHECK(pb.sample.empty());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().samples.empty());
    CHECK(bus.project().scenes[0].tracks[1].slices.gridCount == 4);
}

TEST_CASE("domain: a DECK track's song is one undo step, and only a DECK track takes one", "[domain][deck]")
{
    edit::CommandBus bus;
    const model::SampleRef a {"song:a", "$Lib/Samples/a.mp3", "a", {}}, b {"song:b", "$Lib/Samples/b.flac", "b", {}};
    CHECK_FALSE(domain::assignSong(bus, 0, 5, a)); // a SAMPLE track
    auto& track = const_cast<model::Project&>(bus.project()).scenes[0].tracks[5];
    track.type = model::TrackType::Deck;
    REQUIRE(domain::assignSong(bus, 0, 5, a));
    CHECK(track.deck.song == "song:a");
    CHECK(bus.project().samples.size() == 1);
    CHECK_FALSE(domain::assignSong(bus, 0, 5, a)); // already so
    REQUIRE(domain::assignSong(bus, 0, 5, b));
    CHECK(bus.project().samples.size() == 2);
    REQUIRE(domain::assignSong(bus, 0, 5, {})); // off the deck; the pool keeps it, as for samples
    CHECK(track.deck.song.empty());
    REQUIRE(bus.undo());
    CHECK(track.deck.song == "song:b");
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(track.deck.song.empty());
    CHECK(bus.project().samples.empty());
    CHECK_FALSE(bus.canUndo());

    // The same song from another place: only the place changes, for every track that has it.
    REQUIRE(domain::assignSong(bus, 0, 5, a));
    track.deck.cue = 700, track.deck.tempo = 2;
    const auto deck = track.deck;
    REQUIRE(domain::assignSong(bus, 0, 5, {"song:a", "$USB/a.mp3", "a", {}}));
    CHECK(track.deck == deck);
    REQUIRE(bus.project().samples.size() == 1);
    CHECK(bus.project().samples[0].path == "$USB/a.mp3");
    REQUIRE(bus.undo());
    CHECK(bus.project().samples[0].path == a.path);
}

TEST_CASE("domain: steps, colors and AREA follow a track's slices to the ones they became", "[domain][sample][chop]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& track = scene.tracks[1];
    track.slices.gridCount = 40;
    track.slices.colours = {7, 3, -1, 5};
    track.slices.windowOffset = 2;
    track.slices.padOffset = 20;
    const auto step = [&](int pattern, int at, model::LockSlot slot, double value) {
        const edit::StepAt where {base::SceneIndex {0}, base::PatternIndex {pattern}, base::TrackIndex {1}, at};
        REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(where, slot, edit::SetStepLock::Lock {value})));
    };
    step(0, 0, model::LockSlot::Slice, 3);
    step(2, 5, model::LockSlot::Slice, 1);
    step(2, 6, model::LockSlot::Slice, 39); // led nowhere: keeps its number
    step(2, 7, model::LockSlot::Slice, 0);
    step(2, 8, model::LockSlot::Pitch, 3); // no slice number
    const auto before = scene;
    const auto value = [&](int pattern, int at) {
        for (const auto& lock : scene.patterns[static_cast<std::size_t>(pattern)].locks)
            if (lock.track == 1 && lock.step == at)
                return lock.value;
        return -1.0;
    };

    domain::TrackSampleLoad load {.track = 1, .sample = {}, .slices = model::SliceSettings {}};
    load.sample.ref = {"sha256:chain", "$Lib/Samples/chain.wav", "chain", {}};
    load.sample.frames = 1000;
    load.sample.sourceBpm = 97.0;
    load.slices->gridCount = 34;
    load.follow.assign(40, -1);
    load.follow[0] = 1, load.follow[1] = 1, load.follow[2] = 2, load.follow[3] = 4; // 1 and 2 became one
    REQUIRE(domain::assignTrackSamples(bus, 0, std::array {load}, "LOAD TO TRACK"));
    CHECK(track.playback.sourceBpm == 97.0);
    CHECK(track.slices.gridCount == 34);
    CHECK(track.slices.colours == std::vector<std::int64_t> {-1, 7, -1, -1, 5});
    CHECK(track.slices.windowOffset == 2);
    CHECK(track.slices.padOffset == 18); // the last sixteen of 34
    CHECK(value(0, 0) == 4);
    CHECK(value(2, 5) == 1);
    CHECK(value(2, 6) == 39);
    CHECK(value(2, 7) == 1);
    CHECK(value(2, 8) == 3);
    REQUIRE(bus.undo());
    CHECK(scene == before);
}

TEST_CASE("domain: trimming rebases playback, slice starts and region locks together", "[domain][sample]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& tr = scene.tracks[0];
    auto& pat = scene.patterns[0];
    tr.playback.sample = "original";
    tr.playback.start = 300;
    tr.playback.length = 450;
    tr.playback.loopStart = 410;
    tr.slices.gridCount = 4;
    tr.slices.sounds = {{.pitchCents = 1}, {.pitchCents = 2}, {.pitchCents = 3}, {.pitchCents = 4}};
    const auto sounds = tr.slices.sounds;
    pat.setLock({0, 0, model::LockSlot::Start, 420, model::LockChange::Hold});
    pat.setLock({1, 0, model::LockSlot::Slice, 2});
    pat.setLock({2, 0, model::LockSlot::Start, 750, model::LockChange::Hold});
    pat.setLock({3, 0, model::LockSlot::LoopStart, 900});
    pat.setLock({1, 1, model::LockSlot::Start, 420});
    domain::SampleLoad load;
    load.ref = {"trim", "$Lib/Recordings/trim.wav", "trim", {}};
    load.frames = 450;
    REQUIRE(domain::assignTrimmedSample(bus, 0, 0, load, 300, 1000));
    CHECK(tr.playback.sample == "trim");
    CHECK(tr.playback.start == 0);
    CHECK(tr.playback.loopStart == 110);
    const auto points = domain::slice::slicePoints(tr.slices, 450);
    REQUIRE(points.count == 2);
    CHECK(points.start(0) == 0);
    CHECK(points.start(1) == 200);
    CHECK(tr.slices.sounds == std::vector {sounds[1], sounds[2]});
    CHECK(pat.lock(0, 0, model::LockSlot::Start)->value == 120);
    CHECK(pat.lock(0, 0, model::LockSlot::Start)->change == model::LockChange::Hold);
    CHECK(pat.lock(1, 0, model::LockSlot::Slice)->value == 1);
    CHECK(pat.lock(1, 1, model::LockSlot::Start)->value == 420);
    CHECK(pat.lock(2, 0, model::LockSlot::Start) == nullptr);
    CHECK(pat.lock(3, 0, model::LockSlot::LoopStart) == nullptr);
    REQUIRE(bus.undo());
    CHECK(tr.playback.sample == "original");
    CHECK(tr.slices.gridCount == 4);
    CHECK(tr.slices.sounds == sounds);
    REQUIRE(pat.lock(2, 0, model::LockSlot::Start));
    CHECK(pat.lock(2, 0, model::LockSlot::Start)->value == 750);
    CHECK(pat.lock(2, 0, model::LockSlot::Start)->change == model::LockChange::Hold);
    CHECK(pat.lock(0, 0, model::LockSlot::Start)->value == 420);
}

TEST_CASE("domain: an edited sample keeps the region; DISCARD restores playback and slices", "[domain]")
{
    edit::CommandBus bus;
    auto& tr = const_cast<model::Project&>(bus.project()).scenes[2].tracks[4];
    tr.playback.sample = "old";
    tr.playback.start = 100;
    tr.playback.length = 500;
    tr.playback.loopStart = 150;
    tr.slices.gridCount = 8;
    const auto playback = tr.playback;
    const auto slices = tr.slices;

    domain::SampleLoad load;
    load.ref = {"new", "$Lib/Recordings/x.wav", "x", {}};
    load.frames = 400; // shorter: the region is clamped
    load.keepRegion = true;
    REQUIRE(domain::assignSample(bus, 2, 4, load));
    CHECK(tr.playback.sample == "new");
    CHECK(tr.playback.start == 100);
    CHECK(tr.playback.length == 300);
    CHECK(tr.playback.loopStart == 150);
    CHECK(tr.slices.gridCount == 8);

    load.ref.id = "take";
    load.keepRegion = false;
    load.resetSlices = true;
    REQUIRE(domain::assignSample(bus, 2, 4, load));
    CHECK(tr.slices.gridCount == 16);
    REQUIRE(domain::restoreSample(bus, 2, 4, playback, slices, "DISCARD RECORDING"));
    CHECK(tr.playback == playback);
    CHECK(tr.slices == slices);
    CHECK_FALSE(domain::restoreSample(bus, 2, 4, playback, slices, "DISCARD RECORDING"));
    REQUIRE(bus.undo());
    CHECK(tr.playback.sample == "take");
}

TEST_CASE("domain: a region goes to other tracks without copying the sample, in one undo step", "[domain][sample][chop]")
{
    edit::CommandBus bus;
    domain::SampleLoad load;
    load.ref = {.id = "loop", .path = "$Lib/loop.wav", .name = "loop"};
    load.frames = 48000;
    REQUIRE(domain::assignSample(bus, 0, 0, load));
    auto& tracks = const_cast<model::Project&>(bus.project()).scenes[0].tracks;
    tracks[0].playback.pitchCents = 300;
    tracks[0].playback.reverse = true;
    tracks[0].playback.loop = true;
    tracks[4].slices.gridCount = 8;
    tracks[5].type = model::TrackType::Midi;
    const auto before = tracks[4];

    const domain::RegionSend send {4, 1000, 2500};
    REQUIRE(domain::sendRegions(bus, 0, 0, {&send, 1}, "SLICE TO PAD"));
    const auto& got = tracks[4].playback;
    CHECK(got.sample == "loop");
    CHECK(got.start == 1000);
    CHECK(got.length == 2500);
    CHECK(got.pitchCents == 300);
    CHECK(got.reverse);
    CHECK_FALSE(got.loop); // a slice is a one-shot
    CHECK(tracks[4].slices.gridCount == 16);
    CHECK(bus.project().samples.size() == 1); // the same pool sample
    REQUIRE(bus.undo());
    CHECK(tracks[4].playback == before.playback);
    CHECK(tracks[4].slices == before.slices);

    const domain::RegionSend onMidi {5, 0, 100}, onItself {0, 0, 100};
    CHECK_FALSE(domain::sendRegions(bus, 0, 0, {&onMidi, 1}, "SLICE TO PAD"));
    CHECK_FALSE(domain::sendRegions(bus, 0, 0, {&onItself, 1}, "SLICE TO PAD"));
    const std::array<domain::RegionSend, 2> partly {{{6, 0, 100}, {5, 100, 100}}};
    CHECK_FALSE(domain::sendRegions(bus, 0, 0, partly, "SLICES TO PADS")); // all of them or none
    CHECK(tracks[6].playback.sample.empty());
    CHECK_FALSE(domain::sendRegions(bus, 0, 9, {&send, 1}, "SLICE TO PAD")); // no sample there to send
}

TEST_CASE("domain: a slice copied to a pad takes its own sound along", "[domain][sample][chop][slice-sound]")
{
    edit::CommandBus bus;
    domain::SampleLoad load;
    load.ref = {.id = "loop", .path = "$Lib/loop.wav", .name = "loop"};
    load.frames = 48000;
    REQUIRE(domain::assignSample(bus, 0, 0, load));
    auto& project = const_cast<model::Project&>(bus.project());
    auto& tracks = project.scenes[0].tracks;
    tracks[0].playback.pitchCents = 300;
    tracks[0].playback.reverse = true;
    const auto send = [&](model::SliceSound sound) {
        const domain::RegionSend one {4, 1000, 2500, sound};
        return domain::sendRegions(bus, 0, 0, {&one, 1}, "SLICE TO PAD");
    };
    // How loud the pad plays, in dB.
    const auto level = [&](const model::Track& t) {
        const int v = t.ampEnv.volume;
        const float gain = t.ampEnv.bypass ? 1.0f : project.settings.mode2000 ? static_cast<float>(model::mode2000::value(v)) / 100.0f
                                                                              : model::ampenv::velocityGain(v);
        return 20.0 * std::log10(static_cast<double>(gain));
    };
    const auto before = tracks[4];

    REQUIRE(send({.reverse = true, .pitchCents = -500, .levelTenths = -60}));
    CHECK_FALSE(tracks[4].playback.reverse); // turned around twice
    CHECK(tracks[4].playback.pitchCents == -200);
    CHECK(level(tracks[4]) == Catch::Approx(-6.0).margin(0.1));
    CHECK(tracks[4].slices == model::SliceSettings {}); // its sound is the track's now, not a slice's on top
    CHECK(tracks[4].volume == before.volume);           // the mixer is the user's
    REQUIRE(bus.undo());
    CHECK(tracks[4] == before);

    SECTION("PITCH stops at the track's range")
    {
        REQUIRE(send({.pitchCents = 2400}));
        CHECK(tracks[4].playback.pitchCents == 2400);
        CHECK(tracks[4].playback.reverse);
    }
    SECTION("the pad is as loud as the slice is on its own track, whatever was copied there before")
    {
        tracks[0].ampEnv.volume = 100;
        project.settings.mode2000 = GENERATE(false, true);
        CAPTURE(project.settings.mode2000);
        REQUIRE(send({.levelTenths = -60}));
        const auto steps = bus.history().undoDepth();
        REQUIRE(send({.levelTenths = -60})); // there already, and not quieter still
        CHECK(bus.history().undoDepth() == steps);
        CHECK(level(tracks[4]) == Catch::Approx(level(tracks[0]) - 6.0).margin(0.15));
        REQUIRE(send({}));
        CHECK(tracks[4].ampEnv.volume == 100);
    }
    SECTION("a LEVEL past full velocity is left out")
    {
        tracks[4].ampEnv.volume = 90;
        CHECK_FALSE(domain::levelFits(project, 0, 0, 4, 10));
        REQUIRE(send({.levelTenths = 10}));
        CHECK(tracks[4].ampEnv.volume == 127);
        tracks[0].ampEnv.volume = 64; // room above it
        CHECK(domain::levelFits(project, 0, 0, 4, 10));
        REQUIRE(send({.levelTenths = 10}));
        CHECK(level(tracks[4]) == Catch::Approx(level(tracks[0]) + 1.0).margin(0.1));
    }
    SECTION("a bypassed envelope has no level to set")
    {
        tracks[4].ampEnv.bypass = true;
        CHECK_FALSE(domain::levelFits(project, 0, 0, 4, -60));
        CHECK(domain::levelFits(project, 0, 0, 4, 0));
        tracks[0].ampEnv.volume = 64; // quieter than the bypassed pad would play it
        CHECK_FALSE(domain::levelFits(project, 0, 0, 4, 0));
        tracks[0].ampEnv.bypass = true;
        CHECK(domain::levelFits(project, 0, 0, 4, 0));
        tracks[0].ampEnv = before.ampEnv;
        REQUIRE(send({.levelTenths = -60}));
        CHECK(tracks[4].ampEnv == [&] { auto e = before.ampEnv; e.bypass = true; return e; }());
        tracks[4].ampEnv.bypass = false;
        tracks[0].ampEnv.bypass = true; // the source at full level
        tracks[0].ampEnv.volume = 5;
        REQUIRE(send({.levelTenths = -60}));
        CHECK(level(tracks[4]) == Catch::Approx(-6.0).margin(0.1));
    }
    SECTION("the quietest LEVEL is not silence")
    {
        tracks[0].ampEnv.volume = 20;
        REQUIRE(send({.levelTenths = -600}));
        CHECK(tracks[4].ampEnv.volume == 1);
    }
    SECTION("a plain selection leaves the envelope alone")
    {
        tracks[4].ampEnv.volume = 90;
        const domain::RegionSend selection {4, 1000, 2500};
        REQUIRE(domain::sendRegions(bus, 0, 0, {&selection, 1}, "SELECTION TO PAD"));
        CHECK(tracks[4].ampEnv.volume == 90);
        CHECK(tracks[4].playback.reverse);
        CHECK(tracks[4].playback.pitchCents == 300);
    }
}

TEST_CASE("domain: FX knobs use real labels, per-knob subkeys, round-trip cancel, and gesture batches", "[domain]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    REQUIRE(domain::selectFxType(bus, 0, 0, 0, EffectType::InsertDelay));
    bus.checkpoint();

    REQUIRE(domain::setFxKnob(bus, 0, 0, 0, 1, 0.3));
    CHECK(bus.undoLabel() == "FEEDBACK");
    now += 100;
    REQUIRE(domain::setFxKnob(bus, 0, 0, 0, 1, 0.2));
    CHECK(bus.history().undoDepth() == 2); // SELECT + coalesced FEEDBACK

    now += 100;
    const double origMix = bus.project().scenes[0].tracks[0].insertFx[0].params[5];
    REQUIRE(domain::setFxKnob(bus, 0, 0, 0, 5, 0.8)); // different knob -> separate step
    CHECK(bus.undoLabel() == "MIX RATIO");
    CHECK(bus.history().undoDepth() == 3);

    now += 100;
    REQUIRE(domain::setFxKnob(bus, 0, 0, 0, 5, origMix)); // round-trip cancels MIX entry
    CHECK(bus.history().undoDepth() == 2);
    CHECK(bus.undoLabel() == "FEEDBACK");

    REQUIRE(domain::selectFxType(bus, 0, 0, 0, EffectType::ParametricEq2));
    const double origF = bus.project().scenes[0].tracks[0].insertFx[0].params[0];
    const double origG = bus.project().scenes[0].tracks[0].insertFx[0].params[1];
    bus.checkpoint();
    const domain::FxKnobEdit d1[] = {{0, 0.2}, {1, 0.8}};
    const domain::FxKnobEdit d2[] = {{0, 0.3}, {1, 0.7}};
    REQUIRE(domain::setFxKnobs(bus, 0, 0, 0, d1, 42, "EQ"));
    now += 1500;
    REQUIRE(domain::setFxKnobs(bus, 0, 0, 0, d2, 42, "EQ"));
    CHECK(bus.undoLabel() == "EQ");
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].params[0] == origF);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].params[1] == origG);
    CHECK_FALSE(bus.dirty());
}

TEST_CASE("domain: pattern length, master key, and AFS coalesce cleanly", "[domain]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    bus.checkpoint();

    domain::Performer perf(bus, nullptr);
    REQUIRE(perf.setPatternLength(0, 0, 32));
    now += 200;
    REQUIRE(perf.setPatternLength(0, 0, 64));
    CHECK(bus.history().undoDepth() == 1);
    CHECK(bus.undoLabel() == "PATTERN LENGTH");
    now += 200;
    REQUIRE(perf.setPatternLength(0, 0, 16));
    CHECK(bus.history().undoDepth() == 0);
    CHECK_FALSE(bus.dirty());

    auto& p = const_cast<model::Project&>(bus.project());
    p.scenes[0].tracks[0].padScale.type = 1; // Major
    p.scenes[0].tracks[0].masterKeyFollow = 0; // Auto
    REQUIRE(bus.execute(domain::frame::setMasterKey(bus.project(), 1))); // C MAJ
    now += 200;
    REQUIRE(bus.execute(domain::frame::setMasterKey(bus.project(), 2))); // C MIN (or next key)
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project().settings.masterKey == 0);
    CHECK(bus.project().scenes[0].tracks[0].padScale.type == 1);

    model::AfsSettings a = domain::frame::afsOf(bus.project(), 0);
    a.sendTrack = 0;
    a.routeMode = model::AfsRouteMode::Pre;
    REQUIRE(bus.execute(domain::frame::setAfs(bus.project(), 0, a, true)));
    now += 200;
    a.sendTrack = 2;
    REQUIRE(bus.execute(domain::frame::setAfs(bus.project(), 0, a, true)));
    CHECK(bus.history().undoDepth() == 1);
    a.enabled = ! a.enabled;
    REQUIRE(bus.execute(domain::frame::setAfs(bus.project(), 0, a, false)));
    CHECK(bus.history().undoDepth() == 2); // toggle stays separate
}

TEST_CASE("Paul Stretch scales loop, slice and lock positions in one undo", "[domain][sample][paulstretch]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    auto& tr = scene.tracks[0];
    auto& pat = scene.patterns[0];
    tr.playback.sample = "original";
    tr.playback.stretch = model::StretchMode::MasterTempo;
    tr.playback.loopStart = 400;
    tr.slices.gridCount = 4;
    tr.slices.grids = {1, 300, domain::slice::kAddedTag, 350};
    tr.slices.colours = {2, 3, 4, 5, 6};
    tr.slices.sounds = {{}, {.levelTenths = -10}, {}, {.reverse = true}, {.pitchCents = 5}};
    const auto slices = tr.slices;
    domain::SampleLoad load;
    load.ref = {"stretched", "$Lib/Recordings/long.wav", "long", {}};
    pat.setLock({0, 0, model::LockSlot::Start, 200});
    pat.setLock({1, 0, model::LockSlot::LoopStart, 400});
    pat.setLock({2, 0, model::LockSlot::Length, 80});
    pat.setLock({3, 0, model::LockSlot::Length, static_cast<double>(model::playback::kWholeSample)});
    pat.setLock({4, 0, model::LockSlot::Slice, 3});
    pat.setLock({5, 0, model::LockSlot::Start, 700});
    SECTION("whole sample keeps editable grid and added points")
    {
        load.frames = 2000;
        REQUIRE(domain::assignStretchedSample(bus, 0, 0, load, 0, 1000, 1000));
        CHECK(tr.slices.gridCount == 4);
        CHECK(tr.slices.grids == std::vector<std::int64_t>{1, 600, domain::slice::kAddedTag, 700});
        CHECK(tr.slices.colours == slices.colours);
        CHECK(tr.slices.sounds == slices.sounds);
        CHECK(tr.playback.loopStart == 800);
        CHECK(pat.lock(0, 0, model::LockSlot::Start)->value == 400);
        CHECK(pat.lock(2, 0, model::LockSlot::Length)->value == 160);
    }
    SECTION("partial selection rebases points, pad area and lock indices")
    {
        tr.slices.padOffset = 1;
        tr.playback.start = 320;
        tr.playback.length = 380;
        load.frames = 1140;
        REQUIRE(domain::assignStretchedSample(bus, 0, 0, load, 320, 380, 1000));
        CHECK(tr.playback.start == 0);
        CHECK(tr.playback.loopStart == 240);
        CHECK(tr.playback.length == 1140);
        const auto points = domain::slice::slicePoints(tr.slices, load.frames);
        REQUIRE(points.count == 3);
        CHECK(points.start(1) == 90);
        CHECK(points.start(2) == 540);
        CHECK(tr.slices.padOffset == 0);
        CHECK(tr.slices.colours == std::vector<std::int64_t>{3, 4, 5});
        CHECK(tr.slices.sounds == std::vector {slices.sounds[1], slices.sounds[2], slices.sounds[3]});
        CHECK(pat.lock(0, 0, model::LockSlot::Start)->value == 0);
        CHECK(pat.lock(1, 0, model::LockSlot::LoopStart)->value == 240);
        CHECK(pat.lock(2, 0, model::LockSlot::Length)->value == 240);
        CHECK(pat.lock(4, 0, model::LockSlot::Slice)->value == 2);
        CHECK_FALSE(pat.lock(5, 0, model::LockSlot::Start));
    }
    CHECK(tr.playback.stretch == model::StretchMode::Off);
    CHECK(pat.lock(3, 0, model::LockSlot::Length)->value == static_cast<double>(model::playback::kWholeSample));
    REQUIRE(bus.undo());
    CHECK(tr.playback.sample == "original");
    CHECK(tr.playback.stretch == model::StretchMode::MasterTempo);
    CHECK(tr.slices.grids == slices.grids);
    CHECK(pat.lock(5, 0, model::LockSlot::Start)->value == 700);
}
