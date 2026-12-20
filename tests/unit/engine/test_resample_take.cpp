// SOURCE RESAMPLE through the whole engine: a sample on track 1 triggered on step 1 of every bar, the master tap in the
// capture ring, and a take started on a bar (REC QUANTIZE 1 BAR, REC THRESHOLD PLAY, LIVE SAMPLING). The take's first
// frame must be the bar's first frame as the master plays it: the onset of the downbeat's sample is frame 0, the frame
// before it is silent, whatever the device period (the engine cuts any period into 64-frame blocks), with a bar that
// does not begin on a block boundary, and with a master path that delays the master: the MASTER FX's COMPRESSOR with
// LOOK AHEAD (88 frames at 44.1 kHz), the analog filter on MASTER through a loop (period + the engine's input block),
// its lag configured or measured.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/seq/PatternData.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "model/InputCodes.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace cap = base::capture;
using engine::taps::kSourceResample;

namespace
{
constexpr std::int64_t kBarFrames = 88200; // 120 BPM at 44.1 kHz: 1378.125 blocks, so bar 2 begins mid-block
constexpr int kHitFrames = 4000;           // the sample: shorter than a bar, so every bar line is preceded by silence

enum class Start { Quantize, Play, Live };
// What lies between the tracks and the resample tap: nothing, the MASTER FX's COMPRESSOR with LOOK AHEAD, the analog
// filter on MASTER through a loop that returns each device period's send in the next period (its lag configured as the
// device's part, or measured with MEASURE).
enum class Path { Plain, MasterLookAhead, AnalogConfigured, AnalogMeasured };

struct Result
{
    std::int64_t start = -1; // the take's first ring frame
    std::int64_t onset = -1; // the downbeat's first sounding frame, relative to the take's first frame
    float before = 0.0f;     // the loudest of the 32 frames before the take's first frame
};

void enableMasterLookAhead(engine::Engine& eng)
{
    auto& bank = eng.fx();
    const int comp = fx::typeIndexOf(bank.types(fx::SlotKind::Master), "compressor");
    REQUIRE(comp >= 0);
    const auto* desc = fx::EffectRegistry::builtin().find("compressor");
    REQUIRE(desc != nullptr);
    const int lookAhead = engine::fxbank::optionIndexOf(*desc, "compressor", "lookAhead");
    REQUIRE(lookAhead >= 0);
    bank.setType(engine::fxbank::kMasterSlot, comp);
    bank.setOption(engine::fxbank::kMasterSlot, comp, lookAhead, 1);
}

Result resampleTake(Start mode, int period, Path path = Path::Plain)
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> hit(
        dsp::allocateSampleBuffer(kHitFrames, 1, base::kEngineRate));
    REQUIRE(hit);
    auto* samples = dsp::writableChannel(hit.get(), 0);
    for (int i = 0; i < kHitFrames; ++i)
        samples[i] = 0.5f;

    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*eng);
    REQUIRE(bridge.installSample(0, 0, hit.get()));
    model::Pattern pattern;
    pattern.cells[0][0].trig = model::Trig::Full; // track 1, step 1: every bar's downbeat (a 16-step pattern = a bar)
    REQUIRE(bridge.installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                              &engine::seq::destroyPattern));
    eng->transport().setTempo(120.0);
    if (path == Path::MasterLookAhead)
        enableMasterLookAhead(*eng);

    auto* hub = new cap::CaptureHub();
    REQUIRE(hub->ring.allocate(static_cast<std::int64_t>(10 * base::kEngineRate)));
    auto& smp = eng->sampling();

    const auto n = static_cast<std::size_t>(period);
    std::vector<std::vector<float>> outs(engine::Engine::kOutputs, std::vector<float>(n));
    std::vector<float*> out;
    for (auto& o : outs)
        out.push_back(o.data());
    constexpr auto kSend = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::FilterSend));
    std::vector<float> silence(n), retL(n), retR(n);
    std::array<const float*, engine::Engine::kInputs> in {};
    in.fill(silence.data());
    in[model::input::kInReturnL] = retL.data();
    in[model::input::kInReturnR] = retR.data();
    engine::AudioIO io;
    io.in = in.data();
    const bool analog = path == Path::AnalogConfigured || path == Path::AnalogMeasured;
    io.numIn = analog ? engine::Engine::kInputs : 0;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = period;
    const auto run = [&](std::int64_t frames) {
        for (std::int64_t f = 0; f < frames; f += period)
        {
            {
                base::rt::ScopedRealtimeThread rt;
                eng->process(io);
            }
            std::copy(outs[kSend].begin(), outs[kSend].end(), retL.begin()); // the loop: back one period later
            std::copy(outs[kSend + 1].begin(), outs[kSend + 1].end(), retR.begin());
        }
    };
    run(8 * 64); // the installs drain
    if (analog)
    {
        auto& afs = eng->analogFilter();
        afs.setLoopLatencyFrames(path == Path::AnalogConfigured ? period : 0, path == Path::AnalogMeasured);
        afs.setConfig({.active = true, .track = -1});
        run(kBarFrames / 4); // past the switch's dip
        REQUIRE(afs.looping());
        if (path == Path::AnalogMeasured)
        {
            afs.ping();
            for (int k = 0; k < 400 && afs.measuredLatency() <= 0; ++k)
                run(period);
            REQUIRE(afs.measuredLatency() == period + engine::kBlockFrames);
            run(kBarFrames / 4);
        }
        REQUIRE(afs.masterLatencyFrames() == period + engine::kBlockFrames);
    }
    smp.install(hub);
    smp.setSource(kSourceResample);
    smp.setLengthBars(1);
    auto& live = smp.lane(1);
    if (mode == Start::Quantize)
        smp.setQuantize(3); // 4 BEATS = 1 BAR
    if (mode == Start::Play)
    {
        smp.setThreshold(engine::taps::kThresholdPlay);
        smp.rec(true, 0, 1);
    }
    run(4 * 64);
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    run(kBarFrames / 2); // into bar 1
    if (mode == Start::Quantize)
        smp.rec(true, 0, 1);
    if (mode == Start::Live)
    {
        smp.setLiveMode(true);
        smp.setLiveLength(2); // 1 BAR
        smp.setLiveInput(1, kSourceResample); // the track's input
        smp.liveArm(0, 1, 0, false);
    }
    run(3 * kBarFrames);

    Result r;
    if (mode == Start::Live)
    {
        REQUIRE(live.take().length > 0);
        r.start = live.take().start;
    }
    else
    {
        REQUIRE(smp.state() == cap::RecState::Done);
        r.start = smp.takeStart();
    }
    std::vector<float> l(4096);
    REQUIRE(hub->ring.read(r.start - 32, static_cast<int>(l.size()), l.data(), nullptr));
    for (int i = 0; i < 32; ++i)
        r.before = std::max(r.before, std::abs(l[static_cast<std::size_t>(i)]));
    for (std::size_t i = 32; i < l.size() && r.onset < 0; ++i)
        if (std::abs(l[i]) > 1e-4f)
            r.onset = static_cast<std::int64_t>(i) - 32;
    smp.install(nullptr);
    hub->release();
    return r;
}
} // namespace

TEST_CASE("resample take: a take started on a bar begins with that bar's first frame, at any period",
          "[engine][taps][resample]")
{
    const auto mode = GENERATE(Start::Quantize, Start::Play, Start::Live);
    const int period = GENERATE(64, 256, 100, 1000);
    CAPTURE(static_cast<int>(mode), period);
    const auto r = resampleTake(mode, period);
    CAPTURE(r.start, r.onset, r.before);
    CHECK(r.onset == 0);
    CHECK(r.before < 1e-4f);
}

TEST_CASE("resample take: a delayed master path is compensated: the take begins with the bar as the master plays it",
          "[engine][taps][resample]")
{
    const auto path = GENERATE(Path::MasterLookAhead, Path::AnalogConfigured, Path::AnalogMeasured);
    const auto mode = GENERATE(Start::Quantize, Start::Play, Start::Live);
    const int period = GENERATE(64, 256, 100);
    CAPTURE(static_cast<int>(path), static_cast<int>(mode), period);
    const auto r = resampleTake(mode, period, path);
    CAPTURE(r.start, r.onset, r.before);
    CHECK(r.onset == 0);
    CHECK(r.before < 1e-4f);
}

TEST_CASE("resample take: PLAY uses the output mode that takes effect on its first block", "[engine][taps][resample]")
{
    using engine::mix::AssignMode;
    using engine::mix::RoutingParam;
    const bool stock = GENERATE(false, true);
    const bool analog = GENERATE(false, true);
    const auto selected = GENERATE(AssignMode::EightChannel, AssignMode::MasterPlus6);
    const auto initial = selected == AssignMode::EightChannel ? AssignMode::MasterPlus6 : AssignMode::EightChannel;
    CAPTURE(stock, analog, static_cast<int>(selected));

    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    eng->setStockPlayback(stock);
    enableMasterLookAhead(*eng);
    auto& outputs = eng->outputs();
    const auto setMode = [&](AssignMode mode) {
        REQUIRE(outputs.set(RoutingParam::AssignMode, base::Scope::ofScene(base::SceneIndex {0}),
                            static_cast<float>(mode)));
    };
    constexpr int frames = engine::kBlockFrames;
    constexpr int send = 2 * static_cast<int>(engine::OutPort::FilterSend);
    std::array<float, frames> silence {}, sendL {}, sendR {};
    std::array<const float*, engine::Engine::kInputs> input {};
    std::array<float*, engine::Engine::kOutputs> output {};
    engine::AudioIO io;
    io.frames = frames;
    if (analog)
    {
        input[model::input::kInReturnL] = input[model::input::kInReturnR] = silence.data();
        output[send] = sendL.data();
        output[send + 1] = sendR.data();
        io.in = input.data();
        io.numIn = engine::Engine::kInputs;
        io.out = output.data();
        io.numOut = engine::Engine::kOutputs;
        eng->analogFilter().setLoopLatencyFrames(frames, false);
        eng->analogFilter().setConfig({.active = true, .track = -1});
    }
    const auto step = [&] {
        base::rt::ScopedRealtimeThread rt;
        eng->process(io);
    };
    setMode(initial);
    for (int i = 0; i < 16; ++i)
        step();
    REQUIRE(outputs.router().mode() == initial);
    const auto masterDelay = eng->fx().masterLatency();
    REQUIRE(masterDelay > 0);
    const auto filterDelay = eng->analogFilter().masterLatencyFrames();
    REQUIRE(filterDelay == (analog ? 2 * frames : 0));

    std::unique_ptr<cap::CaptureHub, decltype(&cap::releaseCaptureHub)> hub(new cap::CaptureHub(), cap::releaseCaptureHub);
    REQUIRE(hub->ring.allocate(static_cast<std::int64_t>(2 * base::kEngineRate)));
    auto& smp = eng->sampling();
    smp.install(hub.get());
    smp.setSource(kSourceResample);
    smp.setThreshold(engine::taps::kThresholdPlay);

    setMode(selected);
    step();
    step(); // the 128-frame fade out finishes while the old route is still the one playing
    REQUIRE(outputs.router().mode() == initial);
    const auto head = hub->ring.head();
    smp.rec(true, 0, 1);
    engine::bridge::EngineBridge bridge(*eng);
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    step();

    REQUIRE(outputs.router().mode() == selected);
    const auto expected = selected == AssignMode::EightChannel ? (stock ? filterDelay : masterDelay)
                                                               : masterDelay + filterDelay;
    CHECK(hub->status.latency.load() == expected);
    CHECK(smp.takeStart() == head + expected);
    smp.install(nullptr);
}
