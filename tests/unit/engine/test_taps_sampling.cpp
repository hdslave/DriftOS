// The sampling taps in the engine block (engine/taps/SamplingStage + LiveSampler; ported from v1
// test_sampling_engine at the stage level): REC LENGTH exactness, OFF and its 32 s limit, REC THRESHOLD with PRE-ROLL,
// PLAY with latency compensation, SOURCE RESAMPLE / mono inputs, the meters, REC QUANTIZE, drop, a replaced hub, and
// live sampling (stock and RETRO windows, MANUAL, LOOP AFTER REC's On with its locks, 8 BARS and its 64 s limit, the
// next window it publishes for the ring view under every PATTERN QUANTIZE and in the block that ends a count-in, the
// frame a boundary takes (the sequencer's), a RETRO take's SOURCE, a SOURCE sent while a take records, the arm's
// echo).
#include "NoteRig.h"
#include "SeqRig.h"
#include "engine/transport/Transport.h"

#include "base/rt/RealtimeContract.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/taps/SamplingStage.h"
#include "engine/voice/PlaybackParams.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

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
    double bpm = kBpm;
    double barBpm = 0.0; // the bars' tempo (BlockContext::barBpm; 0 = bpm)
    // setBpm(): the transport's position at its last tempo change (0 and 0: none, ppq = playFrames at `bpm`).
    double ppqBase = 0.0;
    std::int64_t framesBase = 0;
    bool playing = false, wasPlaying = false;
    bool restart = false; // the next block is a restart while playing (Stop then Start in it)
    // This block's switch fields (a boundary here, a queued switch beyond), set before the stage reads them.
    std::function<void(engine::BlockBuffers::Timing&)> switchHook;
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
        const double ppf = bpm / 60.0 / kFs;
        ctx.bpm = bpm;
        ctx.barBpm = barBpm;
        ctx.playing = playing;
        ctx.startedThisBlock = playing && (! wasPlaying || restart);
        restart = false;
        ctx.stoppedThisBlock = ! playing && wasPlaying;
        ctx.ppqStart = ppqBase + static_cast<double>(playFrames - framesBase) * ppf;
        ctx.ppqEnd = playing ? ctx.ppqStart + kBlockFrames * ppf : ctx.ppqStart;
        const double passQ = sw.currentLength() * 0.25;
        timing.patternStartPpq = static_cast<double>(static_cast<std::int64_t>(ctx.ppqStart / passQ)) * passQ;
        timing.boundary = {};
        timing.nextSwitchPpq = std::numeric_limits<double>::infinity();
        timing.nextSwitchBarBpm = 0.0;
        if (switchHook)
            switchHook(timing);
        b->timing = timing; // capture() reads the block's, as the engine passes it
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
    // A tempo change while playing: the position runs on from where it is, at `to` (setting `bpm` alone rescales it).
    void setBpm(double to)
    {
        ppqBase = ppqAt(playFrames);
        framesBase = playFrames;
        bpm = to;
    }
    // The transport's position at transport frame `frame` (at or after the last setBpm()).
    double ppqAt(std::int64_t frame) const
    {
        return ppqBase + static_cast<double>(frame - framesBase) * (bpm / 60.0 / kFs);
    }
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

TEST_CASE("taps.sampling: REC LENGTH n bars lasts them at the bars' tempo, a followed clock's without the steer "
          "that holds its phase, not at the block's steered tempo", "[engine][taps]")
{
    Rig rig;
    rig.bpm = 122.4; // the block's tempo: 120 steered 2 % ahead
    rig.barBpm = kBpm;
    rig.run(3);
    rig.st->setLengthBars(2);
    rig.st->rec(true, 1, 5);
    rig.step();
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeEnd() == rig.st->takeStart() + 8 * kBeat); // not 8 beats at 122.4 (172,941 frames)
    CHECK(rig.hub->status.takeBpm.load() == 120.0f);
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

TEST_CASE("taps.sampling: the input meter shows what is recorded, and loses no block", "[engine][taps]")
{
    Rig rig;
    int block = 0;
    rig.input = [&block](std::int64_t, float& l, float& r) // loud in one block of eleven
    {
        l = block == 3 ? 0.5f : 0.01f;
        r = block == 7 ? -0.25f : 0.01f;
    };
    const auto& status = rig.hub->status;
    for (block = 0; block < 11; ++block)
        rig.step();
    const auto shown = status.takePeaks();
    CHECK(shown[0] == 0.5f);
    CHECK(shown[1] == 0.25f);
    CHECK(status.takePeaks() == std::array<float, 2> {}); // taken once
    rig.step();
    CHECK(status.takePeaks() == std::array {0.01f, 0.01f});
    // RESAMPLE records the master's tap: the meter reads it, not LINE IN, and OVER is what a 16-bit take cuts off.
    rig.st->setSource(kSourceResample);
    rig.tap = rig.tapL.data();
    rig.tapL.fill(0.7f);
    rig.step();
    CHECK(status.takePeaks() == std::array {0.7f, 0.7f});
    const auto clips = status.clips.load();
    rig.tapL[20] = 1.5f;
    rig.step();
    CHECK(status.takePeaks()[0] == 1.5f);
    CHECK(status.clips.load() == clips + 1);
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

TEST_CASE("taps.live: a STOP that cut the loop (stopPlayback) starts it again on the next PLAY's boundary",
          "[engine][taps][stop-tails]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process();
        rig.step();
    }
    REQUIRE(live.state() == LiveState::Looping);
    rig.notes->router.process();

    rig.playing = false; // the engine calls this on a STOP that cuts loops (and on the second STOP)
    live.stopPlayback();
    CHECK(live.state() == LiveState::LoopPending);
    for (int k = 0; k < 8; ++k) // stopped: no boundary, no trigger
    {
        rig.step();
        CHECK(rig.notes->router.pendingEvents().empty());
    }
    CHECK(live.state() == LiveState::LoopPending);

    rig.playing = true;
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process();
        rig.step();
    }
    CHECK(live.state() == LiveState::Looping);
    const auto pending = rig.notes->router.pendingEvents();
    REQUIRE(pending.size() == 1);
    CHECK(pending[0].track == 6);
    CHECK(pending[0].kind == engine::notes::NoteKind::On);
}

TEST_CASE("taps.live: a loop that played on through a STOP or a pause starts again on PLAY's first boundary with its "
          "locks, as after a STOP that cut it, and so on a restart; STOP cancels an overdub still capturing, not a "
          "finished one", "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    while (live.state() != LiveState::Looping)
    {
        rig.notes->router.process();
        rig.step();
    }
    rig.notes->router.process();
    const auto loopsOnce = [&](int frame) {
        const auto pending = rig.notes->router.pendingEvents();
        REQUIRE(pending.size() == 1);
        CHECK(pending[0].track == 6);
        CHECK(pending[0].kind == engine::notes::NoteKind::On);
        CHECK(pending[0].frame == frame);
        REQUIRE(pending[0].locks != nullptr);
        float v = 0.0f;
        REQUIRE(pending[0].locks->get(ls::Start, v));
        CHECK(v == static_cast<float>(kBeat));
        REQUIRE(pending[0].locks->get(ls::Loop, v));
        CHECK(v == 1.0f);
    };

    rig.playing = false; // a STOP that cuts no loops (FIRST PRESS CUTS LOOPS off), or a pause: the loop plays on
    rig.step();
    CHECK(live.state() == LiveState::Looping);
    rig.run(20); // stopped: no new loop note
    CHECK(rig.notes->router.pendingEvents().empty());
    CHECK(live.state() == LiveState::Looping);
    rig.playFrames = 0; // PLAY from the top: the loop starts again on playback's first frame, in time with the bars
    rig.playing = true;
    rig.step();
    CHECK(live.state() == LiveState::Looping);
    loopsOnce(0);

    rig.notes->router.process();
    rig.run(5);
    rig.notes->router.process();
    rig.playing = false; // a STOP that cuts loops: the engine sends the loop to wait
    live.stopPlayback();
    rig.step();
    CHECK(live.state() == LiveState::LoopPending);
    CHECK(rig.hub->status.liveState.load() == static_cast<int>(LiveState::LoopPending));
    rig.run(20); // stopped: no loop note
    CHECK(rig.notes->router.pendingEvents().empty());
    CHECK(live.state() == LiveState::LoopPending);
    rig.playFrames = 0;
    rig.playing = true;
    rig.step();
    CHECK(live.state() == LiveState::Looping);
    loopsOnce(0);

    rig.notes->router.process();
    rig.run(5);
    rig.notes->router.process();
    rig.playFrames = 0; // a restart (a MIDI Start while playing): Stop then Start in one block
    rig.restart = true;
    rig.step();
    CHECK(live.state() == LiveState::Looping);
    loopsOnce(0);

    rig.notes->router.process();
    rig.run(2);
    using base::capture::OverdubState;
    const auto overdubState = [&] { return static_cast<OverdubState>(rig.hub->status.overdubState.load()); };
    live.setOverdub(true, 0, 6); // one loop from its next wrap, then Done: STOP leaves that for the app to build
    for (int b = 0; b < 1000 && overdubState() != OverdubState::Done; ++b)
        rig.step();
    REQUIRE(overdubState() == OverdubState::Done);
    rig.playing = false; // a STOP that cuts loops
    live.stopPlayback();
    rig.step();
    CHECK(overdubState() == OverdubState::Done);
    CHECK(live.state() == LiveState::LoopPending);
    rig.playFrames = 0;
    rig.playing = true;
    rig.step();
    REQUIRE(live.state() == LiveState::Looping);

    live.setOverdub(true, 0, 6); // armed (capturing): STOP cancels it
    rig.step(); // published
    REQUIRE(live.capturingOverdub());
    REQUIRE(rig.hub->status.overdubState.load() != static_cast<int>(base::capture::OverdubState::Idle));
    rig.playing = false; // a STOP that cuts no loops: the loop plays on, the overdub ends
    rig.step();
    CHECK(rig.hub->status.overdubState.load() == static_cast<int>(base::capture::OverdubState::Idle));
    CHECK(live.state() == LiveState::Looping);
}

namespace
{
// Steps the rig until the router holds the live loop's next note (at most `blocks` blocks): that note, and its
// transport frame in `at`. False when none came.
bool nextLoopNote(Rig& rig, std::int64_t blocks, engine::notes::NoteEvent& out, std::int64_t& at)
{
    for (std::int64_t n = 0; n < blocks; ++n)
    {
        rig.notes->router.process();
        rig.step();
        const auto pending = rig.notes->router.pendingEvents();
        if (! pending.empty())
        {
            REQUIRE(pending.size() == 1);
            REQUIRE(pending[0].locks != nullptr);
            out = pending[0];
            at = rig.playFrames - kBlockFrames + out.frame;
            return true;
        }
    }
    return false;
}
// `at` is whole `unit`s from `from` (± a frame of rounding).
bool wholeFrom(std::int64_t at, std::int64_t from, std::int64_t unit)
{
    const auto r = ((at - from) % unit + unit) % unit;
    return r <= 1 || r >= unit - 1;
}
} // namespace

TEST_CASE("taps.live: a loop plays as recorded at the take's tempo; at another bars' tempo its note comes again at the "
          "loop's next pass without the STRETCH lock, none for a later change, and one with it back at the take's "
          "tempo; OVERDUB waits while it is stretched; the take's record carries its tempo",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
    CHECK(f.bpm == 120.0f); // the take's tempo: its sidecar's BPM
    live.takeReady(6, live.seq());
    engine::notes::NoteEvent e;
    std::int64_t first = 0, at = 0;
    REQUIRE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, first));
    CHECK(wholeFrom(first, 0, kPassFrames)); // LoopPending: on a pass start
    float v = -1.0f;
    REQUIRE(e.locks->get(ls::TimeStretch, v)); // at the take's tempo: STRETCH off, the take as recorded
    CHECK(v == 0.0f);
    rig.notes->router.process();
    rig.step(); // published
    CHECK(rig.hub->status.liveStretched.load() == 0);

    // Half a beat on, the bars' tempo moves (TAP TEMPO, the TEMPO knob): no note until the loop's next pass.
    rig.run(kBeat / 2 / kBlockFrames);
    rig.barBpm = 90.0;
    REQUIRE(nextLoopNote(rig, 2 * kBeat / kBlockFrames, e, at));
    CHECK(live.state() == LiveState::Looping); // it played on: never LoopPending
    CHECK(wholeFrom(at, first, kBeat));        // the loop's next pass, a beat on: not the pass end
    CHECK(at - first < 2 * kBeat);
    CHECK_FALSE(e.locks->get(ls::TimeStretch, v)); // the track's TIME STRETCH plays it
    rig.notes->router.process();
    rig.step();
    CHECK(rig.hub->status.liveStretched.load() == 1);
    live.setOverdub(true, 0, 6);
    CHECK_FALSE(live.capturingOverdub()); // the take buffer's frames are not what plays

    // Another tempo again: the voice's TIME STRETCH follows it, with no new note.
    rig.barBpm = 100.0;
    CHECK_FALSE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, at));

    // Back at the take's tempo (BlockContext::barBpm 0 = the block's 120): as recorded again, at the next pass.
    rig.barBpm = 0.0;
    const auto back = rig.playFrames;
    REQUIRE(nextLoopNote(rig, 2 * kBeat / kBlockFrames, e, at));
    CHECK(wholeFrom(at, first, kBeat));
    CHECK(at - back <= kBeat);
    REQUIRE(e.locks->get(ls::TimeStretch, v));
    CHECK(v == 0.0f);
    rig.notes->router.process();
    rig.step();
    CHECK(rig.hub->status.liveStretched.load() == 0);
    live.setOverdub(true, 0, 6);
    CHECK(live.capturingOverdub());

    // A followed clock's estimate a hundredth of a BPM off the take's is another tempo: stretched from the next pass.
    live.setOverdub(false, 0, 6);
    rig.barBpm = 120.01;
    REQUIRE(nextLoopNote(rig, 2 * kBeat / kBlockFrames, e, at));
    CHECK(wholeFrom(at, first, kBeat));
    CHECK_FALSE(e.locks->get(ls::TimeStretch, v));
}

TEST_CASE("taps.live: a loop of two bars in one-bar patterns starts again for a tempo change at its own next pass in "
          "the bars, not the next pattern's, ending an OVERDUB it was capturing; a replacement while it is stretched "
          "waits for its next pass in the bars too, not take-length frames on",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(5); // 8 beats: two passes of the 16-step pattern
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    engine::notes::NoteEvent e;
    std::int64_t first = 0, at = 0;
    REQUIRE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, first));
    CHECK(wholeFrom(first, 0, kPassFrames));
    const double loopPpq = rig.ppqAt(first);
    const auto passesFrom = [&](std::int64_t frame, double beats) {
        const double q = (rig.ppqAt(frame) - loopPpq) / beats;
        return std::abs(q - std::round(q)) < 1e-3 ? std::lround(q) : -1L;
    };
    rig.notes->router.process();
    rig.step();
    live.setOverdub(true, 0, 6); // from the loop's wrap
    REQUIRE(live.capturingOverdub());

    // In the loop's first bar the tempo goes to 90 (the transport too): the next pattern starts in a bar, the loop's
    // next pass in the bars in two.
    rig.setBpm(90.0);
    rig.barBpm = 90.0;
    constexpr std::int64_t kBeat90 = 29400;
    REQUIRE(nextLoopNote(rig, 8 * kBeat90 / kBlockFrames + 4, e, at));
    CHECK(passesFrom(at, 8.0) == 1); // its phrase stays where it was
    float v = -1.0f;
    CHECK_FALSE(e.locks->get(ls::TimeStretch, v));
    CHECK_FALSE(live.capturingOverdub()); // timed to the loop it ended
    CHECK(rig.hub->status.overdubState.load() == static_cast<int>(base::capture::OverdubState::Idle));

    // NORMALIZE's copy at the wrap: the loop's next pass in the bars (8 beats at 90), not the next pattern and not the
    // take's 8 beats at 120.
    rig.notes->router.process();
    rig.step();
    live.takeReady(6, live.seq(), true);
    REQUIRE(live.state() == LiveState::LoopPending);
    REQUIRE(nextLoopNote(rig, 8 * kBeat90 / kBlockFrames + 4, e, at));
    CHECK(passesFrom(at, 8.0) == 2);
    CHECK_FALSE(e.locks->get(ls::TimeStretch, v)); // still another tempo: stretched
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

TEST_CASE("taps.live: a RETRO take keeps the SOURCE its window started in; every arm's id is echoed, also a refused "
          "one's", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    auto& st = rig.hub->status;
    live.setMode(true);
    live.setLengthIndex(1); // 1/2 beat
    live.setRetro(true);
    rig.step(); // LINE IN: stereo
    REQUIRE(st.ringChannels.load() == 2);
    live.arm(0, 1, 7);
    rig.step();
    REQUIRE(live.state() == LiveState::Armed);
    CHECK(st.liveArmAck.load() == 7);
    // SOURCE set while the window fills (a picker still open when REC landed): the ring keeps LINE IN until the take
    // is done, then takes it.
    rig.st->setSource(model::input::kCodeLineL);
    rig.run(4);
    CHECK(st.ringChannels.load() == 2);
    rig.playing = true;
    while (live.state() == LiveState::Armed)
        rig.step();
    REQUIRE(live.state() == LiveState::Done); // the window is all before PLAY: done in PLAY's block
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(st, live.seq(), f));
    CHECK(f.track == 1);
    CHECK(f.channels == 2); // the window, recorded in stereo
    rig.step();
    CHECK(st.ringChannels.load() == 1); // LINE IN L from the take's end
    // A plain arm leaves SOURCE free: its take begins at the boundary, in the SOURCE then.
    live.setRetro(false);
    live.arm(0, 3, 8);
    rig.st->setSource(kSourceLineIn);
    rig.step();
    REQUIRE(live.state() == LiveState::Armed);
    CHECK(st.liveArmAck.load() == 8);
    CHECK(st.ringChannels.load() == 2);
    // REC while that take records: refused (one take at a time), and the echo still goes out.
    while (live.state() == LiveState::Armed)
        rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    live.arm(0, 2, 9);
    rig.step();
    CHECK(st.liveArmAck.load() == 9);
    CHECK(live.state() == LiveState::Recording);
    CHECK(st.liveTrack.load() == 3);
    // SOURCE sent while that take records (SMP-001): held until it ends, then taken, the last one sent; not lost.
    rig.st->setSource(kSourceResample);
    rig.st->setSource(model::input::kCodeLineL);
    rig.step();
    CHECK(rig.st->source() == kSourceLineIn);
    CHECK(st.ringChannels.load() == 2);
    while (live.state() == LiveState::Recording)
        rig.step();
    rig.step();
    CHECK(rig.st->source() == model::input::kCodeLineL);
    CHECK(st.ringChannels.load() == 1);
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
    // The block that ends the count-in (PPQ −½ block … +½ block): the take starts at PPQ 0, where the view drew it,
    // also with PATTERN QUANTIZE OFF (not at the block's first frame, in the count-in).
    ctx.ppqStart = -0.5 * kBlockFrames * kPpf;
    ctx.ppqEnd = ctx.ppqStart + kBlockFrames * kPpf;
    for (const auto u : {SwitchUnit::Off, SwitchUnit::Step, SwitchUnit::Beat, SwitchUnit::Bar, SwitchUnit::Pattern})
    {
        CAPTURE(static_cast<int>(u));
        CHECK(next(u) == Catch::Approx(0.0).margin(1e-12));
        CHECK(boundaryFrame(ctx, t, u, 128) == kBlockFrames / 2);
    }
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

TEST_CASE("taps.live: a fractional boundary belongs to the frame containing it, including frame 63", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    engine::BlockContext ctx;
    ctx.playing = true;
    engine::BlockBuffers::Timing t;
    const auto at = [&](double p0) {
        ctx.ppqStart = p0;
        ctx.ppqEnd = p0 + kBlockFrames * kPpf;
    };
    for (const auto u : {SwitchUnit::Step, SwitchUnit::Beat})
    {
        at(22.0 - 31.5 * kPpf);
        CHECK(boundaryFrame(ctx, t, u, 128) == 31);
        at(22.0 - 63.25 * kPpf);
        CHECK(boundaryFrame(ctx, t, u, 128) == 63);
        at(ctx.ppqEnd);
        CHECK(boundaryFrame(ctx, t, u, 128) == -1);
        CHECK(nextBoundaryPpq(ctx, t, u, 128) > 22.0);
    }
    t.patternStartPpq = 32.0;
    at(32.0 + 0.94 * kPpf);
    CHECK(boundaryFrame(ctx, t, SwitchUnit::Pattern, 128) == -1);
    CHECK(nextBoundaryPpq(ctx, t, SwitchUnit::Pattern, 128) == Catch::Approx(64.0));
}

TEST_CASE("taps.live: starts respect the transport edge for count-in and MIDI Continue", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    const double ppq = GENERATE(0.0, 3.0, 3.25);
    const double offset = GENERATE(31.5, 37.0);
    engine::transport::Transport transport;
    transport.prepare(kFs);
    transport.startAt(ppq, offset, kBpm);
    engine::BlockContext ctx;
    transport.advance(ctx);
    engine::BlockBuffers::Timing timing;
    engine::seq::ScenePatternSwitcher sw;
    sw.advance(ctx, timing);
    REQUIRE(ctx.startedThisBlock);
    REQUIRE(ctx.startFrame == static_cast<int>(std::ceil(offset)));
    for (const auto unit : {SwitchUnit::Off, SwitchUnit::Step, SwitchUnit::Beat, SwitchUnit::Bar, SwitchUnit::Pattern})
    {
        const bool due = unit == SwitchUnit::Off || unit == SwitchUnit::Step || ppq == 0.0 ||
                         (unit == SwitchUnit::Beat && ppq == 3.0);
        CHECK(boundaryFrame(ctx, timing, unit, 16) == (due ? ctx.startFrame : -1));
    }
    CHECK(nextBoundaryPpq(ctx, timing, SwitchUnit::Off, 16) == Catch::Approx(ppq));
}

TEST_CASE("taps.live: RESAMPLE and RETRO end or start exactly at the sequencer hit and the preview", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    const bool queued = GENERATE(false, true);
    const bool retro = GENERATE(false, true);
    auto seq = std::make_unique<seqtest::Rig>();
    seq->sw.setUnit(SwitchUnit::Step);
    seq->setPattern(0, 0, seqtest::pattern(16, 1, {1}));
    seq->setPattern(0, 1, seqtest::pattern(16, 1, {0}));
    seq->clock.play();
    Rig rig;
    rig.st->setSource(kSourceResample);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setRetro(retro);
    live.setLengthIndex(0);
    std::int64_t hit = -1;
    for (int k = 0; k < 100 && hit < 0; ++k)
    {
        if (k == 1)
        {
            live.arm(0, 3);
            if (queued)
                seq->sw.request(0, 1);
        }
        const auto c = seq->clock.next();
        seq->sw.advance(c, seq->timing);
        rig.st->schedule(c, seq->timing, seq->sw, &seq->router);
        seq->seq.collect(c, seq->timing, seq->router);
        rig.tapL.fill(0.0f);
        for (const auto& e : seq->router.pendingEvents())
            if (e.kind == engine::notes::NoteKind::On && e.track == 1)
            {
                hit = rig.head() + e.frame;
                rig.tapL[e.frame] = 0.75f;
            }
        seq->router.process();
        rig.st->capture(c, *rig.b, rig.tapL.data(), nullptr, 0);
    }
    REQUIRE(hit == 5512);
    const auto boundary = live.take().start + (retro ? live.take().length : 0);
    REQUIRE(boundary == hit);
    CHECK(rig.hub->status.liveNextAt.load() == hit);
    float edge = 0;
    REQUIRE(rig.hub->ring.read(boundary - (retro ? 1 : 0), 1, &edge, nullptr));
    CHECK(edge == (retro ? 0.0f : 0.75f));
}

TEST_CASE("taps.live: the selected tap and its latency apply on the first recording block", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    const bool retro = GENERATE(false, true);
    Rig rig;
    rig.input = [](auto, float& l, float& r) { l = r = 0.25f; };
    rig.tapL.fill(0.75f);
    rig.tap = rig.tapL.data();
    auto& live = rig.st->live();
    live.setMode(true);
    live.setRetro(retro);
    live.setLengthIndex(2);
    rig.playing = true;
    rig.sw.setUnit(retro ? SwitchUnit::Beat : SwitchUnit::Off);
    if (retro)
        rig.run(400); // old LINE IN history, now between beats
    const auto change = rig.head();
    rig.st->setSource(kSourceResample);
    live.arm(0, 3);
    rig.step();
    REQUIRE(rig.hub->status.latency.load() == 0);
    if (retro)
        rig.st->setSource(model::input::kCodeLineL); // deferred while waiting for the beat
    rig.run(400);
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
    CHECK(f.sourceStart == change);
    CHECK(f.start == (retro ? kBeat : 0));
    CHECK(f.channels == 2);
    float x = 0;
    REQUIRE(rig.hub->ring.read(change, 1, &x, nullptr));
    CHECK(x == 0.75f);
    REQUIRE(rig.hub->ring.read(f.start + f.length - 1, 1, &x, nullptr));
    CHECK(x == 0.75f);
    if (retro)
    {
        CHECK(rig.hub->status.ringChannels.load() == 1);
        CHECK(rig.hub->status.validUntil(f) == rig.hub->status.sourceStart.load());
    }
}

TEST_CASE("taps.live: a delayed loop trigger cannot fire in a different scene", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setRetro(true);
    live.setLoopAfterRec(true);
    rig.sw.setUnit(engine::seq::SwitchUnit::Off);
    rig.playing = true;
    live.arm(0, 3);
    rig.step();
    REQUIRE(live.state() == LiveState::Done);
    rig.timing.scene = 1;
    rig.notes->router.setScene(1);
    rig.step();
    live.takeReady(3, live.seq());
    rig.step();
    CHECK(rig.notes->router.pendingEvents().empty());
    CHECK(live.state() == LiveState::Done);
}

TEST_CASE("taps.live: the published next window is where the take records, under every PATTERN QUANTIZE, in an "
          "8-bar pattern, to the frame the sequencer plays the boundary on", "[engine][taps]")
{
    using engine::seq::SwitchUnit;
    const auto unit = GENERATE(SwitchUnit::Off, SwitchUnit::Step, SwitchUnit::Beat, SwitchUnit::Bar,
                               SwitchUnit::Pattern);
    const bool retro = GENERATE(false, true);
    // At 120 the odd sixteenths fall between frames. At 93.3 even whole beats do.
    const double bpm = GENERATE(kBpm, 93.3);
    CAPTURE(static_cast<int>(unit), retro, bpm);
    Rig rig(20.0);
    rig.bpm = bpm;
    rig.sw.setPatternLength(0, 0, 128); // 8 bars
    rig.sw.setUnit(unit);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(4); // 1 bar
    live.setRetro(retro);
    rig.playing = true;
    const double beat = 60.0 * kFs / bpm, ppf = bpm / 60.0 / kFs;
    rig.run(static_cast<std::int64_t>((20.0 + 1.0 / 3.0) * beat + 100.0) / kBlockFrames); // bar 6, between steps
    const auto& st = rig.hub->status;
    REQUIRE(rig.head() == rig.playFrames); // the ring and the transport both started with the first block
    // Count containing frames from PLAY's first frame, independent of the block-local implementation.
    const auto frameAt = [&](double ppq) { return static_cast<std::int64_t>(std::floor(ppq / ppf + 1e-6)); };
    // The boundary: the first multiple of the unit whose frame is not before the next block (OFF: that block's start).
    const double u = unit == SwitchUnit::Step   ? 0.25
                     : unit == SwitchUnit::Beat ? 1.0
                     : unit == SwitchUnit::Bar  ? 4.0
                                                : 32.0;
    std::int64_t boundary = rig.playFrames;
    std::int64_t length = beatsToFrames(4.0, bpm, kFs);
    if (unit != SwitchUnit::Off)
    {
        double k = std::floor(static_cast<double>(rig.playFrames) * ppf / u) - 1.0;
        while (frameAt(k * u) < rig.playFrames)
            k += 1.0;
        boundary = frameAt(k * u);
        if (retro)
            length = boundary - frameAt(k * u - 4.0); // actual distance between the two sequencer edges
    }
    boundary += kBlockFrames; // + LINE IN's latency
    live.arm(0, 1);
    std::vector<std::int64_t> predicted, predictedLength;
    while (live.state() == LiveState::Armed)
    {
        predicted.push_back(st.liveNextAt.load());
        predictedLength.push_back(st.liveNextLength.load());
        rig.step();
    }
    REQUIRE(live.state() != LiveState::Armed);
    REQUIRE_FALSE(predicted.empty());
    const auto at = retro ? live.take().start + live.take().length : live.take().start;
    CHECK(at == boundary);
    CHECK(live.take().length == length);
    // The view's window every block it was armed, published a block before: the same frame (OFF: each block's own,
    // so only the last, one block earlier).
    CHECK(std::ranges::all_of(predictedLength, [&](std::int64_t n) { return n == live.take().length; }));
    CHECK(at - predicted.back() == (unit == SwitchUnit::Off ? kBlockFrames : 0));
    if (unit != SwitchUnit::Off)
        for (const auto p : predicted)
            CHECK(p == at);
}

TEST_CASE("taps.live: a take lasts its bars at the bars' tempo, a followed clock's without the steer that holds its "
          "phase, and so does the published window; the boundary still takes the frame of the block's rate",
          "[engine][taps]")
{
    const bool retro = GENERATE(false, true);
    CAPTURE(retro);
    Rig rig(20.0);
    rig.bpm = 122.4; // the block's tempo: 120 steered 2 % ahead
    rig.barBpm = kBpm;
    rig.sw.setUnit(engine::seq::SwitchUnit::Beat);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(4); // 1 bar
    live.setRetro(retro);
    rig.playing = true;
    const double ppf = rig.bpm / 60.0 / kFs;
    rig.run(static_cast<std::int64_t>(4.5 / ppf) / kBlockFrames); // between beats 4 and 5
    // The next beat's frame by the sequencer's rule at the block's rate (from PLAY's first frame), + LINE IN's latency.
    const auto frameAt = [&](double ppq) { return static_cast<std::int64_t>(std::floor(ppq / ppf + 1e-6)); };
    double k = std::floor(static_cast<double>(rig.playFrames) * ppf);
    while (frameAt(k) < rig.playFrames)
        k += 1.0;
    const std::int64_t boundary = frameAt(k) + kBlockFrames;
    live.arm(0, 1);
    const auto& st = rig.hub->status;
    std::vector<std::int64_t> predictedLength;
    while (live.state() == LiveState::Armed)
    {
        predictedLength.push_back(st.liveNextLength.load());
        rig.step();
    }
    REQUIRE(live.state() != LiveState::Armed);
    const auto bar = beatsToFrames(4.0, kBpm, kFs);
    REQUIRE(bar == 4 * kBeat); // not a bar at 122.4 (86,471 frames)
    CHECK(live.take().length == bar);
    CHECK((retro ? live.take().start + live.take().length : live.take().start) == boundary);
    REQUIRE_FALSE(predictedLength.empty());
    CHECK(std::ranges::all_of(predictedLength, [&](std::int64_t n) { return n == bar; }));
    CHECK(st.liveMargin.load() == kBeat);
    CHECK(st.liveBpm.load() == 120.0f);
}

TEST_CASE("taps.live: a forward take that starts at a switch setting a tempo (SCENE BPM) lasts its bars at that tempo, "
          "as the window published before the switch showed; a RETRO window keeps the tempo it was played at; so does "
          "SAMPLING's REC LENGTH take from that block", "[engine][taps]")
{
    const bool retro = GENERATE(false, true);
    CAPTURE(retro);
    // A switch queued for PPQ 6 (bar 2, beat 3), to a scene of 90 BPM: transport frame 132,300, block 2067's frame 12.
    constexpr double kAt = 6.0;
    constexpr std::int64_t kFrame = 6 * kBeat;
    const auto hook = [](Rig& rig) {
        return [&rig](engine::BlockBuffers::Timing& t) {
            const std::int64_t first = rig.playFrames;
            if (first + kBlockFrames <= kFrame)
            {
                t.nextSwitchPpq = kAt;
                t.nextSwitchBarBpm = 90.0;
            }
            else if (first <= kFrame)
                t.boundary = {true, static_cast<std::uint8_t>(kFrame - first), kAt, 90.0};
        };
    };
    Rig rig(20.0);
    rig.switchHook = hook(rig);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(4); // 1 bar
    live.setRetro(retro);
    rig.playing = true;
    rig.run(static_cast<std::int64_t>(4.5 * kBeat) / kBlockFrames); // bar 2: the pass end (PPQ 8) is after the switch
    live.arm(0, 1);
    std::vector<std::int64_t> predicted;
    while (live.state() == LiveState::Armed)
    {
        predicted.push_back(rig.hub->status.liveNextLength.load());
        rig.step();
    }
    REQUIRE(live.state() != LiveState::Armed);
    const std::int64_t at = kFrame + kBlockFrames; // + LINE IN's latency
    const std::int64_t length = retro ? 4 * kBeat : 117600; // 4 beats at 120 (the window's), or at 90 (60 × 4 / 90 s)
    CHECK(live.take().length == length);
    CHECK((retro ? live.take().start + live.take().length : live.take().start) == at);
    REQUIRE_FALSE(predicted.empty());
    CHECK(std::ranges::all_of(predicted, [&](std::int64_t n) { return n == length; }));
    CHECK(rig.hub->status.liveBpm.load() == (retro ? 120.0f : 90.0f));
    CHECK(rig.hub->status.liveMargin.load() == (retro ? kBeat : 29400));

    if (! retro)
    {
        Rig smp;
        smp.switchHook = hook(smp);
        smp.playing = true;
        smp.run(kFrame / kBlockFrames); // the switch's block next
        smp.st->setLengthBars(1);
        smp.st->rec(true, 1, 5); // threshold OFF: from that block's first frame
        smp.step();
        REQUIRE(smp.st->state() == RecState::Recording);
        CHECK(smp.st->takeEnd() - smp.st->takeStart() == 117600);
        CHECK(smp.hub->status.takeBpm.load() == 90.0f);
    }
}

TEST_CASE("taps.live: 8 BARS is 32 beats; a take that would pass 64 s is halved until it fits (8 bars below 30 BPM: "
          "4, below 15: 2)", "[engine][taps]")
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
    CHECK(lengthAt(15.0, false) == beatsToFrames(16.0, 15.0, kFs)); // 16 beats at 15 BPM: exactly 64 s
    CHECK(lengthAt(14.9, false) == beatsToFrames(8.0, 14.9, kFs));  // a followed MIDI clock reaches 10 BPM
    CHECK(lengthAt(10.0, true) == beatsToFrames(8.0, 10.0, kFs));
    live.setLengthIndex(6); // 4 bars fit down to 15 BPM
    CHECK(lengthAt(20.0, false) == beatsToFrames(16.0, 20.0, kFs));
    CHECK(lengthAt(14.9, false) == beatsToFrames(8.0, 14.9, kFs));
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

TEST_CASE("taps.live: RETRO keeps the previous downbeat through fractional bars and tempo edits", "[engine][taps]")
{
    const double initial = GENERATE(133.7, 90.0, 120.0);
    const double changed = initial == 90.0 ? 120.0 : initial == 120.0 ? 90.0 : initial;
    auto seq = std::make_unique<seqtest::Rig>();
    seq->setPattern(0, 0, seqtest::pattern(16, 1, {0}));
    seq->sw.setUnit(engine::seq::SwitchUnit::Bar);
    seq->clock.setTempo(initial);
    seq->clock.play();
    Rig rig;
    rig.st->setSource(kSourceResample);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(4);
    std::int64_t previous = -1;
    int hits = 0;
    bool edited = false;
    for (int i = 0; i < 10000 && hits < 5; ++i)
    {
        if (! edited && hits == 2 && seq->clock.ppqAt(seq->clock.block) >= 6.0)
        {
            seq->clock.setTempo(changed);
            edited = true;
        }
        const auto c = seq->clock.next();
        seq->sw.advance(c, seq->timing);
        rig.st->schedule(c, seq->timing, seq->sw, &seq->router);
        seq->seq.collect(c, seq->timing, seq->router);
        rig.tapL.fill(0.0f);
        std::int64_t hit = -1;
        for (const auto& e : seq->router.pendingEvents())
            if (e.kind == engine::notes::NoteKind::On && e.track == 1)
            {
                hit = rig.head() + e.frame;
                rig.tapL[e.frame] = 0.75f;
            }
        seq->router.process();
        rig.st->capture(c, *rig.b, rig.tapL.data(), nullptr, 0);
        if (hit < 0)
            continue;
        if (previous >= 0)
        {
            const auto& take = live.take();
            REQUIRE(live.state() == LiveState::Done);
            CHECK(take.start == previous);
            CHECK(take.start + take.length == hit);
            CHECK(rig.hub->status.liveNextLength.load() == hit - previous);
            float first = 0.0f, last = 0.0f;
            REQUIRE(rig.hub->ring.read(take.start, 1, &first, nullptr));
            REQUIRE(rig.hub->ring.read(take.start + take.length - 1, 1, &last, nullptr));
            CHECK(first == 0.75f);
            CHECK(last == 0.0f);
        }
        ++hits;
        previous = hit;
        live.arm(0, 3);
    }
    CHECK(edited);
    CHECK(hits == 5);
}

TEST_CASE("taps.live: sequencer starts, own-grid hits and RETRO agree after count-in and Continue", "[engine][taps]")
{
    const double bpm = GENERATE(128.0, 100.9, 93.3, 120.0, 113.0);
    const int bars = GENERATE(0, 1, 2);
    CAPTURE(bpm, bars);
    auto seq = std::make_unique<seqtest::Rig>();
    auto pat = seqtest::pattern(16, 1, {0, 12});
    pat.cells[2] = pat.cells[1];
    pat.loops.length[2] = 12;
    seq->setPattern(0, 0, pat);
    seq->sw.setUnit(engine::seq::SwitchUnit::Beat);
    engine::transport::Transport tr;
    tr.prepare(kFs);
    tr.command({engine::TransportCmd::SetTempo, bpm});
    if (bars == 0)
        tr.startAt(3.0, 31.5, bpm);
    else
        tr.command({engine::TransportCmd::Play, static_cast<double>(bars)});
    Rig rig;
    rig.st->setSource(kSourceResample);
    auto& live = rig.st->live();
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(2);
    live.arm(0, 3);
    std::array<int, 2> hits {};
    std::int64_t start = -1;
    for (int i = 0; i < 5000 && (start < 0 || rig.head() < start + 2 * kBlockFrames); ++i)
    {
        engine::BlockContext c;
        tr.advance(c);
        if (c.startedThisBlock)
            start = rig.head() + c.startFrame;
        seq->timing.preCount = tr.preCountThisBlock();
        seq->sw.advance(c, seq->timing);
        rig.st->schedule(c, seq->timing, seq->sw, &seq->router);
        seq->seq.collect(c, seq->timing, seq->router);
        for (const auto& e : seq->router.pendingEvents())
            if (e.kind == engine::notes::NoteKind::On && (e.track == 1 || e.track == 2))
            {
                CHECK(rig.head() + e.frame == start);
                ++hits[static_cast<std::size_t>(e.track - 1)];
            }
        seq->router.process();
        rig.st->capture(c, *rig.b, nullptr, nullptr, c.startFrame);
    }
    REQUIRE(start >= 0);
    CHECK(hits[0] == 1);
    CHECK(hits[1] == 1);
    CHECK(live.take().start + live.take().length == start);
}

TEST_CASE("taps.live: project replacement cuts old history and the input pipeline at the exact frame", "[engine][taps]")
{
    Rig rig;
    rig.st->setInputLatency(17);
    rig.input = [](auto, float& l, float& r) { l = 0.5f; r = 0.25f; };
    rig.run(10);
    const auto cut = rig.head();
    rig.st->newProject();
    rig.run(2);
    CHECK(rig.hub->status.sourceStart.load() == cut);
    std::array<float, 2 * kBlockFrames> l {}, r {};
    REQUIRE(rig.hub->ring.read(cut, 2 * kBlockFrames, l.data(), r.data()));
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        CHECK(l[i] == (i < kBlockFrames + 17 ? 0.0f : 0.5f));
        CHECK(r[i] == (i < kBlockFrames + 17 ? 0.0f : 0.25f));
    }
}

TEST_CASE("taps.live: the 64 second limit measures the recorded phrase across tempo changes", "[engine][taps]")
{
    // 640 Hz makes a block a tenth of a second. Two contiguous tempo segments end exactly at beat 32.
    const bool slowEnd = GENERATE(false, true);
    constexpr double rate = 640.0;
    LiveSampler live;
    live.prepare(rate);
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(7);
    live.arm(0, 1);
    CaptureHub hub;
    engine::BlockContext c;
    c.playing = true;
    c.sampleRate = rate;
    const int edit = slowEnd ? 155 : 720; // 31 beats at 120, or 24 beats at 20
    const int stop = edit + (slowEnd ? 30 : 40);
    for (int block = 0; block <= stop; ++block)
    {
        c.bpm = (block < edit) == slowEnd ? 120.0 : 20.0;
        c.ppqStart = c.ppqEnd;
        c.ppqEnd += c.bpm / 600.0;
        const int frame = block == stop ? 0 : -1;
        live.schedule(c, frame, block * kBlockFrames, 0, nullptr, &hub.status, 32.0);
    }
    live.publishNext(c, 32.0, stop * kBlockFrames, 0, &hub.status, 0);
    // 18.5 seconds fits all eight bars. 76 seconds needs halving to the most recent four bars (28 seconds).
    CHECK(live.take().length == (slowEnd ? 185 : 280) * kBlockFrames);
    CHECK(live.take().start == (slowEnd ? 0 : 480) * kBlockFrames);
    CHECK(hub.status.liveNextLength.load() == live.take().length);
    CHECK(hub.status.liveNextBars.load() == (slowEnd ? 8.0f : 4.0f));
}
