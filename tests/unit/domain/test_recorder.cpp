// domain::Recorder: the engine's recorded hits and erased steps written into the pattern, one recording pass = one
// undo step labelled RECORD (EDT-U3), closed by STOP or REC off; end to end through a real engine (SEQ-013/041/046).
#include "domain/Recorder.h"

#include "base/rt/RealtimeContract.h"
#include "domain/NoteSteps.h"
#include "domain/Performer.h"
#include "domain/SceneOps.h"
#include "domain/StepEdits.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/notes/NoteRouter.h"
#include "engine/notes/TrackSettings.h"
#include "engine/sources/InstrumentSource.h"
#include "model/DrumPads.h"
#include "model/PluginMotion.h"
#include "model/Project.h"
#include "model/Scales.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
engine::EngineEvent hit(int track, int step, int velocity, int offset = 0)
{
    engine::EngineEvent e;
    e.kind = engine::EngineEvent::Kind::RecordedHit;
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(step);
    e.value = static_cast<std::int16_t>(velocity);
    e.offset48 = static_cast<std::int8_t>(offset);
    return e;
}

const model::StepCell& cell(const edit::CommandBus& bus, int s, int p, int t, int step)
{
    return bus.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)]
        .cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
}
} // namespace

TEST_CASE("recorded hits and erased steps land in the pattern; a pass is one undo step")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);
    CHECK(rec.onEvent(hit(2, 4, 90, 60), 1, 3));
    CHECK(rec.passOpen());
    CHECK(rec.onEvent(hit(2, 8, 0), 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Full);
    CHECK(cell(bus, 1, 3, 2, 4).velocity == 90);
    CHECK(cell(bus, 1, 3, 2, 4).offset == 47); // clamped to the cell's range
    CHECK(cell(bus, 1, 3, 2, 8).velocity == 1);
    engine::EngineEvent erase;
    erase.kind = engine::EngineEvent::Kind::ErasedStep;
    erase.track = 2;
    erase.step = 4;
    CHECK(rec.onEvent(erase, 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Off);
    engine::EngineEvent other;
    other.kind = engine::EngineEvent::Kind::SwitchDone;
    CHECK_FALSE(rec.onEvent(other, 1, 3));

    rec.update(true, true);
    CHECK(rec.passOpen());
    rec.update(true, false); // STOP ends the pass
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(perf.undoRecordingPass()); // SHIFT + REC
    CHECK(cell(bus, 1, 3, 2, 8).trig == model::Trig::Off);
    CHECK(rec.recorded() == 2);
    CHECK(rec.erased() == 1);
}

TEST_CASE("motion gestures record into one pattern and undo together", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    CHECK_FALSE(rec.recordMotion(0, 1, 3, "track.pan", 1.2, -23));
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackMotionRec, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {3}), 1.0)));
    REQUIRE(rec.recordMotion(0, 1, 3, "track.pan", 1.2, -23));
    REQUIRE(rec.recordMotion(0, 1, 3, "track.pan", 1.24, -24));
    REQUIRE(rec.recordMotion(0, 1, 3, "track.pan", 1.26, 79));
    const auto& lanes = bus.project().scenes[0].tracks[3].motion;
    REQUIRE(lanes.size() == 1);
    CHECK(lanes[0].pattern == 1);
    REQUIRE(lanes[0].points.size() == 2);
    CHECK(lanes[0].points[0].position == 1.125);
    CHECK(lanes[0].points[0].value == -24);
    CHECK(lanes[0].points[1].position == 1.25);
    CHECK(lanes[0].points[1].value == 64);
    rec.update(false, true);
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(bus.undo());
    CHECK(lanes.empty());
}

TEST_CASE("a pitched hit on a sample track locks PITCH to what was heard (SEQ-041)")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch,
                                                 base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 2.0));
    auto e = hit(0, 0, 100);
    e.pitched = true;
    e.semitones = 5;
    rec.onEvent(e, 0, 0);
    const auto* lock = bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Pitch);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(7.0));
}

TEST_CASE("a SLICE-mode pad's hit locks SLICE to the slice it played; a plain hit leaves SLICE alone")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    auto e = hit(0, 4, 100);
    e.slice = 9; // slice 10
    rec.onEvent(e, 0, 0);
    const auto& pattern = bus.project().scenes[0].patterns[0];
    const auto* lock = pattern.lock(4, 0, model::LockSlot::Slice);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(9.0));
    rec.onEvent(hit(0, 6, 100), 0, 0);
    CHECK(pattern.lock(6, 0, model::LockSlot::Slice) == nullptr);
    rec.update(false, false);
    REQUIRE(bus.undo()); // the pass is one undo step, its SLICE locks included
    CHECK(pattern.lock(4, 0, model::LockSlot::Slice) == nullptr);
}

namespace
{
struct LiveRig
{
    std::unique_ptr<engine::Engine> eng = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*eng};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    domain::Recorder rec {bus};
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(
        engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));

    void run(int blocks)
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        perf.observeOwnTranspose(f.ownTranspose);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    }
};
} // namespace

TEST_CASE("PAD STARTS SEQ: the first hit while stopped and armed starts the transport and lands on step 1 (SEQ-047)")
{
    LiveRig r;
    r.eng->sequencer().setPadStartsSequence(true); // the project setting (ParamApply), set before the first block
    r.perf.toggleRecArm();
    r.run(2);
    REQUIRE_FALSE(r.eng->transport().playing());
    r.perf.padPress(3, 100);
    r.run(2);
    CHECK(r.eng->transport().playing());
    r.perf.padRelease(3);
    r.run(static_cast<int>(domain::Performer::kSettleBlocks)); // the performer adopts the start made by the engine
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    CHECK(r.rec.recorded() == 1);
    CHECK(cell(r.bus, 0, 0, 3, 0).trig == model::Trig::Full);
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
}

TEST_CASE("end to end: REC armed + PLAY, a pad hit is recorded into the current pattern")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*eng);
    edit::CommandBus bus;
    domain::Performer perf(bus, &bridge);
    domain::Recorder rec(bus);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    };
    perf.toggleRecArm();
    perf.play();
    run(8);
    REQUIRE(eng->transport().playing());
    perf.padPress(6, 100);
    run(2);
    perf.padRelease(6);
    run(2);
    CHECK(rec.recorded() == 1);
    int found = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        found += cell(bus, 0, 0, 6, s).trig == model::Trig::Full ? 1 : 0;
    CHECK(found == 1);
    perf.stop();
    run(1);
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
}

TEST_CASE("end to end: REC keeps soft and hard PLUGIN pad hits with either VELOCITY setting", "[velocity]")
{
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = model::TrackType::Plugin;
    REQUIRE(track.ampEnv.velocitySensitive);
    SECTION("default") {}
    SECTION("fixed playback") { track.ampEnv.velocitySensitive = false; }
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    r.bus.replaceProject(std::move(project));
    r.eng->transport().setTempo(120.0);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);
    for (int velocity : {32, 114})
    {
        r.perf.padPress(3, velocity);
        r.run(2);
        r.perf.padRelease(3);
        r.run(86); // about one step at 120 BPM
    }
    r.perf.stop();
    r.run(1);
    std::vector<int> recorded;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        const auto& step = cell(r.bus, 0, 0, 3, s);
        if (step.trig == model::Trig::Full)
            recorded.push_back(step.velocity);
    }
    CHECK(recorded == std::vector<int> {32, 114});
}

// ---- MIDI IN keys on MIDI / AS-1 tracks (origin kOriginMidi): the step's chord, velocity and LENGTH ----
namespace
{
engine::EngineEvent key(int track, int step, int velocity, int semitones, int offset = 0)
{
    auto e = hit(track, step, velocity, offset);
    e.origin = engine::EngineEvent::kOriginMidi;
    e.pitched = true;
    e.semitones = static_cast<std::int8_t>(semitones);
    e.scene = 0;
    e.pattern = 0;
    return e;
}
engine::EngineEvent released(int track, int step, float steps)
{
    engine::EngineEvent e;
    e.kind = engine::EngineEvent::Kind::RecordedLength;
    e.origin = engine::EngineEvent::kOriginMidi;
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(step);
    e.scene = 0;
    e.pattern = 0;
    e.amount = steps;
    return e;
}
const model::StepLock* lockOf(const edit::CommandBus& bus, int t, int step, model::LockSlot slot)
{
    return bus.project().scenes[0].patterns[0].lock(step, t, slot);
}
double lockValue(const edit::CommandBus& bus, int t, int step, model::LockSlot slot)
{
    const auto* l = lockOf(bus, t, step, slot);
    return l != nullptr ? l->value : -1000.0;
}
} // namespace

TEST_CASE("MIDI IN keys on a MIDI track: the keys of one step are its chord, loudest velocity, longest hold",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = model::TrackType::Midi;
    scene.tracks[2].midi.notes[0] = 48; // NOTE
    scene.tracks[2].seq.transpose = 2;  // TRANSPOSE: playback adds it to the step, so it is taken off
    auto& before = scene.patterns[0];   // what step 5 played before the take
    before.cells[2][4] = {model::Trig::Full, 60, 0, 0};
    before.setLock({4, 2, LockSlot::MidiLength, 8.0});
    before.setLock({4, 2, LockSlot::Note2, 5.0});
    before.setLock({4, 2, LockSlot::Note4, 9.0});
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);

    REQUIRE(rec.onEvent(key(2, 4, 80, 4, 2), 0, 0)); // E: the first key replaces the step's notes and LENGTH
    REQUIRE(rec.onEvent(key(2, 4, 100, 0, 3), 0, 0)); // C
    REQUIRE(rec.onEvent(key(2, 4, 90, 7), 0, 0));     // G
    const auto& c = cell(bus, 0, 0, 2, 4);
    CHECK(c.trig == model::Trig::Full);
    CHECK(c.velocity == 100);
    CHECK(c.offset == 2); // the first key's timing
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 46.0); // 48 + 0 − 2
    CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 4.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note3) == 7.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 0.0); // OFF
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiVelocity) == 100.0);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiLength) == nullptr); // the track's LENGTH until a key is released

    CHECK(rec.onEvent(released(2, 4, 1.9f), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 2.0); // quarter steps
    CHECK(rec.onEvent(released(2, 4, 0.6f), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 2.0); // the longest key
    CHECK(rec.onEvent(released(2, 7, 1.0f), 0, 0));          // a step this take did not record
    CHECK(lockOf(bus, 2, 7, LockSlot::MidiLength) == nullptr);

    REQUIRE(rec.onEvent(key(2, 4, 50, 12), 0, 0)); // a fourth key
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 12.0);
    for (const int offset : {14, 15, 17, 19})
        REQUIRE(rec.onEvent(key(2, 4, 95, offset), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::Note8) == 19.0);
    REQUIRE(rec.onEvent(key(2, 4, 120, 21), 0, 0)); // ninth replaces the softest
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 14.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note8) == 21.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiVelocity) == 120.0);
    REQUIRE(rec.onEvent(key(2, 4, 30, -5), 0, 0)); // softer than all eight
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 46.0);
    CHECK(rec.recorded() == 9);

    rec.update(true, false); // STOP: the pass closes
    CHECK(rec.onEvent(released(2, 4, 6.0f), 0, 0)); // a key released after it: nothing to write
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 2.0);
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(perf.undoRecordingPass()); // SHIFT + REC: the step as it was
    CHECK(cell(bus, 0, 0, 2, 4).velocity == 60);
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 8.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 5.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 9.0);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiNote) == nullptr);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiVelocity) == nullptr);
}

TEST_CASE("MIDI IN keys outside NOTE's range (0–119) are not recorded", "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    project->scenes[0].tracks[2].type = model::TrackType::Midi;
    project->scenes[0].tracks[2].midi.notes[0] = 60;
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(key(2, 4, 90, 65), 0, 0)); // key 125: NOTE 125
    REQUIRE(rec.onEvent(key(2, 5, 90, -61), 0, 0)); // NOTE −1
    CHECK(rec.recorded() == 0);
    CHECK(cell(bus, 0, 0, 2, 4).trig == model::Trig::Off);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiNote) == nullptr);
    CHECK(lockOf(bus, 2, 5, LockSlot::MidiNote) == nullptr);
    REQUIRE(rec.onEvent(key(2, 4, 90, 59), 0, 0)); // NOTE 119: the top one fits
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 119.0);
    CHECK(rec.recorded() == 1);
}

TEST_CASE("MIDI IN keys on an AS-1 track keep the latest key; on a sample track they stay a pitched hit",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    project->scenes[0].tracks[1].type = model::TrackType::As1;
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(key(1, 0, 90, 0), 0, 0));
    REQUIRE(rec.onEvent(key(1, 0, 70, 5), 0, 0));
    CHECK(lockValue(bus, 1, 0, LockSlot::MidiNote) == 65.0);
    CHECK(lockValue(bus, 1, 0, LockSlot::MidiVelocity) == 70.0);
    CHECK(lockOf(bus, 1, 0, LockSlot::Note2) == nullptr); // mono: no chord
    REQUIRE(rec.onEvent(key(0, 0, 90, 5), 0, 0));         // track 1 is a SAMPLE track
    CHECK(lockValue(bus, 0, 0, LockSlot::Pitch) == 5.0);
    CHECK(lockOf(bus, 0, 0, LockSlot::MidiNote) == nullptr);
}

TEST_CASE("end to end: REC + PLAY, a chord from MIDI IN on a MIDI track is recorded with its length, one undo",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    LiveRig r;
    auto project = model::newProject();
    project->scenes[0].tracks[1].type = model::TrackType::Midi;
    r.bus.replaceProject(std::move(project));
    r.eng->router().setTrackParam(0, 1, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    r.eng->sequencer().setGateSteps(0, 1, 1.0f);
    const auto key = [&](int note, int velocity) {
        engine::midi_rt::MidiInEvent m;
        m.size = 3;
        m.bytes = {static_cast<std::uint8_t>(velocity > 0 ? 0x91 : 0x81), static_cast<std::uint8_t>(note),
                   static_cast<std::uint8_t>(velocity)}; // CH2: track 2's IN channel
        r.eng->midi().injectAt(m, static_cast<double>(r.eng->blocks() * engine::kBlockFrames + 1));
    };
    r.eng->transport().setTempo(120.0);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);
    REQUIRE(r.eng->transport().playing());
    key(60, 100);
    key(64, 80);
    key(67, 90);
    r.run(2);
    r.run(170); // about two steps at 120 BPM
    key(60, 0);
    key(64, 0);
    key(67, 0);
    r.run(2);
    CHECK(r.rec.recorded() == 3);
    int step = -1;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        if (cell(r.bus, 0, 0, 1, s).trig == model::Trig::Full)
            step = step < 0 ? s : 100;
    REQUIRE(step >= 0);
    REQUIRE(step < base::kStepsPerPattern);
    const auto& keys = r.bus.project().scenes[0].patterns[0].midiNotes;
    REQUIRE(keys.size() == 3);
    CHECK(keys[0].pitch == 60);
    CHECK(keys[1].pitch == 64);
    CHECK(keys[2].pitch == 67);
    CHECK(keys[0].velocity == 100);
    CHECK(keys[1].velocity == 80);
    CHECK(keys[2].velocity == 90);
    for (const auto& note : keys)
        CHECK(std::abs(note.length - 240) <= 2);
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
    REQUIRE(r.perf.undoRecordingPass());
    CHECK(cell(r.bus, 0, 0, 1, step).trig == model::Trig::Off);
    CHECK(lockOf(r.bus, 1, step, LockSlot::MidiNote) == nullptr);
    CHECK(lockOf(r.bus, 1, step, LockSlot::MidiLength) == nullptr);
}

// ---- MOTION RECORD moves (Recorder::motionMove / motionFrame) ----
namespace
{
using Points = std::vector<std::pair<double, double>>; // (position in steps, value) in the lane's list order

void armMotion(edit::CommandBus& bus, int track, bool on = true)
{
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackMotionRec, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {track}), on ? 1.0 : 0.0)));
}

// Pattern 1 of scene 0 began at the transport's start; `step` is the position being heard.
domain::MotionClock heard(double step)
{
    return domain::MotionClock {0, 1, step * 0.25, 0.0}; // lint-ok: quarters per step
}

Points points(const edit::CommandBus& bus, int track, std::string_view key, int pattern = 1)
{
    Points out;
    for (const auto& lane : bus.project().scenes[0].tracks[static_cast<std::size_t>(track)].motion)
        if (lane.param == key && lane.pattern == pattern)
            for (const auto& p : lane.points)
                out.emplace_back(p.position, p.value);
    return out;
}

Points sorted(Points p)
{
    std::sort(p.begin(), p.end());
    return p;
}

void frame(domain::Recorder& rec, double step, double ms)
{
    const auto c = heard(step);
    rec.motionFrame(&c, ms);
}

void putPoint(edit::CommandBus& bus, int track, std::string_view key, double step, double value)
{
    REQUIRE(bus.execute(domain::scenes::recordMotionPoint(bus.project(), 0, 1, track, key, step, value)));
}
} // namespace

TEST_CASE("MOTION RECORD: a bucket keeps the first value of a move", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    REQUIRE(rec.motionMove(heard(2.05), 3, "track.volume", 90, 10)); // still the bucket at step 2
    CHECK(points(bus, 3, "track.volume") == Points {{2.0, 100}});    // a plain point would now read 90
    frame(rec, 2.2, 20); // the next bucket: the change lands there
    CHECK(points(bus, 3, "track.volume") == Points {{2.0, 100}, {2.125, 90}});
}

TEST_CASE("MOTION RECORD: a still value holds, then changes; a move overwrites only where it went", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    for (const auto& [step, value] : Points {{3.0, 10}, {4.0, 20}, {5.0, 30}, {6.0, 60}, {8.0, 40}})
        putPoint(bus, 3, "track.volume", step, value);
    const Points before = points(bus, 3, "track.volume");
    std::vector<std::pair<int, bool>> live;
    rec.onLive = [&live](int scene, int track, std::string_view key, bool on) {
        CHECK(scene == 0);
        CHECK(key == "track.volume");
        live.emplace_back(track, on);
    };

    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    CHECK(live == std::vector<std::pair<int, bool>> {{3, true}});
    frame(rec, 2.5, 30); // held: nothing written while the value stays
    frame(rec, 3.0, 60);
    frame(rec, 3.5, 90);
    CHECK(sorted(points(bus, 3, "track.volume")) == Points {{2.0, 100}, {3.0, 10}, {4.0, 20}, {5.0, 30}, {6.0, 60}, {8.0, 40}});

    // The change: the held value at the last bucket it stood at, then the new one; the old points in between go.
    REQUIRE(rec.motionMove(heard(4.0), 3, "track.volume", 50, 100));
    CHECK(sorted(points(bus, 3, "track.volume")) == Points {{2.0, 100}, {3.5, 100}, {4.0, 50}, {5.0, 30}, {6.0, 60}, {8.0, 40}});

    // kMotionHoldMs after the last report the move ends with its value where it got to.
    frame(rec, 4.5, 150);
    frame(rec, 5.5, 260);
    CHECK(sorted(points(bus, 3, "track.volume")) == Points {{2.0, 100}, {3.5, 100}, {4.0, 50}, {5.5, 50}, {6.0, 60}, {8.0, 40}});
    CHECK(rec.motionMoves() == 1);
    CHECK(live.size() == 1); // the lane still rests (a turn may go on)

    // A report within kMotionJoinMs goes on: joined by a line from where the hold ended, no held value before it.
    REQUIRE(rec.motionMove(heard(6.5), 3, "track.volume", 70, 400));
    CHECK(sorted(points(bus, 3, "track.volume")) == Points {{2.0, 100}, {3.5, 100}, {4.0, 50}, {5.5, 50}, {6.5, 70}, {8.0, 40}});
    frame(rec, 7.0, 950); // ends
    frame(rec, 7.1, 960); // forgotten: the lane plays again
    CHECK(sorted(points(bus, 3, "track.volume")) ==
          Points {{2.0, 100}, {3.5, 100}, {4.0, 50}, {5.5, 50}, {6.5, 70}, {7.0, 70}, {8.0, 40}});
    CHECK(rec.motionMoves() == 0);
    CHECK(live == std::vector<std::pair<int, bool>> {{3, true}, {3, false}});

    // One undo step: the lane exactly as it was, in its order.
    rec.update(true, false);
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(bus.undo());
    CHECK(points(bus, 3, "track.volume") == before);
    REQUIRE(bus.redo());
    CHECK(sorted(points(bus, 3, "track.volume")) ==
          Points {{2.0, 100}, {3.5, 100}, {4.0, 50}, {5.5, 50}, {6.5, 70}, {7.0, 70}, {8.0, 40}});
}

TEST_CASE("MOTION RECORD: a move resumed far on leaves what lies between; stopping ends a move where it was", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    putPoint(bus, 3, "track.pan", 6.0, 60);
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.pan", -20, 0));
    frame(rec, 2.1, 160); // the hold ends
    REQUIRE(rec.motionMove(heard(7.0), 3, "track.pan", 20, 300)); // 5 steps on: more than kMotionJoinBuckets
    CHECK(sorted(points(bus, 3, "track.pan")) == Points {{2.0, -20}, {6.0, 60}, {7.0, 20}});

    frame(rec, 7.5, 320); // held …
    rec.motionFrame(nullptr, 330); // … and stopped: the held value is written where it was
    CHECK(sorted(points(bus, 3, "track.pan")) == Points {{2.0, -20}, {6.0, 60}, {7.0, 20}, {7.5, 20}});
    CHECK(rec.motionMoves() == 0);

    // MOTION RECORD off on a track: nothing.
    int lives = 0;
    rec.onLive = [&lives](int, int, std::string_view, bool) { ++lives; };
    CHECK_FALSE(rec.motionMove(heard(2.0), 4, "track.pan", 10, 400));
    CHECK_FALSE(rec.motionMove(heard(2.0), 3, "no.such.key", 10, 400));
    CHECK(lives == 0);
    CHECK(points(bus, 4, "track.pan").empty());
}

TEST_CASE("MOTION RECORD: STOP before the feed stops keeps a held move's end in the pass's one undo step", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    putPoint(bus, 3, "track.pan", 6.0, 60);
    const Points before = points(bus, 3, "track.pan");
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.pan", -20, 0));
    frame(rec, 2.5, 30); // held
    rec.update(true, false); // STOP: the transport state first …
    rec.motionFrame(nullptr, 50); // … the feed a frame later
    rec.update(true, false);
    CHECK(sorted(points(bus, 3, "track.pan")) == Points {{2.0, -20}, {2.5, -20}, {6.0, 60}});
    CHECK(rec.motionMoves() == 0);
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(bus.undo()); // the whole pass, its held end included
    CHECK(points(bus, 3, "track.pan") == before);
}

TEST_CASE("eraseMotionSpan: the points in a span go and come back in their places", "[motion]")
{
    edit::CommandBus bus;
    armMotion(bus, 2);
    for (const auto& [step, value] : Points {{5.0, 1}, {1.0, 2}, {3.0, 3}, {2.0, 4}})
        putPoint(bus, 2, "track.volume", step, value);
    CHECK(domain::scenes::eraseMotionSpan(bus.project(), 0, 1, 2, "track.volume", 3.5, 4.5) == nullptr); // none there
    CHECK(domain::scenes::eraseMotionSpan(bus.project(), 0, 1, 2, "track.volume", 3.0, 3.0) == nullptr);
    CHECK(domain::scenes::eraseMotionSpan(bus.project(), 0, 1, 2, "track.pan", 0.0, 8.0) == nullptr); // no lane
    REQUIRE(bus.execute(domain::scenes::eraseMotionSpan(bus.project(), 0, 1, 2, "track.volume", 1.0, 3.0)));
    CHECK(points(bus, 2, "track.volume") == Points {{5.0, 1}, {3.0, 3}});
    REQUIRE(bus.undo());
    CHECK(points(bus, 2, "track.volume") == Points {{5.0, 1}, {1.0, 2}, {3.0, 3}, {2.0, 4}});
    REQUIRE(bus.redo());
    CHECK(points(bus, 2, "track.volume") == Points {{5.0, 1}, {3.0, 3}});
    armMotion(bus, 2, false);
    CHECK(domain::scenes::eraseMotionSpan(bus.project(), 0, 1, 2, "track.volume", 0.0, 8.0) == nullptr); // REC off
}

TEST_CASE("MOTION RECORD: the touch strip records PITCH and USER items, HOLD included, and where they return", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    armMotion(bus, 5);
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 0, "track.volume"));
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 1, "track.pan"));
    constexpr int kPitch = 0, kRepeat = 1, kUser1 = 2, kUser2 = 3;
    const auto strip = [&rec](double step, double ms, int mode, int position, std::uint16_t targets) {
        const auto c = heard(step);
        rec.stripFrame(&c, {mode, position, targets}, ms);
        rec.motionFrame(&c, ms);
    };

    // PITCH at the top on tracks 3 and 4 (4 records nothing: MOTION RECORD off): its PITCH + 200 cents.
    strip(2.0, 0, kPitch, 127, (1u << 3) | (1u << 4));
    CHECK(points(bus, 3, "playback.pitch") == Points {{2.0, 2.0}});
    CHECK(points(bus, 4, "playback.pitch").empty());
    strip(2.5, 30, kPitch, 127, 1u << 3); // held there (a finger, or HOLD): reported every frame, nothing new
    strip(3.0, 60, kPitch, 127, 1u << 3);
    CHECK(points(bus, 3, "playback.pitch") == Points {{2.0, 2.0}});
    CHECK(rec.motionMoves() == 1);
    strip(3.5, 90, kPitch, -1, 0); // let go: the held value up to here, then back to the track's PITCH
    CHECK(sorted(points(bus, 3, "playback.pitch")) == Points {{2.0, 2.0}, {3.0, 2.0}, {3.5, 0.0}});
    strip(4.0, 300, kPitch, -1, 0); // the move ends
    CHECK(sorted(points(bus, 3, "playback.pitch")) == Points {{2.0, 2.0}, {3.0, 2.0}, {3.5, 0.0}, {4.0, 0.0}});

    // USER1 at the bottom on track 5: VOLUME 0, PAN −64; a mode change ends it: back to VOLUME 100, PAN 0.
    strip(8.0, 1000, kUser1, 0, 1u << 5);
    strip(8.5, 1030, kUser1, 0, 1u << 5);
    CHECK(points(bus, 5, "track.volume") == Points {{8.0, 0.0}});
    CHECK(points(bus, 5, "track.pan") == Points {{8.0, -64.0}});
    strip(9.0, 1060, kUser2, 0, 1u << 5); // USER2 holds no item
    CHECK(sorted(points(bus, 5, "track.volume")) == Points {{8.0, 0.0}, {8.5, 0.0}, {9.0, 100.0}});
    CHECK(sorted(points(bus, 5, "track.pan")) == Points {{8.0, -64.0}, {8.5, -64.0}, {9.0, 0.0}});
    strip(9.5, 1300, kUser2, 0, 1u << 5);

    // REPEAT, no target, or not recording: nothing.
    strip(12.0, 3000, kRepeat, 100, 1u << 3);
    strip(12.5, 3030, kUser1, 100, 0);
    rec.stripFrame(nullptr, {kUser1, 100, 1u << 3}, 3060);
    CHECK(points(bus, 3, "track.volume").empty());
    CHECK(sorted(points(bus, 3, "playback.pitch")) == Points {{2.0, 2.0}, {3.0, 2.0}, {3.5, 0.0}, {4.0, 0.0}});
    CHECK(sorted(points(bus, 5, "track.volume")) == Points {{8.0, 0.0}, {8.5, 0.0}, {9.0, 100.0}, {9.5, 100.0}});
}

TEST_CASE("MOTION RECORD: the touch strip records PITCH in UP mode from 0 to +RANGE", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    constexpr int kPitch = 0;
    const auto strip = [&rec](double step, double ms, int position, std::uint16_t targets) {
        const auto c = heard(step);
        rec.stripFrame(&c, {kPitch, position, targets, 1}, ms); // PITCH MODE UP
        rec.motionFrame(&c, ms);
    };

    // UP at the bottom: the track's own PITCH; at the top: +200 cents; let go: back to the track's.
    strip(2.0, 0, 0, 1u << 3);
    CHECK(points(bus, 3, "playback.pitch") == Points {{2.0, 0.0}});
    strip(2.5, 30, 127, 1u << 3);
    CHECK(sorted(points(bus, 3, "playback.pitch")) == Points {{2.0, 0.0}, {2.5, 2.0}});
    strip(3.0, 60, 127, 0);
    CHECK(sorted(points(bus, 3, "playback.pitch")) == Points {{2.0, 0.0}, {2.5, 2.0}, {3.0, 0.0}});
}

namespace
{
void setKey(edit::CommandBus& bus, std::string_view key, int track, double value)
{
    const auto* spec = params::find(key);
    REQUIRE(spec != nullptr);
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(
        spec->id, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {track}), value)));
}
} // namespace

TEST_CASE("MOTION RECORD: the touch strip records a MIDI track's PITCH BEND row in UP mode", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    setKey(bus, "track.type", 2, static_cast<double>(model::TrackType::Midi));
    setKey(bus, "midi.pitchBendActive", 2, 1);
    armMotion(bus, 2);
    constexpr int kPitch = 0;
    const auto strip = [&rec](double step, double ms, int position, int pitchMode) {
        const auto c = heard(step);
        rec.stripFrame(&c, {kPitch, position, 1u << 2, pitchMode}, ms);
        rec.motionFrame(&c, ms);
    };

    strip(1.0, 0, 0, 0); // BIPOLAR at the bottom: −8192
    CHECK(points(bus, 2, "midi.pitchBend") == Points {{1.0, -8192}});
    strip(1.5, 30, 0, 1); // UP at the bottom: 0
    strip(2.0, 60, 127, 1); // UP at the top: +8191
    CHECK(sorted(points(bus, 2, "midi.pitchBend")) == Points {{1.0, -8192}, {1.5, 0.0}, {2.0, 8191}});
}

TEST_CASE("MOTION RECORD: a MIDI track's rows record while ACTIVE and not bypassed", "[motion]")
{
    edit::CommandBus bus;
    const auto midi = static_cast<double>(model::TrackType::Midi);
    setKey(bus, "track.type", 2, midi);
    const auto& p = bus.project();
    // The sample-track parameters record on any track, as before.
    CHECK(domain::motionRecordable(p, 0, 0, "track.volume"));
    CHECK(domain::motionRecordable(p, 0, 0, "env.attack"));
    CHECK(domain::motionRecordable(p, 0, 0, "env.release"));
    CHECK(domain::motionRecordable(p, 0, 0, "playback.grain.speed"));
    CHECK(domain::motionRecordable(p, 0, 0, "playback.wave.position"));
    CHECK_FALSE(domain::motionRecordable(p, 0, 0, "playback.wave.frameSize"));
    CHECK(domain::motionRecordable(p, 0, 0, "fx1.p1"));
    CHECK_FALSE(domain::motionRecordable(p, 0, 0, "track.mute"));
    CHECK_FALSE(domain::motionRecordable(p, 0, 0, "midi.cc2.p1")); // a sample track has no MIDI rows
    // A MIDI row: only while ACTIVE, and not while its page is bypassed.
    for (const auto* key : {"midi.pitchBend", "midi.aftertouch", "midi.cc1.p3", "midi.cc2.p1", "midi.cc3.p6", "midi.cc4.p2"})
    {
        INFO(key);
        CHECK_FALSE(domain::motionRecordable(p, 0, 2, key));
    }
    setKey(bus, "midi.pitchBendActive", 2, 1);
    setKey(bus, "midi.aftertouchActive", 2, 1);
    setKey(bus, "midi.cc1.p3.active", 2, 1);
    setKey(bus, "midi.cc2.p1.active", 2, 1);
    setKey(bus, "midi.cc3.p6.active", 2, 1);
    setKey(bus, "midi.cc4.p2.active", 2, 1);
    for (const auto* key : {"midi.pitchBend", "midi.aftertouch", "midi.cc1.p3", "midi.cc2.p1", "midi.cc3.p6", "midi.cc4.p2"})
    {
        INFO(key);
        CHECK(domain::motionRecordable(p, 0, 2, key));
    }
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.cc2.p2")); // not ACTIVE
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.cc2.p1.cc")); // its CC number is not a row
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.velocity"));
    setKey(bus, "midi.cc1Bypass", 2, 1);
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.pitchBend"));
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.cc1.p3"));
    CHECK(domain::motionRecordable(p, 0, 2, "midi.cc2.p1"));
    setKey(bus, "midi.cc3Bypass", 2, 1);
    CHECK_FALSE(domain::motionRecordable(p, 0, 2, "midi.cc3.p6"));
    CHECK(domain::motionRecordable(p, 0, 2, "midi.cc4.p2"));
}

TEST_CASE("MOTION RECORD: just after a pattern switch, a move still heard in the old pattern writes nothing in the new",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    // Pattern 2 plays from quarter 8 (a switch; its run's start): the output still plays the old pattern's end.
    domain::MotionClock c {0, 1, 7.95, 8.0, 8.0}; // lint-ok: quarters
    CHECK(rec.motionMove(c, 3, "track.volume", 100, 0)); // the move goes on …
    CHECK(points(bus, 3, "track.volume").empty());       // … with nothing at the new pattern's end
    c.heardPpq = 8.01;
    CHECK(rec.motionMove(c, 3, "track.volume", 90, 20));
    CHECK(points(bus, 3, "track.volume") == Points {{0.0, 90}});
    rec.motionFrame(&c, 24); // the report before the switch is not taken up again
    c.heardPpq = 8.3;
    rec.motionFrame(&c, 30);
    for (const auto& point : points(bus, 3, "track.volume"))
        CHECK(point.second == 90);
    // A later pass of the same run: just before its start is the last pass's end (wrapped), as before.
    const domain::MotionClock later {0, 1, 11.95, 12.0, 8.0}; // lint-ok: quarters
    CHECK(rec.motionMove(later, 3, "track.pan", 30, 40));
    CHECK(points(bus, 3, "track.pan") == Points {{15.75, 30}});
}

TEST_CASE("MOTION RECORD: under SWITCH MODE CONTINUE, a move heard before the boundary writes nothing in the new "
          "pattern",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    // Pattern 2 plays from quarter 9, its pass begun at quarter 8 (CONTINUE kept step 5): before 9 the output still
    // plays the old pattern.
    domain::MotionClock c {0, 1, 8.95, 8.0, 9.0}; // lint-ok: quarters
    CHECK(rec.motionMove(c, 3, "track.volume", 100, 0)); // the move goes on …
    CHECK(points(bus, 3, "track.volume").empty());       // … with nothing at the new pattern's step 4
    c.heardPpq = 9.01;
    CHECK(rec.motionMove(c, 3, "track.volume", 90, 20));
    CHECK(points(bus, 3, "track.volume") == Points {{4.0, 90}});
}

TEST_CASE("MOTION RECORD: a move whose last report comes just after a switch begins once the new pattern is heard",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    int live = 0;
    rec.onLive = [&live](int, int, std::string_view, bool on) { live += on ? 1 : -1; };
    domain::MotionClock c {0, 1, 7.95, 8.0, 8.0}; // lint-ok: quarters (pattern 2 plays from quarter 8)
    CHECK(rec.motionMove(c, 3, "track.volume", 100, 0)); // its last report, the old pattern still heard
    rec.motionFrame(&c, 4);
    CHECK(points(bus, 3, "track.volume").empty());
    CHECK(live == 0);
    c.heardPpq = 8.01;
    rec.motionFrame(&c, 8);
    CHECK(points(bus, 3, "track.volume") == Points {{0.0, 100}});
    CHECK(rec.moving(0, 1, 3, "track.volume"));
    CHECK(live == 1);
    c.heardPpq = 8.3;
    rec.motionFrame(&c, 152); // its hold ends 150 ms after the report, not after the run was heard
    CHECK_FALSE(rec.moving(0, 1, 3, "track.volume"));
    // Another pattern, or a hold over, by the time the run is heard: nothing.
    domain::MotionClock d {0, 1, 15.95, 16.0, 16.0}; // lint-ok: quarters
    CHECK(rec.motionMove(d, 3, "track.pan", 30, 1000));
    d.pattern = 2;
    d.heardPpq = 16.01;
    rec.motionFrame(&d, 1004);
    d.pattern = 1;
    rec.motionFrame(&d, 1008);
    CHECK(points(bus, 3, "track.pan").empty());
    d.heardPpq = 15.95;
    CHECK(rec.motionMove(d, 3, "track.pan", 30, 2000));
    rec.motionFrame(&d, 2100);
    d.heardPpq = 16.01;
    rec.motionFrame(&d, 2150);
    CHECK(points(bus, 3, "track.pan").empty());
    CHECK(live == 0);
    // REC off before the run is heard: the pass ends with the report dropped.
    d.heardPpq = 15.95;
    CHECK(rec.motionMove(d, 3, "track.pan", 30, 3000));
    REQUIRE(rec.passOpen());
    rec.update(false, true);
    d.heardPpq = 16.01;
    rec.motionFrame(&d, 3004);
    CHECK(points(bus, 3, "track.pan").empty());
}

TEST_CASE("MOTION RECORD: a move going on when its own pattern starts again writes nothing at the pattern's end",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    const domain::MotionClock run {0, 1, 9.5, 8.0, 8.0}; // lint-ok: quarters (step 7 of a run begun at quarter 8)
    REQUIRE(rec.motionMove(run, 3, "track.volume", 100, 0));
    REQUIRE(! points(bus, 3, "track.volume").empty());
    // The same pattern plays again from quarter 12, a run of its own (a locate back there, a switch to itself between
    // its pass ends); the output still plays the last pass's end. The move ends where it was.
    const domain::MotionClock again {0, 1, 11.95, 12.0, 12.0}; // lint-ok: quarters
    rec.motionFrame(&again, 50);
    rec.motionFrame(&again, 300); // the hand rests: a move still going on would write its held value up to here
    for (const auto& point : points(bus, 3, "track.volume"))
        CHECK(point.first < 15.0);
}

TEST_CASE("MOTION RECORD: a move of a MIDI row that goes on after a new TRACK TYPE writes nothing", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    setKey(bus, "track.type", 2, static_cast<double>(model::TrackType::Midi));
    setKey(bus, "midi.pitchBendActive", 2, 1);
    armMotion(bus, 2);
    REQUIRE(rec.motionMove(heard(1.0), 2, "midi.pitchBend", 90, 0));
    REQUIRE(points(bus, 2, "midi.pitchBend") == Points {{1.0, 90}});
    int dropped = 0;
    REQUIRE(bus.execute(domain::scenes::changeTrackType(bus.project(), 0, 2,
                                                        static_cast<double>(model::TrackType::Sample), dropped)));
    REQUIRE(dropped == 1);
    REQUIRE(bus.project().scenes[0].tracks[2].motion.empty());
    rec.motionMove(heard(1.5), 2, "midi.pitchBend", 40, 20); // the same hold, a frame later
    frame(rec, 2.5, 40);
    frame(rec, 3.0, 1000); // the hold ends: its tail would be written now
    CHECK(bus.project().scenes[0].tracks[2].motion.empty()); // no PITCH BEND lane on a SAMPLE track
    CHECK_FALSE(rec.recordMotion(0, 1, 2, "midi.pitchBend", 4.0, 64));
    CHECK(rec.recordMotion(0, 1, 2, "track.volume", 4.0, 64)); // what a SAMPLE track records still records
    CHECK(rec.recordMotion(0, 1, 2, "env.velocity", 4.0, 64)); // and a strip USER item's parameter
}

TEST_CASE("MOTION RECORD: a move of a MIDI row made inactive meanwhile erases nothing", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    setKey(bus, "track.type", 2, static_cast<double>(model::TrackType::Midi));
    setKey(bus, "midi.pitchBendActive", 2, 1);
    armMotion(bus, 2);
    putPoint(bus, 2, "midi.pitchBend", 2.0, 30); // an earlier pass's point
    REQUIRE(rec.motionMove(heard(1.0), 2, "midi.pitchBend", 90, 0));
    setKey(bus, "midi.pitchBendActive", 2, 0); // ACTIVE off while the move goes on
    rec.motionMove(heard(3.0), 2, "midi.pitchBend", 40, 20); // it would join 1.0 to 3.0 over the point at 2.0
    frame(rec, 4.0, 1000);
    CHECK(sorted(points(bus, 2, "midi.pitchBend")) == Points {{1.0, 90}, {2.0, 30}});
}

TEST_CASE("MOTION RECORD: the strip's PITCH on a MIDI track records its PITCH BEND row", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    setKey(bus, "track.type", 2, static_cast<double>(model::TrackType::Midi));
    armMotion(bus, 2);
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 0, "midi.cc2.p1"));
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 1, "track.volume"));
    const auto strip = [&rec](double step, double ms, int mode, int position) {
        const auto c = heard(step);
        rec.stripFrame(&c, {mode, position, 1u << 2}, ms);
        rec.motionFrame(&c, ms);
    };
    strip(1.0, 0, 0, 127); // PITCH BEND not ACTIVE: nothing
    CHECK(points(bus, 2, "midi.pitchBend").empty());
    setKey(bus, "midi.pitchBendActive", 2, 1);
    strip(2.0, 1000, 0, 127);
    strip(3.0, 1100, 0, 0);
    strip(4.0, 1200, 0, 64);
    CHECK(sorted(points(bus, 2, "midi.pitchBend")) == Points {{2.0, 8191}, {3.0, -8192}, {4.0, 0}});
    // USER1 on a MIDI track: its MIDI rows (ACTIVE) only, not VOLUME.
    strip(8.0, 3000, 2, 127);
    CHECK(points(bus, 2, "midi.cc2.p1").empty());
    setKey(bus, "midi.cc2.p1.active", 2, 1);
    strip(9.0, 4000, 2, 127);
    CHECK(points(bus, 2, "midi.cc2.p1") == Points {{9.0, 127}});
    CHECK(points(bus, 2, "track.volume").empty());
}

TEST_CASE("MOTION RECORD: a move records until its hold ends; CLEAR ALL takes the pattern's lanes", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    CHECK(rec.moving(0, 1, 3, "track.volume"));
    CHECK(rec.moving(0, 1, 3, {})); // any lane of the track
    CHECK_FALSE(rec.moving(0, 1, 3, "track.pan"));
    CHECK_FALSE(rec.moving(0, 0, 3, "track.volume"));
    CHECK_FALSE(rec.moving(0, 1, 2, {}));
    frame(rec, 3.0, 1000); // the hold ended
    CHECK_FALSE(rec.moving(0, 1, 3, {}));
    rec.update(false, false); // the pass ends: what follows are undo steps of their own

    putPoint(bus, 3, "track.pan", 1.0, 10);
    REQUIRE(bus.execute(domain::scenes::recordMotionPoint(bus.project(), 0, 2, 3, "track.pan", 1.0, 20)));
    const auto volume = points(bus, 3, "track.volume");
    REQUIRE_FALSE(volume.empty());
    REQUIRE(bus.execute(domain::scenes::clearMotionLanes(bus.project(), 0, 1, 3)));
    CHECK(points(bus, 3, "track.volume").empty());
    CHECK(points(bus, 3, "track.pan").empty());
    CHECK(points(bus, 3, "track.pan", 2) == Points {{1.0, 20}}); // another pattern's lane stays
    CHECK(domain::scenes::clearMotionLanes(bus.project(), 0, 1, 3) == nullptr); // none left
    REQUIRE(bus.undo());
    CHECK(points(bus, 3, "track.volume") == volume);
    CHECK(points(bus, 3, "track.pan") == Points {{1.0, 10}});
}

TEST_CASE("MOTION RECORD: a point recorded into an OFF lane turns it ON, or leaves it OFF (REC INTO OFF LANE)",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    putPoint(bus, 3, "track.volume", 0.0, 10);
    const auto enabled = [&bus](std::string_view key) {
        for (const auto& lane : bus.project().scenes[0].tracks[3].motion)
            if (lane.param == key && lane.pattern == 1)
                return lane.enabled;
        FAIL("no lane " << key);
        return false;
    };
    const auto turnOff = [&] {
        REQUIRE(bus.execute(domain::scenes::setMotionLane(bus.project(), 0, 1, 3, "track.volume", false)));
        REQUIRE_FALSE(enabled("track.volume"));
    };
    turnOff();
    CHECK(rec.offLaneTurnsOn()); // TURN ON by default, as before the setting
    REQUIRE(rec.recordMotion(0, 1, 3, "track.volume", 2.0, 80));
    CHECK(enabled("track.volume"));

    turnOff();
    rec.setOffLaneTurnsOn(false); // LEAVE OFF: the point is kept, the lane stays OFF
    REQUIRE(rec.recordMotion(0, 1, 3, "track.volume", 4.0, 60));
    CHECK_FALSE(enabled("track.volume"));
    CHECK(sorted(points(bus, 3, "track.volume")) == Points {{0.0, 10}, {2.0, 80}, {4.0, 60}});
    CHECK_FALSE(rec.recordMotion(0, 1, 3, "track.volume", 4.0, 60)); // nothing changes: no command
    REQUIRE(rec.recordMotion(0, 1, 3, "track.pan", 1.0, 20));         // a new lane is ON either way
    CHECK(enabled("track.pan"));

    rec.setOffLaneTurnsOn(true);
    REQUIRE(rec.recordMotion(0, 1, 3, "track.volume", 4.0, 60)); // the same point now turns the lane ON
    CHECK(enabled("track.volume"));
    REQUIRE(bus.undo());
    CHECK_FALSE(enabled("track.volume")); // and UNDO turns it OFF again
}

TEST_CASE("Take-over: a move not recorded takes a playing lane over until the pass ends", "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3); // to write the lanes; a take-over does not depend on it
    std::vector<std::pair<std::string, bool>> told;
    rec.onTakeOver = [&told](int, int track, std::string_view key, bool on) {
        told.emplace_back(std::to_string(track) + " " + std::string(key), on);
    };
    putPoint(bus, 3, "track.volume", 0.0, 10);
    putPoint(bus, 3, "track.pan", 0.0, 10);
    REQUIRE(bus.execute(domain::scenes::setMotionLane(bus.project(), 0, 1, 3, "track.pan", false))); // OFF
    auto clock = heard(2.0);

    CHECK_FALSE(rec.takeOver(clock, 3, "send.amount")); // no lane
    CHECK_FALSE(rec.takeOver(clock, 3, "track.pan"));   // its lane is OFF
    CHECK_FALSE(rec.takeOver(clock, 2, "track.volume")); // another track
    CHECK(told.empty());
    REQUIRE(rec.takeOver(clock, 3, "track.volume"));
    REQUIRE(rec.takeOver(heard(3.0), 3, "track.volume")); // turned on in the same pass: told once
    REQUIRE(told.size() == 1);
    CHECK(told[0] == std::pair<std::string, bool> {"3 track.volume", true});
    CHECK(rec.takenOver(0, 1, 3, "track.volume"));
    CHECK(rec.takenOver(0, 1, 3, {}));
    CHECK_FALSE(rec.takenOver(0, 2, 3, {}));
    CHECK(points(bus, 3, "track.volume") == Points {{0.0, 10}}); // nothing recorded

    rec.takeOverFrame(&clock); // the same pass: it stays
    CHECK(rec.takenOver(0, 1, 3, {}));
    clock.patternStartPpq = 4.0; // the next pass
    rec.takeOverFrame(&clock);
    CHECK_FALSE(rec.takenOver(0, 1, 3, {}));
    REQUIRE(told.size() == 2);
    CHECK(told[1] == std::pair<std::string, bool> {"3 track.volume", false});

    REQUIRE(rec.takeOver(clock, 3, "track.volume"));
    rec.takeOverFrame(nullptr); // STOP
    CHECK_FALSE(rec.takenOver(0, 1, 3, {}));
    CHECK(told.size() == 4);
}

TEST_CASE("MOTION RECORD: a plug-in's parameters record as the app's own, in one undo step", "[motion]")
{
    using model::pluginmotion::Target;
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    std::vector<std::pair<std::string, bool>> live;
    rec.onLive = [&live](int, int track, std::string_view key, bool on) {
        live.emplace_back(std::to_string(track) + " " + std::string(key), on);
    };
    const auto x = std::make_shared<const Target>(Target {"plugin:-1:test.pad:1", "Pad", "X", 0.0, 1.0, false});
    const auto y = std::make_shared<const Target>(Target {"plugin:-1:test.pad:2", "Pad", "Y", 0.0, 10.0, false});
    CHECK_FALSE(rec.motionMove(heard(2.0), 3, x->key, 0.5, 0, x)); // MOTION RECORD is off on the track
    armMotion(bus, 3);
    CHECK(rec.motionRecordable(0, 3, x->key));
    CHECK_FALSE(rec.motionRecordable(0, 3, "plugin:-1:test.pad"));
    CHECK_FALSE(rec.motionMove(heard(2.0), 3, x->key, 0.5, 0)); // nothing says what it is

    // Both axes of a pad, a finger that rests (the same value each frame) and moves on.
    double now = 0;
    const std::tuple<double, double, double> reports[] = {
        {2.0, 0.25, 4.0}, {2.5, 0.25, 4.0}, {3.0, 0.25, 4.0}, {3.5, 0.75, 20.0}};
    for (const auto& [step, vx, vy] : reports)
    {
        REQUIRE(rec.motionMove(heard(step), 3, x->key, vx, now += 60, x));
        REQUIRE(rec.motionMove(heard(step), 3, y->key, vy, now, y));
        const auto clock = heard(step);
        rec.motionFrame(&clock, now);
    }
    CHECK(rec.moving(0, 1, 3, x->key));
    rec.motionFrame(nullptr, now); // STOP
    CHECK_FALSE(rec.moving(0, 1, 3, {}));
    using Told = std::vector<std::pair<std::string, bool>>;
    CHECK((live == Told {{"3 " + x->key, true}, {"3 " + y->key, true}, {"3 " + y->key, false}, {"3 " + x->key, false}}));
    CHECK(sorted(points(bus, 3, x->key)).front() == std::pair {2.0, 0.25});
    CHECK(sorted(points(bus, 3, x->key)).back() == std::pair {3.5, 0.75});
    CHECK(sorted(points(bus, 3, y->key)).back() == std::pair {3.5, 10.0}); // into the range
    for (const auto& lane : bus.project().scenes[0].tracks[3].motion)
        CHECK(model::pluginmotion::targetOf(lane) == (lane.param == x->key ? *x : *y));

    // REC off: a move while the lane plays takes it over, with the same calls the app's own lanes get.
    std::vector<std::string> taken;
    rec.onTakeOver = [&taken](int, int, std::string_view key, bool on) {
        taken.push_back(std::string(key) + (on ? " on" : " off"));
    };
    CHECK(rec.takeOver(heard(4.0), 3, x->key));
    rec.takeOverFrame(nullptr);
    CHECK(taken == std::vector<std::string> {x->key + " on", x->key + " off"});

    rec.update(false, true);
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[3].motion.empty());
}

TEST_CASE("MOTION RECORD: a track exchange moves a move still recording and a take-over with their tracks",
          "[motion][track-exchange]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    armMotion(bus, 2);
    std::vector<std::pair<std::string, bool>> live, taken;
    rec.onLive = [&live](int scene, int track, std::string_view key, bool on) {
        live.emplace_back(std::to_string(scene) + " " + std::to_string(track) + " " + std::string(key), on);
    };
    rec.onTakeOver = [&taken](int, int track, std::string_view key, bool on) {
        taken.emplace_back(std::to_string(track) + " " + std::string(key), on);
    };
    putPoint(bus, 2, "track.pan", 0.0, 10);
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    REQUIRE(rec.takeOver(heard(2.0), 2, "track.pan"));

    // TRACK SETTING's swap: the model's, then the engine's, whose hook tells the recorder.
    REQUIRE(bus.execute(domain::scenes::exchangeTracks(bus.project(), 0, 2, 3)));
    rec.exchangeTracks(0, 2, 3);
    CHECK(rec.moving(0, 1, 2, "track.volume"));
    CHECK_FALSE(rec.moving(0, 1, 3, {}));
    CHECK(rec.takenOver(0, 1, 3, "track.pan"));
    CHECK_FALSE(rec.takenOver(0, 1, 2, {}));

    REQUIRE(rec.motionMove(heard(2.3), 2, "track.volume", 80, 30)); // the same move, on the track's new lane
    rec.motionFrame(nullptr, 40);                                    // STOP: it ends there
    rec.takeOverFrame(nullptr);
    using Told = std::vector<std::pair<std::string, bool>>;
    CHECK(live == Told {{"0 3 track.volume", true}, {"0 2 track.volume", false}});
    CHECK(taken == Told {{"2 track.pan", true}, {"3 track.pan", false}});
    CHECK(points(bus, 3, "track.volume").empty());
    CHECK(sorted(points(bus, 2, "track.volume")) == Points {{2.0, 100}, {2.25, 80}});
}

TEST_CASE("MOTION RECORD: an exchange the engine did not get ends the moved lanes there and begins them again",
          "[motion][track-exchange]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    armMotion(bus, 2);
    std::vector<std::pair<std::string, bool>> live, taken;
    rec.onLive = [&live](int scene, int track, std::string_view key, bool on) {
        live.emplace_back(std::to_string(scene) + " " + std::to_string(track) + " " + std::string(key), on);
    };
    rec.onTakeOver = [&taken](int, int track, std::string_view key, bool on) {
        taken.emplace_back(std::to_string(track) + " " + std::string(key), on);
    };
    putPoint(bus, 2, "track.pan", 0.0, 10);
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    REQUIRE(rec.takeOver(heard(2.0), 2, "track.pan"));
    REQUIRE(rec.motionMove(heard(2.0), 5, "track.volume", 100, 0) == false); // not armed: no move
    live.clear();
    taken.clear();

    // The model swapped; the bundle could not be posted, so the engine keeps the lanes' state on the old tracks.
    REQUIRE(bus.execute(domain::scenes::exchangeTracks(bus.project(), 0, 2, 3)));
    rec.exchangeTracks(0, 2, 3, false);
    using Told = std::vector<std::pair<std::string, bool>>;
    CHECK(live == Told {{"0 3 track.volume", false}, {"0 2 track.volume", true}});
    CHECK(taken == Told {{"2 track.pan", false}, {"3 track.pan", true}});
    CHECK(rec.moving(0, 1, 2, "track.volume"));
    CHECK(rec.takenOver(0, 1, 3, "track.pan"));
    live.clear();
    rec.exchangeTracks(1, 2, 3, false); // another scene's exchange: nothing of scene 1's is sent
    CHECK(live.empty());
}

TEST_CASE("MOTION RECORD: a move forgotten in one scene ends its lane there though the parameter moves in another",
          "[motion]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    armMotion(bus, 3);
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackMotionRec, base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {3}), 1.0)));
    std::vector<std::pair<std::string, bool>> live;
    rec.onLive = [&live](int scene, int track, std::string_view key, bool on) {
        live.emplace_back(std::to_string(scene) + " " + std::to_string(track) + " " + std::string(key), on);
    };
    const domain::MotionClock other {1, 1, 2.0 * 0.25, 0.0}; // lint-ok: quarters per step (scene 2 plays)
    REQUIRE(rec.motionMove(heard(2.0), 3, "track.volume", 100, 0));
    REQUIRE(rec.motionMove(other, 3, "track.volume", 90, 10)); // the scene switched: the same knob goes on there
    rec.motionFrame(&other, 20);                               // scene 1's move ends
    using Told = std::vector<std::pair<std::string, bool>>;
    CHECK(live == Told {{"0 3 track.volume", true}, {"1 3 track.volume", true}, {"0 3 track.volume", false}});
    rec.motionFrame(nullptr, 30);
    CHECK(live.back() == std::pair<std::string, bool> {"1 3 track.volume", false});
}

// A PLUGIN track's steps play their NOTE … NOTE4 (as a MIDI track's): a take keeps its keys, velocity and length.
TEST_CASE("MIDI IN keys on a PLUGIN track are recorded as the step's chord, loudest velocity and longest hold",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = model::TrackType::Plugin;
    scene.tracks[2].ampEnv.velocitySensitive = false; // playback at full level still records the keys' dynamics
    scene.tracks[2].seq.transpose = 2; // playback adds it to the step, so it is taken off
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);
    REQUIRE(rec.onEvent(key(2, 4, 80, 4, 2), 0, 0)); // E4, G4, C4 on step 5
    REQUIRE(rec.onEvent(key(2, 4, 100, 7), 0, 0));
    REQUIRE(rec.onEvent(key(2, 4, 90, 0), 0, 0));
    REQUIRE(rec.onEvent(key(2, 6, 60, 12), 0, 0)); // C5 alone on step 7
    const auto& c = cell(bus, 0, 0, 2, 4);
    CHECK(c.trig == model::Trig::Full);
    CHECK(c.velocity == 100);
    CHECK(c.offset == 2); // the first key's timing
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 58.0); // 60 + 0 − 2
    CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 4.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note3) == 7.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 0.0); // OFF
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiVelocity) == nullptr);
    CHECK(cell(bus, 0, 0, 2, 6).velocity == 60);
    CHECK(lockValue(bus, 2, 6, LockSlot::MidiNote) == 70.0);
    CHECK(rec.onEvent(released(2, 4, 1.9f), 0, 0));
    CHECK(rec.onEvent(released(2, 4, 0.6f), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 2.0); // the longest key, in quarter steps
    CHECK(lockOf(bus, 2, 6, LockSlot::MidiLength) == nullptr); // still held: the track's LENGTH
    CHECK(rec.recorded() == 4);
    rec.update(true, false); // STOP: the pass closes
    CHECK(bus.undoLabel() == "RECORD");
    REQUIRE(perf.undoRecordingPass()); // SHIFT + REC: one step back
    CHECK(cell(bus, 0, 0, 2, 4).trig == model::Trig::Off);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiNote) == nullptr);
}

TEST_CASE("A pad's hold sets its step's LENGTH on a note track: the longest hold in the pass, in quarter steps",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = model::TrackType::Plugin;
    scene.tracks[3].type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    scene.patterns[0].setLock({6, 2, LockSlot::MidiLength, 8.0}); // an older take's LENGTH on step 7
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);
    const auto pad = [](int track, int step, int velocity) {
        auto e = hit(track, step, velocity); // origin: live (a pad)
        e.scene = 0;
        e.pattern = 0;
        return e;
    };
    const auto lifted = [](int track, int step, float steps) {
        auto e = released(track, step, steps);
        e.origin = engine::EngineEvent::kOriginLive;
        return e;
    };
    REQUIRE(rec.onEvent(pad(2, 4, 30), 0, 0)); // a quick soft tap on step 5
    REQUIRE(rec.onEvent(pad(2, 6, 120), 0, 0)); // a long hard hold on step 7
    CHECK(lockValue(bus, 2, 6, LockSlot::MidiLength) == 8.0); // until the pad lifts, the step keeps its LENGTH
    CHECK(rec.onEvent(lifted(2, 4, 0.4f), 0, 0));
    CHECK(rec.onEvent(lifted(2, 6, 3.1f), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 0.5); // quarter steps
    CHECK(lockValue(bus, 2, 6, LockSlot::MidiLength) == 3.0);
    CHECK(cell(bus, 0, 0, 2, 4).velocity == 30); // and each keeps its velocity
    CHECK(cell(bus, 0, 0, 2, 6).velocity == 120);
    REQUIRE(rec.onEvent(pad(2, 6, 60), 0, 0)); // a second, shorter hit on step 7 in the same pass: the longest stays
    CHECK(rec.onEvent(lifted(2, 6, 1.0f), 0, 0));
    CHECK(lockValue(bus, 2, 6, LockSlot::MidiLength) == 3.0);
    CHECK(rec.onEvent(lifted(2, 8, 2.0f), 0, 0)); // no pad was recorded there: nothing
    CHECK(lockOf(bus, 2, 8, LockSlot::MidiLength) == nullptr);

    REQUIRE(rec.onEvent(pad(3, 4, 90), 0, 0)); // MIDI and AS-1 pads record LENGTH too (issue #64)
    CHECK(rec.onEvent(lifted(3, 4, 2.0f), 0, 0));
    CHECK(lockValue(bus, 3, 4, LockSlot::MidiLength) == 2.0);
    REQUIRE(rec.onEvent(pad(0, 4, 90), 0, 0)); // a SAMPLE track has no LENGTH
    CHECK(rec.onEvent(lifted(0, 4, 2.0f), 0, 0));
    CHECK(lockOf(bus, 0, 4, LockSlot::MidiLength) == nullptr);

    rec.update(true, false); // STOP: the pass closes; a pad lifted after it sets nothing
    CHECK(rec.onEvent(lifted(2, 4, 6.0f), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 0.5);
    REQUIRE(perf.undoRecordingPass()); // SHIFT + REC: one step back, the lengths with it
    CHECK(lockValue(bus, 2, 6, LockSlot::MidiLength) == 8.0);
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiLength) == nullptr);
}

TEST_CASE("A pad played at a pitch (SCALE pad mode) is recorded as the step's NOTE on a note track",
          "[midi-in-tracks]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = model::TrackType::Plugin;
    scene.tracks[2].midi.notes[0] = 48; // NOTE
    scene.tracks[2].seq.transpose = 1;  // playback adds it to the step, so it is taken off
    scene.tracks[3].type = model::TrackType::Midi;
    scene.tracks[1].seq.transpose = 3;
    scene.patterns[0].setLock({1, 2, LockSlot::Pitch, 4.0});      // would move the note
    scene.patterns[0].setLock({1, 2, LockSlot::Note2, 7.0});      // what step 2 held before the take: its own chord
    scene.patterns[0].setLock({1, 2, LockSlot::MidiLength, 3.0}); // goes (the pad sounded the track's), LENGTH stays
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    const auto pad = [](int track, int step, int semitones) {
        auto e = hit(track, step, 90);
        e.pitched = true; // a SCALE pad's degree; origin: live
        e.semitones = static_cast<std::int8_t>(semitones);
        e.scene = 0;
        e.pattern = 0;
        return e;
    };
    REQUIRE(rec.onEvent(pad(2, 1, 5), 0, 0));
    CHECK(cell(bus, 0, 0, 2, 1).trig == model::Trig::Full);
    CHECK(cell(bus, 0, 0, 2, 1).velocity == 90);
    CHECK(lockValue(bus, 2, 1, LockSlot::MidiNote) == 52.0); // 48 + 5 − 1
    CHECK(lockOf(bus, 2, 1, LockSlot::Note2) == nullptr);    // the track's NOTE2–4 play, as the pad sounded them
    CHECK(lockOf(bus, 2, 1, LockSlot::Pitch) == nullptr);
    CHECK(lockValue(bus, 2, 1, LockSlot::MidiLength) == 3.0);
    REQUIRE(rec.onEvent(pad(2, 5, 100), 0, 0)); // 147: no step can hold it
    CHECK(cell(bus, 0, 0, 2, 5).trig == model::Trig::Off);
    REQUIRE(rec.onEvent(hit(2, 3, 70), 0, 0)); // a pad in PLAY mode: the step, with no NOTE of its own
    CHECK(cell(bus, 0, 0, 2, 3).trig == model::Trig::Full);
    CHECK(lockOf(bus, 2, 3, LockSlot::MidiNote) == nullptr);
    REQUIRE(rec.onEvent(pad(3, 1, 5), 0, 0)); // a MIDI track: its NOTE too (it played the pad's note)
    CHECK(cell(bus, 0, 0, 3, 1).trig == model::Trig::Full);
    CHECK(lockValue(bus, 3, 1, LockSlot::MidiNote) == 65.0); // the track's NOTE 60 + 5
    CHECK(lockOf(bus, 3, 1, LockSlot::Note2) == nullptr);
    REQUIRE(rec.onEvent(pad(0, 1, 5), 0, 0)); // a SAMPLE track: its PITCH
    CHECK(lockValue(bus, 0, 1, LockSlot::Pitch) == 5.0);
    REQUIRE(rec.onEvent(pad(1, 1, 5), 0, 0)); // … less the TRANSPOSE that playback adds
    CHECK(lockValue(bus, 1, 1, LockSlot::Pitch) == 2.0);
}

// The bug report: a progression played as chords on several SCALE pads of a MIDI (external synth) or PLUGIN track
// recorded every step as pad 1 (the track's NOTE) on MIDI, and kept one pad of each chord on PLUGIN. Each pad is a key
// of its step's chord, as MIDI IN keys are.
namespace
{
engine::EngineEvent scalePad(int track, int step, int velocity, int semitones, int offset = 0)
{
    auto e = hit(track, step, velocity, offset);
    e.pitched = true; // origin: live
    e.semitones = static_cast<std::int8_t>(semitones);
    e.scene = 0;
    e.pattern = 0;
    return e;
}
} // namespace

TEST_CASE("SCALE pads on a MIDI track: the pads of one step are its chord", "[midi-in-tracks][scale-pads]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = model::TrackType::Midi;
    scene.tracks[2].midi.notes[0] = 48; // NOTE
    scene.tracks[2].seq.transpose = 2;  // playback adds it to the step, so it is taken off
    scene.patterns[0].setLock({4, 2, LockSlot::MidiLength, 8.0}); // kept until a pad of this take lifts (issue #64)
    scene.patterns[0].setLock({4, 2, LockSlot::Note4, 9.0});      // the take's chord replaces the old one
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);

    // A C minor chord on three pads (C, Eb, G above NOTE), the fifth landing first.
    REQUIRE(rec.onEvent(scalePad(2, 4, 80, 7, 3), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 4, 110, 0), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 4, 95, 3), 0, 0));
    CHECK(cell(bus, 0, 0, 2, 4).trig == model::Trig::Full);
    CHECK(cell(bus, 0, 0, 2, 4).velocity == 110); // the loudest pad
    CHECK(cell(bus, 0, 0, 2, 4).offset == 3);     // the first pad's
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 46.0); // 48 + 0 − 2: the lowest pad
    CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 3.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note3) == 7.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 0.0); // OFF
    CHECK(lockOf(bus, 2, 4, LockSlot::MidiVelocity) == nullptr); // a pad plays at the track's VELOCITY, as the step does
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 8.0);

    // The next chord of the progression, on another step: its own notes.
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 5), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 8), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 12), 0, 0));
    CHECK(lockValue(bus, 2, 8, LockSlot::MidiNote) == 51.0); // 48 + 5 − 2
    CHECK(lockValue(bus, 2, 8, LockSlot::Note2) == 3.0);
    CHECK(lockValue(bus, 2, 8, LockSlot::Note3) == 7.0);

    // One pad alone sounded the track's own NOTE2–4 on its note: the step leaves them to the track.
    REQUIRE(rec.onEvent(scalePad(2, 12, 90, 4), 0, 0));
    CHECK(lockValue(bus, 2, 12, LockSlot::MidiNote) == 50.0);
    CHECK(lockOf(bus, 2, 12, LockSlot::Note2) == nullptr);
    CHECK(lockOf(bus, 2, 12, LockSlot::Note3) == nullptr);
    CHECK(lockOf(bus, 2, 12, LockSlot::Note4) == nullptr);

    // The chord's pads lifted (issue #64): the longest hold on step 5 sets its LENGTH.
    auto release = released(2, 4, 1.6f);
    release.origin = engine::EngineEvent::kOriginLive;
    REQUIRE(rec.onEvent(release, 0, 0));
    release.amount = 2.2f;
    REQUIRE(rec.onEvent(release, 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 2.25); // the longest hold, in quarter steps

    // A pad in PLAY mode (not pitched) is the step alone, as before.
    REQUIRE(rec.onEvent(hit(2, 14, 70), 0, 0));
    CHECK(cell(bus, 0, 0, 2, 14).trig == model::Trig::Full);
    CHECK(lockOf(bus, 2, 14, LockSlot::MidiNote) == nullptr);
}

TEST_CASE("A key recorded on a step that was edited during the pass meets the step as it is now",
          "[midi-in-tracks][scale-pads][step-scale]")
{
    using model::LockSlot;
    const bool foundry = GENERATE(false, true);
    CAPTURE(foundry);
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[2];
    track.type = model::TrackType::Plugin;
    track.midi.notes[0] = 36;
    if (foundry)
    {
        track.plugin.id = "com.hdslave.foundry";
        track.midiScale = model::drums::foundryPadMap();
    }
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(scalePad(2, 4, 90, 0), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 4, 90, 2), 0, 0)); // the pass collects the step's keys
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 36.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 2.0);

    // The step takes another pad's pitch under the player's finger, then the loop comes round to it.
    domain::PadPitches pitch;
    pitch.add(5);
    REQUIRE(domain::setStepPitches(bus, {0, 0, 2}, base::stepBit(4), pitch, model::Trig::Full) == 1);
    REQUIRE(rec.onEvent(scalePad(2, 4, 90, 12), 0, 0));
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == (foundry ? 41.0 : 48.0)); // a drum take adds, a key replaces
    if (foundry)
        CHECK(lockValue(bus, 2, 4, LockSlot::Note2) == 7.0);
    // Without an edit the pass goes on collecting, a chord wider than NOTE2's range included.
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, -36), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 80), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 3), 0, 0));
    CHECK(lockValue(bus, 2, 8, LockSlot::MidiNote) == 0.0);
    CHECK(lockValue(bus, 2, 8, LockSlot::Note2) == 39.0);
    CHECK(lockValue(bus, 2, 8, LockSlot::Note3) > 39.0);
    // Cleared by hand: the next key is the step's only one.
    REQUIRE(domain::toggleStep(bus, {0, 0, 2}, 8, model::Trig::Full, {}) == false);
    REQUIRE(rec.onEvent(scalePad(2, 8, 90, 4), 0, 0));
    CHECK(lockValue(bus, 2, 8, LockSlot::MidiNote) == 40.0);
}

TEST_CASE("SCALE pads on a DRUM MAP track: one pad is its drum note alone", "[midi-in-tracks][scale-pads]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[5];
    track.type = model::TrackType::Midi;
    track.midi.notes[0] = 60;
    track.midiScale.type = model::scales::kDrumMap;
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(scalePad(5, 0, 100, 36 - 60), 0, 0)); // the kick, note 36
    CHECK(lockValue(bus, 5, 0, LockSlot::MidiNote) == 36.0);
    CHECK(lockValue(bus, 5, 0, LockSlot::Note2) == 0.0); // OFF: the pad sounded no chord
    REQUIRE(rec.onEvent(scalePad(5, 0, 100, 42 - 60), 0, 0)); // the hat on the same step
    CHECK(lockValue(bus, 5, 0, LockSlot::MidiNote) == 36.0);
    CHECK(lockValue(bus, 5, 0, LockSlot::Note2) == 6.0);
}

TEST_CASE("SCALE pads on a PLUGIN track: the pads of one step are its chord, the longest hold its LENGTH",
          "[midi-in-tracks][scale-pads]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[6].type = model::TrackType::Plugin;
    scene.tracks[6].midi.notes[0] = 60;
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(scalePad(6, 0, 70, 0), 0, 0));
    REQUIRE(rec.onEvent(scalePad(6, 0, 100, 4), 0, 0));
    REQUIRE(rec.onEvent(scalePad(6, 0, 90, 7), 0, 0));
    CHECK(cell(bus, 0, 0, 6, 0).velocity == 100);
    CHECK(lockValue(bus, 6, 0, LockSlot::MidiNote) == 60.0);
    CHECK(lockValue(bus, 6, 0, LockSlot::Note2) == 4.0);
    CHECK(lockValue(bus, 6, 0, LockSlot::Note3) == 7.0);
    CHECK(lockValue(bus, 6, 0, LockSlot::Note4) == 0.0);
    CHECK(lockOf(bus, 6, 0, LockSlot::MidiVelocity) == nullptr); // a PLUGIN step plays at the cell's velocity
    auto release = released(6, 0, 1.6f);
    release.origin = engine::EngineEvent::kOriginLive;
    REQUIRE(rec.onEvent(release, 0, 0));
    release.amount = 2.2f;
    REQUIRE(rec.onEvent(release, 0, 0));
    CHECK(lockValue(bus, 6, 0, LockSlot::MidiLength) == 2.25); // the longest hold, in quarter steps
}

TEST_CASE("Foundry drum overdubs keep the hits of previous recording passes", "[foundry][midi-in-tracks][scale-pads]")
{
    using model::LockSlot;
    auto project = model::newProject();
    constexpr int track = 2;
    auto& foundry = project->scenes[0].tracks[track];
    foundry.type = model::TrackType::Plugin;
    foundry.plugin.id = "com.hdslave.foundry";
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);

    REQUIRE(rec.onEvent(scalePad(track, 4, 105, 36 - 60, 3), 0, 0));
    REQUIRE(rec.onEvent(scalePad(track, 4, 90, 37 - 60), 0, 0));
    rec.update(true, false);
    REQUIRE(rec.onEvent(key(track, 4, 80, 43 - 60), 0, 0));
    CHECK(lockValue(bus, track, 4, LockSlot::MidiNote) == 36.0);
    CHECK(lockValue(bus, track, 4, LockSlot::Note2) == 1.0);
    CHECK(lockValue(bus, track, 4, LockSlot::Note3) == 7.0);
    CHECK(cell(bus, 0, 0, track, 4).offset == 3);
    CHECK(cell(bus, 0, 0, track, 4).velocity == 105);
    rec.update(true, false);

    REQUIRE(bus.undo());
    CHECK(lockValue(bus, track, 4, LockSlot::Note2) == 1.0);
    CHECK(lockValue(bus, track, 4, LockSlot::Note3) == 0.0);

    REQUIRE(rec.onEvent(key(track, 4, 80, 43 - 60), 0, 0));
    auto erase = hit(track, 4, 0);
    erase.kind = engine::EngineEvent::Kind::ErasedStep;
    REQUIRE(rec.onEvent(erase, 0, 0));
    REQUIRE(rec.onEvent(key(track, 4, 80, 42 - 60), 0, 0));
    CHECK(lockValue(bus, track, 4, LockSlot::MidiNote) == 42.0);
    CHECK(lockValue(bus, track, 4, LockSlot::Note2) == 0.0);

    // A PITCH the step had moved its drums: they stay where they sounded, and the new one lands where it was played.
    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {track}, 4};
    REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(at, LockSlot::Pitch, edit::SetStepLock::Lock {2.0})));
    rec.update(true, false);
    REQUIRE(rec.onEvent(key(track, 4, 80, 48 - 60), 0, 0));
    CHECK(lockValue(bus, track, 4, LockSlot::MidiNote) == 44.0);
    CHECK(lockValue(bus, track, 4, LockSlot::Note2) == 4.0);
    CHECK(lockOf(bus, track, 4, LockSlot::Pitch) == nullptr);
}

TEST_CASE("end to end: a chord on three SCALE pads records all three on MIDI and PLUGIN tracks",
          "[midi-in-tracks][scale-pads]")
{
    using model::LockSlot;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    CAPTURE(static_cast<int>(type));
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = type;
    track.midi.notes[0] = 60; // NOTE = the SCALE root: pad 1 plays it
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    r.bus.replaceProject(std::move(project));
    r.eng->transport().setTempo(120.0);
    r.perf.setSelected(3);
    r.perf.setPadMode(domain::PadMode::Scale);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);
    const std::array<int, 3> chord {0, 4, 7}; // three pads at once
    for (int pad : chord)
        r.perf.padPress(pad, 100);
    r.run(40);
    for (int pad : chord)
        r.perf.padRelease(pad);
    r.run(4);
    r.perf.stop();
    r.run(1);

    int steps = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        if (cell(r.bus, 0, 0, 3, s).trig != model::Trig::Full)
            continue;
        ++steps;
        std::vector<int> heard;
        if (type == model::TrackType::Midi)
        {
            const auto& pat = r.bus.project().scenes[0].patterns[0];
            for (const auto& note : pat.midiNotes)
                if (note.track == 3 && note.step(pat.length) == s)
                    heard.push_back(note.pitch);
            std::sort(heard.begin(), heard.end());
        }
        else
        {
            heard.push_back(static_cast<int>(lockValue(r.bus, 3, s, LockSlot::MidiNote)));
            for (auto slot : {LockSlot::Note2, LockSlot::Note3, LockSlot::Note4})
                if (const int offset = static_cast<int>(lockValue(r.bus, 3, s, slot)); offset > 0)
                    heard.push_back(heard[0] + offset);
        }
        std::vector<int> played; // the notes the pads played (SET SCALE (MIDI))
        for (int pad : chord)
            played.push_back(engine::notes::midiScalePadNote(r.eng->router().settings(0, 3), pad));
        std::sort(played.begin(), played.end());
        CHECK(heard == played);
        CHECK(played.size() == 3);
        CHECK(played.front() == 60); // pad 1: the root, the track's NOTE
    }
    CHECK(steps == 1);
}

TEST_CASE("Recorded chord uses the release of each key even in reverse order", "[domain][roll]")
{
    edit::CommandBus bus;
    auto& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    scene.tracks[0].type = model::TrackType::Midi;
    domain::Recorder rec(bus);
    auto e = hit(0, 0, 38);
    e.origin = engine::EngineEvent::kOriginMidi;
    e.tick = e.rawTick = 3;
    e.keyId = 42;
    REQUIRE(rec.onEvent(e, 0, 0));
    e.keyId = 43;
    e.semitones = 7;
    e.value = 101;
    REQUIRE(rec.onEvent(e, 0, 0));
    e.kind = engine::EngineEvent::Kind::RecordedLength;
    e.amount = 0.25f;
    REQUIRE(rec.onEvent(e, 0, 0));
    e.amount = 1.5f;
    e.keyId = 42;
    REQUIRE(rec.onEvent(e, 0, 0));
    rec.update(false, false);
    const auto& notes = scene.patterns[0].midiNotes;
    REQUIRE(notes.size() == 2);
    CHECK(notes[1].pitch - notes[0].pitch == 7);
    CHECK(notes[0].length == 180);
    CHECK(notes[1].length == 30);
    CHECK(notes[0].velocity == 38);
    CHECK(notes[1].velocity == 101);
    bus.undo();
    CHECK(notes.empty());
}

TEST_CASE("end to end: a step entered after a SCALE pad holds what REC stores for the same pad", "[scale-pads][step-scale]")
{
    using model::LockSlot;
    using model::TrackType;
    struct Case
    {
        const char* name;
        TrackType type;
        std::array<int, 3> notes; // NOTE, NOTE2, NOTE3
        int scale, area, degrees, root, transpose;
        int recorded; // of the sixteen pads
    };
    constexpr int kDrums = model::scales::kDrumMap, kFoundry = -1;
    const auto c = GENERATE_COPY(values<Case>({
        {"SAMPLE", TrackType::Sample, {60, 0, 0}, 2, -1, 0, 3, 5, 16},
        {"MIDI chromatic", TrackType::Midi, {60, 0, 0}, 0, 0, 0, 60, 0, 16},
        {"MIDI past the notes a step holds", TrackType::Midi, {48, 0, 0}, 0, 1, 3, 90, -5, 6}, // 114–119, then none
        {"MIDI DRUM MAP", TrackType::Midi, {60, 4, 7}, kDrums, 0, 0, 60, 0, 15}, // pad 6 is OFF
        {"PLUGIN with a chord", TrackType::Plugin, {57, 3, 7}, 5, -1, 2, 62, 7, 16},
        {"Foundry", TrackType::Plugin, {60, 0, 0}, kFoundry, 0, 0, 36, 0, 16},
        {"AS-1", TrackType::As1, {50, 0, 0}, 4, 0, 0, 48, 2, 16},
    }));
    CAPTURE(c.name);
    constexpr int kTrack = 3;
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[kTrack];
    track.type = c.type;
    std::copy(c.notes.begin(), c.notes.end(), track.midi.notes.begin());
    if (c.type == TrackType::As1)
        track.midi.synthPreset = model::kAs1SynthPreset;
    track.seq.transpose = c.transpose;
    track.playback.pitchCents = 1000; // the upper pads reach the end of PITCH
    if (c.scale == kFoundry)
    {
        track.plugin.id = model::drums::kFoundryId;
        track.midiScale = model::drums::foundryPadMap();
    }
    else if (c.type == TrackType::Sample)
    {
        track.padScale.type = c.scale;
        track.padScale.windowOffset = c.area;
        track.padScale.keyShift = c.root;
    }
    else
    {
        track.midiScale.type = c.scale;
        track.midiScale.position = c.area;
        track.midiScale.degreeOffset = c.degrees;
        track.midiScale.rootNote = c.root;
        track.midiScale.drumNotes[5] = model::scales::kDrumOff;
    }
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    edit::CommandBus entered(std::make_unique<model::Project>(*project));
    r.bus.replaceProject(std::move(project));
    const auto& image = r.bus.project().scenes[0].tracks[kTrack];
    r.perf.setSelected(kTrack);
    r.perf.setPadMode(domain::PadMode::Scale);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);

    const domain::TrackPattern at {0, 0, kTrack};
    int recorded = 0;
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        CAPTURE(pad);
        const auto pitch = domain::scalePadSemitones(image, pad);
        if (pitch)
            CHECK(*pitch == engine::notes::scalePadSemitones(r.eng->router().settings(0, kTrack), pad));
        r.perf.padPress(pad, 100);
        r.run(2);
        r.perf.padRelease(pad);
        r.run(2);
        const auto& take = r.bus.project().scenes[0].patterns[0];
        int step = -1;
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (! take.cells[kTrack][static_cast<std::size_t>(s)].empty())
                step = s;
        domain::PadPitches pitches;
        if (pitch)
            pitches.add(*pitch);
        const auto target = static_cast<std::size_t>(std::max(step, 0));
        const int changed = domain::setStepPitches(entered, at, base::stepBit(static_cast<int>(target)), pitches,
                                                   model::Trig::Full);
        CHECK(changed == (step >= 0 ? 1 : 0));
        const auto locks = [&](const edit::CommandBus& bus) {
            std::vector<std::pair<LockSlot, double>> out;
            for (const auto& l : bus.project().scenes[0].patterns[0].locks)
                if (l.track == kTrack && l.slot != LockSlot::MidiLength) // the pad's hold
                    out.emplace_back(l.slot, l.value);
            return out;
        };
        CHECK(locks(r.bus) == locks(entered));
        recorded += step >= 0 ? 1 : 0;
        // The next pad on an empty track again, in a take of its own.
        domain::clearTriggers(r.bus, at, ~base::StepMask {});
        domain::clearTriggers(entered, at, ~base::StepMask {});
        r.rec.update(true, false);
    }
    CHECK(recorded == c.recorded);
}

// ---- each note of a recorded chord keeps its own velocity and length ----
namespace
{
// A silent instrument that adds TRANSPOSE itself, or does not.
struct Synth final : engine::sources::InstrumentSource
{
    explicit Synth(bool t) : takes(t) {}
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    bool takesTranspose() const noexcept override { return takes; }
    const bool takes;
};
// The release of the key or SCALE pad that played `semitones`.
engine::EngineEvent keyUp(int track, int step, float steps, int semitones, bool pad = false)
{
    auto e = released(track, step, steps);
    e.origin = pad ? engine::EngineEvent::kOriginLive : engine::EngineEvent::kOriginMidi;
    e.pitched = true;
    e.semitones = static_cast<std::int8_t>(semitones);
    return e;
}
// A step's notes as the roll shows them: {pitch, velocity, length in steps}, lowest NOTE slot first.
using Heard = std::vector<std::array<double, 3>>;
Heard heardOn(const edit::CommandBus& bus, int t, int step)
{
    const auto& scene = bus.project().scenes[0];
    const auto& trk = scene.tracks[static_cast<std::size_t>(t)];
    std::array<domain::StepNote, base::kMidiNotesPerStep> notes {};
    const int n = domain::stepNotes(scene.patterns[0], trk.midi, trk.type, t, step, notes);
    Heard heard;
    for (const auto& note : std::span(notes).first(static_cast<std::size_t>(n)))
        heard.push_back({static_cast<double>(note.pitch),
                         static_cast<double>(domain::stepNoteVelocity(scene.patterns[0], trk, t, step, note.slot)),
                         domain::stepNoteLengthTicks(scene.patterns[0], trk.midi, t, step, note.slot) / 120.0});
    return heard;
}
int ownLocks(const edit::CommandBus& bus, int t, int step)
{
    int n = 0;
    for (const auto& l : bus.project().scenes[0].patterns[0].locks)
        n += l.track == t && l.step == step && model::ownNoteSlot(l.slot) ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("Each key of a recorded chord keeps its own velocity and length", "[midi-in-tracks][chord-notes]")
{
    using model::LockSlot;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    CAPTURE(static_cast<int>(type));
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[2].type = type;
    scene.tracks[2].midi.length = 1.0;
    scene.tracks[2].seq.transpose = 2;
    auto& before = scene.patterns[0]; // an older chord with own values: the take replaces it
    before.cells[2][4] = {model::Trig::Full, 60, 0, 0};
    before.setLock({4, 2, LockSlot::Note2, 5.0});
    before.setLock({4, 2, LockSlot::NoteVel1, 0.1});
    before.setLock({4, 2, LockSlot::NoteLen2, 0.25});
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);

    REQUIRE(rec.onEvent(key(2, 4, 75, 7), 0, 0));
    CHECK(ownLocks(bus, 2, 4) == 0);
    REQUIRE(rec.onEvent(key(2, 4, 100, 0), 0, 0));
    REQUIRE(rec.onEvent(key(2, 4, 33, 4), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{58, 100, 1}, {62, 33, 1}, {65, 75, 1}}); // no key is up: the track's LENGTH
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.9f, 4), 0, 0)); // the first one up: the others are still held
    CHECK(heardOn(bus, 2, 4) == Heard {{58, 100, 1}, {62, 33, 1}, {65, 75, 1}});
    REQUIRE(rec.onEvent(keyUp(2, 4, 3.1f, 0), 0, 0)); // the longest is the step's LENGTH
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiLength) == 3.0);
    CHECK(heardOn(bus, 2, 4) == Heard {{58, 100, 3}, {62, 33, 1}, {65, 75, 3}});
    REQUIRE(rec.onEvent(keyUp(2, 4, 2.0f, 7), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{58, 100, 3}, {62, 33, 1}, {65, 75, 2}});
    // Another key below and louder: it is the step's NOTE and VELOCITY now, and every key keeps what it played.
    REQUIRE(rec.onEvent(key(2, 4, 120, -5), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.5f, -5), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{53, 120, 0.5}, {58, 100, 3}, {62, 33, 1}, {65, 75, 2}});
    CHECK(cell(bus, 0, 0, 2, 4).velocity == 120);
    // A key played twice on the step: its louder and its longer time.
    REQUIRE(rec.onEvent(key(2, 4, 90, 4), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.25f, 4), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{53, 120, 0.5}, {58, 100, 3}, {62, 90, 1}, {65, 75, 2}});
    // One key alone is the step's: no value of its own.
    REQUIRE(rec.onEvent(key(2, 8, 40, 0), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 8, 0.5f, 0), 0, 0));
    CHECK(ownLocks(bus, 2, 8) == 0);
    CHECK(heardOn(bus, 2, 8) == Heard {{58, 40, 0.5}});

    rec.update(true, false); // STOP
    REQUIRE(perf.undoRecordingPass()); // SHIFT + REC: the step as it was
    CHECK(lockValue(bus, 2, 4, LockSlot::NoteVel1) == 0.1);
    CHECK(lockValue(bus, 2, 4, LockSlot::NoteLen2) == 0.25);
    CHECK(ownLocks(bus, 2, 4) == 2);
}

TEST_CASE("SCALE pads record their own velocities where the track plays them, and always their lengths",
          "[midi-in-tracks][scale-pads][chord-notes]")
{
    enum class Case
    {
        Plugin,
        VelocityOff,
        FixedVelocity
    };
    const auto c = GENERATE(Case::Plugin, Case::VelocityOff, Case::FixedVelocity);
    CAPTURE(static_cast<int>(c));
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = c == Case::Plugin ? model::TrackType::Plugin : model::TrackType::Midi;
    track.midi.velocity = c == Case::FixedVelocity ? 80 : 0;
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(scalePad(3, 0, 60, 7), 0, 0));
    REQUIRE(rec.onEvent(scalePad(3, 0, 120, 0), 0, 0));
    REQUIRE(rec.onEvent(scalePad(3, 0, 30, 3), 0, 0));
    REQUIRE(rec.onEvent(keyUp(3, 0, 2.0f, 0, true), 0, 0));
    REQUIRE(rec.onEvent(keyUp(3, 0, 0.5f, 3, true), 0, 0));
    REQUIRE(rec.onEvent(keyUp(3, 0, 1.0f, 7, true), 0, 0));
    if (c == Case::FixedVelocity) // every pad sounded at the track's VELOCITY
        CHECK(heardOn(bus, 3, 0) == Heard {{60, 80, 2}, {63, 80, 0.5}, {67, 80, 1}});
    else
        CHECK(heardOn(bus, 3, 0) == Heard {{60, 120, 2}, {63, 30, 0.5}, {67, 60, 1}});
    if (c == Case::FixedVelocity)
        return;
    // A MIDI IN key joins the pads: one longest note and one loudest, whichever they came from.
    REQUIRE(rec.onEvent(key(3, 0, 127, 12), 0, 0));
    REQUIRE(rec.onEvent(keyUp(3, 0, 1.0f, 12), 0, 0));
    CHECK(heardOn(bus, 3, 0) == Heard {{60, 120, 2}, {63, 30, 0.5}, {67, 60, 1}, {72, 127, 1}});
    REQUIRE(rec.onEvent(scalePad(3, 0, 64, -2), 0, 0));
    CHECK(heardOn(bus, 3, 0) == Heard {{58, 64, 2}, {60, 120, 2}, {63, 30, 0.5}, {67, 60, 1}, {72, 127, 1}});
}

TEST_CASE("Recorded own values: a replaced key takes none, an AS-1 track has none, an exchanged track keeps its keys",
          "[midi-in-tracks][chord-notes]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[1].type = model::TrackType::As1;
    scene.tracks[2].type = model::TrackType::Midi;
    scene.patterns[0].cells[1][0] = {model::Trig::Full, 60, 0, 0};
    scene.patterns[0].setLock({0, 1, model::LockSlot::NoteVel1, 0.5});
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(key(1, 0, 90, 0), 0, 0));
    REQUIRE(rec.onEvent(key(1, 0, 70, 5), 0, 0)); // the AS-1 plays the latest key
    REQUIRE(rec.onEvent(keyUp(1, 0, 3.0f, 0), 0, 0));
    REQUIRE(rec.onEvent(keyUp(1, 0, 1.0f, 5), 0, 0));
    CHECK(ownLocks(bus, 1, 0) == 0);
    CHECK(heardOn(bus, 1, 0) == Heard {{65, 70, 3}});

    for (int k = 0; k < 8; ++k)
        REQUIRE(rec.onEvent(key(2, 4, 100 + k, k), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.5f, 0), 0, 0)); // the softest, up already
    REQUIRE(rec.onEvent(keyUp(2, 4, 4.0f, 7), 0, 0));
    CHECK(heardOn(bus, 2, 4)[0] == std::array<double, 3> {60, 100, 0.5});
    REQUIRE(rec.onEvent(key(2, 4, 110, -1), 0, 0)); // a ninth, louder: it takes the softest's place, not its length
    CHECK(heardOn(bus, 2, 4)[0] == std::array<double, 3> {59, 110, 4});

    REQUIRE(bus.execute(domain::scenes::exchangeTracks(bus.project(), 0, 2, 9)));
    rec.exchangeTracks(0, 2, 9);
    REQUIRE(rec.onEvent(keyUp(9, 4, 1.0f, -1), 0, 0)); // (its event names the track as it is now)
    CHECK(heardOn(bus, 9, 4)[0] == std::array<double, 3> {59, 110, 1});
    CHECK(heardOn(bus, 9, 4)[1] == std::array<double, 3> {61, 101, 4});
}

TEST_CASE("Foundry overdubs keep the velocity and length of the hits already on the step",
          "[foundry][midi-in-tracks][scale-pads][chord-notes]")
{
    auto project = model::newProject();
    auto& foundry = project->scenes[0].tracks[2];
    foundry.type = model::TrackType::Plugin;
    foundry.plugin.id = "com.hdslave.foundry";
    edit::CommandBus bus(std::move(project));
    domain::Recorder rec(bus);
    REQUIRE(rec.onEvent(scalePad(2, 4, 100, 36 - 60), 0, 0));
    REQUIRE(rec.onEvent(scalePad(2, 4, 40, 38 - 60), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 4, 1.0f, 36 - 60, true), 0, 0));
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.5f, 38 - 60, true), 0, 0));
    rec.update(true, false);
    REQUIRE(rec.onEvent(scalePad(2, 4, 120, 42 - 60), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{36, 100, 1}, {38, 40, 0.5}, {42, 120, 1}});
    REQUIRE(rec.onEvent(keyUp(2, 4, 2.0f, 42 - 60, true), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{36, 100, 1}, {38, 40, 0.5}, {42, 120, 2}});
    rec.update(true, false);
    REQUIRE(rec.onEvent(scalePad(2, 4, 50, 46 - 60), 0, 0)); // a short one does not shorten the others
    REQUIRE(rec.onEvent(keyUp(2, 4, 0.25f, 46 - 60, true), 0, 0));
    CHECK(heardOn(bus, 2, 4) == Heard {{36, 100, 1}, {38, 40, 0.5}, {42, 120, 2}, {46, 50, 0.25}});
}

TEST_CASE("end to end: three SCALE pads of one step record their own velocities and holds",
          "[midi-in-tracks][scale-pads][chord-notes]")
{
    const bool takes = GENERATE(false, true); // the plug-in adds TRANSPOSE itself
    CAPTURE(takes);
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = model::TrackType::Plugin;
    track.seq.transpose = 5;
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    r.bus.replaceProject(std::move(project));
    Synth synth(takes);
    r.eng->setInstrument(0, 3, &synth);
    r.eng->transport().setTempo(120.0);
    r.perf.setSelected(3);
    r.perf.setPadMode(domain::PadMode::Scale);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);
    const std::array<std::pair<int, int>, 3> pads {{{0, 50}, {4, 110}, {7, 80}}};
    for (const auto& [pad, velocity] : pads)
        r.perf.padPress(pad, velocity);
    for (const auto& [pad, velocity] : pads) // one step (125 ms at 44.1 kHz) more for each
    {
        r.run(86);
        r.perf.padRelease(pad);
    }
    r.run(4);
    r.perf.stop();
    r.run(1);
    const auto first = [&] {
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (cell(r.bus, 0, 0, 3, s).trig == model::Trig::Full)
                return s;
        return -1;
    }();
    REQUIRE(first >= 0);
    const auto heard = heardOn(r.bus, 3, first);
    REQUIRE(heard.size() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        CHECK(heard[i][1] == pads[i].second);
        CHECK(heard[i][2] == static_cast<double>(i + 1));
        CHECK(heard[i][0] ==
              engine::notes::midiScalePadNote(r.eng->router().settings(0, 3), pads[i].first) - (takes ? 0 : 5));
    }
    r.eng->setInstrument(0, 3, nullptr);
}

TEST_CASE("end to end: a plug-in that adds TRANSPOSE itself records its keys as played, any other less TRANSPOSE",
          "[midi-in-tracks][scale-pads][transpose]")
{
    using model::LockSlot;
    const bool takes = GENERATE(true, false);
    const bool midi = GENERATE(true, false); // a MIDI IN key, or a SCALE pad
    CAPTURE(takes, midi);
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = model::TrackType::Plugin;
    track.midi.notes[0] = 60;
    track.seq.transpose = 5;
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    r.bus.replaceProject(std::move(project));
    Synth synth(takes);
    r.eng->setInstrument(0, 3, &synth);
    r.eng->transport().setTempo(120.0);
    r.perf.setSelected(3);
    r.perf.setPadMode(domain::PadMode::Scale);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(8);
    int played = 67;
    if (midi)
        REQUIRE(r.eng->router().pushMidi(3, 0, 67, 0, 0, 100, 7));
    else
    {
        r.perf.padPress(4, 100);
        played = engine::notes::midiScalePadNote(r.eng->router().settings(0, 3), 4);
    }
    r.run(4);
    r.perf.stop();
    r.run(1);
    REQUIRE(r.rec.recorded() == 1);
    int steps = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        if (cell(r.bus, 0, 0, 3, s).trig == model::Trig::Full)
        {
            ++steps;
            // What the step sends: its NOTE, and TRANSPOSE too unless the plug-in adds it to this note as it did live.
            CHECK(lockValue(r.bus, 3, s, LockSlot::MidiNote) == played - (takes ? 0 : 5));
        }
    CHECK(steps == 1);
    r.eng->setInstrument(0, 3, nullptr);
}

TEST_CASE("SCALE pads put on steps leave TRANSPOSE to a plug-in that adds it itself, as REC does",
          "[step-scale][scale-pads][transpose]")
{
    using model::LockSlot;
    const bool takes = GENERATE(true, false);
    CAPTURE(takes);
    LiveRig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[3];
    track.type = model::TrackType::Plugin;
    track.midi.notes[0] = 60;
    track.seq.transpose = 5;
    r.eng->installScene(*engine::scene::buildSceneImage(*project, 0, r.eng->fx()));
    r.bus.replaceProject(std::move(project));
    Synth synth(takes);
    r.eng->setInstrument(0, 3, &synth);
    r.perf.setSelected(3);
    r.perf.setPadMode(domain::PadMode::Scale);
    r.run(2);
    const auto keyOf = [&](int pad) {
        return engine::notes::midiScalePadNote(r.eng->router().settings(0, 3), pad) - (takes ? 0 : 5);
    };
    // Hit a pad, then a step key.
    r.perf.padPress(4, 100);
    r.run(1);
    r.perf.padRelease(4);
    REQUIRE(r.perf.toggleStep(0, 0, 3, 2));
    CHECK(lockValue(r.bus, 3, 2, LockSlot::MidiNote) == keyOf(4));
    // Hold a step and hit two pads: its chord.
    const domain::HeldSteps held {{0, 0, 3}, base::stepBit(6), {}, 1};
    REQUIRE(r.perf.padToSteps(6, held, static_cast<int>(model::Trig::Full)));
    CHECK(lockValue(r.bus, 3, 6, LockSlot::MidiNote) == keyOf(6));
    REQUIRE(r.perf.padToSteps(9, held, static_cast<int>(model::Trig::Full))); // pad 6 is still down
    CHECK(lockValue(r.bus, 3, 6, LockSlot::MidiNote) == keyOf(6));
    CHECK(lockValue(r.bus, 3, 6, LockSlot::Note2) == keyOf(9) - keyOf(6));
    // The plug-in goes: the next steps lose TRANSPOSE, which playback adds again.
    r.eng->setInstrument(0, 3, nullptr);
    r.run(2);
    REQUIRE(r.perf.padToSteps(6, {{0, 0, 3}, base::stepBit(9), {}, 2}, static_cast<int>(model::Trig::Full)));
    CHECK(lockValue(r.bus, 3, 9, LockSlot::MidiNote) ==
          engine::notes::midiScalePadNote(r.eng->router().settings(0, 3), 6) - 5);
}
