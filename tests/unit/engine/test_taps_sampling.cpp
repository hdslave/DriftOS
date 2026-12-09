// The sampling taps in the engine block (engine/taps/SamplingStage + LiveSampler; ported from v1
// test_sampling_engine at the stage level): REC LENGTH exactness, OFF and its 32 s limit, REC THRESHOLD with PRE-ROLL,
// PLAY with latency compensation, SOURCE RESAMPLE / mono inputs, the meters, REC QUANTIZE, drop, a replaced hub, and
// live sampling (stock and RETRO windows, MANUAL, LOOP AFTER REC's On with its locks, 8 BARS and its 64 s limit, the
// next window it publishes for the ring view under every PATTERN QUANTIZE).
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/taps/SamplingStage.h"
#include "engine/voice/PlaybackParams.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>

using base::capture::CaptureHub;
using base::capture::LiveState;
using base::capture::RecState;
using engine::kBlockFrames;
using namespace engine::taps;

namespace
{
constexpr double kFs = 44100.0;
constexpr double kBpm = 120.0;
constexpr double kPpf = kBpm / 60.0 / kFs;                   // quarters per frame
constexpr std::int64_t kBeat = 22050;                         // frames per quarter at 120 BPM
constexpr std::int64_t kPassFrames = 4 * kBeat;               // a 16-step pattern = 4 quarters

using InputFn = std::function<void(std::int64_t frame, float& l, float& r)>;

struct Rig
{
    std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
    std::unique_ptr<SamplingStage> st = std::make_unique<SamplingStage>();
    engine::seq::ScenePatternSwitcher sw;
    std::unique_ptr<notetest::Rig> notes = notetest::makeRig();
    CaptureHub* hub = nullptr;
    engine::BlockContext ctx;
    engine::BlockBuffers::Timing timing;
    std::int64_t block = 0;      // blocks run (= ring head / kBlockFrames)
    std::int64_t playFrames = 0; // transport frames since PLAY
    bool playing = false, wasPlaying = false;
    alignas(16) std::array<float, kBlockFrames> inL {}, inR {}, tapL {}, tapR {};
    InputFn input;
    const float* tap = nullptr;

    explicit Rig(double ringSeconds = 10.0)
    {
        st->prepare(kFs);
        hub = new CaptureHub();
        REQUIRE(hub->ring.allocate(static_cast<std::int64_t>(ringSeconds * kFs)));
        st->install(hub);
    }
    ~Rig()
    {
        st->install(nullptr);
        hub->release();
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    void step()
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            float l = 0.0f, r = 0.0f;
            if (input)
                input(block * kBlockFrames + i, l, r);
            inL[static_cast<std::size_t>(i)] = l;
            inR[static_cast<std::size_t>(i)] = r;
        }
        b->inputs.fill(nullptr);
        b->inputs[model::input::kInLineL] = inL.data();
        b->inputs[model::input::kInLineR] = inR.data();
        ctx = {};
        ctx.sampleRate = kFs;
        ctx.bpm = kBpm;
        ctx.playing = playing;
        ctx.startedThisBlock = playing && ! wasPlaying;
        ctx.stoppedThisBlock = ! playing && wasPlaying;
        ctx.ppqStart = static_cast<double>(playFrames) * kPpf;
        ctx.ppqEnd = playing ? ctx.ppqStart + kBlockFrames * kPpf : ctx.ppqStart;
        const double passQ = sw.currentLength() * 0.25;
        timing.patternStartPpq = static_cast<double>(static_cast<std::int64_t>(ctx.ppqStart / passQ)) * passQ;
        st->input(*b);
        st->schedule(ctx, timing, sw, &notes->router);
        st->capture(ctx, *b, tap, tap, 0);
        wasPlaying = playing;
        if (playing)
            playFrames += kBlockFrames;
        ++block;
    }
    void run(std::int64_t blocks)
    {
        for (std::int64_t i = 0; i < blocks; ++i)
            step();
    }
    std::int64_t head() const { return hub->ring.head(); }
};

// The finished-take record of take `seq` in the status's slots (false: none holds it).
bool finishedTake(const base::capture::CaptureStatus& st, std::uint32_t seq, base::capture::FinishedTake& out)
{
    for (int k = 0; k < base::capture::kFinishedSlots; ++k)
        if (base::capture::FinishedTake f; st.readFinished(k, f) && f.seq == seq && seq != 0)
        {
            out = f;
            return true;
        }
    return false;
}
} // namespace

TEST_CASE("taps.sampling: REC LENGTH n bars is exactly n × 4 × 60 / BPM × fs frames", "[engine][taps]")
{
    Rig rig;
    rig.run(3);
    rig.st->setLengthBars(2);
    rig.st->rec(true, 1, 5);
    CHECK(rig.st->state() == RecState::Standby);
    rig.step(); // threshold OFF: starts at this block's first frame
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 3 * kBlockFrames);
    CHECK(rig.st->takeEnd() == rig.st->takeStart() + 8 * kBeat);
    CHECK(rig.hub->status.takeScene.load() == 1);
    CHECK(rig.hub->status.takeTrack.load() == 5);
    CHECK(rig.hub->status.takeBars.load() == 2);
    while (rig.st->state() == RecState::Recording)
        rig.step();
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.head() >= rig.st->takeEnd());
    CHECK(rig.head() - kBlockFrames < rig.st->takeEnd());
    CHECK(rig.hub->status.state.load() == static_cast<int>(RecState::Done));
    CHECK(rig.hub->status.takeEnd.load() == rig.st->takeEnd());
}

TEST_CASE("taps.sampling: OFF runs until REC again (at most 32 s); a standby REC cancels", "[engine][taps]")
{
    Rig rig;
    rig.st->rec(true, 0, 0);
    rig.run(10);
    CHECK(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeEnd() == -1);
    rig.st->rec(false, 0, 0);
    rig.step();
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.st->takeEnd() == 10 * kBlockFrames);

    // Standby (threshold, silence) then REC off: cancelled.
    rig.st->setThreshold(21);
    rig.st->rec(true, 0, 0);
    rig.run(4);
    CHECK(rig.st->state() == RecState::Standby);
    rig.st->rec(false, 0, 0);
    CHECK(rig.st->state() == RecState::Cancelled);

    // The 32 s limit of OFF.
    rig.st->setThreshold(kThresholdOff);
    rig.st->rec(true, 0, 0);
    rig.step();
    const std::int64_t start = rig.st->takeStart();
    const auto limit = static_cast<std::int64_t>(kOffSeconds * kFs);
    rig.run(limit / kBlockFrames + 1);
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.st->takeEnd() == start + limit);
}

TEST_CASE("taps.sampling: REC THRESHOLD −40 dB starts at the first louder frame, PRE-ROLL keeps the lead-in",
          "[engine][taps]")
{
    Rig rig;
    rig.input = [](std::int64_t f, float& l, float& r) {
        l = f >= 1000 ? 0.1f : 0.005f; // −46 dB lead-in, then −20 dB
        r = 0.0f;
    };
    rig.st->setThreshold(21); // −40 dB
    rig.st->setPreRollMs(10); // 441 frames
    rig.st->rec(true, 0, 0);
    rig.run(10);
    CHECK(rig.st->state() == RecState::Standby);
    rig.run(10);
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 1000 - 441);
}

TEST_CASE("taps.sampling: REC THRESHOLD PLAY starts at the sequencer start, latency compensated", "[engine][taps]")
{
    Rig rig;
    rig.st->setThreshold(kThresholdPlay);
    rig.st->setInputLatency(100);
    rig.st->rec(true, 0, 0);
    rig.run(5);
    CHECK(rig.st->state() == RecState::Standby);
    rig.playing = true;
    rig.step();
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 5 * kBlockFrames + kBlockFrames + 100);
    CHECK(rig.st->latency() == kBlockFrames + 100);
}

TEST_CASE("taps.sampling: SOURCE RESAMPLE captures the tap exactly; LINE IN L is mono", "[engine][taps]")
{
    Rig rig;
    for (int i = 0; i < kBlockFrames; ++i)
        rig.tapL[static_cast<std::size_t>(i)] = 0.001f * static_cast<float>(i);
    rig.tap = rig.tapL.data();
    rig.input = [](std::int64_t, float& l, float& r) {
        l = 0.25f;
        r = -0.5f;
    };
    rig.st->setSource(kSourceResample);
    CHECK(rig.st->latency() == 0);
    rig.step();
    std::array<float, kBlockFrames> l {}, r {};
    REQUIRE(rig.hub->ring.read(0, kBlockFrames, l.data(), r.data()));
    CHECK(l == rig.tapL);
    CHECK(r == rig.tapL);
    // The monitored input stays the unit's LINE IN while resampling.
    CHECK(rig.b->inputL == rig.inL.data());

    rig.st->setSource(model::input::kCodeLineL);
    rig.st->rec(true, 0, 2);
    rig.step();
    REQUIRE(rig.hub->ring.read(kBlockFrames, kBlockFrames, l.data(), r.data()));
    CHECK(l[10] == 0.25f);
    CHECK(r[10] == 0.25f); // mono: L on both sides
    CHECK(rig.hub->status.takeChannels.load() == 1);
    CHECK(rig.hub->status.ringChannels.load() == 1);
    // SOURCE is locked while the take records.
    rig.st->setSource(kSourceLineIn);
    CHECK(rig.st->source() == model::input::kCodeLineL);
}

TEST_CASE("taps.sampling: a missing input records silence; the meters read the post-limiter input", "[engine][taps]")
{
    Rig rig;
    rig.input = [](std::int64_t f, float& l, float& r) { l = r = f % 2 ? 1.0f : -1.0f; };
    rig.st->setLimiter(true);
    rig.step();
    const float ceiling = std::pow(10.0f, -0.3f / 20.0f);
    CHECK(rig.hub->status.peakL.load() <= ceiling);
    CHECK(rig.hub->status.peakL.load() > 0.9f);
    CHECK(rig.hub->status.clips.load() == 1);
    CHECK(rig.hub->status.blocks.load() == 1);

    rig.st->setSource(model::input::kCodeUsbFirst); // USB 1/2: absent
    rig.step();
    CHECK(rig.b->inputL == nullptr);
    std::array<float, kBlockFrames> l {};
    l.fill(1.0f);
    REQUIRE(rig.hub->ring.read(kBlockFrames, kBlockFrames, l.data(), nullptr));
    CHECK(l[0] == 0.0f);
}

TEST_CASE("taps.sampling: REC QUANTIZE starts on the next beat boundary, latency compensated; stopped waits for PLAY",
          "[engine][taps]")
{
    Rig rig;
    rig.st->setQuantize(1); // 1 beat
    rig.st->rec(true, 0, 0);
    rig.run(4);
    CHECK(rig.st->state() == RecState::Standby); // stopped: waits
    CHECK(rig.hub->status.startInBeats.load() == -1.0f);
    rig.playing = true;
    rig.step(); // the pass start is a beat boundary
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 4 * kBlockFrames + kBlockFrames);

    // Mid-beat: the next boundary.
    rig.st->rec(false, 0, 0);
    rig.run(2);
    rig.st->rec(true, 0, 0);
    const std::int64_t played = rig.playFrames;
    const std::int64_t nextBeat = (played / kBeat + 1) * kBeat;
    rig.step();
    CHECK(rig.st->state() == RecState::Standby);
    CHECK(static_cast<double>(rig.hub->status.startInBeats.load()) ==
          Catch::Approx(static_cast<double>(nextBeat - played) / kBeat).margin(1e-4));
    while (rig.st->state() == RecState::Standby)
        rig.step();
    const std::int64_t headAtStart = rig.head() - kBlockFrames - (rig.playFrames - kBlockFrames);
    CHECK(rig.st->takeStart() == headAtStart + nextBeat + kBlockFrames);
}

TEST_CASE("taps.sampling: drop throws the take away; another track's drop is ignored; a new hub cancels",
          "[engine][taps]")
{
    Rig rig;
    rig.st->setThreshold(21);
    rig.st->rec(true, 2, 3);
    rig.st->drop(2, 4);
    CHECK(rig.st->state() == RecState::Standby);
    rig.st->drop(2, 3);
    CHECK(rig.st->state() == RecState::Cancelled);

    rig.st->setThreshold(kThresholdOff);
    rig.st->rec(true, 2, 3);
    rig.step();
    CHECK(rig.st->state() == RecState::Recording);
    auto* other = new CaptureHub();
    REQUIRE(other->ring.allocate(kFs));
    rig.st->install(other);
    CHECK(rig.st->state() == RecState::Cancelled);
    rig.st->install(rig.hub);
    other->release();
}

TEST_CASE("taps.live: a 1-beat take starts at the pattern boundary, loops after rec with its locks", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.run(3);
    CHECK(live.state() == LiveState::Armed); // stopped: no boundary
    rig.playing = true;
    rig.step(); // the pass start
    REQUIRE(live.state() == LiveState::Recording);
    CHECK(live.take().start == 3 * kBlockFrames + kBlockFrames); // head + frame 0 + LINE IN latency
    CHECK(live.take().length == kBeat);
    CHECK(live.margin() == kBeat);
    CHECK(rig.hub->status.liveState.load() == static_cast<int>(LiveState::Recording));
    while (live.state() == LiveState::Recording)
        rig.step();
    CHECK(live.state() == LiveState::Done);
    CHECK(rig.head() >= live.take().start + live.take().length);

    live.takeReady(6, live.seq() + 1); // another take: ignored
    CHECK(live.state() == LiveState::Done);
    live.takeReady(6, live.seq());
    CHECK(live.state() == LiveState::LoopPending);
    // The next boundary: the pass end (PATTERN QUANTIZE).
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process(); // clear the previous block's events
        rig.step();
    }
    CHECK(live.state() == LiveState::Looping);
    const auto pending = rig.notes->router.pendingEvents();
    REQUIRE(pending.size() == 1);
    const auto& e = pending[0];
    CHECK(e.track == 6);
    CHECK(e.kind == engine::notes::NoteKind::On);
    REQUIRE(e.locks != nullptr);
    namespace ls = engine::voice::lockslot;
    float v = 0.0f;
    REQUIRE(e.locks->get(ls::Start, v));
    CHECK(v == static_cast<float>(kBeat));
    REQUIRE(e.locks->get(ls::Length, v));
    CHECK(v == static_cast<float>(kBeat));
    REQUIRE(e.locks->get(ls::Loop, v));
    CHECK(v == 1.0f);
    CHECK((rig.playFrames - kBlockFrames + e.frame) % kPassFrames <= 1); // on the pass end (frame rounding)

    live.takeReady(6, live.seq()); // a normalized replacement arrived while the original loop was sounding
    CHECK(live.state() == LiveState::LoopPending);
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process();
        rig.step();
    }
    CHECK(live.state() == LiveState::Looping);
    CHECK(rig.notes->router.pendingEvents().size() == 1);

    // NUDGE restarts the loop with the moved window; unload stops the loop triggers.
    live.setNudge(-100);
    CHECK(live.state() == LiveState::LoopPending);
    CHECK(live.take().nudge == -100);
    live.unload(6);
    CHECK(live.state() == LiveState::Done);
}

TEST_CASE("taps.live: RETRO takes the window that ends at the boundary; MANUAL runs until disarm", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(1); // 1/2 beat
    live.setRetro(true);
    rig.playing = true;
    rig.run(kPassFrames / kBlockFrames + 4); // well past the first pass start
    live.arm(0, 1);
    while (live.state() == LiveState::Armed)
        rig.step();
    // The boundary: the second pass start, inside the last block.
    const std::int64_t blockStart = rig.playFrames - kBlockFrames;
    const auto frame = static_cast<std::int64_t>(2 * kPassFrames - blockStart);
    REQUIRE(frame >= 0);
    REQUIRE(frame < kBlockFrames);
    const std::int64_t boundaryHead = rig.head() - kBlockFrames;
    CHECK(live.take().length == kBeat / 2);
    CHECK(std::llabs(live.take().start - (boundaryHead + frame + kBlockFrames - kBeat / 2)) <= 1);
    rig.run(2);
    CHECK(live.state() == LiveState::Done);

    // MANUAL (not RETRO): the take ends at disarm.
    live.setRetro(false);
    live.setLengthIndex(kLiveManual);
    rig.sw.setUnit(engine::seq::SwitchUnit::Off); // OFF: starts now
    live.arm(0, 2);
    rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    rig.run(100);
    live.disarm();
    rig.step();
    CHECK(live.state() == LiveState::Done);
    CHECK(live.take().length == 101 * kBlockFrames); // the start lags one block (the LINE IN latency)
    base::capture::FinishedTake f; // the record the app builds from: the length disarm gave it, not −1
    REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
    CHECK(f.length == 101 * kBlockFrames);
    CHECK(f.track == 2);
    CHECK(static_cast<double>(rig.hub->status.liveBars.load()) ==
          Catch::Approx(101.0 * kBlockFrames / kBeat / 4.0).margin(1e-4));
}

TEST_CASE("taps.live: a finished take's record outlives the next arm and the next take", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    const auto& st = rig.hub->status;
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(st, live.seq(), f));
    CHECK(f.start == live.take().start);
    CHECK(f.length == kBeat);
    CHECK(f.margin == live.margin());
    CHECK(f.track == 6);
    CHECK(f.scene == 0);
    CHECK(f.channels == 2); // LINE IN L/R
    const auto first = f;
    // REC again at once, in the take's trailing beat: the live state moves on to the next take, the record stays.
    live.arm(1, 2);
    rig.step();
    CHECK(live.state() == LiveState::Armed);
    CHECK(st.liveTrack.load() == 2);
    REQUIRE(finishedTake(st, first.seq, f));
    CHECK(f.start == first.start);
    CHECK(f.length == first.length);
    CHECK(f.track == 6);
    while (live.state() != LiveState::Done)
        rig.step();
    // Both records are there: the next take's, and still the first's (built or not by now, the app's to say).
    REQUIRE(finishedTake(st, first.seq + 1, f));
    CHECK(f.start == live.take().start);
    CHECK(f.track == 2);
    CHECK(f.scene == 1);
    REQUIRE(finishedTake(st, first.seq, f));
    CHECK(f.start == first.start);
    CHECK(f.track == 6);
}

TEST_CASE("taps.live: the next boundary follows PATTERN QUANTIZE, a queued switch, the pre-count and a stopped "
          "transport", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    engine::BlockContext ctx;
    ctx.sampleRate = kFs;
    ctx.bpm = kBpm;
    ctx.playing = true;
    ctx.ppqStart = 21.3; // bar 6 of an 8-bar pattern, between steps
    ctx.ppqEnd = ctx.ppqStart + kBlockFrames * kPpf;
    engine::BlockBuffers::Timing t;
    t.patternStartPpq = 0.0;
    const auto next = [&](SwitchUnit u) { return nextBoundaryPpq(ctx, t, u, 128); };
    CHECK(next(SwitchUnit::Off) == Catch::Approx(21.3));
    CHECK(next(SwitchUnit::Step) == Catch::Approx(21.5));
    CHECK(next(SwitchUnit::Beat) == Catch::Approx(22.0));
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(24.0));
    CHECK(next(SwitchUnit::Pattern) == Catch::Approx(32.0)); // the pass end, 8 bars from its start
    t.patternStartPpq = 20.0; // a 1-bar pattern: the pass that holds p0 started at PPQ 20
    CHECK(nextBoundaryPpq(ctx, t, SwitchUnit::Pattern, 16) == Catch::Approx(24.0));
    t.patternStartPpq = 0.0;
    // A queued switch that lands first is the boundary; one landing in this block is its own.
    t.nextSwitchPpq = 22.5;
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(22.5));
    CHECK(next(SwitchUnit::Step) == Catch::Approx(21.5));
    t.nextSwitchPpq = std::numeric_limits<double>::infinity();
    t.boundary = {true, 10, 21.31};
    CHECK(next(SwitchUnit::Pattern) == Catch::Approx(21.31));
    t.boundary = {};
    // The count-in, as the transport runs it: not playing, PPQ −4 … 0, and the switcher still holding the pass start
    // of the last run (it resets it to 0 once playback starts): PPQ 0, where playback starts, whatever the unit.
    ctx.playing = false;
    t.preCount = true;
    t.patternStartPpq = 32.0;
    ctx.ppqStart = -3.0;
    ctx.ppqEnd = ctx.ppqStart + kBlockFrames * kPpf;
    for (const auto u : {SwitchUnit::Off, SwitchUnit::Step, SwitchUnit::Bar, SwitchUnit::Pattern})
        CHECK(next(u) == Catch::Approx(0.0));
    t.preCount = false;
    t.patternStartPpq = 0.0;
    ctx.playing = true;
    // Stopped at the top: PLAY's first frame, whatever pass start the switcher still holds.
    ctx.playing = false;
    ctx.ppqStart = ctx.ppqEnd = 0.0;
    t.patternStartPpq = 32.0;
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(0.0));
    CHECK(next(SwitchUnit::Pattern) == Catch::Approx(0.0));
    // Paused mid-pass: where CONTINUE (PLAY after a pause) finds it.
    ctx.ppqStart = ctx.ppqEnd = 21.3;
    t.patternStartPpq = 0.0;
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(24.0));
    // Located while stopped: the pass the switcher re-anchors on CONTINUE, not the stale one it still holds.
    ctx.ppqStart = ctx.ppqEnd = 40.3; // forward, into the second pass (32 … 64)
    CHECK(next(SwitchUnit::Step) == Catch::Approx(40.5));
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(44.0));
    CHECK(next(SwitchUnit::Pattern) == Catch::Approx(64.0));
    t.patternStartPpq = 64.0; // backward, into the first pass (0 … 32)
    ctx.ppqStart = ctx.ppqEnd = 21.3;
    CHECK(next(SwitchUnit::Bar) == Catch::Approx(24.0));
    CHECK(next(SwitchUnit::Pattern) == Catch::Approx(32.0));
}

TEST_CASE("taps.live: the published next window is where the take records, under every PATTERN QUANTIZE, in an "
          "8-bar pattern", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    const auto unit = GENERATE(SwitchUnit::Off, SwitchUnit::Step, SwitchUnit::Beat, SwitchUnit::Bar,
                               SwitchUnit::Pattern);
    const bool retro = GENERATE(false, true);
    CAPTURE(static_cast<int>(unit), retro);
    Rig rig(20.0);
    rig.sw.setPatternLength(0, 0, 128); // 8 bars
    rig.sw.setUnit(unit);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(4); // 1 bar
    live.setRetro(retro);
    rig.playing = true;
    rig.run((5 * 4 * kBeat + kBeat / 3 + 100) / kBlockFrames); // bar 6, between steps
    const auto& st = rig.hub->status;
    REQUIRE(rig.head() == rig.playFrames); // the ring and the transport both started with the first block
    // Where the boundary is, in transport frames, from the arm's position (the next block's start for OFF).
    const double q = static_cast<double>(rig.playFrames) / kBeat;
    double b = q;
    switch (unit)
    {
        case SwitchUnit::Off: break;
        case SwitchUnit::Step: b = std::ceil(q * 4.0) / 4.0; break;
        case SwitchUnit::Beat: b = std::ceil(q); break;
        case SwitchUnit::Bar: b = std::ceil(q / 4.0) * 4.0; break;
        case SwitchUnit::Pattern: b = 32.0; break;
    }
    const auto boundary = static_cast<std::int64_t>(std::llround(b * kBeat)) + kBlockFrames; // + LINE IN's latency
    live.arm(0, 1);
    std::int64_t predicted = -1, predictedLength = 0;
    while (live.state() == LiveState::Armed)
    {
        predicted = st.liveNextAt.load();
        predictedLength = st.liveNextLength.load();
        rig.step();
    }
    REQUIRE(live.state() != LiveState::Armed);
    const auto at = retro ? live.take().start + live.take().length : live.take().start;
    CHECK(std::llabs(at - boundary) <= 1);
    CHECK(predictedLength == live.take().length);
    CHECK(live.take().length == 4 * kBeat);
    // The view's window, published a block before: the same boundary (OFF: its own block, one earlier).
    CHECK(std::llabs(at - predicted - (unit == SwitchUnit::Off ? kBlockFrames : 0)) <= 1);
}

TEST_CASE("taps.live: 8 BARS is 32 beats; a take that would pass 64 s is halved (8 bars below 30 BPM: 4)",
          "[engine][taps]")
{
    CaptureHub hub;
    LiveSampler live;
    live.prepare(kFs);
    live.setMode(true);
    live.setLengthIndex(7);
    engine::BlockContext ctx;
    ctx.sampleRate = kFs;
    ctx.playing = true;
    const auto lengthAt = [&](double bpm, bool retro) {
        ctx.bpm = bpm;
        ctx.ppqEnd = kBlockFrames * bpm / 60.0 / kFs;
        live.setRetro(retro);
        live.publishNext(ctx, 0.0, 0, 0, &hub.status);
        return hub.status.liveNextLength.load();
    };
    CHECK(lengthAt(kBpm, false) == 32 * kBeat);
    CHECK(lengthAt(kBpm, true) == 32 * kBeat);
    CHECK(lengthAt(30.0, false) == static_cast<std::int64_t>(64 * kFs)); // exactly 64 s: kept
    CHECK(lengthAt(29.9, false) == beatsToFrames(16.0, 29.9, kFs));
    CHECK(lengthAt(20.0, true) == beatsToFrames(16.0, 20.0, kFs));
    live.setLengthIndex(6); // 4 bars fit at any tempo
    CHECK(lengthAt(20.0, false) == beatsToFrames(16.0, 20.0, kFs));
    live.setLengthIndex(kLiveManual); // RETRO has no MANUAL: 8 bars; MANUAL itself has no window to show
    CHECK(lengthAt(kBpm, true) == 32 * kBeat);
    CHECK(lengthAt(kBpm, false) == 0);
    // The take records what the window showed.
    live.setLengthIndex(7);
    live.setRetro(false);
    for (const double bpm : {kBpm, 25.0})
    {
        live.reset();
        live.arm(0, 2);
        ctx.bpm = bpm;
        ctx.ppqEnd = kBlockFrames * bpm / 60.0 / kFs;
        live.schedule(ctx, 0, 1000, 0, nullptr, &hub.status);
        REQUIRE(live.state() == LiveState::Recording);
        CHECK(live.take().length == lengthAt(bpm, false));
        CHECK(hub.status.liveBars.load() == (bpm < 30.0 ? 4.0f : 8.0f));
        CHECK(hub.status.liveNextBars.load() == hub.status.liveBars.load()); // the window's caption, the same
    }
}

TEST_CASE("live overdub records exactly one loop from its own boundary and compensates input latency", "[overdub]")
{
    using base::capture::OverdubState;
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2);
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    do { rig.step(); } while (live.state() == LiveState::Recording);
    REQUIRE(live.state() == LiveState::Done);
    live.takeReady(6, live.seq());
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process();
        rig.step();
    }
    REQUIRE(live.state() == LiveState::Looping);
    const auto loop = live.lastLoopFrame();
    rig.st->setSource(model::input::kCodeLineL);
    rig.st->overdub(true, 0, 6);
    do { rig.step(); }
    while (rig.hub->status.overdubState.load() != static_cast<int>(OverdubState::Done) &&
           rig.head() < loop + 3 * kBeat);
    REQUIRE(rig.hub->status.overdubState.load() == static_cast<int>(OverdubState::Done));
    CHECK(rig.hub->status.overdubStart.load() == loop + kBeat + kBlockFrames);
    CHECK(rig.head() >= loop + 2 * kBeat + kBlockFrames);
    CHECK(live.state() == LiveState::Looping);
    rig.st->setSource(model::input::kCodeLine);
    rig.step();
    CHECK(rig.hub->status.ringChannels.load() == 2);
    CHECK(rig.hub->status.overdubChannels.load() == 1);

    live.takeReady(6, live.seq(), true);
    while (live.state() == LiveState::LoopPending && rig.head() < loop + 4 * kBeat)
    {
        rig.notes->router.process();
        rig.step();
    }
    REQUIRE(live.state() == LiveState::Looping);
    CHECK((live.lastLoopFrame() - loop) % kBeat == 0);

    rig.st->overdub(true, 0, 6);
    rig.step();
    rig.playing = false;
    rig.step();
    CHECK(rig.hub->status.overdubState.load() == static_cast<int>(OverdubState::Idle));
}

TEST_CASE("taps.sampling: the per-block calls do not allocate", "[engine][taps][rt]")
{
    Rig rig;
    rig.st->live().setMode(true);
    rig.st->live().arm(0, 0);
    rig.st->setThreshold(21);
    rig.st->rec(true, 0, 0);
    rig.input = [](std::int64_t f, float& l, float& r) { l = r = f > 3000 ? 0.5f : 0.0f; };
    rig.playing = true;
    rig.step(); // std::function's first call may set up nothing, but keep it outside the scope anyway
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 200; ++i)
        {
            rig.st->input(*rig.b);
            rig.st->schedule(rig.ctx, rig.timing, rig.sw, &rig.notes->router);
            rig.st->capture(rig.ctx, *rig.b, nullptr, nullptr, 0);
        }
    }
    CHECK(rig.hub->status.blocks.load() == 201);
    // The live take to its end, its finished record written, under the same guard.
    rig.st->live().setLengthIndex(0); // 1/4 beat
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 2 * kPassFrames / kBlockFrames && rig.st->live().state() != LiveState::Done; ++i)
            rig.step();
    }
    REQUIRE(rig.st->live().state() == LiveState::Done);
    CHECK(rig.hub->status.finishedCount.load() == 1);
}
