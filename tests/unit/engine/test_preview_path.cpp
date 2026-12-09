// The BROWSE preview path (LIB-011): EngineBridge::installPreview hands a retained buffer to the engine's preview
// voice, which plays it once into aux (added after the master fader, so it reaches MAIN); null fades it out; the
// gain control scales it; every reference is given back.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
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
    REQUIRE(bridge->installPreview(nullptr));
    run(*e, 4); // the 2 ms fade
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

TEST_CASE("engine: the live sampling controls reach the LiveSampler through the bridge", "[engine][live]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    using engine::bridge::ControlId;
    REQUIRE(bridge->control(ControlId::LiveMode, 0, true));
    REQUIRE(bridge->control(ControlId::LiveArm, 0, false, 0, 2));
    run(*e, 1);
    CHECK(e->sampling().live().mode());
    CHECK(e->sampling().live().state() == base::capture::LiveState::Armed);
    REQUIRE(bridge->control(ControlId::LiveDisarm, 0));
    run(*e, 1);
    CHECK(e->sampling().live().state() == base::capture::LiveState::Idle);
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, true));
    run(*e, 1);
    CHECK(e->sampling().live().retro());
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, false));
    run(*e, 1);
    CHECK_FALSE(e->sampling().live().retro());
    REQUIRE(bridge->control(ControlId::LiveMode, 0, false));
    run(*e, 1);
    CHECK_FALSE(e->sampling().live().mode());
}
