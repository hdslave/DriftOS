// The BROWSE preview path (LIB-011): EngineBridge::installPreview hands a retained buffer to the engine's preview
// voice, which plays it once into aux (added after the master fader, so it reaches MAIN); null fades it out; the
// gain control scales it; every reference is given back.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/InputCodes.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

using engine::Engine;

namespace
{
// Peak of MAIN L over `blocks` blocks.
float run(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    float peak = 0;
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        for (float v : bufs[0])
            peak = std::max(peak, std::abs(v));
    }
    return peak;
}
} // namespace

TEST_CASE("engine: an audition loops a stretch of a loaded sample, its ends move while it sounds", "[engine][preview][audition]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i) // loud from 10000 to 20000 only
        ch[i] = i >= 10000 && i < 20000 ? 0.25f * static_cast<float>(std::sin(i * 0.05)) : 0.0f;
    const auto frame = [&] { return e->preview().auditionFrame(); };
    const auto audition = [&](std::int64_t from, std::int64_t to, bool loop, bool restart) {
        REQUIRE(bridge->installAudition({buf, from, to, loop, restart}));
        run(*e, 1);
        bridge->collect();
    };
    constexpr int kBlock = engine::kBlockFrames;
    CHECK(frame() == -1);

    audition(10000, 12000, false, false); // edges alone start nothing
    CHECK(frame() == -1);
    CHECK(run(*e, 4) < 1e-6f);

    audition(10000, 12000, false, true); // once
    CHECK(frame() == 10000 + kBlock);
    CHECK(run(*e, 8) > 0.05f);
    run(*e, 40);
    CHECK(frame() == -1);

    audition(10000, 12000, true, true); // looped: it stays inside
    for (int i = 0; i < 100; ++i)
    {
        run(*e, 1);
        REQUIRE(frame() >= 10000);
        REQUIRE(frame() < 12000);
    }
    CHECK(run(*e, 8) > 0.05f);

    // The end moves on while it sounds: it plays into the new stretch without starting again.
    const auto before = frame();
    audition(10000, 18000, true, false);
    CHECK(frame() == before + kBlock);
    std::int64_t furthest = 0;
    for (int i = 0; i < 130; ++i)
    {
        run(*e, 1);
        furthest = std::max(furthest, frame());
    }
    CHECK(furthest > 17000);
    CHECK(furthest < 18000);

    // Both ends leave the playing frame behind: it starts again at the new start.
    audition(19000, 19500, true, false);
    CHECK(frame() >= 19000);
    CHECK(frame() < 19500);

    // Ends past the sample are taken to its own.
    audition(44000, 90000, true, true);
    for (int i = 0; i < 10; ++i)
    {
        run(*e, 1);
        REQUIRE(frame() >= 44000);
        REQUIRE(frame() < 44100);
    }

    audition(10000, 12000, true, true);
    REQUIRE(bridge->installPreview(nullptr)); // wave.stop
    run(*e, 4);
    CHECK(frame() == -1);
    CHECK(run(*e, 4) < 1e-6f);

    audition(10000, 12000, true, true);
    REQUIRE(bridge->installPreview(buf)); // a BROWSE preview of the same sample takes over, whole
    run(*e, 4);
    CHECK(frame() == -1);
    CHECK(e->preview().active());
    REQUIRE(bridge->installPreview(nullptr));
    run(*e, 4);
    bridge->collect();
    run(*e, 4);
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("engine: a preview buffer plays through the bridge into MAIN, stops on null, gives its reference back",
          "[engine][preview]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));
    CHECK(run(*e, 4) < 1e-6f);
    REQUIRE(bridge->installPreview(buf));
    const float loud = run(*e, 8);
    CHECK(loud > 0.05f);
    REQUIRE(bridge->control(engine::bridge::ControlId::PreviewGain, 0.25f));
    run(*e, 2);
    CHECK(run(*e, 8) < loud * 0.5f);
    SECTION("first STOP fades an active preview")
    {
        REQUIRE(bridge->transport(engine::TransportCmd::Play));
        REQUIRE(run(*e, 4) > 0.01f);
        REQUIRE(bridge->transport(engine::TransportCmd::Stop, 1.0));
    }
    SECTION("clearing the buffer fades an active preview")
    {
        REQUIRE(bridge->installPreview(nullptr));
    }
    run(*e, 4); // the 2 ms fade
    CHECK(run(*e, 4) < 1e-6f);
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// A BROWSE selection always posts a new request, but the buffer it carries can be the very pointer the voice played
// last: a pool-resident file selected again, or a fresh decode that the allocator placed where the previous preview's
// freed buffer was. The voice keyed "already playing" on that address, so such a request stayed silent.
TEST_CASE("engine: every preview request plays, also one whose buffer is the one that played last", "[engine][preview]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(4410, 1, 44100.0); // 0.1 s: a one-shot that ends before the next selection
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 4410; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));

    REQUIRE(bridge->installPreview(buf));
    CHECK(run(*e, 8) > 0.05f);
    run(*e, 64); // played to its end
    CHECK(run(*e, 4) < 1e-6f);
    bridge->collect();
    CHECK(buf->refs.load() == 0); // what lets the service free it, and the allocator hand the address out again

    SECTION("after it finished")
    {
        REQUIRE(bridge->installPreview(buf));
        CHECK(run(*e, 8) > 0.05f);
    }
    SECTION("while it still plays: it starts again from its first frame")
    {
        REQUIRE(bridge->installPreview(buf));
        run(*e, 40); // 40 of its 69 blocks
        REQUIRE(bridge->installPreview(buf));
        run(*e, 40);
        CHECK(run(*e, 20) > 0.05f); // blocks 40 to 60 of the new start: the first one would have ended at 29
    }
    REQUIRE(bridge->installPreview(nullptr));
    run(*e, 4);
    CHECK(run(*e, 4) < 1e-6f);
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

namespace
{
// Peaks of MAIN L and PHONES L over `blocks` blocks.
std::pair<float, float> mainAndPhones(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    constexpr auto phones = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::Phones));
    float main = 0, ph = 0;
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        for (std::size_t i = 0; i < engine::kBlockFrames; ++i)
        {
            main = std::max(main, std::abs(bufs[0][i]));
            ph = std::max(ph, std::abs(bufs[phones][i]));
        }
    }
    return {main, ph};
}
} // namespace

TEST_CASE("engine: PREVIEW MONITOR HEADPHONES plays the preview in the headphones only, MAIN never hears it",
          "[engine][preview]")
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Phones);
    e->prepare(config);
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));
    using engine::bridge::ControlId;
    REQUIRE(bridge->installPreview(buf));
    const auto both = mainAndPhones(*e, 8); // MASTER + HEADPHONES, the default: MAIN, and the headphones' MASTER cue
    CHECK(both.first > 0.05f);
    CHECK(both.second > 0.02f);
    REQUIRE(bridge->control(ControlId::PreviewPhones, 0.0f, true));
    mainAndPhones(*e, 1);
    CHECK(e->previewPhonesOnly());
    const auto phones = mainAndPhones(*e, 8);
    CHECK(phones.first < 1e-6f); // nothing on MAIN
    CHECK(phones.second > 0.02f);
    CHECK(std::abs(phones.second - both.second) < both.second * 0.25f); // about the same level in the headphones
    REQUIRE(bridge->control(ControlId::PreviewPhones, 0.0f, false));
    mainAndPhones(*e, 1);
    CHECK(mainAndPhones(*e, 8).first > 0.05f);
    REQUIRE(bridge->installPreview(nullptr));
    mainAndPhones(*e, 4);
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("engine: METRONOME MONITOR sends the click to the master, the headphones or both", "[engine][metronome]")
{
    using engine::bridge::ControlId;
    using engine::mix::ClickMonitor;
    const bool phonesPort = GENERATE(true, false);
    const bool eightChannel = GENERATE(false, true);
    const bool phonesCueOut34 = GENERATE(false, true);
    const bool preview = GENERATE(false, true); // silence, but it uses the shared bus first
    const bool xyElsewhere = GENERATE(false, true); // XY FX off the master: a silent mix takes the short path
    CAPTURE(phonesPort, eightChannel, phonesCueOut34, preview, xyElsewhere);
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34);
    if (phonesPort)
        config.topology.outputs |= engine::bit(engine::OutPort::Phones);
    e->prepare(config);
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    const auto scene = base::Scope::ofScene(base::SceneIndex {0});
    e->outputs().set(engine::mix::RoutingParam::AssignMode, scene, eightChannel ? 1.0f : 0.0f);
    e->outputs().set(engine::mix::RoutingParam::HeadphoneCue, scene, phonesCueOut34 ? 2.0f : 0.0f);
    if (xyElsewhere)
        REQUIRE(bridge->control(ControlId::Xy, 2.0f, false, static_cast<int>(engine::fxbank::XyField::Output)));
    auto* buf = dsp::allocateSampleBuffer(44100 * 4, 1, 44100.0);
    REQUIRE(buf != nullptr);
    if (preview)
        REQUIRE(bridge->installPreview(buf));
    e->transport().setMetronome(true);
    mainAndPhones(*e, 64); // the mode's and the cue's fades
    REQUIRE(bridge->transport(engine::TransportCmd::Play));
    constexpr int kBeat = 345; // 120 BPM: a click in each
    const auto heard = [&](float v) { return v > 0.05f; };
    for (int setting = 0; setting < 3; ++setting)
    {
        CAPTURE(setting);
        REQUIRE(bridge->control(ControlId::MetronomeMonitor, static_cast<float>(setting)));
        mainAndPhones(*e, 24); // a click of the previous setting ends
        const auto [main, phones] = mainAndPhones(*e, kBeat);
        const bool onlyPhones = setting == 2 && phonesPort;
        CHECK(heard(main) == (! eightChannel && ! onlyPhones)); // in 8CH no output plays the master
        // MASTER: the headphones only while they follow the master, except in 8CH, where it would be silent.
        CHECK(heard(phones) == (phonesPort && (setting != 1 || eightChannel || ! phonesCueOut34)));
        if (onlyPhones)
            CHECK(main < 1e-6f);
    }
    REQUIRE(bridge->transport(engine::TransportCmd::HardStop));
    REQUIRE(bridge->installPreview(nullptr));
    mainAndPhones(*e, 24);
    const auto silent = mainAndPhones(*e, 64); // no bus repeats its last block
    CHECK(silent.first < 1e-6f);
    CHECK(silent.second < 1e-6f);
    bridge->collect();
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("engine: PREVIEW MONITOR HEADPHONES: the headphones go silent when the preview stops; with no headphone "
          "port the preview plays on MAIN",
          "[engine][preview]")
{
    const bool phonesPort = GENERATE(true, false);
    const bool secondStop = GENERATE(true, false);
    INFO("headphone port " << phonesPort);
    INFO("second STOP " << secondStop);
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs = engine::bit(engine::OutPort::Main);
    if (phonesPort)
        config.topology.outputs |= engine::bit(engine::OutPort::Phones);
    e->prepare(config);
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));
    using engine::bridge::ControlId;
    REQUIRE(bridge->control(ControlId::PreviewPhones, 0.0f, true));
    mainAndPhones(*e, 1);
    REQUIRE(bridge->installPreview(buf));
    const auto playing = mainAndPhones(*e, 8);
    if (phonesPort)
    {
        CHECK(playing.first < 1e-6f);
        CHECK(playing.second > 0.02f);
    }
    else
        CHECK(playing.first > 0.05f); // MAIN, as MASTER + HEADPHONES would play it
    if (secondStop)
        REQUIRE(bridge->transport(engine::TransportCmd::HardStop));
    else
        REQUIRE(bridge->installPreview(nullptr));
    mainAndPhones(*e, 4); // the stop's fade
    const auto stopped = mainAndPhones(*e, 8);
    CHECK(stopped.first < 1e-6f);
    CHECK(stopped.second < 1e-6f); // the headphones' bus does not repeat its last block
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    REQUIRE(bridge->installPreview(buf));
    const auto replayed = mainAndPhones(*e, 8);
    CHECK((phonesPort ? replayed.second : replayed.first) > 0.02f);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("engine: the live sampling controls reach the LiveSamplers through the bridge, a lane a track",
          "[engine][live]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    using engine::bridge::ControlId;
    REQUIRE(bridge->control(ControlId::LiveMode, 0, true));
    REQUIRE(bridge->control(ControlId::LiveInput, static_cast<float>(model::input::kCodeLineR), false, 2));
    REQUIRE(bridge->control(ControlId::LiveArm, 0, false, 0, 2));
    REQUIRE(bridge->control(ControlId::LiveArm, 0, false, 0, 5));
    run(*e, 1);
    const auto& two = e->sampling().lane(2);
    const auto& five = e->sampling().lane(5);
    CHECK(two.mode());
    CHECK(two.input() == model::input::kCodeLineR);
    CHECK(two.state() == base::capture::LiveState::Armed);
    CHECK(five.state() == base::capture::LiveState::Armed);
    REQUIRE(bridge->control(ControlId::LiveDisarm, 0, false, 2)); // track 2's alone
    run(*e, 1);
    CHECK(two.state() == base::capture::LiveState::Idle);
    CHECK(five.state() == base::capture::LiveState::Armed);
    REQUIRE(bridge->control(ControlId::LiveDisarm, 0, true)); // flag: every track's
    run(*e, 1);
    CHECK(five.state() == base::capture::LiveState::Idle);
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, true));
    run(*e, 1);
    CHECK(two.retro());
    CHECK(five.retro());
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, false));
    run(*e, 1);
    CHECK_FALSE(two.retro());
    REQUIRE(bridge->control(ControlId::LiveMode, 0, false));
    run(*e, 1);
    CHECK_FALSE(two.mode());
}

TEST_CASE("engine: the first STOP restarts a LOOP AFTER REC take at the next PLAY (STOP ALL samples); off, it "
          "loops on until the second STOP; a restart in one block keeps it; a PLAY-key pause fades it and its Continue "
          "rejoins "
          "it",
          "[engine][live][stop-tails]")
{
    using base::capture::LiveState;
    using engine::TransportCmd;
    using engine::bridge::ControlId;
    std::unique_ptr<dsp::SampleBuffer, decltype(&dsp::freeSampleBuffer)> sample{nullptr, dsp::freeSampleBuffer};
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* hub = new base::capture::CaptureHub();
    REQUIRE(hub->ring.allocate(10 * 48000));
    e->sampling().install(hub);
    auto& live = e->sampling().lane(6);
    // Runs blocks until the take is in `s` (at most ~10 s of blocks).
    auto runUntil = [&](LiveState s)
    {
        for (int k = 0; k < 8000 && live.state() != s; ++k)
            run(*e, 1);
        return live.state() == s;
    };

    REQUIRE(bridge->control(ControlId::LiveMode, 0, true));
    REQUIRE(bridge->control(ControlId::LiveLength, 2)); // 1 beat
    REQUIRE(bridge->control(ControlId::LiveLoopAfterRec, 0, true));
    REQUIRE(bridge->control(ControlId::LiveArm, 1, false, 0, 6));
    REQUIRE(bridge->transport(TransportCmd::Play));
    REQUIRE(runUntil(LiveState::Done));
    const auto frames = live.take().length + 2 * live.margin();
    sample.reset(dsp::allocateSampleBuffer(frames, 1, 44100.0));
    REQUIRE(sample != nullptr);
    auto* audio = dsp::writableChannel(sample.get(), 0);
    for (std::int64_t i = 0; i < frames; ++i)
        audio[i] = 0.5f * static_cast<float>(std::sin(static_cast<double>(i) * 0.05));
    REQUIRE(bridge->installSample(0, 6, sample.get()));
    REQUIRE(bridge->control(ControlId::LiveTakeReady, static_cast<float>(live.seq()), false, 6));
    REQUIRE(runUntil(LiveState::Looping));

    SECTION("a restart (Stop(1) and PLAY in one drain) keeps the take looping")
    {
        REQUIRE(bridge->transport(TransportCmd::Stop, 1.0));
        REQUIRE(bridge->transport(TransportCmd::Play));
        run(*e, 1);
        CHECK(e->transport().playing());
        CHECK(live.state() == LiveState::Looping);
    }
    SECTION("STOP ALL samples (default): the first STOP sets the take to start again on the next PLAY")
    {
        REQUIRE(e->stopCutsLoops());
        REQUIRE(bridge->transport(TransportCmd::Stop, 1.0));
        run(*e, 1);
        CHECK(live.state() == LiveState::LoopPending);
        run(*e, 64); // stopped: no boundary
        CHECK(live.state() == LiveState::LoopPending);
        REQUIRE(bridge->transport(TransportCmd::Play));
        CHECK(runUntil(LiveState::Looping));
    }
    SECTION("PLAY ON: the take loops on after the first STOP; the second STOP cuts it")
    {
        REQUIRE(bridge->control(ControlId::StopSamples, 0));
        REQUIRE(bridge->transport(TransportCmd::Stop, 1.0));
        run(*e, 1);
        CHECK_FALSE(e->stopCutsLoops());
        CHECK_FALSE(e->transport().playing());
        CHECK(live.state() == LiveState::Looping);
        REQUIRE(bridge->transport(TransportCmd::Stop, 1.0)); // stopped: the hard stop
        run(*e, 1);
        CHECK(live.state() == LiveState::LoopPending);
    }
    SECTION("a PLAY-key pause fades the loop; Continue rejoins it in its place in the bars on "
            "its first frame")
    {
        const auto loop = live.lastLoopFrame();
        const std::int64_t length = live.take().length;
        run(*e, 100);
        const auto paused = hub->ring.head(); // the position stops after this frame's block
        REQUIRE(bridge->transport(TransportCmd::Pause, 1.0));
        run(*e, 1);
        CHECK_FALSE(e->transport().playing());
        run(*e, 50);
        CHECK(live.state() == LiveState::LoopPending);
        CHECK(run(*e, 1) < 1e-5f);
        CHECK(live.lastLoopFrame() == loop);
        REQUIRE(bridge->transport(TransportCmd::Continue));
        const auto resumed = hub->ring.head();
        const float resumedPeak = run(*e, 1);
        CHECK(e->context().continuedThisBlock);
        CHECK(live.state() == LiveState::Looping);
        CHECK(resumedPeak > 0.001f);
        // Where it started, as its frames count: back from the Continue by its place in the loop when it paused.
        const auto into = (paused - loop) % length;
        // The pass is not in the Continue's block (it would start whole there).
        REQUIRE(into + engine::kBlockFrames < length);
        CHECK(std::llabs(live.lastLoopFrame() - (resumed - into)) <= 1);
    }
    e->sampling().install(nullptr);
    hub->release();
}
