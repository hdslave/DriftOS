// domain::Recorder: the engine's recorded hits and erased steps written into the pattern, one recording pass = one
// undo step labelled RECORD (EDT-U3), closed by STOP or REC off; end to end through a real engine (SEQ-013/041/046).
#include "domain/Recorder.h"

#include "base/rt/RealtimeContract.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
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
    e.offset24 = static_cast<std::int8_t>(offset);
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
    CHECK(rec.onEvent(hit(2, 4, 90, 30), 1, 3));
    CHECK(rec.passOpen());
    CHECK(rec.onEvent(hit(2, 8, 0), 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Full);
    CHECK(cell(bus, 1, 3, 2, 4).velocity == 90);
    CHECK(cell(bus, 1, 3, 2, 4).offset == 23); // clamped to the cell's range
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
    REQUIRE(rec.onEvent(key(2, 4, 120, 14), 0, 0)); // a fifth, louder than the softest: replaces it
    CHECK(lockValue(bus, 2, 4, LockSlot::Note4) == 14.0);
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiVelocity) == 120.0);
    REQUIRE(rec.onEvent(key(2, 4, 30, -5), 0, 0)); // a sixth, softer than all four: not kept
    CHECK(lockValue(bus, 2, 4, LockSlot::MidiNote) == 46.0);
    CHECK(rec.recorded() == 5);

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
    CHECK(lockValue(r.bus, 1, step, LockSlot::MidiNote) == 60.0);
    CHECK(lockValue(r.bus, 1, step, LockSlot::Note2) == 4.0);
    CHECK(lockValue(r.bus, 1, step, LockSlot::Note3) == 7.0);
    CHECK(lockValue(r.bus, 1, step, LockSlot::Note4) == 0.0);
    CHECK(lockValue(r.bus, 1, step, LockSlot::MidiVelocity) == 100.0);
    CHECK(lockValue(r.bus, 1, step, LockSlot::MidiLength) == 2.0);
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
    REQUIRE(r.perf.undoRecordingPass());
    CHECK(cell(r.bus, 0, 0, 1, step).trig == model::Trig::Off);
    CHECK(lockOf(r.bus, 1, step, LockSlot::MidiNote) == nullptr);
    CHECK(lockOf(r.bus, 1, step, LockSlot::MidiLength) == nullptr);
}
