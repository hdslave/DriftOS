// The engine bridge (engine/bridge, plan §4.4 / §5.1 step 1): typed messages applied at the block start in post order,
// the parameter dispatch, object swaps with the ≥ 2-block retire grace, sample references, live notes through the
// MPSC queue, the per-block budget, and the destructor's clean-up. The drain runs inside the real-time contract.
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/ParamApply.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/ChainPlan.h"
#include "engine/seq/PatternData.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using params::ParamId;

namespace
{
std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    return e;
}

void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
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
    }
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

int gDestroyed = 0;
void countDestroy(const void* p) noexcept
{
    ++gDestroyed;
    delete static_cast<const engine::seq::ChainPlan*>(p);
}
} // namespace

TEST_CASE("bridge.param: dispatch to the stages", "[engine][bridge]")
{
    auto e = makeEngine();
    using engine::bridge::applyParam;
    CHECK(applyParam(*e, ParamId::TrackVolume, trackScope(2, 3), 77.0f));
    CHECK(e->mixer().strip(2, 3).volume == 77);
    CHECK(applyParam(*e, ParamId::TrackPan, trackScope(2, 3), -100.0f));
    CHECK(e->mixer().strip(2, 3).pan == -64);
    CHECK(applyParam(*e, ParamId::TrackChoke, trackScope(0, 5), 3.0f));
    CHECK(e->router().settings(0, 5).chokeGroup == 3);
    CHECK(applyParam(*e, ParamId::EnvVelocity, trackScope(0, 1), 40.0f));
    CHECK(e->envelope(0, 1).velocity == 40);
    CHECK(e->sources().envelopes().params(1).velocity == 40); // scene 1 is current
    CHECK(applyParam(*e, ParamId::EnvVelocity, trackScope(4, 1), 20.0f));
    CHECK(e->envelope(4, 1).velocity == 20);
    CHECK(e->sources().envelopes().params(1).velocity == 40); // scene 5 is not
    CHECK(applyParam(*e, ParamId::PlaybackPitch, trackScope(0, 2), 3.5f));
    CHECK(e->playback(0, 2).pitchCents == 350.0f);
    CHECK(applyParam(*e, ParamId::LfoDepth, trackScope(1, 6), 99.0f));
    CHECK(e->lfos().params(1, 6).depth == 99);
    CHECK(applyParam(*e, ParamId::SeqRetriggerCount, trackScope(1, 6), 4.0f));
    CHECK(applyParam(*e, ParamId::SeqRetriggerSpeed, trackScope(1, 6), 3.0f));
    CHECK(e->perf().trackRetrig(1, 6).count == 4);
    CHECK(e->perf().trackRetrig(1, 6).speedIndex == 3);
    CHECK(e->sequencer().trackProbability(1, 6) == 100);
    CHECK(applyParam(*e, ParamId::SeqCondition, trackScope(1, 6), 4));
    CHECK(applyParam(*e, ParamId::EnvelopeModAttack, trackScope(1, 6), 38));
    CHECK(applyParam(*e, ParamId::EnvelopeModHold, trackScope(1, 6), 21));
    CHECK(e->lfos().params(1, 6).envelopeAttack == 38);
    CHECK(e->lfos().params(1, 6).envelopeHold == 21);
    CHECK(applyParam(*e, ParamId::SeqProbability, trackScope(1, 6), 35.4f));
    CHECK(e->sequencer().trackProbability(1, 6) == 35);
    CHECK(applyParam(*e, ParamId::SeqProbability, trackScope(1, 6), 140.0f)); // clamped to always
    CHECK(e->sequencer().trackProbability(1, 6) == 100);
    CHECK(applyParam(*e, ParamId::SceneBpm, base::Scope::ofScene(base::SceneIndex {7}), 140.0f));
    CHECK(e->switcher().sceneBpm(7) == 140.0f);
    CHECK(applyParam(*e, ParamId::ProjectSwing, base::Scope::project(), 60.0f));
    CHECK(e->sequencer().swing() == Catch::Approx(0.2)); // the unit's 60 %: 60 / 300 of a step
    CHECK(applyParam(*e, ParamId::TrackThruBypass, trackScope(0, 4), 1.0f));
    CHECK(e->outputs().thruBypassMask() == (1u << 4));
    CHECK(engine::bridge::applyLfoDestination(*e, trackScope(1, 6), static_cast<int>(ParamId::TrackPan)));
    CHECK(e->lfos().params(1, 6).destination == ParamId::TrackPan);

    // Wrong scope, or no engine effect.
    CHECK_FALSE(applyParam(*e, ParamId::TrackVolume, base::Scope::project(), 1.0f));
    CHECK_FALSE(applyParam(*e, ParamId::TrackColour, trackScope(0, 0), 3.0f));
    CHECK_FALSE(applyParam(*e, ParamId::SceneBpm, base::Scope::project(), 100.0f));
}

TEST_CASE("bridge.param: PAD QUANTIZE reaches the recorder with every grid", "[engine][bridge]")
{
    auto e = makeEngine();
    using engine::bridge::applyParam;
    using Q = model::QuantizeUnit;
    for (const auto unit : {Q::Off, Q::Step, Q::ThirtySecond, Q::SixteenthTriplet, Q::EighthTriplet, Q::Eighth})
    {
        CHECK(applyParam(*e, ParamId::ProjectPadQuantize, base::Scope::project(), static_cast<float>(unit)));
        CHECK(e->sequencer().recordQuantize() == unit);
    }
}

TEST_CASE("bridge.msgs: applied at the next block, in post order, within the budget", "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    CHECK(b.setParam(ParamId::TrackVolume, trackScope(0, 0), 10.0f));
    CHECK(b.setParam(ParamId::TrackVolume, trackScope(0, 0), 20.0f));
    CHECK(b.setParam(ParamId::TrackColour, trackScope(0, 0), 1.0f));
    CHECK(e->mixer().strip(0, 0).volume == 100); // not before the block
    runBlocks(*e, 1);
    CHECK(e->mixer().strip(0, 0).volume == 20);
    CHECK(b.applied() == 3);
    CHECK(b.ignored() == 1);

    for (int i = 0; i < EngineBridge::kMaxPerBlock + 100; ++i)
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    runBlocks(*e, 1);
    CHECK(b.applied() == 3 + EngineBridge::kMaxPerBlock);
    runBlocks(*e, 1);
    CHECK(b.applied() == 3 + EngineBridge::kMaxPerBlock + 100);
    CHECK(e->mixer().strip(0, 1).volume == ((EngineBridge::kMaxPerBlock + 99) & 127));

    CHECK(b.transport(engine::TransportCmd::Play));
    runBlocks(*e, 2);
    CHECK(e->transport().playing());
}

TEST_CASE("bridge.stats: the block of the longest drain", "[engine][bridge]")
{
    auto e = makeEngine();
    // A drain that spins in one chosen block: 2 ms in block 3 (not timed), 2 ms in block 7, then 0.2 ms in block 12.
    static std::uint64_t slowAt = 3;
    static std::int64_t spinNs = 2'000'000;
    e->setDrainHook(
        [](void*, Engine& engine) noexcept
        {
            if (engine.blocks() != slowAt)
                return;
            const auto start = base::os::monotonicNs();
            while (base::os::monotonicNs() - start < spinNs)
            {
            }
        },
        nullptr);
    CHECK(e->dspTiming().slowestDrainNs == -1);
    runBlocks(*e, 5);
    CHECK(e->dspTiming().slowestDrainNs == -1); // not timed: not recorded
    CHECK(e->dspTiming().slowestDrainAtBlock == 0);
    slowAt = 7;
    e->setDspTiming(true);
    runBlocks(*e, 5); // blocks 5 to 9
    CHECK(e->dspTiming().slowestDrainAtBlock == 7);
    CHECK(e->dspTiming().slowestDrainNs >= 2'000'000);
    slowAt = 12;
    spinNs = 200'000;
    runBlocks(*e, 5); // blocks 10 to 14: a shorter one later leaves block 7
    CHECK(e->dspTiming().slowestDrainAtBlock == 7);
}

TEST_CASE("bridge.stats: the most messages in one block, the blocks at the limit, the drain's time",
          "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    constexpr int kLimit = EngineBridge::kMaxPerBlock;
    CHECK(b.mostInOneBlock() == 0);
    CHECK(b.countedFromBlock() == -1);
    runBlocks(*e, 1); // nothing queued: block 0 finds the queue empty, so the counts start in block 1
    CHECK(b.countedFromBlock() == 1);
    CHECK(b.mostInOneBlock() == 0);
    CHECK(b.blocksAtLimit() == 0);
    CHECK(e->dspTiming().drain.count() == 0); // not measured unless asked

    for (int i = 0; i < 3; ++i)
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i)));
    runBlocks(*e, 1);
    CHECK(b.mostInOneBlock() == 3);
    CHECK(b.blocksAtLimit() == 0);

    e->setDspTiming(true);
    for (int i = 0; i < kLimit - 1; ++i) // one short of the limit
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    runBlocks(*e, 1);
    CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kLimit - 1));
    CHECK(b.blocksAtLimit() == 0);
    CHECK(e->dspTiming().drain.count() == 1);

    for (int i = 0; i < kLimit + 100; ++i) // the limit, then 100 in the next block
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    runBlocks(*e, 1);
    CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kLimit));
    CHECK(b.blocksAtLimit() == 1);
    runBlocks(*e, 2);
    CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kLimit)); // the most stays
    CHECK(b.blocksAtLimit() == 1);
    CHECK(e->dspTiming().drain.count() == 4);
    CHECK(e->dspTiming().tracks.count() == 4);

    e->setDspTiming(false);
    for (int i = 0; i < kLimit; ++i) // exactly the limit, counted with timing off too
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    runBlocks(*e, 1);
    CHECK(b.blocksAtLimit() == 2);
    CHECK(e->dspTiming().drain.count() == 4);
}

TEST_CASE("bridge.stats: the messages sent before the first blocks are not counted", "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    constexpr int kLimit = EngineBridge::kMaxPerBlock;
    for (int i = 0; i < 2 * kLimit + 100; ++i) // a start-up's project: twice the limit and 100 more
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    CHECK(b.countedFromBlock() == -1);
    runBlocks(*e, 2); // the limit, the limit
    CHECK(b.countedFromBlock() == -1);
    runBlocks(*e, 1); // the 100 that empty the queue in block 2: the counts start in block 3
    CHECK(b.countedFromBlock() == 3);
    CHECK(b.applied() == static_cast<std::uint64_t>(2 * kLimit + 100));
    CHECK(b.mostInOneBlock() == 0);
    CHECK(b.blocksAtLimit() == 0);
    CHECK(b.mostAtBlock() == 0);
    runBlocks(*e, 1); // counted, with nothing in it: no block is named
    CHECK(b.mostAtBlock() == 0);

    for (int i = 0; i < 7; ++i) // the next block counts
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i)));
    const auto sevenAt = e->blocks();
    runBlocks(*e, 1);
    CHECK(b.mostInOneBlock() == 7);
    CHECK(b.mostAtBlock() == sevenAt);
    CHECK(b.blocksAtLimit() == 0);
    const auto burst = [&] { // a later burst, a project opened while playing: the limit, then one
        for (int i = 0; i < kLimit + 1; ++i)
            REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
        const auto at = e->blocks();
        runBlocks(*e, 2);
        return at;
    };
    const auto firstAt = burst();
    CHECK(b.mostAtBlock() == firstAt);
    for (int i = 0; i < 3; ++i) // fewer: the most and its block stay
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i)));
    runBlocks(*e, 1);
    CHECK(b.mostAtBlock() == firstAt);
    const auto lastAt = burst(); // as many again: the block is the last one's
    CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kLimit));
    CHECK(b.mostAtBlock() == lastAt);
    CHECK(b.blocksAtLimit() == 2);
    CHECK(b.countedFromBlock() == 3); // set once
}

TEST_CASE("bridge.stats: the drain's time is the drain hook's, step 1", "[engine][bridge]")
{
    auto e = makeEngine();
    // A drain that takes 2 ms: the drain's time holds it. Only a lower bound is checked, which load cannot break.
    e->setDrainHook(
        [](void*, Engine&) noexcept
        {
            const auto start = base::os::monotonicNs();
            while (base::os::monotonicNs() - start < 2'000'000)
            {
            }
        },
        nullptr);
    e->setDspTiming(true);
    runBlocks(*e, 1);
    CHECK(e->dspTiming().drain.count() == 1);
    CHECK(e->dspTiming().drain.maxUs() >= 2000);
}

TEST_CASE("bridge.stats: a message held before the queue first empties keeps the counts off", "[engine][bridge]")
{
    using engine::bridge::InstallKind;
    constexpr int kRetire = static_cast<int>(EngineBridge::kRetireCapacity);
    const auto chain = [] {
        auto* plan = new engine::seq::ChainPlan {};
        plan->length = 2;
        return plan;
    };
    // Sent before the first block, with no collect(): installs 2 ... kRetire + 1 fill the retire queue, install
    // kRetire + 2 is held in the third block with room left in its budget, and ten more wait behind it.
    constexpr int kInstalls = kRetire + 12;
    gDestroyed = 0;
    {
        auto e = makeEngine();
        EngineBridge b(*e);
        for (int k = 0; k < kInstalls; ++k)
            REQUIRE(b.installRaw(InstallKind::Chain, 0, 0, chain(), &countDestroy));
        runBlocks(*e, 3);
        CHECK(b.deferred() == 1);
        CHECK(b.countedFromBlock() == -1);
        b.collect(); // room again
        runBlocks(*e, 1); // the held install and the ten behind it: the queue empties in block 3, still not counted
        CHECK(b.deferred() == 1);
        CHECK(b.countedFromBlock() == 4);
        CHECK(b.mostInOneBlock() == 0);
        CHECK(b.blocksAtLimit() == 0);
        for (int i = 0; i < 5; ++i)
            REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i)));
        runBlocks(*e, 1);
        CHECK(b.mostInOneBlock() == 5);
    }
    CHECK(gDestroyed == kInstalls);
}

TEST_CASE("bridge.stats: a message kept for the next block is not counted in its block", "[engine][bridge]")
{
    using engine::bridge::InstallKind;
    constexpr int kLimit = EngineBridge::kMaxPerBlock;
    constexpr int kRetire = static_cast<int>(EngineBridge::kRetireCapacity);
    const auto chain = [] {
        auto* plan = new engine::seq::ChainPlan {};
        plan->length = 2;
        return plan;
    };
    // With no collect(), installs 2 … kRetire + 1 each retire the chain before them and fill the retire queue;
    // install kRetire + 2 finds no room and is kept for a later block.
    constexpr int kFirstKept = kRetire + 2;
    gDestroyed = 0;
    {
        // The kept install is the 512th message of the third block: 511 applied there, not the limit.
        auto e = makeEngine();
        EngineBridge b(*e);
        runBlocks(*e, 1); // nothing queued: the counts start
        constexpr int kParams = 3 * kLimit - kFirstKept;
        static_assert(kParams > 0 && kParams < kLimit);
        for (int i = 0; i < kParams; ++i)
            REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
        for (int k = 0; k < kFirstKept + 10; ++k)
            REQUIRE(b.installRaw(InstallKind::Chain, 0, 0, chain(), &countDestroy));
        runBlocks(*e, 2);
        CHECK(b.blocksAtLimit() == 2);
        CHECK(b.deferred() == 0);
        const auto calls = b.applied();
        runBlocks(*e, 1);
        CHECK(b.deferred() == 1);
        CHECK(b.applied() - calls == static_cast<std::uint64_t>(kLimit)); // 512 tries, the last one kept
        CHECK(b.blocksAtLimit() == 2);
        CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kLimit));
        runBlocks(*e, 1); // still no room: kept again, nothing else taken
        CHECK(b.deferred() == 2);
        CHECK(b.blocksAtLimit() == 2);
        b.collect(); // room again
        runBlocks(*e, 1); // the kept install, then the ten behind it
        CHECK(b.deferred() == 2);
        CHECK(b.blocksAtLimit() == 2);
    }
    CHECK(gDestroyed == kFirstKept + 10);

    gDestroyed = 0;
    constexpr int kBatch = 300; // the third block then applies 425 before it keeps one
    {
        // The block that keeps a message is the busiest: its count is the most, the kept one left out.
        auto e = makeEngine();
        EngineBridge b(*e);
        runBlocks(*e, 1); // nothing queued: the counts start
        static_assert(2 * kBatch < kFirstKept && kFirstKept - 2 * kBatch > kBatch && kFirstKept - 2 * kBatch < kLimit);
        for (int batch = 0; batch < 3; ++batch)
        {
            const int count = batch < 2 ? kBatch : kLimit - 1;
            for (int k = 0; k < count; ++k)
                REQUIRE(b.installRaw(InstallKind::Chain, 0, 0, chain(), &countDestroy));
            runBlocks(*e, 1);
        }
        CHECK(b.deferred() == 1);
        CHECK(b.mostInOneBlock() == static_cast<std::uint32_t>(kFirstKept - 1 - 2 * kBatch));
        CHECK(b.blocksAtLimit() == 0);
    }
    CHECK(gDestroyed == 2 * kBatch + kLimit - 1);
}

TEST_CASE("bridge.install: swaps retire the old object for two blocks", "[engine][bridge]")
{
    auto e = makeEngine();
    gDestroyed = 0;
    {
        EngineBridge b(*e);
        auto* p1 = new engine::seq::ChainPlan {};
        p1->length = 2;
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, p1, &countDestroy));
        runBlocks(*e, 1);
        CHECK(b.collect() == 0);
        auto* p2 = new engine::seq::ChainPlan {};
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, p2, &countDestroy));
        runBlocks(*e, 1); // p1 retired at this block
        CHECK(b.collect() == 0);
        CHECK(gDestroyed == 0);
        runBlocks(*e, 1);
        b.collect();
        CHECK(gDestroyed == 0); // one block after: still in grace
        runBlocks(*e, 1);
        CHECK(b.collect() == 1);
        CHECK(gDestroyed == 1);

        // A pattern through the typed install (destroyPattern).
        model::Pattern mp {};
        mp.length = 16;
        const auto* pd = engine::seq::buildPattern(mp);
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Pattern, 3, 5, pd, &engine::seq::destroyPattern));
        runBlocks(*e, 1);
        CHECK(e->sequencer().installed(3, 5) == pd);

        // Queued but never drained: freed by the destructor.
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, new engine::seq::ChainPlan {}, &countDestroy));
    }
    CHECK(gDestroyed == 3); // p2 (held) + the queued one
    CHECK(e->sequencer().installed(3, 5) == nullptr);
}

TEST_CASE("bridge.install: song mode refuses a new chain, as it refuses pattern requests", "[engine][bridge][chain]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    const auto chain = [] {
        auto p = std::make_unique<engine::seq::ChainPlan>();
        p->length = 2;
        p->patterns[1] = 1;
        return p;
    };
    auto song = std::make_unique<engine::seq::ArrangementPlan>();
    song->count = 1;
    song->startPpq16[1] = 16;
    REQUIRE(b.install(engine::bridge::InstallKind::Arrangement, 0, 0, std::move(song)));
    using engine::bridge::SwitchMsg;
    using engine::bridge::SwitchOp;
    REQUIRE(b.post(SwitchMsg {SwitchOp::SongMode, 0, 0, true, 0.0f}));
    runBlocks(*e, 1);
    REQUIRE(e->arranger().engaged());
    REQUIRE(b.install(engine::bridge::InstallKind::Chain, 0, 0, chain()));
    runBlocks(*e, 2);
    CHECK(e->chain().plan() == nullptr);
    CHECK_FALSE(e->chain().active());
    REQUIRE(b.post(SwitchMsg {SwitchOp::SongMode, 0, 0, false, 0.0f}));
    REQUIRE(b.install(engine::bridge::InstallKind::Chain, 0, 0, chain()));
    runBlocks(*e, 2);
    CHECK(e->chain().active());
    SECTION("and SHIFT's next pattern while song mode holds the chain: none waits for song mode to end")
    {
        REQUIRE(b.post(SwitchMsg {SwitchOp::SongMode, 0, 0, true, 0.0f}));
        runBlocks(*e, 1);
        REQUIRE(e->arranger().engaged());
        REQUIRE(e->chain().active());
        const int before = e->uiFeed().pattern;
        REQUIRE(b.post(SwitchMsg {SwitchOp::ChainNext, 0, 1, false, 0.0f}));
        runBlocks(*e, 2);
        CHECK(e->chain().next() == -1);
        REQUIRE(b.post(SwitchMsg {SwitchOp::SongMode, 0, 0, false, 0.0f}));
        runBlocks(*e, 2);
        REQUIRE(e->chain().active());
        CHECK(e->uiFeed().pattern == before); // nothing left over
        REQUIRE(b.post(SwitchMsg {SwitchOp::ChainNext, 0, 1, false, 0.0f}));
        runBlocks(*e, 2);
        CHECK(e->uiFeed().pattern == 1); // song mode off: taken, stopped: at once
    }
}

TEST_CASE("bridge.sample: the engine adopts the reference", "[engine][bridge]")
{
    auto e = makeEngine();
    auto* buf = dsp::allocateSampleBuffer(1000, 1, base::kEngineRate);
    REQUIRE(buf != nullptr);
    {
        EngineBridge b(*e);
        REQUIRE(b.installSample(0, 2, buf));
        CHECK(buf->refs.load() == 1); // the message's reference
        runBlocks(*e, 1);
        CHECK(e->sample(0, 2) == buf);
        CHECK(e->sources().sample(2).hasSample());
        CHECK(buf->refs.load() >= 1);
        REQUIRE(b.installSample(0, 2, nullptr));
        runBlocks(*e, 3);
        CHECK(e->sample(0, 2) == nullptr);
        CHECK(buf->refs.load() == 0);

        REQUIRE(b.installSample(5, 1, buf)); // scene 6: the table holds it, the stage does not
        runBlocks(*e, 1);
        CHECK(e->sample(5, 1) == buf);
        CHECK(buf->refs.load() == 1);
    }
    e.reset(); // the engine releases what its table holds
    CHECK(buf->refs.load() == 0);
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("bridge.notes: live notes through the MPSC queue", "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    engine::notes::LiveNote n;
    n.pad = 3;
    n.track = 3;
    n.velocity = 100;
    const auto before = e->router().hits(3);
    REQUIRE(b.postNote(n));
    runBlocks(*e, 1);
    CHECK(e->router().hits(3) != before);
}

TEST_CASE("bridge.sample: playback estimates BPM from the played loop only without a saved tempo",
          "[engine][bridge][stretch]")
{
    constexpr int rate = 44100;
    // A bar at 120 BPM, with a beat of margin on either side. The full three seconds would estimate 160 BPM.
    const std::unique_ptr<dsp::SampleBuffer, decltype(&dsp::freeSampleBuffer)> sample(
        dsp::allocateSampleBuffer(3 * rate, 1, rate), dsp::freeSampleBuffer);
    REQUIRE(sample);
    auto e = makeEngine();
    EngineBridge b(*e);
    const auto scope = trackScope(0, 0);
    const float savedBpm = GENERATE(0.0f, 100.0f);
    REQUIRE(b.installSample(0, 0, sample.get(), false, savedBpm));
    REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f));
    REQUIRE(b.setParam(ParamId::PlaybackStretch, scope, 1));
    REQUIRE(b.setParam(ParamId::PlaybackStart, scope, rate / 4));
    REQUIRE(b.setParam(ParamId::PlaybackLoopStart, scope, rate / 2));
    REQUIRE(b.setParam(ParamId::PlaybackLength, scope, 9 * rate / 4));
    REQUIRE(b.setParam(ParamId::PlaybackLoop, scope, 1));
    REQUIRE(b.postNote({.pad = 0, .track = 0, .velocity = 100}));
    runBlocks(*e, 2);
    auto& voice = e->sources().sample(0).voice();
    REQUIRE(voice.mainActive());
    CHECK(voice.resampleRate() == Catch::Approx(savedBpm > 0.0f ? 1.2 : 1.0));
    const auto checkAdvance = [&](double rateRatio) {
        const auto before = voice.position();
        runBlocks(*e, 1);
        CHECK(voice.position() - before == Catch::Approx(engine::kBlockFrames * rateRatio).margin(1.0));
        CHECK(voice.resampleRate() == Catch::Approx(rateRatio));
    };

    // The new 1.25-second period estimates 96 BPM, half a bar. Saved tempo still wins.
    REQUIRE(b.setParam(ParamId::PlaybackLoopStart, scope, 5 * rate / 4));
    checkAdvance(savedBpm > 0.0f ? 1.2 : 1.25);

    REQUIRE(b.setParam(ParamId::PlaybackSourceBpm, scope, 80));
    checkAdvance(1.5);
    REQUIRE(b.setParam(ParamId::PlaybackSourceBpm, scope, 0));
    REQUIRE(b.setParam(ParamId::PlaybackLoop, scope, 0));
    checkAdvance(savedBpm > 0.0f ? 1.2 : 0.75);
}

// PAD TRIG FLASH: the UI feed carries every track's hit counter, so the panel can flash a track's pad for a step or a
// MIDI note as well as a press.
TEST_CASE("bridge.notes: the UI feed publishes each track's hit counter", "[engine][bridge][trig-flash]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    runBlocks(*e, 8);
    const auto before = e->uiFeed().trackHits;
    engine::notes::LiveNote n;
    n.pad = 5;
    n.track = 5;
    n.velocity = 100;
    REQUIRE(b.postNote(n));
    runBlocks(*e, 8);
    const auto after = e->uiFeed().trackHits;
    CHECK(after[5] == e->router().hits(5));
    CHECK(after[5] != before[5]);
    for (int t = 0; t < base::kTracks; ++t)
        if (t != 5)
            CHECK(after[static_cast<std::size_t>(t)] == before[static_cast<std::size_t>(t)]);
}

TEST_CASE("bridge: 2000 MODE switches every SAMPLE track to linear interpolation and the 2000 envelope, and back",
          "[bridge][mode2000]")
{
    using engine::voice::InterpolatorKind;
    auto e = makeEngine();
    const auto all = [&](InterpolatorKind kind) {
        for (int t = 0; t < base::kTracks; ++t)
            if (e->sources().sample(t).voice().quality() != kind)
                return false;
        return true;
    };
    CHECK(all(InterpolatorKind::Hermite4));
    CHECK_FALSE(e->sources().envelopes().mode2000());
    REQUIRE(engine::bridge::applyParam(*e, ParamId::ProjectMode2000, base::Scope::project(), 1.0f));
    CHECK(all(InterpolatorKind::Linear));
    CHECK(e->sources().envelopes().mode2000()); // and the 2000 amp envelope
    REQUIRE(engine::bridge::applyParam(*e, ParamId::EnvVelocityToAttack, trackScope(0, 3), 46.0f));
    REQUIRE(engine::bridge::applyParam(*e, ParamId::EnvVelocityToLevel, trackScope(0, 3), 78.0f));
    CHECK(e->sources().envelopes().params(3).velocityToAttack == 46);
    CHECK(e->sources().envelopes().params(3).velocityToLevel == 78);
    CHECK(e->sources().envelopes().params(2).velocityToLevel == 100);
    REQUIRE(engine::bridge::applyParam(*e, ParamId::ProjectMode2000, base::Scope::project(), 0.0f));
    CHECK(all(InterpolatorKind::Hermite4));
    CHECK_FALSE(e->sources().envelopes().mode2000());
}

TEST_CASE("bridge.param: BEAT and MORPH TO reach the last kit seed", "[engine][generative][beat]")
{
    auto e = makeEngine();
    const auto scope = trackScope(1, 6);
    const auto& g = e->sequencer().generative(1, 6);
    REQUIRE(engine::bridge::applyParam(*e, ParamId::SeqGenOn, scope, 1.0f));
    for (const auto& [value, beat] :
         {std::pair{5.0f, 5}, std::pair{6.0f, 6}, std::pair{37.0f, 37}, std::pair{90.0f, 37}})
    {
        REQUIRE(engine::bridge::applyParam(*e, ParamId::SeqGenBeat, scope, value));
        CHECK(g.beat == beat);
        REQUIRE(engine::bridge::applyParam(*e, ParamId::SeqGenNextBeat, scope, value));
        CHECK(g.nextBeat == beat);
    }
}

TEST_CASE("bridge.param: GROOVE bypasses and restores a track's patch", "[engine][generative][groove]")
{
    auto e = makeEngine();
    const auto scope = trackScope(1, 6);
    EngineBridge bridge(*e);
    REQUIRE(bridge.setParam(ParamId::SeqGenOn, scope, 1));
    REQUIRE(bridge.setParam(ParamId::SeqGenWoggle, scope, 45));
    REQUIRE(bridge.setParam(ParamId::SeqGenToVel, scope, 0));
    REQUIRE(bridge.setParam(ParamId::SeqGenGroove, scope, 1));
    REQUIRE(bridge.setParam(ParamId::SeqGenRoll, scope, 75));
    runBlocks(*e, 1);
    const auto& g = e->sequencer().generative(1, 6);
    REQUIRE(g.groove);
    CHECK(g.roll == 75);
    CHECK((g.dest & engine::seq::kGenToVel) == 0);
    CHECK(engine::seq::timesOffGrid(g));
    CHECK_FALSE(e->sequencer().generative(0, 6).groove);
    REQUIRE(bridge.setParam(ParamId::SeqGenGroove, scope, 0));
    runBlocks(*e, 1);
    CHECK((g.dest & engine::seq::kGenToVel) == 0);
    CHECK_FALSE(engine::seq::timesOffGrid(g));
    REQUIRE(bridge.setParam(ParamId::SeqGenToVel, scope, 1));
    runBlocks(*e, 1);
    CHECK((g.dest & engine::seq::kGenToVel) != 0);
}
