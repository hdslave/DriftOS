// domain::Performer: the physical UI's engine-facing actions — pad notes through the velocity curve, the pad state,
// the transport state machine (PLAY / STOP / REC, pre-count, following the feed), mutes and solos as undoable edits,
// the scene / pattern queue, step entry, pattern length, PATTERN + pad clear and SHIFT + REC's undo of a pass.
// Covers PAD-001/002, SEQ-006/040/044, SCN-011/020/021, A p.23 / p.89.
#include "domain/Performer.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

using domain::PadMode;
using domain::Performer;
using domain::TransportState;
using engine::Engine;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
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
        e.peaksTaken(e.uiFeed()); // a look after every block, so that a peak is the last block's alone
    }
}

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    Performer perf {bus, &bridge};
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
        const auto f = engine->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
};
} // namespace

TEST_CASE("velocity curves: LINEAR is the identity, HARD is quieter, SOFT louder, FIXED ignores hit strength")
{
    using domain::VelocityCurve;
    CHECK(domain::applyVelocityCurve(0, VelocityCurve::Linear, 100) == 0);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Linear, 100) == 64);
    CHECK(domain::applyVelocityCurve(200, VelocityCurve::Linear, 100) == 127);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard3, 100) < domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100));
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100) < 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100) > 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft3, 100) > domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100));
    CHECK(domain::applyVelocityCurve(1, VelocityCurve::Hard3, 100) == 1); // a hit never becomes silent
    CHECK(domain::applyVelocityCurve(127, VelocityCurve::Hard3, 100) == 127);
    CHECK(domain::applyVelocityCurve(10, VelocityCurve::Fixed, 90) == 90);
    CHECK(domain::padVelocity(10, {VelocityCurve::Linear, 100}) == 10); // no machine-wide switch: the track decides
    CHECK(domain::padVelocity(0, {VelocityCurve::Linear, 100}) == 0);
}

TEST_CASE("aftertouch feel: the defaults pass pad pressure through; THRESHOLD, SENSITIVITY and CURVE shape it",
          "[aftertouch]")
{
    using domain::PressureFeel;
    using domain::VelocityCurve;
    const PressureFeel plain {};
    for (int v = 0; v <= 127; ++v)
        CHECK(domain::shapePressure(v, plain) == v);
    PressureFeel threshold {8, VelocityCurve::Linear, 20};
    CHECK(domain::shapePressure(20, threshold) == 0);  // at or below the threshold: not pressed
    CHECK(domain::shapePressure(21, threshold) == 1);  // just above: the bottom of the range
    CHECK(domain::shapePressure(127, threshold) == 127);
    CHECK(domain::shapePressure(74, threshold) == 64); // (74 − 20) · 127 / 107 = 64.1
    PressureFeel hot {16, VelocityCurve::Linear, 0};
    CHECK(domain::shapePressure(32, hot) == 64);
    CHECK(domain::shapePressure(100, hot) == 127); // clamped
    PressureFeel cool {4, VelocityCurve::Linear, 0};
    CHECK(domain::shapePressure(100, cool) == 50);
    CHECK(domain::shapePressure(1, cool) == 1); // a pressed pad stays pressed
    PressureFeel hard {8, VelocityCurve::Hard2, 0};
    CHECK(domain::shapePressure(64, hard) == domain::applyVelocityCurve(64, VelocityCurve::Hard2, 127));
    CHECK(domain::shapePressure(64, hard) < 64);
    PressureFeel fixed {8, VelocityCurve::Fixed, 0}; // FIXED is not a pressure curve: LINEAR
    CHECK(domain::shapePressure(40, fixed) == 40);

    // The Performer shapes what it posts; the engine's router holds the shaped value.
    Rig r;
    r.perf.setPadMode(PadMode::Play);
    r.settle();
    REQUIRE(r.perf.padPress(2, 100) > 0);
    r.perf.setPressureFeel(threshold);
    r.perf.padPressure(2, 74);
    r.settle();
    CHECK(r.engine->router().padPressure()[2] == 64);
    r.perf.setPressureFeel(plain);
    r.perf.padPressure(2, 74);
    r.settle();
    CHECK(r.engine->router().padPressure()[2] == 74);
    r.perf.padRelease(2);
    r.settle();
}

TEST_CASE("pad state and notes reach the engine's note router")
{
    Rig r;
    r.perf.setPadMode(PadMode::Mute);
    r.perf.setSelected(5);
    r.perf.setShift(true);
    r.settle();
    const auto& ps = r.engine->router().padState();
    CHECK(ps.mode == engine::notes::PadMode::Mute);
    CHECK(ps.selected == 5);
    CHECK(ps.shift);
    r.perf.setShift(false);
    r.perf.setPadMode(PadMode::Play);
    r.settle();
    CHECK_FALSE(r.engine->router().padState().shift);

    r.perf.setFeel({domain::VelocityCurve::Fixed, 77});
    CHECK(r.perf.padPress(3, 20) == 77);
    CHECK(r.perf.padPress(-1, 20) == 0);
    CHECK(r.perf.padPress(base::kPads, 20) == 0);
    r.perf.padRelease(3);
    r.settle();
    CHECK(r.bridge.dropped() == 0);

    Performer offline {r.bus, nullptr}; // no engine: nothing is posted, nothing breaks
    CHECK(offline.padPress(0, 100) == 0);
    offline.play();
    CHECK(offline.transport() == TransportState::Playing);
}

TEST_CASE("PLAY / STOP: play, pause, continue, stop, hard stop (SEQ-006)")
{
    Rig r;
    using S = engine::transport::State;
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Playing);
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Paused);
    CHECK(r.engine->transport().state() == S::Paused);
    r.perf.play();
    r.settle();
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.stop();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
    CHECK(r.engine->transport().state() == S::Stopped);
    r.perf.stop(); // again: the hard stop
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
}

namespace
{
// The sample and the pattern outlive the engine that plays them (a base constructed before Rig).
struct StopSources
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample {dsp::allocateSampleBuffer(44100, 1, 44100.0)};
    engine::seq::PatternData pattern;
};
// Three tracks sounding a one-second sample: track 1 a sequenced one-shot on step 1, track 2 a TOGGLE pad's loop
// (256 frames: it wraps before the next STOP), track 3 a live one-shot that plays on after its pad's release.
struct StopRig : StopSources, Rig
{
    StopRig()
    {
        REQUIRE(sample);
        std::fill_n(dsp::writableChannel(sample.get(), 0), 44100, 0.5f);
        pattern.cells[0][0].velocity = 100;
        pattern.stepTracks[0] = 1;
        pattern.tracksWithSteps = 1;
        engine->sequencer().install(0, 0, &pattern);
        perf.setPadMode(PadMode::Play);
        for (int t : {0, 1, 2})
            REQUIRE(bridge.installSample(0, t, sample.get()));
        auto playback = engine->playback(0, 1);
        playback.region.length = 256;
        playback.region.loop = true;
        engine->setPlayback(0, 1, playback);
        engine->router().setTrackParam(0, 1, engine::notes::TrackField::TriggerMode,
                                       static_cast<float>(model::TriggerMode::Toggle));
    }
    void playAll()
    {
        perf.play();
        settle();
        REQUIRE(perf.padPress(1, 100) > 0);
        perf.padRelease(1);
        REQUIRE(perf.padPress(2, 100) > 0); // a live one-shot keeps playing after pad release
        perf.padRelease(2);
        settle();
        for (int t : {0, 1, 2})
            REQUIRE(peak(t) > 0.01f);
    }
    float peak(int t) const { return engine->uiFeed().peak[static_cast<std::size_t>(t)][0]; }
};
} // namespace

TEST_CASE("STOP: first press fades sequenced and live samples by default, loops only when selected", "[stop-tails]")
{
    const bool loopsOnly = GENERATE(false, true);
    StopRig r;
    CHECK(r.engine->stopSamples() == engine::Engine::StopSamples::All);
    if (loopsOnly)
        REQUIRE(r.bridge.control(engine::bridge::ControlId::StopSamples, 1.0f));
    CHECK_FALSE(r.perf.stopCutsAll()); // FIRST PRESS CUTS ALL: OFF by default
    r.playAll();

    r.perf.stop();
    r.settle();
    REQUIRE_FALSE(r.engine->uiFeed().playing);
    for (int t : {0, 2})
        CHECK((loopsOnly ? r.peak(t) > 0.01f : r.peak(t) == 0.0f));
    CHECK(r.peak(1) == 0.0f); // the loop faded

    REQUIRE(r.perf.padPress(1, 100) > 0); // its TOGGLE pad starts the loop again (no toggle off of a silent note)
    r.perf.padRelease(1);
    r.settle();
    CHECK(r.peak(1) > 0.01f);

    r.perf.stop();
    r.settle();
    for (int t : {0, 1, 2})
        CHECK(r.peak(t) == 0.0f);

    REQUIRE(r.perf.padPress(1, 100) > 0);
    r.settle();
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("STOP: with PLAY ON, loops play on until the second press", "[stop-tails]")
{
    StopRig r;
    REQUIRE(r.bridge.control(engine::bridge::ControlId::StopSamples, 0.0f));
    r.settle();
    REQUIRE_FALSE(r.engine->stopCutsLoops());
    r.playAll();

    r.perf.stop();
    r.settle();
    REQUIRE_FALSE(r.engine->uiFeed().playing);
    for (int t : {0, 1, 2})
        CHECK(r.peak(t) > 0.01f);

    r.perf.stop();
    r.settle();
    for (int t : {0, 1, 2})
        CHECK(r.peak(t) == 0.0f);

    REQUIRE(r.perf.padPress(1, 100) > 0); // the second press forgot the toggle too
    r.settle();
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("STOP: with FIRST PRESS CUTS ALL, one press stops the sequence and cuts every voice", "[stop-tails]")
{
    StopRig r;
    r.perf.setStopCutsAll(true);
    r.playAll();

    r.perf.stop();
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    REQUIRE_FALSE(r.engine->uiFeed().playing);
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    for (int t : {0, 1, 2})
        CHECK(r.peak(t) == 0.0f);

    REQUIRE(r.perf.padPress(1, 100) > 0); // the toggle pad plays again
    r.settle();
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("STOP: a restart (Stop(1) and PLAY in one drain) keeps loops playing", "[stop-tails]")
{
    StopRig r;
    REQUIRE(r.engine->stopCutsLoops());
    r.playAll();

    REQUIRE(r.bridge.transport(engine::TransportCmd::Stop, 1.0));
    REQUIRE(r.bridge.transport(engine::TransportCmd::Play, 0.0));
    r.settle();
    REQUIRE(r.engine->uiFeed().playing);
    CHECK(r.peak(1) > 0.01f); // the loop plays on
}

TEST_CASE("STOP: PLAY during the count-in cancels it without cutting loops", "[stop-tails]")
{
    StopRig r;
    REQUIRE(r.perf.padPress(1, 100) > 0); // the TOGGLE loop, started while stopped
    r.perf.padRelease(1);
    r.settle();
    REQUIRE(r.peak(1) > 0.01f);
    r.perf.setPreCountBars(1);
    r.perf.toggleRecArm();
    r.perf.play();
    r.settle();
    REQUIRE(r.engine->transport().state() == engine::transport::State::PreCount);
    r.perf.play(); // cancels the count-in: back to step 1, not a STOP press
    r.settle();
    REQUIRE(r.engine->transport().state() == engine::transport::State::Stopped);
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("PLAY: a pause fades loops whatever SAMPLES ON FIRST PRESS says; after CONTINUE they stay silent until a "
          "new hit; one-shots ring on",
          "[stop-tails]")
{
    const bool cutsLoops = GENERATE(true, false);
    CAPTURE(cutsLoops);
    StopRig r;
    REQUIRE(r.bridge.control(engine::bridge::ControlId::StopSamples, cutsLoops ? 2.0f : 0.0f));
    r.settle();
    REQUIRE(r.engine->stopCutsLoops() == cutsLoops);
    r.playAll();

    r.perf.play(); // pause
    r.settle();
    REQUIRE(r.perf.transport() == TransportState::Paused);
    REQUIRE(r.engine->transport().state() == engine::transport::State::Paused);
    CHECK(r.peak(0) > 0.01f); // the one-shots ring on
    CHECK(r.peak(2) > 0.01f);
    CHECK(r.peak(1) == 0.0f); // the loop faded

    r.perf.play(); // CONTINUE: the loop does not come back by itself
    r.settle(64);
    REQUIRE(r.engine->transport().state() == engine::transport::State::Playing);
    CHECK(r.peak(1) == 0.0f);

    REQUIRE(r.perf.padPress(1, 100) > 0); // a new hit of its TOGGLE pad starts it (the toggle was forgotten)
    r.perf.padRelease(1);
    r.settle();
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("PLAY: a sequenced loop paused mid-pattern waits for its step after CONTINUE", "[stop-tails]")
{
    StopRig r;
    auto playback = r.engine->playback(0, 0); // track 1's step-1 sample, looping
    playback.region.length = 256;
    playback.region.loop = true;
    r.engine->setPlayback(0, 0, playback);
    r.perf.play();
    r.settle(64);
    REQUIRE(r.peak(0) > 0.01f);
    r.perf.play(); // pause, well before the pattern's end (16 steps: 2 s at 120 BPM)
    r.settle();
    CHECK(r.peak(0) == 0.0f);
    const double paused = r.engine->transport().ppq();
    REQUIRE(paused > 0.0);
    REQUIRE(paused < 2.0);
    r.perf.play();
    r.settle(64);
    CHECK(r.peak(0) == 0.0f);
    // On to step 1 of the next pass: (4 − paused) quarters at 120 BPM = 22,050 frames a quarter.
    const auto blocks = static_cast<int>((4.0 - r.engine->transport().ppq()) * 22050.0 / engine::kBlockFrames) + 8;
    r.settle(blocks);
    REQUIRE(r.engine->transport().ppq() > 4.0);
    CHECK(r.peak(0) > 0.01f);
}

TEST_CASE("PLAY: a plain pause (a MIDI Stop's Stop(0), Pause(0)) leaves loops playing", "[stop-tails]")
{
    const double plain = GENERATE(0.0, 1.0);
    CAPTURE(plain);
    StopRig r;
    r.playAll();
    if (plain == 0.0)
        REQUIRE(r.bridge.transport(engine::TransportCmd::Stop, 0.0));
    else
        REQUIRE(r.bridge.transport(engine::TransportCmd::Pause, 0.0));
    r.settle();
    REQUIRE(r.engine->transport().state() == engine::transport::State::Paused);
    CHECK(r.peak(1) > 0.01f);
}

TEST_CASE("GATE PLAY: from stop it plays from step 1 with no count-in until its end, which cuts every voice at once",
          "[gate-play]")
{
    const bool cutsAll = GENERATE(false, true); // FIRST PRESS CUTS ALL changes nothing: the cue always ends sharply
    CAPTURE(cutsAll);
    StopRig r;
    r.perf.setStopCutsAll(cutsAll);
    r.perf.setPreCountBars(1);
    r.perf.toggleRecArm(); // a PLAY would count in; a cue plays at once
    REQUIRE(r.perf.gateStart());
    CHECK(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Playing);
    r.settle();
    REQUIRE(r.engine->transport().state() == engine::transport::State::Playing);
    CHECK(r.peak(0) > 0.01f); // step 1 played
    REQUIRE(r.perf.padPress(1, 100) > 0); // the TOGGLE loop
    r.perf.padRelease(1);
    REQUIRE(r.perf.padPress(2, 100) > 0); // a live one-shot
    r.perf.padRelease(2);
    r.settle(64);
    REQUIRE(r.peak(1) > 0.01f);
    REQUIRE(r.peak(2) > 0.01f);
    CHECK_FALSE(r.perf.gateStart()); // playing: not a gate (the surface makes it a PLAY)
    CHECK(r.perf.gating());

    r.perf.gateEnd();
    CHECK_FALSE(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    CHECK(r.engine->transport().ppq() == 0.0); // back to step 1
    for (int t : {0, 1, 2})
        CHECK(r.peak(t) == 0.0f); // the hard stop: the one-shots are cut too, not only the loop

    REQUIRE(r.perf.padPress(2, 100) > 0); // a pad after the cue plays
    r.perf.padRelease(2);
    r.settle();
    REQUIRE(r.peak(2) > 0.01f);
    r.perf.gateEnd(); // a second end does nothing (no second cut)
    r.settle();
    CHECK(r.peak(2) > 0.01f);
}

TEST_CASE("GATE PLAY: a run another PLAY or STOP ended is not stopped again by the gate's end", "[gate-play]")
{
    StopRig r;
    r.engine->setStopSamples(engine::Engine::StopSamples::Loops); // keep the one-shot as a probe
    REQUIRE(r.perf.gateStart());
    r.settle();
    r.perf.stop(); // the first STOP
    CHECK_FALSE(r.perf.gating());
    r.settle();
    REQUIRE(r.peak(0) > 0.01f);
    r.perf.gateEnd(); // would be the second STOP's hard stop
    r.settle();
    CHECK(r.peak(0) > 0.01f);

    r.perf.stop();
    r.settle();
    REQUIRE(r.perf.gateStart());
    r.settle();
    r.perf.play(); // pause
    CHECK_FALSE(r.perf.gating());
    r.perf.gateEnd();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Paused);
    CHECK(r.engine->transport().state() == engine::transport::State::Paused);
}

TEST_CASE("GATE PLAY: a run the engine stopped by itself before the feed showed it is still cut by the gate's end",
          "[gate-play]")
{
    StopRig r;
    r.engine->setStopSamples(engine::Engine::StopSamples::Loops); // keep the one-shot as a probe
    REQUIRE(r.perf.gateStart());
    r.settle(64);
    REQUIRE(r.peak(0) > 0.01f);
    REQUIRE(r.bridge.transport(engine::TransportCmd::Stop, 1.0)); // a FOLLOW ACTION's STOP, the song's end
    runBlocks(*r.engine, 4);                                       // no observe: the UI has not seen it yet
    REQUIRE(r.engine->transport().state() == engine::transport::State::Stopped);
    REQUIRE(r.perf.transport() == TransportState::Playing);
    REQUIRE(r.peak(0) > 0.01f); // the engine's own (first) STOP: the one-shot rings on
    r.perf.gateEnd();
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    CHECK(r.peak(0) == 0.0f); // the cue's end cuts it all the same
}

TEST_CASE("GATE PLAY: a run that stopped or paused by itself while PLAY was held is cut by the gate's end",
          "[gate-play]")
{
    const double stop = GENERATE(1.0, 0.0); // a FOLLOW ACTION's STOP; a MIDI Stop's pause (IN START/STOP)
    CAPTURE(stop);
    StopRig r;
    r.engine->setStopSamples(engine::Engine::StopSamples::Loops); // keep the one-shot as a probe
    REQUIRE(r.perf.gateStart());
    r.settle(64);
    REQUIRE(r.perf.padPress(1, 100) > 0); // the TOGGLE loop
    r.perf.padRelease(1);
    r.settle();
    REQUIRE(r.peak(0) > 0.01f);
    REQUIRE(r.peak(1) > 0.01f);
    REQUIRE(r.bridge.transport(engine::TransportCmd::Stop, stop));
    r.settle(); // the feed shows it this time
    REQUIRE_FALSE(r.engine->uiFeed().playing);
    CHECK(r.perf.transport() == TransportState::Stopped);
    CHECK(r.perf.gating()); // PLAY is still held
    REQUIRE(r.peak(0) > 0.01f); // the one-shot rings on (and, paused, the loop plays on)

    r.perf.gateEnd();
    CHECK_FALSE(r.perf.gating());
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    CHECK(r.engine->transport().ppq() == 0.0); // a pause too goes back to step 1
    CHECK(r.peak(0) == 0.0f);
    CHECK(r.peak(1) == 0.0f);
}

TEST_CASE("GATE PLAY: a run started elsewhere after the gate's run stopped is not the gate's to end", "[gate-play]")
{
    StopRig r;
    REQUIRE(r.perf.gateStart());
    r.settle(64);
    REQUIRE(r.bridge.transport(engine::TransportCmd::Stop, 1.0)); // the song's end
    r.settle();
    REQUIRE(r.perf.gating());
    REQUIRE(r.bridge.transport(engine::TransportCmd::Play, 0.0)); // a MIDI Start
    r.settle();
    CHECK(r.perf.transport() == TransportState::Playing);
    CHECK_FALSE(r.perf.gating());
    r.perf.gateEnd(); // PLAY let go: nothing
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Playing);
    CHECK(r.peak(0) > 0.01f);
}

TEST_CASE("STOP: with FIRST PRESS CUTS REPEAT off, REPEAT goes on after the first press; the second silences held "
          "REPEAT pads until a new hit",
          "[stop-tails]")
{
    constexpr int frames = 44100;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(dsp::allocateSampleBuffer(frames, 1, 44100.0));
    REQUIRE(sample);
    std::fill_n(dsp::writableChannel(sample.get(), 0), frames, 0.5f);
    Rig r;
    r.engine->setStopSamples(engine::Engine::StopSamples::Loops); // isolate REPEAT from the sample cut
    REQUIRE(r.bridge.control(engine::bridge::ControlId::StopCutsRepeat, 0.0f, false));
    r.perf.setPadMode(PadMode::Play);
    r.perf.setSelected(1);
    REQUIRE(r.bridge.installSample(0, 0, sample.get()));
    REQUIRE(r.bridge.installSample(0, 1, sample.get()));
    auto& ribbon = r.engine->ribbon();
    ribbon.setMode(engine::mod::RibbonMode::Repeat);
    ribbon.setApplyTo(engine::mod::RibbonApplyTo::SelectedTrack);
    ribbon.setRepeatPriority(engine::mod::Ribbon::RepeatPriority::HeldFirst);
    r.perf.play();
    REQUIRE(r.perf.padPress(0, 100) > 0);
    r.settle();
    ribbon.onStrip(127, true);
    r.settle();
    REQUIRE(ribbon.repeating());

    REQUIRE_FALSE(r.engine->stopCutsRepeat());
    r.perf.stop();
    r.settle();
    REQUIRE(r.engine->uiFeed().peak[0][0] > 0.01f);
    CHECK(ribbon.repeating()); // REPEAT goes on after the first press
    r.perf.stop();
    r.settle(200);
    CHECK_FALSE(ribbon.repeating());
    CHECK(r.engine->uiFeed().peak[0][0] == 0.0f);
    r.perf.padRelease(0);
    r.settle(200); // releasing the held pad must not restart REPEAT on the selected track
    CHECK_FALSE(ribbon.repeating());
    CHECK(r.engine->uiFeed().peak[1][0] == 0.0f);

    REQUIRE(r.perf.padPress(0, 100) > 0);
    r.settle();
    CHECK(ribbon.repeating());
    CHECK(r.engine->uiFeed().peak[0][0] > 0.01f);
}

TEST_CASE("STOP: the first press stops held REPEAT until a new hit (FIRST PRESS CUTS REPEAT, the default)",
          "[stop-tails]")
{
    constexpr int frames = 44100;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(dsp::allocateSampleBuffer(frames, 1, 44100.0));
    REQUIRE(sample);
    std::fill_n(dsp::writableChannel(sample.get(), 0), frames, 0.5f);
    Rig r;
    r.perf.setPadMode(PadMode::Play);
    r.perf.setSelected(1);
    REQUIRE(r.bridge.installSample(0, 0, sample.get()));
    REQUIRE(r.bridge.installSample(0, 1, sample.get()));
    auto& ribbon = r.engine->ribbon();
    ribbon.setMode(engine::mod::RibbonMode::Repeat);
    ribbon.setApplyTo(engine::mod::RibbonApplyTo::SelectedTrack);
    ribbon.setRepeatPriority(engine::mod::Ribbon::RepeatPriority::HeldFirst);
    r.perf.play();
    REQUIRE(r.perf.padPress(0, 100) > 0);
    r.settle();
    REQUIRE(r.engine->stopCutsRepeat()); // ON by default
    ribbon.onStrip(127, true);
    r.settle();
    REQUIRE(ribbon.repeating());

    r.perf.stop();
    r.settle(200);
    REQUIRE_FALSE(r.engine->uiFeed().playing);
    CHECK_FALSE(ribbon.repeating());
    r.perf.padRelease(0);
    r.settle(200); // releasing the held pad must not restart REPEAT on the selected track
    CHECK_FALSE(ribbon.repeating());
    CHECK(r.engine->uiFeed().peak[1][0] == 0.0f);

    REQUIRE(r.perf.padPress(0, 100) > 0); // a new hit repeats again, stopped
    r.settle();
    CHECK(ribbon.repeating());
}

TEST_CASE("STOP fades a playing sample but keeps its reverb until the second press", "[stop-tails]")
{
    using namespace engine::fxbank;
    const auto [slot, meter] = GENERATE(table<int, int>(
        {{insertSlot(0, 0), 0}, {kSendSlot, engine::mix::kMeterSend}, {kMasterSlot, engine::mix::kMeterMaster}}));
    CAPTURE(slot);
    constexpr int frames = 44100;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(dsp::allocateSampleBuffer(frames, 1, 44100.0));
    REQUIRE(sample);
    std::fill_n(dsp::writableChannel(sample.get(), 0), frames, 0.5f);
    Rig r;
    r.perf.setPadMode(PadMode::Play);
    REQUIRE(r.bridge.installSample(0, 0, sample.get()));
    const auto type = fx::typeIndexOf(r.engine->fx().types(FxSlotBank::kindOf(slot)), "reverb");
    REQUIRE(type >= 0);
    r.engine->setFxType(0, slot, type);
    r.engine->setFxKnob(0, slot, type, 1, 0.5f); // room size
    r.engine->setFxKnob(0, slot, type, 2, 0.5f); // decay time
    r.engine->setFxKnob(0, slot, type, 5, 1.0f); // wet mix
    const auto track = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    REQUIRE(r.bridge.setParam(params::ParamId::SendAmount, track, 100.0f));
    r.perf.play();
    r.settle();
    REQUIRE(r.perf.padPress(0, 100) > 0);
    r.settle();
    REQUIRE(r.engine->uiFeed().position[0] >= 0.0f);
    r.settle(76);
    REQUIRE(r.engine->uiFeed().position[0] >= 0.0f);

    r.perf.stop();
    r.settle(16);
    REQUIRE(r.engine->uiFeed().position[0] < 0.0f);
    REQUIRE(r.engine->uiFeed().peak[meter][0] > 0.001f);

    r.perf.stop();
    r.settle(16);
    CHECK(r.engine->uiFeed().peak[meter][0] == 0.0f);

    REQUIRE(r.perf.padPress(0, 100) > 0);
    r.settle(80);
    CHECK(r.engine->uiFeed().peak[meter][0] > 0.001f);
}

TEST_CASE("REC arms the recorder; PLAY from stop with REC armed counts in (SEQ-044)")
{
    Rig r;
    r.perf.setPreCountBars(1);
    r.perf.toggleRecArm();
    CHECK(r.perf.recArmed());
    r.perf.play();
    CHECK(r.perf.transport() == TransportState::PreCount);
    r.settle();
    CHECK(r.engine->sequencer().armed());
    CHECK(r.engine->transport().state() == engine::transport::State::PreCount);
    r.perf.play(); // PLAY during the count-in cancels it
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    r.perf.toggleRecArm();
    r.settle();
    CHECK_FALSE(r.engine->sequencer().armed());
}

TEST_CASE("the transport follows a start or stop made elsewhere once the engine settled")
{
    Rig r;
    r.settle(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play); // e.g. MIDI START
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Playing);
    r.bridge.transport(engine::TransportCmd::Stop, 1.0);
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Stopped);
}

TEST_CASE("mutes and solos are undoable document edits; SHIFT + pad in MUTE mode mutes the others / unmutes all")
{
    Rig r;
    r.perf.toggleMute(0, 2);
    CHECK(r.track(0, 2).mute);
    CHECK(r.perf.track(0, 2).muted);
    r.perf.toggleSolo(0, 4);
    CHECK(r.track(0, 4).solo);
    CHECK(r.perf.anySolo(0));
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 4).solo);
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 2).mute);

    CHECK(r.perf.muteOthers(0, 7));
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(r.track(0, t).mute == (t != 7));
    CHECK(r.perf.muteOthers(0, 7)); // the same again: everything plays
    for (int t = 0; t < base::kTracks; ++t)
        CHECK_FALSE(r.track(0, t).mute);
    CHECK(r.perf.undo()); // one undo step per gesture
    CHECK(r.track(0, 0).mute);
    CHECK_FALSE(r.track(0, 7).mute);
}

TEST_CASE("step entry toggles a trigger; PATTERN + pad clears a track's triggers; SHIFT + PATTERN sets the length")
{
    Rig r;
    CHECK(r.perf.toggleStep(0, 0, 3, 4));
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    CHECK(r.perf.patternContent(0) == 1u);
    CHECK(r.perf.sceneHasContent(0));
    CHECK_FALSE(r.perf.sceneHasContent(1));
    r.perf.setStepTrig(2);
    CHECK(r.perf.toggleStep(0, 0, 3, 5));
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);
    CHECK(r.perf.toggleStep(0, 0, 3, 4));
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 0);
    CHECK_FALSE(r.perf.toggleStep(0, 0, 3, base::kStepsPerPattern));

    CHECK(r.perf.clearTriggers(0, 0, 3));
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 0);
    CHECK_FALSE(r.perf.clearTriggers(0, 0, 3)); // nothing left: no edit
    CHECK(r.perf.undo());
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);

    CHECK(r.perf.setPatternLength(0, 0, 32));
    CHECK(r.perf.patternLength(0, 0) == 32);
    CHECK(r.perf.stepTrig(0, 0, 3, 16 + 5) == 2); // the new bar repeats the first
    CHECK(r.perf.setPatternLength(0, 0, 2));
    CHECK(r.perf.patternLength(0, 0) == 4); // the panel's minimum (manual A p.83: 4 steps)
    CHECK_FALSE(r.perf.setPatternLength(0, 0, 4)); // already 4: no edit
    CHECK(r.perf.setPatternLength(0, 0, 6));
    CHECK(r.perf.patternLength(0, 0) == 6);
}

TEST_CASE("step entry with a slice: a new FULL trigger of a SAMPLE track plays it, anything else stays plain",
          "[step-slice]")
{
    Rig r;
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    const auto slice = [&](int step, int track = 3) {
        const auto* l = pat.lock(step, track, model::LockSlot::Slice);
        return l != nullptr ? static_cast<int>(l->value) : -1;
    };
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, true, 1, 0));
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    CHECK(slice(4) == 0);
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 4, true, 1, 7)); // set already: entry leaves it alone
    CHECK(slice(4) == 0);
    CHECK(r.perf.setStepTrigger(0, 0, 3, 5, true, 2, 7)); // HALF
    CHECK(r.perf.setStepTrigger(0, 0, 3, 6, true, 3, 7)); // PARAM
    CHECK(pat.locks.size() == 1);

    // A PARAM step entered as a note keeps its locks and takes the slice, in one undo step.
    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {3}, 6};
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Volume,
                                                              edit::SetStepLock::Lock {40.0})));
    const auto param = pat;
    CHECK(r.perf.setStepTrigger(0, 0, 3, 6, true, 1, 7));
    CHECK(r.perf.stepTrig(0, 0, 3, 6) == 1);
    CHECK(slice(6) == 7);
    CHECK(pat.lock(6, 3, model::LockSlot::Volume) != nullptr);
    CHECK(r.perf.undo());
    CHECK(pat == param);

    const_cast<model::Project&>(r.bus.project()).scenes[0].tracks[2].type = model::TrackType::Midi;
    CHECK(r.perf.setStepTrigger(0, 0, 2, 4, true, 1, 7));
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(slice(4, 2) == -1);
}

TEST_CASE("scene / pattern requests are pending until the engine switched; the current one cancels (SCN-020/021)")
{
    Rig r;
    r.settle();
    CHECK(r.perf.currentPattern() == 0);
    r.perf.requestPattern(0, 3);
    CHECK(r.perf.pendingPattern() == 3);
    CHECK(r.perf.pendingScene() == 0);
    r.perf.requestPattern(0, 0); // the current one again
    CHECK(r.perf.pendingPattern() == -1);
    r.perf.requestPattern(0, 2); // stopped: switches at once
    r.settle();
    CHECK(r.perf.currentPattern() == 2);
    CHECK(r.perf.pendingPattern() == -1);
}

TEST_CASE("SHIFT + REC undoes the last recording pass only")
{
    Rig r;
    r.perf.toggleMute(0, 1);
    CHECK_FALSE(r.perf.undoRecordingPass()); // the last step is not a pass
    r.bus.beginGroup("RECORD");
    r.perf.toggleStep(0, 0, 0, 0);
    r.perf.toggleStep(0, 0, 0, 1);
    CHECK_FALSE(r.perf.undo()); // not while the pass is open
    CHECK(r.perf.undoRecordingPass());
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
    CHECK(r.track(0, 1).mute);
}

TEST_CASE("TAP sets the project tempo from the second tap; NUDGE holds one side")
{
    Rig r;
    CHECK_FALSE(r.perf.tap(1000.0));
    const auto bpm = r.perf.tap(1500.0);
    REQUIRE(bpm);
    CHECK(*bpm == Catch::Approx(120.0));
    CHECK(r.bus.project().settings.tempo == Catch::Approx(120.0));
    r.perf.nudge(+1, true);
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(-1, false); // the other side's release keeps it
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(+1, false);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("a switch queued elsewhere (SCENE MANAGER, MIDI) is adopted as pending from the feed")
{
    Rig r;
    auto settleQueued = [&](int blocks)
    {
        runBlocks(*r.engine, blocks);
        r.bridge.collect();
        const auto f = r.engine->uiFeed();
        r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        r.perf.observeQueued(f.pendingScene, f.pendingPattern);
        return f;
    };
    settleQueued(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play);
    settleQueued(int(Performer::kSettleBlocks));
    // Playing: a request waits for the pattern's end. Posted by someone else, not through the Performer.
    r.bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 0, 5, false, 0.0f});
    const auto f = settleQueued(4);
    REQUIRE(f.pendingPattern == 5);
    CHECK(r.perf.pendingPattern() == 5);
    CHECK(r.perf.pendingScene() == 0);
    // The Performer's own request is not overwritten by a feed that has not seen it yet.
    r.perf.requestPattern(0, 7);
    r.perf.observeQueued(0, 5);
    CHECK(r.perf.pendingPattern() == 7);
}
