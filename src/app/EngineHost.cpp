#include "app/EngineHost.h"

#include "audio/bridge/BridgeSet.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"
#include "model/InputCodes.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace app
{
namespace
{
// Device channel pairs in order; the desktop's map stops after OUT 7/8, the unit's codec group goes on with PHONES and
// FILTER SEND (platform/imx6/audio/CodecGroup.h: its logical channels 8/9 and 10/11).
constexpr engine::OutPort kPairs[] = {engine::OutPort::Main,  engine::OutPort::Out34,  engine::OutPort::Out56,
                                      engine::OutPort::Out78, engine::OutPort::Phones, engine::OutPort::FilterSend};
constexpr int kDesktopPairs = 4;
// The unit's whole UI snapshots, 172 a second: almost three for each frame of its 60 Hz screen.
constexpr int kFeedFrames = 4 * engine::kBlockFrames;
constexpr engine::OutPort kMainPhones[] = {engine::OutPort::Main, engine::OutPort::Phones};
} // namespace

EngineHost::EngineHost(int outputChannels, int inputChannels, double rate, ChannelMap map, int loopLatencyFrames,
                       bool analogLoop)
{
    const bool sp16 = map == ChannelMap::UnitCodecs;
    unit_ = map != ChannelMap::Desktop;
    const auto ports = sp16                           ? std::span<const engine::OutPort>(kPairs)
                       : map == ChannelMap::MainPhones ? std::span<const engine::OutPort>(kMainPhones)
                                                       : std::span<const engine::OutPort>(kPairs, kDesktopPairs);
    const auto pairCount = std::clamp(outputChannels / 2, 1, static_cast<int>(ports.size()));
    pairs_ = ports.first(static_cast<std::size_t>(pairCount));
    // The SP-16's LINE IN L/R can be followed by the analog filter's return L/R.
    inputs_ = std::clamp(inputChannels, 0, sp16 ? model::input::kInReturnR + 1 : model::input::kInLineR + 1);
    engine::EngineConfig config;
    config.sampleRate = base::kEngineRate;
    config.fxSleep = unit_;
    if (unit_)
    {
        config.fxInstances = fx::Instances::OnDemand; // retain only the types a project is using or preparing
        config.feedFrames = kFeedFrames;
    }
    if (std::abs(rate - base::kEngineRate) > 0.5)
        APP_LOG_WARN("engine", "the device runs at %.0f Hz, the engine at %.0f Hz: pitch and tempo are off until the "
                               "device rate converter exists",
                     rate, base::kEngineRate);
    config.topology.outputs = 0;
    for (auto port : pairs_)
        config.topology.outputs |= engine::bit(port);
    config.topology.inputs = static_cast<std::uint8_t>((1u << inputs_) - 1);
    config.topology.analogLoop = analogLoop && sp16 && pairs_.size() == std::size(kPairs) &&
                                 inputs_ == model::input::kInReturnR + 1;
    config.topology.invertAnalogReturn = config.topology.analogLoop;
    config.topology.analogLoopLatencyFrames = loopLatencyFrames;
    engine_ = std::make_unique<engine::Engine>();
    engine_->prepare(config);
    // Step chance: each session rolls its own sequence. A render engine keeps the fixed default seed, so it repeats.
    engine_->sequencer().setChanceSeed(
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    bridge_ = std::make_unique<engine::bridge::EngineBridge>(*engine_);
    sync_ = std::make_unique<domain::EngineSync>(*bridge_, engine_->fx());
    triggers_ = std::make_unique<domain::PadTriggers>(*bridge_);
}

base::Result<void> EngineHost::attachPanel(hal::Panel& panel)
{
    auto r = panel.start(triggers_.get());
    padsDirect_ = r.ok();
    return r;
}

EngineHost::~EngineHost()
{
    stopDspHelper();
    // The device is stopped before the host goes (Bootstrap): the bridge frees what it holds, then the engine.
    sync_.reset();
    triggers_.reset(); // the panel was stopped first (Bootstrap)
    bridge_.reset();
    engine_.reset();
}

bool EngineHost::startDspHelper(const base::threads::ThreadMap& map, bool adaptive, bool timing)
{
    if (dsp_ != nullptr)
        return dsp_->hasWorker();
    using base::threads::Role;
    const auto& audio = map[Role::Audio];
    const auto& helper = map[Role::Dsp];
    const bool tryAdaptive = adaptive && audio.cores == (1u << 1) && helper.cores == (1u << 3) && audio.realtime &&
                             helper.realtime && helper.priority < audio.priority;

    dsp_ = std::make_unique<engine::parallel::ForkJoin>();
    dsp_->setTiming(timing);
    dspScheduling_.store(0, std::memory_order_relaxed);
    auto thread = base::threads::spawn(
        map, Role::Dsp, [this] { dsp_->workerLoop(); }, "dsp",
        [this, priority = helper.priority](const base::os::Applied& applied)
        {
            dspScheduling_.store(applied.pinned && applied.realtime && applied.priority == priority ? 1 : -1,
                                 std::memory_order_release);
        });
    if (! thread)
    {
        dsp_.reset();
        return false;
    }
    dspThread_ = std::move(thread.value());
    if (tryAdaptive)
    {
        const auto deadline = base::os::monotonicNs() + 100'000'000;
        while (! dsp_->hasWorker() && dspScheduling_.load(std::memory_order_acquire) >= 0 &&
               base::os::monotonicNs() < deadline)
            base::os::sleepForNs(1'000'000);
        dspAdaptiveReady_ = dsp_->hasWorker() && dspScheduling_.load(std::memory_order_acquire) == 1;
    }
    // Keep the alternating helper until the device confirms adaptive scheduling can run on both threads.
    engine_->setForkJoin(dsp_.get(), engine::mix::TrackSlots::HelperSplit::Alternating);
    if (dspAdaptiveReady_)
        APP_LOG_INFO("dsp", "core 3 helper ready; adaptive scheduling requires audio on core 1");
    else if (adaptive)
        APP_LOG_INFO("dsp", "adaptive scheduling unavailable for this DSP thread; using the alternating split");
    return true;
}

void EngineHost::audioThreadReady(bool qualified) noexcept
{
    if (dsp_ == nullptr || ! dspAdaptiveReady_)
        return;
    dspAdaptiveActive_ = qualified;
    using Split = engine::mix::TrackSlots::HelperSplit;
    engine_->setForkJoin(dsp_.get(), qualified ? Split::Adaptive : Split::Alternating);
}

void EngineHost::stopDspHelper() noexcept
{
    if (dsp_ == nullptr)
        return;
    engine_->setForkJoin(nullptr);
    dsp_->stop();
    dspThread_.join();
    const auto& waits = dsp_->waits();
    APP_LOG_INFO("dsp",
                 "helper active (%s): forks=%llu rendered_tracks=%llu reclaimed_tracks=%llu sleeps=%llu "
                 "idle_wakes=%llu pinned_forks=%llu reclaimed_groups=%llu",
                 dspAdaptiveActive_ ? "adaptive" : "alternating",
                 static_cast<unsigned long long>(dsp_->forks()),
                 static_cast<unsigned long long>(dsp_->renderedTracks()),
                 static_cast<unsigned long long>(dsp_->takebacks()),
                 static_cast<unsigned long long>(dsp_->sleeps()),
                 static_cast<unsigned long long>(dsp_->idleWakes()),
                 static_cast<unsigned long long>(dsp_->pinnedForks()),
                 static_cast<unsigned long long>(dsp_->pinnedTakebacks()));
    if (waits.count() != 0)
        APP_LOG_INFO("dsp", "helper wait: n=%llu p99_us=%llu p999_us=%llu max_us=%llu",
                     static_cast<unsigned long long>(waits.count()),
                     static_cast<unsigned long long>(waits.percentileUs(990)),
                     static_cast<unsigned long long>(waits.percentileUs(999)),
                     static_cast<unsigned long long>(waits.maxUs()));
    dspAdaptiveReady_ = false;
    dspAdaptiveActive_ = false;
    dsp_.reset();
}

void EngineHost::reportDspTiming() const noexcept
{
    const auto report = [](const char* stage, const base::rt::TimingHistogram& h)
    {
        if (h.count() != 0)
            APP_LOG_INFO("dsp", "%s: n=%llu p99_us=%llu p999_us=%llu max_us=%llu", stage,
                         static_cast<unsigned long long>(h.count()),
                         static_cast<unsigned long long>(h.percentileUs(990)),
                         static_cast<unsigned long long>(h.percentileUs(999)),
                         static_cast<unsigned long long>(h.maxUs()));
    };
    const auto& invalid = engine_->mixer().invalidSamples();
    for (std::size_t t = 0; t < invalid.size(); ++t)
        if (invalid[t])
            APP_LOG_WARN("dsp", "track %u invalid channel samples silenced=%llu", static_cast<unsigned>(t + 1),
                         static_cast<unsigned long long>(invalid[t]));
    const auto& mixer = engine_->mixer();
    if (mixer.invalidSendSamples() || mixer.invalidMasterSamples())
        APP_LOG_WARN("dsp", "invalid FX channel samples silenced: SEND=%llu MASTER=%llu",
                     static_cast<unsigned long long>(mixer.invalidSendSamples()),
                     static_cast<unsigned long long>(mixer.invalidMasterSamples()));
    const auto& timing = engine_->dspTiming();
    report("drain", timing.drain);
    if (timing.drain.count() != 0) // measured: the bridge's message load
        APP_LOG_INFO("dsp",
                     "bridge: apply_calls=%llu deferrals=%llu ignored=%llu dropped=%llu counted_from_block=%lld "
                     "most_in_one_block=%u most_at_block=%llu blocks_at_limit=%llu limit=%d slowest_drain_at_block=%llu",
                     static_cast<unsigned long long>(bridge_->applied()),
                     static_cast<unsigned long long>(bridge_->deferred()),
                     static_cast<unsigned long long>(bridge_->ignored()),
                     static_cast<unsigned long long>(bridge_->dropped()),
                     static_cast<long long>(bridge_->countedFromBlock()), bridge_->mostInOneBlock(),
                     static_cast<unsigned long long>(bridge_->mostAtBlock()),
                     static_cast<unsigned long long>(bridge_->blocksAtLimit()),
                     engine::bridge::EngineBridge::kMaxPerBlock,
                     static_cast<unsigned long long>(timing.slowestDrainAtBlock));
    report("tracks", timing.tracks);
    report("send", timing.send);
    report("master", timing.master);
}

void EngineHost::prepare(const hal::AudioFormat& format)
{
    (void) format;
}

void EngineHost::process(const hal::AudioIO& io) noexcept
{
    // The secondaries (plan §8.2): drift control and their converted inputs before the engine, their outputs after.
    auto* secondaries = bridges_.load(std::memory_order_acquire);
    if (secondaries != nullptr)
        secondaries->beginPeriod(io.frames, io.periodIndex, io.wakeNs);
    out_.fill(nullptr);
    in_.fill(nullptr);
    const int devOut = static_cast<int>(io.outputs.size());
    for (int k = 0; k < outputPairs(); ++k)
        for (int side = 0; side < 2; ++side)
        {
            const int dev = 2 * k + side;
            if (dev < devOut)
                out_[static_cast<std::size_t>(2 * static_cast<int>(pairs_[static_cast<std::size_t>(k)]) + side)] = io.outputs[static_cast<std::size_t>(dev)];
        }
    // A mono device: MAIN L only; the right side goes nowhere.
    for (int c = 0; c < std::min(inputs_, static_cast<int>(io.inputs.size())); ++c)
        in_[static_cast<std::size_t>(c)] = io.inputs[static_cast<std::size_t>(c)];
    // The desktop's analog filter loop: FILTER SEND on its device pair (replacing a fixed pair there), the return from
    // its input pair (engine inputs kInReturnL/R). Both or neither: the engine runs the loop only with both.
    const int sendPair = sendPair_.load(std::memory_order_relaxed);
    const int returnPair = returnPair_.load(std::memory_order_relaxed);
    const int devIn = static_cast<int>(io.inputs.size());
    int loopFirst = -1;
    if (sendPair > 0 && returnPair > 0 && 2 * sendPair <= devOut && 2 * returnPair <= devIn)
    {
        loopFirst = 2 * (sendPair - 1);
        for (int k = 0; k < outputPairs(); ++k)
            if (2 * k == loopFirst)
                out_[static_cast<std::size_t>(2 * static_cast<int>(pairs_[static_cast<std::size_t>(k)]))] =
                    out_[static_cast<std::size_t>(2 * static_cast<int>(pairs_[static_cast<std::size_t>(k)]) + 1)] = nullptr;
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        out_[fs] = io.outputs[static_cast<std::size_t>(loopFirst)];
        out_[fs + 1] = io.outputs[static_cast<std::size_t>(loopFirst + 1)];
        in_[model::input::kInReturnL] = io.inputs[static_cast<std::size_t>(2 * (returnPair - 1))];
        in_[model::input::kInReturnR] = io.inputs[static_cast<std::size_t>(2 * (returnPair - 1) + 1)];
    }
    if (secondaries != nullptr)
    {
        secondaries->collectInputs(in_.data(), engine::Engine::kInputs);
        const auto direct = secondaries->routedOutputs(engine::kDirectFirst, engine::kDirectChannels);
        if (io.frames <= engine::Engine::kMaxPeriod)
            for (int c = 0; c < engine::kDirectChannels; ++c)
                if (((direct >> c) & 1u) != 0)
                    out_[static_cast<std::size_t>(engine::kDirectFirst + c)] =
                        directOut_[static_cast<std::size_t>(c)].data();
    }
    engine::AudioIO e;
    e.in = in_.data();
    e.numIn = engine::Engine::kInputs;
    e.out = out_.data();
    e.numOut = engine::Engine::kOutputs;
    e.frames = io.frames;
    e.filterTransportHealthy = io.filterTransportHealthy;
    e.timeNs = io.wakeNs; // the MIDI time anchor (plan §9.1) and the device's output latency (0: two periods)
    e.outputLatencyFrames = outputLatency_.load(std::memory_order_relaxed);
    e.discontinuity = io.discontinuity;
    engine_->process(e);
    if (secondaries != nullptr)
        secondaries->endPeriod(out_.data(), engine::Engine::kOutputs, io.frames);
    // Device channels beyond the mapped pairs are silent (the desktop's send pair is the engine's).
    for (int c = 2 * outputPairs(); c < devOut; ++c)
        if (c != loopFirst && c != loopFirst + 1)
        {
            float* out = io.outputs[static_cast<std::size_t>(c)];
            std::fill(out, out + io.frames, 0.0f);
        }
}
} // namespace app
