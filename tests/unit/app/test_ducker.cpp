// A sustaining voice on track 5, with a sample on track 1 keying its Ducker.
// Compare each sample of both channels with a separate dry take at the same frame.
#include "base/rt/RealtimeContract.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/effects/Ducker.h"
#include "model/Project.h"
#include "plugin/adapters/PluginInstrument.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#if defined(CLAP_FIXTURE_DIR)
#include "unit/plugin/PluginTestUtil.h"

namespace
{
constexpr int target = 4;
constexpr int frames = base::kBlockFrames;
constexpr int blocks = 660;

enum class Signal { Constant, Tone, Synth };

std::vector<engine::StereoBlock> take(Signal signal, bool duck)
{
    const bool synth = signal == Signal::Synth;
    plugin::clap::DsoRegistry libraries;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> tone(
        dsp::allocateSampleBuffer(frames * blocks, 1, base::kEngineRate));
    REQUIRE(tone);
    auto* samples = dsp::writableChannel(tone.get(), 0);
    for (int i = 0; i < frames * blocks; ++i)
        samples[i] = signal == Signal::Constant ? 0.25f : 0.25f * std::sin(0.031f * static_cast<float>(i));

    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig config;
    config.fxInstances = fx::Instances::OnDemand;
    config.fxSleep = true;
    eng->prepare(config);
    engine::bridge::EngineBridge bridge(*eng);
    domain::EngineSync sync(bridge, eng->fx());
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[target].type = synth ? model::TrackType::Plugin : model::TrackType::Sample;
    for (auto step : {0u, 2u, 3u, 6u})
        scene.patterns[0].cells[0][step].trig = model::Trig::Full;
    edit::CommandBus bus(std::move(project));
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    sync.installScene(bus.project(), 0);
    sync.installPattern(bus.project(), 0, 0);
    REQUIRE(bridge.installSample(0, 0, tone.get()));
    if (synth)
    {
        auto inst = plugin::clap::Instance::create(libraries, plugintest::exampleSynth(),
                                                    "org.freesp16.example-synth", plugin::clap::Role::Instrument);
        REQUIRE(inst);
        REQUIRE(inst.value()->activate(base::kEngineRate));
        auto* node = new plugin::adapters::PluginInstrument(std::move(inst.value()));
        const bool installed = node->installInto(bridge, 0, target);
        node->release();
        REQUIRE(installed);
    }
    else
        REQUIRE(bridge.installSample(0, target, tone.get()));
    if (duck)
    {
        REQUIRE(domain::selectFxType(bus, 0, 0, target, model::EffectType::Ducker));
        REQUIRE(domain::setFxOption(bus, 0, 0, target, "type1", 0));
    }

    engine::AudioIO io;
    io.frames = frames;
    const auto block = [&] {
        base::rt::ScopedRealtimeThread rt;
        eng->process(io);
    };
    for (int b = 0; b < 16; ++b)
        block();
    auto on = plugintest::note(engine::notes::NoteKind::On, 0, 60, 100, 42);
    on.track = target;
    REQUIRE(eng->router().push(on));
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    std::vector<engine::StereoBlock> audio(blocks);
    int hits = 0;
    for (int b = 0; b < blocks; ++b)
    {
        if (duck && (b == 400 || b == 488))
            REQUIRE(domain::setFxKnob(bus, 0, 0, target, 5, b == 400 ? 0.35 : 0.80));
        block();
        hits += static_cast<int>(eng->fx().context().triggerMask & 1u);
        audio[static_cast<std::size_t>(b)] = eng->buffers().track[target];
    }
    REQUIRE(hits == 4);
    return audio;
}
} // namespace

TEST_CASE("Ducker: source hits and DEPTH turns preserve sample and CLAP waveform timing", "[app][ducker]")
{
    // Measure the gain independently. A pitch bend or time slip cannot be reconstructed
    // by multiplying the dry waveform by this same gain at every frame.
    const auto constant = take(Signal::Constant, false);
    const auto envelope = take(Signal::Constant, true);
    for (const auto signal : {Signal::Tone, Signal::Synth})
    {
        CAPTURE(signal);
        const auto dry = take(signal, false);
        const auto wet = take(signal, true);
        float error = 0, minLevel = 1;
        int audible = 0, reduced = 0;
        for (std::size_t b = 0; b < wet.size(); ++b)
            for (int i = 0; i < frames; ++i)
            {
                const float level = constant[b].l[i];
                minLevel = std::min(minLevel, level);
                const float gain = envelope[b].l[i] / std::max(level, 1.0e-6f);
                error = std::max(error, std::abs(wet[b].l[i] - gain * dry[b].l[i]));
                error = std::max(error, std::abs(wet[b].r[i] - gain * dry[b].r[i]));
                audible += std::abs(wet[b].l[i]) > 0.001f;
                reduced += std::abs(dry[b].l[i]) > 0.001f && gain < 0.5f;
            }
        REQUIRE(minLevel > 0.001f);
        CHECK(audible > 10000);
        CHECK(reduced > 1000);
        CHECK(error < 1.0e-6f);
    }
}
#endif

TEST_CASE("Ducker: SOURCE stays visible between UI frames without repeating the audio hit", "[app][ducker]")
{
    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig config;
    config.fxInstances = fx::Instances::OnDemand;
    config.fxSleep = true;
    eng->prepare(config);
    engine::bridge::EngineBridge bridge(*eng);
    domain::EngineSync sync(bridge, eng->fx());
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 0, 0, 4, model::EffectType::Ducker));
    REQUIRE(domain::setFxOption(bus, 0, 0, 4, "type1", 0));
    REQUIRE(domain::setFxKnob(bus, 0, 0, 4, 2, 0.125)); // one second of release, longer than silent sleep
    sync.installScene(bus.project(), 0);
    constexpr int index = engine::fxbank::insertSlot(4, 0);
    eng->fx().setMeteredSlot(index);
    const auto& slot = eng->fx().slot(index);
    const auto hit = [&](int track) {
        engine::notes::NoteEvent ev;
        ev.track = static_cast<std::uint8_t>(track);
        ev.velocity = 100;
        ev.frame = 17;
        REQUIRE(eng->router().push(ev));
    };
    const auto run = [&](int count) {
        engine::AudioIO io;
        io.frames = 2 * base::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < count; ++i)
            eng->process(io);
        return eng->uiFeed().fx.triggerFlash;
    };
    CHECK(run(200) == 0); // 400 silent blocks
    REQUIRE(slot.asleep());
    hit(3);
    CHECK(run(30) == 0);
    CHECK(slot.asleep()); // an unrelated track does not wake the insert
    hit(0);
    CHECK(run(10) == 1u); // a hit in the first half of a device period, read ~29 ms later
    CHECK(eng->fx().context().triggerMask == 0);
    CHECK_FALSE(slot.asleep());
    CHECK(slot.telemetry(fx::effects::Ducker::kTelGain) < 0.1f);
    run(5);
    hit(4);
    CHECK(run(10) == 0x11u);
    CHECK(run(10) == 0x10u); // the two sources expire independently
    CHECK(run(160) == 0u);
    CHECK_FALSE(slot.asleep()); // still releasing, even with no voice to process
    CHECK(slot.telemetry(fx::effects::Ducker::kTelGain) > 0.4f);
    CHECK(slot.telemetry(fx::effects::Ducker::kTelGain) < 0.6f);
    run(450);
    CHECK(slot.telemetry(fx::effects::Ducker::kTelGain) == 1.0f);
    CHECK(slot.asleep());
}
