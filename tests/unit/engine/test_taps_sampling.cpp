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
    bool resume = false;  // the next start is a Continue (BlockContext::continuedThisBlock): from where it stopped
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
        ctx.continuedThisBlock = ctx.startedThisBlock && resume;
        restart = resume = false;
        ctx.stoppedThisBlock = ! playing && wasPlaying;
        ctx.ppqStart = ppqBase + static_cast<double>(playFrames - framesBase) * ppf;
        ctx.ppqEnd = playing ? ctx.ppqStart + kBlockFrames * ppf : ctx.ppqStart;
        if (ctx.continuedThisBlock)
            ctx.startPpq = ctx.ppqStart; // the transport's: a Continue starts where the position is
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

namespace
{
// LIVE SAMPLING as the bridge drives it (SamplingStage: one LiveSampler lane a track). The checks read `track`'s lane,
// the last one armed (its status: status.lane(track)).
struct Live
{
    SamplingStage& stage;
    int track = 0;
    LiveSampler& lane() const { return stage.lane(track); }
    void setMode(bool on) { stage.setLiveMode(on); }
    void setLengthIndex(int i) { stage.setLiveLength(i); }
    void setRetro(bool on) { stage.setLiveRetro(on); }
    void setLoopAfterRec(bool on) { stage.setLiveLoopAfterRec(on); }
    void arm(int scene, int t, std::uint32_t id = 0, bool now = false)
    {
        track = t & (base::kTracks - 1);
        stage.liveArm(scene, track, id, now);
    }
    void disarm() { stage.liveDisarm(track, false); }
    void setNudge(std::int32_t frames) { stage.liveNudge(track, frames); }
    void stopPlayback() { stage.stopLivePlayback(); }
    void setOverdub(bool on, int scene, int t) { stage.overdub(on, scene, t); }
    void takeReady(int t, std::uint32_t seq, bool atLoopWrap = false) { stage.lane(t).takeReady(t, seq, atLoopWrap); }
    void unload(int t) { stage.lane(t).unload(t); }
    LiveState state() const { return lane().state(); }
    const auto& take() const { return lane().take(); }
    std::uint32_t seq() const { return lane().seq(); }
    std::int32_t margin() const { return lane().margin(); }
    std::int64_t lastLoopFrame() const { return lane().lastLoopFrame(); }
    bool startsNow() const { return lane().startsNow(); }
    bool capturingOverdub() const { return lane().capturingOverdub(); }
};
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
    Live live {*rig.st};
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
    CHECK(rig.hub->status.lane(live.track).liveState.load() == static_cast<int>(LiveState::Recording));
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
    Live live {*rig.st};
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

TEST_CASE("taps.live: a loop that played on through a STOP that cut no loops starts again on PLAY's first boundary "
          "with its locks, as after a STOP that cut it, and so on a restart; STOP cancels an overdub still capturing, "
          "not a finished one",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    Live live {*rig.st};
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

    rig.playing = false; // a STOP that cuts no loops (FIRST PRESS CUTS LOOPS off): the loop plays on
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
    CHECK(rig.hub->status.lane(live.track).liveState.load() == static_cast<int>(LiveState::LoopPending));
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
    const auto overdubState = [&] { return static_cast<OverdubState>(rig.hub->status.lane(live.track).overdubState.load()); };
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
    REQUIRE(rig.hub->status.lane(live.track).overdubState.load() != static_cast<int>(base::capture::OverdubState::Idle));
    rig.playing = false; // a STOP that cuts no loops: the loop plays on, the overdub ends
    rig.step();
    CHECK(rig.hub->status.lane(live.track).overdubState.load() == static_cast<int>(base::capture::OverdubState::Idle));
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
    Live live {*rig.st};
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
    CHECK(rig.hub->status.lane(live.track).liveStretched.load() == 0);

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
    CHECK(rig.hub->status.lane(live.track).liveStretched.load() == 1);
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
    CHECK(rig.hub->status.lane(live.track).liveStretched.load() == 0);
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
    Live live {*rig.st};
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
    CHECK(rig.hub->status.lane(live.track).overdubState.load() == static_cast<int>(base::capture::OverdubState::Idle));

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

namespace
{
// Lock `slot` of a loop note (−1: it has none).
float lockOf(const engine::notes::NoteEvent& n, int slot)
{
    float v = -1.0f;
    return n.locks != nullptr && n.locks->get(slot, v) ? v : -1.0f;
}
// Steps the rig (the router taken in first) until the transport is at frame `until` or past it, on a block start.
void playTo(Rig& rig, std::int64_t until)
{
    while (rig.playFrames < until)
    {
        rig.notes->router.process();
        rig.step();
    }
    rig.notes->router.process();
}
// A pause (PLAY while playing, SEQ-006; a MIDI Stop) where the transport is, 40 blocks of it (the loop plays on), then
// PLAY again: a Continue. The Continue block's one loop note; `paused` = the transport frame the position stopped at.
engine::notes::NoteEvent pauseAndContinue(Rig& rig, Live& live, std::int64_t& paused)
{
    paused = rig.playFrames;
    rig.playing = false;
    for (int b = 0; b < 40; ++b)
    {
        rig.step();
        REQUIRE(rig.notes->router.pendingEvents().empty());
    }
    CHECK(live.state() == LiveState::Looping);
    rig.playing = true;
    rig.resume = true;
    rig.step();
    const auto pending = rig.notes->router.pendingEvents();
    REQUIRE(pending.size() == 1);
    CHECK(pending[0].track == 6);
    CHECK(pending[0].kind == engine::notes::NoteKind::On);
    return pending[0];
}
} // namespace

TEST_CASE("taps.live: a Continue rejoins a loop that played on through a pause at once in its place in the bars: the "
          "rest of its window from there, then whole on its own frames at its next pass, not the next pattern's; an "
          "OVERDUB armed in the rest starts there; again after another pause; a STOP in the rest still brings it whole "
          "there, and PLAY from the top starts it on the first boundary",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    using base::capture::OverdubState;
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(5); // 8 beats: two passes of the 16-step pattern
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    engine::notes::NoteEvent e;
    std::int64_t first = 0, at = 0, paused = 0;
    REQUIRE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, first));
    const std::int64_t length = live.take().length;
    REQUIRE(length == 8 * kBeat);
    REQUIRE(first % length != 0); // its grid is not the top's: PLAY from the top must not rejoin it
    const auto margin = live.margin();
    const auto start = static_cast<float>(margin + live.take().nudge);
    const auto ringOf = [&](const engine::notes::NoteEvent& n) { return rig.head() - kBlockFrames + n.frame; };
    const auto whole = [&](const engine::notes::NoteEvent& n)
    {
        CHECK(lockOf(n, ls::Start) == start);
        CHECK(lockOf(n, ls::LoopStart) == start);
        CHECK(lockOf(n, ls::Length) == static_cast<float>(length));
        CHECK(lockOf(n, ls::Loop) == 1.0f);
        CHECK(lockOf(n, ls::TimeStretch) == 0.0f);
        CHECK(n.loopRestart); // the same take goes on: a 2000 MODE envelope keeps its level
    };
    // The rest of the window from `skip` frames in, on the Continue's first frame: looped (a STOP that cuts loops cuts
    // it), on into the take's trailing beat, STRETCH off (the take's tempo), the take going on (loopRestart).
    const auto rest = [&](const engine::notes::NoteEvent& n, std::int64_t skip)
    {
        CHECK(n.frame == 0);
        CHECK(lockOf(n, ls::Start) == start + static_cast<float>(skip));
        CHECK(lockOf(n, ls::LoopStart) == start + static_cast<float>(skip));
        CHECK(lockOf(n, ls::Length) == static_cast<float>(length - skip + margin));
        CHECK(lockOf(n, ls::Loop) == 1.0f);
        CHECK(lockOf(n, ls::TimeStretch) == 0.0f);
        CHECK(n.loopRestart);
        CHECK(live.state() == LiveState::Looping);
    };

    // Three beats and a bit into the loop.
    playTo(rig, first + 3 * kBeat + 1000);
    e = pauseAndContinue(rig, live, paused);
    std::int64_t skip = paused - first;
    REQUIRE(skip > 3 * kBeat);
    rest(e, skip);
    const auto rest1 = ringOf(e);

    // OVERDUB armed in the rest: from the loop's next pass, where the rest ends and the whole loop starts, to the
    // frame: eight beats from where the loop started, not the next pattern's four. The whole loop's start does not end
    // it.
    rig.st->setLiveInput(live.track, model::input::kCodeLineL);
    rig.notes->router.process();
    rig.step();
    rig.st->overdub(true, 0, 6);
    REQUIRE(nextLoopNote(rig, length / kBlockFrames + 2, e, at));
    CHECK(at == first + length);
    CHECK(ringOf(e) == rest1 + length - skip);
    whole(e);
    CHECK(live.capturingOverdub());
    CHECK(rig.hub->status.lane(live.track).overdubStart.load() == ringOf(e) + kBlockFrames);
    for (std::int64_t b = 0;
         b < length / kBlockFrames + 4 && rig.hub->status.lane(live.track).overdubState.load() != static_cast<int>(OverdubState::Done);
         ++b)
    {
        rig.notes->router.process();
        rig.step();
    }
    CHECK(rig.hub->status.lane(live.track).overdubState.load() == static_cast<int>(OverdubState::Done));

    // Another pause, five beats and a bit into a later pass (past the pattern's pass in the loop): its own grid still.
    playTo(rig, first + 2 * length + 5 * kBeat + 300);
    e = pauseAndContinue(rig, live, paused);
    skip = paused - first - 2 * length;
    REQUIRE(skip > 5 * kBeat);
    rest(e, skip);
    auto restRing = ringOf(e);

    // A pause in the rest that outlasts it: whole where the rest ends, on its own frames, paused; the Continue takes it
    // back to its place on its own grid (the position has not moved: a block on).
    rig.notes->router.process();
    rig.step();
    paused = rig.playFrames;
    rig.playing = false;
    bool came = false;
    for (std::int64_t b = 0; b < length / kBlockFrames + 4; ++b)
    {
        rig.notes->router.process();
        rig.step();
        if (const auto pending = rig.notes->router.pendingEvents(); ! pending.empty())
        {
            REQUIRE(pending.size() == 1);
            REQUIRE_FALSE(came);
            CHECK(ringOf(pending[0]) == restRing + length - skip);
            whole(pending[0]);
            came = true;
        }
    }
    REQUIRE(came);
    rig.notes->router.process();
    rig.playing = true;
    rig.resume = true;
    rig.step();
    {
        const auto pending = rig.notes->router.pendingEvents();
        REQUIRE(pending.size() == 1);
        e = pending[0];
    }
    skip = paused - first - 2 * length;
    rest(e, skip);
    restRing = ringOf(e);

    // A STOP that cuts no loops in the rest (FIRST PRESS CUTS LOOPS off): stopped, the loop still comes whole where the
    // rest ends, on its own frames.
    rig.notes->router.process();
    rig.step();
    rig.playing = false;
    came = false;
    for (std::int64_t b = 0; b < length / kBlockFrames + 2 && ! came; ++b)
    {
        rig.notes->router.process();
        rig.step();
        if (const auto pending = rig.notes->router.pendingEvents(); ! pending.empty())
        {
            REQUIRE(pending.size() == 1);
            e = pending[0];
            came = true;
        }
    }
    REQUIRE(came);
    CHECK(ringOf(e) == restRing + length - skip);
    whole(e);
    CHECK(live.state() == LiveState::Looping);
    rig.notes->router.process();
    rig.run(20); // stopped: no more notes
    CHECK(rig.notes->router.pendingEvents().empty());

    // PLAY from the top: a new run, the loop on its first boundary (playback's first frame), whole.
    rig.playFrames = 0;
    rig.playing = true;
    rig.step();
    const auto pending = rig.notes->router.pendingEvents();
    REQUIRE(pending.size() == 1);
    CHECK(pending[0].frame == 0);
    whole(pending[0]);
}

TEST_CASE("taps.live: a Continue whose block holds the loop's next pass starts it whole there, with nothing after",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(3); // 2 beats
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    engine::notes::NoteEvent e;
    std::int64_t first = 0, at = 0, paused = 0;
    REQUIRE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, first));
    const std::int64_t length = live.take().length;
    REQUIRE(length == 2 * kBeat);
    const auto pass = first + 3 * length; // the block that holds it
    playTo(rig, pass / kBlockFrames * kBlockFrames);
    REQUIRE(rig.playFrames <= pass);
    REQUIRE(rig.playFrames + kBlockFrames > pass);
    e = pauseAndContinue(rig, live, paused);
    CHECK(e.frame == pass - paused);
    CHECK(lockOf(e, ls::Start) == static_cast<float>(live.margin() + live.take().nudge));
    CHECK(lockOf(e, ls::Length) == static_cast<float>(length));
    CHECK(live.state() == LiveState::Looping);
    CHECK_FALSE(nextLoopNote(rig, 3 * length / kBlockFrames, e, at)); // it loops on in the voice: no rest to end
}

TEST_CASE("taps.live: a stretched loop rejoins after a pause with the rest of its window and no STRETCH lock, whole "
          "again at its next pass in the bars; a STOP in the rest brings it whole where the bars would have reached "
          "that pass",
          "[engine][taps]")
{
    namespace ls = engine::voice::lockslot;
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(5); // 8 beats
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.playing = true;
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    engine::notes::NoteEvent e;
    std::int64_t first = 0, at = 0, paused = 0;
    REQUIRE(nextLoopNote(rig, 2 * kPassFrames / kBlockFrames, e, first));
    const std::int64_t length = live.take().length;
    const auto start = static_cast<float>(live.margin() + live.take().nudge);
    const auto ringOf = [&](const engine::notes::NoteEvent& n) { return rig.head() - kBlockFrames + n.frame; };
    rig.notes->router.process();
    rig.step();
    rig.setBpm(90.0);
    rig.barBpm = 90.0;
    constexpr std::int64_t kBeat90 = 29400;
    std::int64_t pass = 0;
    REQUIRE(nextLoopNote(rig, 8 * kBeat90 / kBlockFrames + 4, e, pass)); // stretched from its next pass
    REQUIRE(lockOf(e, ls::TimeStretch) == -1.0f);
    const double loopPpq = rig.ppqAt(pass);
    const auto passesFrom = [&](std::int64_t frame)
    {
        const double q = (rig.ppqAt(frame) - loopPpq) / 8.0;
        return std::abs(q - std::round(q)) < 1e-3 ? std::lround(q) : -1L;
    };
    // The rest from the loop's place in the bars: its phase in the bars as a share of the take's frames.
    const auto rest = [&](const engine::notes::NoteEvent& n)
    {
        const double into = (rig.ppqAt(paused) - loopPpq) / 8.0;
        const double phase = into - std::floor(into);
        const auto skip = static_cast<float>(std::llround(phase * static_cast<double>(length)));
        CHECK(n.frame == 0);
        CHECK(std::abs(lockOf(n, ls::Start) - (start + skip)) <= 1.0f);
        CHECK(lockOf(n, ls::LoopStart) == lockOf(n, ls::Start));
        CHECK(lockOf(n, ls::Length) == static_cast<float>(length + live.margin()) - (lockOf(n, ls::Start) - start));
        CHECK(lockOf(n, ls::Loop) == 1.0f);
        CHECK(lockOf(n, ls::TimeStretch) == -1.0f); // the track's TIME STRETCH plays it
    };

    playTo(rig, pass + 2 * kBeat90 + kBeat90 / 2 + 77);
    e = pauseAndContinue(rig, live, paused);
    rest(e);
    rig.notes->router.process();
    rig.step();
    CHECK(rig.hub->status.lane(live.track).liveStretched.load() == 1);
    rig.setBpm(100.0); // in the rest: its pass comes sooner in frames, the same in the bars
    rig.barBpm = 100.0;
    constexpr std::int64_t kBeat100 = 26460;
    REQUIRE(nextLoopNote(rig, 8 * kBeat90 / kBlockFrames + 4, e, at));
    CHECK(passesFrom(at) == 1);
    CHECK(lockOf(e, ls::Start) == start);
    CHECK(lockOf(e, ls::Length) == static_cast<float>(length));
    CHECK(lockOf(e, ls::TimeStretch) == -1.0f);

    // Again, then a STOP that cuts no loops in the rest: whole where the bars, at their tempo, would have reached the
    // pass (they stand still now).
    playTo(rig, at + 6 * kBeat100 + 1234);
    e = pauseAndContinue(rig, live, paused);
    rest(e);
    const auto restRing = ringOf(e);
    // Transport frames from the pause to the pass at 100 BPM.
    const auto toPass = std::llround((loopPpq + 16.0 - rig.ppqAt(paused)) * 60.0 / rig.bpm * kFs);
    rig.notes->router.process();
    rig.step();
    rig.playing = false;
    bool came = false;
    for (std::int64_t b = 0; b < toPass / kBlockFrames + 2 && ! came; ++b)
    {
        rig.notes->router.process();
        rig.step();
        if (const auto pending = rig.notes->router.pendingEvents(); ! pending.empty())
        {
            REQUIRE(pending.size() == 1);
            e = pending[0];
            came = true;
        }
    }
    REQUIRE(came);
    CHECK(std::llabs(ringOf(e) - (restRing + toPass)) <= 1);
    CHECK(lockOf(e, ls::Start) == start);
    CHECK(lockOf(e, ls::Length) == static_cast<float>(length));
}

TEST_CASE("taps.live: RETRO takes the latest completed beat; MANUAL runs until disarm", "[engine][taps]")
{
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(1); // 1/2 beat
    live.setRetro(true);
    rig.playing = true;
    rig.run(kPassFrames / kBlockFrames + 4); // well past the first pass start
    live.arm(0, 1);
    REQUIRE(rig.hub->status.liveNextCompleted.load());
    rig.step();
    CHECK(live.take().length == kBeat / 2);
    CHECK(live.take().start == kPassFrames + kBlockFrames - kBeat / 2);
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
    CHECK(f.beats == 0.0f); // MANUAL: no REC LENGTH in its name
    CHECK(static_cast<double>(rig.hub->status.lane(live.track).liveBars.load()) ==
          Catch::Approx(101.0 * kBlockFrames / kBeat / 4.0).margin(1e-4));
}

TEST_CASE("taps.live: a RETRO take keeps the ring's input pair its window started in; a SOURCE of another pair waits "
          "for it, one of the pair moves the monitor at once; every arm's id is echoed, also a refused one's",
          "[engine][taps]")
{
    Rig rig;
    Live live {*rig.st};
    auto& st = rig.hub->status;
    live.setMode(true);
    live.setLengthIndex(1); // 1/2 beat
    live.setRetro(true);
    rig.step(); // LINE IN: stereo
    REQUIRE(st.ringChannels.load() == 2);
    live.arm(0, 1, 7);
    rig.step();
    REQUIRE(live.state() == LiveState::Armed);
    CHECK(st.lane(1).liveArmAck.load() == 7);
    // A SOURCE of the ring's pair (LINE IN R) moves the monitor at once; RESAMPLE, another pair, waits for the take.
    rig.st->setSource(model::input::kCodeLineR);
    rig.step();
    CHECK(rig.st->source() == model::input::kCodeLineR);
    rig.st->setSource(kSourceResample);
    rig.run(4);
    CHECK(rig.st->source() == model::input::kCodeLineR);
    CHECK(rig.st->ringSource() == kSourceLineIn);
    CHECK(st.ringChannels.load() == 2);
    rig.playing = true;
    rig.run(kBeat / kBlockFrames + 3); // no completed section until the first beat after PLAY
    REQUIRE(live.state() == LiveState::Done);
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(st, live.seq(), f));
    CHECK(f.track == 1);
    CHECK(f.channels == 2); // the track's input: LINE IN, stereo
    CHECK(f.side == 0);
    rig.step();
    CHECK(rig.st->source() == kSourceResample); // taken once the take is done
    CHECK(rig.st->ringSource() == kSourceResample);
    // An arm of another pair than a take in flight is refused, and still echoed.
    rig.st->setSource(kSourceLineIn);
    rig.step();
    live.setRetro(false);
    live.arm(0, 3, 8); // LINE IN: the ring's pair again from this arm on
    rig.step();
    REQUIRE(live.state() == LiveState::Armed);
    CHECK(st.lane(3).liveArmAck.load() == 8);
    rig.st->setLiveInput(2, kSourceResample);
    live.arm(0, 2, 9);
    rig.step();
    CHECK(st.lane(2).liveArmAck.load() == 9);
    CHECK(live.state() == LiveState::Idle); // track 2's: refused
    CHECK(rig.st->lane(3).state() == LiveState::Armed);
    // The same pair: armed beside it (LINE IN L alone on track 2), and both record from the same boundary.
    rig.st->setLiveInput(2, model::input::kCodeLineL);
    live.arm(0, 2, 10);
    rig.step();
    CHECK(st.lane(2).liveArmAck.load() == 10);
    REQUIRE(live.state() == LiveState::Armed);
    while (live.state() == LiveState::Armed)
        rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    CHECK(rig.st->lane(3).state() == LiveState::Recording);
    CHECK(rig.st->lane(3).take().start == live.take().start);
    // A SOURCE of another pair sent while they record (SMP-001): held until both end, then taken; not lost.
    rig.st->setSource(kSourceResample);
    rig.step();
    CHECK(rig.st->ringSource() == kSourceLineIn);
    CHECK(st.ringChannels.load() == 2);
    while (live.state() == LiveState::Recording || rig.st->lane(3).state() == LiveState::Recording)
        rig.step();
    rig.step();
    CHECK(rig.st->source() == kSourceResample);
    REQUIRE(finishedTake(st, live.seq(), f));
    CHECK(f.track == 2);
    CHECK(f.channels == 1);
    CHECK(f.side == 0);
    REQUIRE(finishedTake(st, rig.st->lane(3).seq(), f));
    CHECK(f.track == 3);
    CHECK(f.channels == 2);
}

TEST_CASE("taps.live: LINE IN L on one track and LINE IN R on another record at once, each its own channel",
          "[engine][taps]")
{
    Rig rig;
    auto& st = rig.hub->status;
    rig.input = [](std::int64_t, float& l, float& r) {
        l = 0.5f;
        r = -0.25f;
    };
    rig.st->setLiveMode(true);
    rig.st->setLiveLength(2); // 1 beat
    rig.st->setLiveInput(11, model::input::kCodeLineL);
    rig.st->setLiveInput(12, model::input::kCodeLineR);
    rig.run(2);
    rig.st->liveArm(0, 11, 1, true); // both pads, stopped: both start at once
    rig.st->liveArm(0, 12, 2, true);
    rig.step();
    auto& a = rig.st->lane(11);
    auto& b = rig.st->lane(12);
    REQUIRE(a.state() == LiveState::Recording);
    REQUIRE(b.state() == LiveState::Recording);
    CHECK(a.take().start == b.take().start);
    CHECK(st.lane(11).liveInput.load() == model::input::kCodeLineL);
    CHECK(st.lane(12).liveInput.load() == model::input::kCodeLineR);
    while (a.state() == LiveState::Recording || b.state() == LiveState::Recording)
        rig.step();
    REQUIRE(a.state() == LiveState::Done);
    REQUIRE(b.state() == LiveState::Done);
    CHECK(b.seq() == a.seq() + 1); // one counter, in arm order
    CHECK(st.lastLiveSeq.load() == b.seq());
    base::capture::FinishedTake fa, fb;
    REQUIRE(finishedTake(st, a.seq(), fa));
    REQUIRE(finishedTake(st, b.seq(), fb));
    CHECK(fa.track == 11);
    CHECK(fb.track == 12);
    CHECK(fa.channels == 1);
    CHECK(fb.channels == 1);
    CHECK(fa.side == 0);
    CHECK(fb.side == 1);
    CHECK(fa.start == fb.start);
    CHECK(fa.length == kBeat);
    // The ring holds the pair: L and R apart, so each take reads its own.
    REQUIRE(st.ringChannels.load() == 2);
    std::array<float, kBlockFrames> l {}, r {};
    REQUIRE(rig.hub->ring.read(fa.start, kBlockFrames, l.data(), r.data()));
    CHECK(l[0] == 0.5f);
    CHECK(r[0] == -0.25f);
    // A disarm is per track: one take ends, the other runs on.
    rig.st->liveArm(0, 11, 3, true);
    rig.st->liveArm(0, 12, 4, true);
    rig.step();
    REQUIRE(a.state() == LiveState::Recording);
    rig.st->liveDisarm(11, false);
    rig.step();
    CHECK(a.state() == LiveState::Done);
    CHECK(b.state() == LiveState::Recording);
}

TEST_CASE("taps.live: all tracks finish before a deferred input change takes effect", "[engine][taps]")
{
    Rig rig;
    auto& status = rig.hub->status;
    rig.st->setLiveMode(true);
    rig.st->setLiveLength(2); // one beat
    rig.run(2);
    for (int t = 0; t < base::kTracks; ++t)
    {
        rig.st->setLiveInput(t, kSourceLineIn);
        rig.st->liveArm(0, t, static_cast<std::uint32_t>(t + 1), true);
    }
    const auto start = rig.head() + rig.st->latency();
    rig.step();
    rig.st->setSource(kSourceResample);
    rig.run((start + kBeat - 1 - rig.head()) / kBlockFrames);
    REQUIRE(status.finishedCount.load() == 0);
    CHECK(rig.st->ringSource() == kSourceLineIn);
    rig.step();
    REQUIRE(status.finishedCount.load() == base::kTracks);
    CHECK(rig.st->ringSource() == kSourceLineIn);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& lane = rig.st->lane(t);
        REQUIRE(lane.state() == LiveState::Done);
        base::capture::FinishedTake take;
        REQUIRE(finishedTake(status, lane.seq(), take));
        CHECK(take.track == t);
        CHECK(take.start == start);
        CHECK(take.length == kBeat);
    }
    const auto change = rig.head();
    rig.run(2);
    CHECK(rig.st->ringSource() == kSourceResample);
    CHECK(status.sourceStart.load() == change);
    CHECK(status.finishedCount.load() == base::kTracks);
}

TEST_CASE("taps.live: an arm from another input pair than a take on its way is refused and echoed; the same pair, or "
          "another once the take is done, is taken",
          "[engine][taps]")
{
    Rig rig;
    auto& st = rig.hub->status;
    rig.st->setLiveMode(true);
    rig.st->setLiveLength(2); // 1 beat
    rig.st->setLiveInput(3, model::input::kCodeLine);
    rig.st->setLiveInput(4, model::input::kCodeUsbFirst); // USB 1/2
    rig.st->setLiveInput(5, model::input::kCodeLineR);
    rig.run(2);
    rig.st->liveArm(0, 3, 1, true);
    rig.step();
    auto& a = rig.st->lane(3);
    REQUIRE(a.state() == LiveState::Recording);
    rig.st->liveArm(0, 4, 2, true); // USB while LINE IN records: refused, its id echoed
    rig.st->liveArm(0, 5, 3, true); // LINE IN R: the same pair, taken
    rig.step();
    CHECK(rig.st->lane(4).state() == LiveState::Idle);
    CHECK(st.lane(4).liveArmAck.load() == 2);
    CHECK(rig.st->lane(5).state() == LiveState::Recording);
    CHECK(st.lane(5).liveArmAck.load() == 3);
    while (a.state() == LiveState::Recording || rig.st->lane(5).state() == LiveState::Recording)
        rig.step();
    rig.st->liveArm(0, 4, 4, true); // nothing on its way now: USB is taken, and the ring follows it
    rig.step();
    CHECK(rig.st->lane(4).state() == LiveState::Recording);
    CHECK(st.lane(4).liveArmAck.load() == 4);
    CHECK(st.lane(4).liveInput.load() == model::input::kCodeUsbFirst);
}

TEST_CASE("taps.live: a finished take's record outlives the next arm and the next take", "[engine][taps]")
{
    Rig rig;
    Live live {*rig.st};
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
    CHECK(st.lane(live.track).liveTrack.load() == 2);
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

TEST_CASE("taps.live: REC START schedules forward takes independently of REC LENGTH", "[engine][taps][rec-start]")
{
    const auto mode = GENERATE(LiveStart::Free, LiveStart::Beat, LiveStart::Bar,
                               static_cast<LiveStart>(static_cast<int>(LiveStart::Bar1) + 4));
    const bool manual = GENERATE(false, true);
    CAPTURE(static_cast<int>(mode), manual);

    Rig rig;
    rig.sw.setPatternLength(0, 0, 128);
    rig.sw.setUnit(engine::seq::SwitchUnit::Pattern); // the separate start control must override this
    rig.st->setLiveMode(true);
    rig.st->setLiveLength(manual ? kLiveManual : 6); // manual or 16 beats
    rig.st->setLiveStart(static_cast<int>(mode));

    rig.playing = rig.wasPlaying = true;
    rig.playFrames = 8 * kBeat + kBeat / 2; // between beats in bar 3
    const auto firstPlayFrame = rig.playFrames;
    const auto target = mode == LiveStart::Free ? firstPlayFrame
                        : mode == LiveStart::Beat ? 9 * kBeat
                        : mode == LiveStart::Bar ? 12 * kBeat
                                                 : 16 * kBeat;
    rig.st->liveArm(0, 3, 1, false);
    rig.st->setLiveStart(static_cast<int>(LiveStart::Free)); // edits after arm affect the next take
    rig.step();

    const auto& lane = rig.hub->status.lane(3);
    const auto start = target - firstPlayFrame + kBlockFrames; // LINE IN reaches the ring a block later
    if (mode != LiveStart::Free)
    {
        REQUIRE(static_cast<LiveState>(lane.liveState.load()) == LiveState::Armed);
        CHECK(lane.next.at.load() == start);
    }
    while (rig.playFrames <= target)
        rig.step();
    REQUIRE(static_cast<LiveState>(lane.liveState.load()) == LiveState::Recording);
    CHECK(lane.liveStart.load() == start);

    if (manual)
    {
        rig.run(16 * kBeat / kBlockFrames + 2);
        CHECK(static_cast<LiveState>(lane.liveState.load()) == LiveState::Recording);
    }
    else
    {
        CHECK(lane.liveLength.load() == 16 * kBeat);
        while (rig.head() < start + 16 * kBeat + kBlockFrames)
            rig.step();
        CHECK(static_cast<LiveState>(lane.liveState.load()) == LiveState::Done);
    }
}

TEST_CASE("taps.live: a numbered REC START wraps and waits for a pattern that has the bar", "[engine][taps][rec-start]")
{
    constexpr auto bar5 = static_cast<LiveStart>(static_cast<int>(LiveStart::Bar1) + 4);
    engine::BlockContext ctx;
    ctx.bpm = kBpm;
    ctx.sampleRate = kFs;
    engine::BlockBuffers::Timing timing;
    const auto locate = [&](double ppq) {
        ctx.ppqStart = ppq;
        ctx.ppqEnd = ppq + kBlockFrames * kPpf;
    };
    locate(0.0);
    CHECK(forwardLiveStart(ctx, timing, 128, LiveStart::Free).frame == 0);
    CHECK(forwardLiveStart(ctx, timing, 128, bar5).frame == -1);
    CHECK(forwardLiveStart(ctx, timing, 128, bar5).ppq == 16.0);
    ctx.playing = true;
    locate(16.5);
    CHECK(forwardLiveStart(ctx, timing, 128, bar5).ppq == 48.0);
    CHECK_FALSE(std::isfinite(forwardLiveStart(ctx, timing, 64, bar5).ppq));

    // A quantized pattern switch inside the block is the new pattern's bar 1.
    locate(32.0 - 8 * kPpf);
    timing.patternStartPpq = 32.0;
    timing.boundary = {true, 8, 32.0};
    CHECK(forwardLiveStart(ctx, timing, 128, LiveStart::Bar1).frame == 8);
    CHECK(forwardLiveStart(ctx, timing, 128, bar5).ppq == 48.0);

    Rig rig;
    rig.st->setLiveMode(true);
    rig.st->setLiveStart(static_cast<int>(bar5));
    rig.st->liveArm(0, 3, 1, false);
    rig.step();
    const auto& lane = rig.hub->status.lane(3);
    CHECK(static_cast<LiveState>(lane.liveState.load()) == LiveState::Armed);
    CHECK(lane.next.at.load() == base::capture::LiveWindow::kMissingBar);
    CHECK(lane.next.length.load() == 0);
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

TEST_CASE("taps.live: RESAMPLE and 8-bar RETRO end or start exactly at the sequencer hit and the preview",
          "[engine][taps]")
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
    rig.st->setLiveInput(3, kSourceResample); // track 4's input, as the session sends it before the arm
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(retro);
    live.setLengthIndex(retro ? kLiveManual - 1 : 0);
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
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(retro);
    live.setLengthIndex(2);
    rig.playing = true;
    rig.sw.setUnit(retro ? SwitchUnit::Beat : SwitchUnit::Off);
    if (retro)
        rig.run(400); // old LINE IN history, now between beats
    const auto change = rig.head();
    rig.st->setSource(kSourceResample);
    rig.st->setLiveInput(3, kSourceResample); // track 4's input, as the session sends it before the arm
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
    if (retro) // LINE IN L taken once the take is done: the ring holds its pair (LIVE SAMPLING's ring)
    {
        CHECK(rig.hub->status.ringChannels.load() == 2);
        CHECK(rig.hub->status.validUntil(f) == rig.hub->status.sourceStart.load());
    }
}

TEST_CASE("taps.live: a delayed loop trigger cannot fire in a different scene", "[engine][taps]")
{
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(kLiveManual - 1);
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
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(retro ? kLiveManual - 1 : 4);
    live.setRetro(retro);
    rig.playing = true;
    const double beat = 60.0 * kFs / bpm, ppf = bpm / 60.0 / kFs;
    rig.run(static_cast<std::int64_t>((36.0 + 1.0 / 3.0) * beat + 100.0) / kBlockFrames); // after 8 complete bars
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
    const double beats = retro ? 32.0 : 4.0;
    std::int64_t length = beatsToFrames(beats, bpm, kFs);
    if (unit != SwitchUnit::Off)
    {
        double k = std::floor(static_cast<double>(rig.playFrames) * ppf / u) - 1.0;
        while (frameAt(k * u) < rig.playFrames)
            k += 1.0;
        boundary = frameAt(k * u);
        if (retro)
            length = boundary - frameAt(k * u - beats); // actual distance between the two sequencer edges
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
    Live live {*rig.st};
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
    const std::int64_t boundary = frameAt(retro ? 4.0 : k) + kBlockFrames;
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
    CHECK(st.lane(live.track).liveMargin.load() == kBeat);
    CHECK(st.lane(live.track).liveBpm.load() == 120.0f);
}

TEST_CASE("taps.live: a forward take that starts at a switch setting a tempo (SCENE BPM) lasts its bars at that tempo, "
          "as the window published before the switch showed; a short RETRO take keeps its completed bar; so does "
          "SAMPLING's REC LENGTH take from that block",
          "[engine][taps]")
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
    Live live {*rig.st};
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
    const std::int64_t at = (retro ? 4 * kBeat : kFrame) + kBlockFrames; // + LINE IN's latency
    const std::int64_t length = retro ? 4 * kBeat : 117600; // 4 beats at 120 (the window's), or at 90 (60 × 4 / 90 s)
    CHECK(live.take().length == length);
    CHECK((retro ? live.take().start + live.take().length : live.take().start) == at);
    REQUIRE_FALSE(predicted.empty());
    CHECK(std::ranges::all_of(predicted, [&](std::int64_t n) { return n == length; }));
    CHECK(rig.hub->status.lane(live.track).liveBpm.load() == (retro ? 120.0f : 90.0f));
    CHECK(rig.hub->status.lane(live.track).liveMargin.load() == (retro ? kBeat : 29400));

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
        CHECK(hub.status.lane(2).liveBars.load() == (bpm < 30.0 ? 4.0f : 8.0f));
        CHECK(hub.status.liveNextBars.load() == hub.status.lane(2).liveBars.load()); // the window's caption, the same
    }
}

TEST_CASE("live overdub records exactly one loop from its own boundary and compensates input latency", "[overdub]")
{
    using base::capture::OverdubState;
    Rig rig;
    Live live {*rig.st};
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
    rig.st->setLiveInput(6, model::input::kCodeLineR); // the track's input for its OVERDUB: LINE IN R alone
    rig.st->overdub(true, 0, 6);
    do { rig.step(); }
    while (rig.hub->status.lane(live.track).overdubState.load() != static_cast<int>(OverdubState::Done) &&
           rig.head() < loop + 3 * kBeat);
    REQUIRE(rig.hub->status.lane(live.track).overdubState.load() == static_cast<int>(OverdubState::Done));
    CHECK(rig.hub->status.lane(live.track).overdubStart.load() == loop + kBeat + kBlockFrames);
    CHECK(rig.head() >= loop + 2 * kBeat + kBlockFrames);
    CHECK(live.state() == LiveState::Looping);
    rig.step();
    CHECK(rig.hub->status.ringChannels.load() == 2); // the ring: LINE IN's pair
    CHECK(rig.hub->status.lane(live.track).overdubChannels.load() == 1);
    CHECK(rig.hub->status.lane(live.track).overdubSide.load() == 1); // its ring channel: R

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
    CHECK(rig.hub->status.lane(live.track).overdubState.load() == static_cast<int>(OverdubState::Idle));
}

TEST_CASE("taps.sampling: the per-block calls do not allocate", "[engine][taps][rt]")
{
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.arm(0, 0);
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
    live.setLengthIndex(0); // 1/4 beat
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 2 * kPassFrames / kBlockFrames && live.state() != LiveState::Done; ++i)
            rig.step();
    }
    REQUIRE(live.state() == LiveState::Done);
    CHECK(rig.hub->status.finishedCount.load() == 1);
}

TEST_CASE("taps.live: short RETRO rolls by bar or beat inside an eight-bar pattern and records the shown window",
          "[engine][taps]")
{
    const int index = GENERATE(2, 3, 4, 5, 6);
    const bool paused = GENERATE(false, true);
    CAPTURE(index, paused);
    Rig rig(20.0);
    rig.sw.setPatternLength(0, 0, 128);
    rig.sw.setUnit(engine::seq::SwitchUnit::Pattern);
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(index);
    rig.playing = true;
    const auto beats = static_cast<std::int64_t>(kLiveBeats[static_cast<std::size_t>(index)]);
    const auto grid = beats < 4 ? 1 : 4;
    const auto& status = rig.hub->status;

    // The end advances one grid division at a time, even for a multi-bar take between pattern boundaries.
    rig.run((16 * kBeat + 2 * kBlockFrames) / kBlockFrames);
    REQUIRE(status.liveNextCompleted.load());
    CHECK(status.liveNextAt.load() == 16 * kBeat + kBlockFrames);
    rig.run((grid * kBeat + kBlockFrames) / kBlockFrames);
    const auto end = (16 + grid) * kBeat + kBlockFrames;
    REQUIRE(status.liveNextCompleted.load());
    REQUIRE(status.liveNextAt.load() == end);
    CHECK(status.liveNextLength.load() == beats * kBeat);
    if (paused)
    {
        rig.playing = false;
        rig.run(5);
        CHECK(status.liveNextAt.load() == end);
    }
    live.arm(0, 1);
    rig.step();
    REQUIRE(live.state() == LiveState::Done);
    CHECK(live.take().start == end - beats * kBeat);
    CHECK(live.take().length == beats * kBeat);
}

TEST_CASE("taps.live: a rolling bar completes on the REC block's first frame", "[engine][taps]")
{
    Rig rig;
    constexpr int kBlocksPerBeat = 350;
    constexpr std::int64_t kBarEnd = 4 * kBlocksPerBeat * kBlockFrames;
    rig.bpm = 60.0 * kFs / (kBlocksPerBeat * kBlockFrames);
    rig.sw.setPatternLength(0, 0, 128);
    rig.st->setSource(kSourceResample);
    rig.st->setLiveInput(1, kSourceResample);
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(true);
    rig.playing = true;
    rig.run(kBarEnd / kBlockFrames); // the downbeat has not yet been rendered
    live.arm(0, 1);
    rig.step();
    REQUIRE(live.state() == LiveState::Done);
    CHECK(live.take().start == 0);
    CHECK(live.take().length == kBarEnd);
    CHECK(rig.hub->status.liveNextCompleted.load());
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
    rig.st->setLiveInput(3, kSourceResample); // track 4's input, as the session sends it before the arm
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(4);
    std::int64_t previous = -1;
    std::int64_t expectedStart = -1, expectedEnd = -1;
    int hits = 0, captured = 0;
    bool edited = false;
    for (int i = 0; i < 10000 && captured < 4; ++i)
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
        if (expectedEnd >= 0)
        {
            const auto& take = live.take();
            REQUIRE(live.state() == LiveState::Done);
            CHECK(take.start == expectedStart);
            CHECK(take.start + take.length == expectedEnd);
            CHECK(rig.hub->status.liveNextLength.load() == expectedEnd - expectedStart);
            float first = 0.0f, last = 0.0f;
            REQUIRE(rig.hub->ring.read(take.start, 1, &first, nullptr));
            REQUIRE(rig.hub->ring.read(take.start + take.length - 1, 1, &last, nullptr));
            CHECK(first == 0.75f);
            CHECK(last == 0.0f);
            expectedEnd = -1;
            ++captured;
        }
        if (hit >= 0)
        {
            ++hits;
            if (previous >= 0)
            {
                expectedStart = previous;
                expectedEnd = hit;
                live.arm(0, 3); // after the downbeat, so it must grab the completed bar
            }
            previous = hit;
        }
    }
    CHECK(edited);
    CHECK(captured == 4);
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
    rig.st->setLiveInput(3, kSourceResample); // track 4's input, as the session sends it before the arm
    Live live {*rig.st};
    live.setMode(true);
    live.setRetro(true);
    live.setLengthIndex(kLiveManual - 1);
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

TEST_CASE("taps.live: a pad's take starts at once while stopped; REC's waits for PLAY; playing or counting in, a pad's "
          "waits for the boundary; the record carries the tempo and REC LENGTH its name is made of",
          "[engine][taps]")
{
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.arm(0, 3);         // REC: stopped, it starts with PLAY
    CHECK_FALSE(live.startsNow());
    rig.run(3);
    CHECK(live.state() == LiveState::Armed);
    live.disarm();
    rig.step();
    REQUIRE(live.state() == LiveState::Idle);
    live.arm(0, 3, 0, true); // a pad
    CHECK(live.startsNow());
    rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    CHECK(live.take().start == 4 * kBlockFrames + kBlockFrames); // head + frame 0 + LINE IN latency
    CHECK(live.take().length == kBeat);
    CHECK(rig.playFrames == 0); // the transport stays stopped
    while (live.state() == LiveState::Recording)
        rig.step();
    REQUIRE(live.state() == LiveState::Done);
    base::capture::FinishedTake f;
    REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
    CHECK(f.track == 3);
    CHECK(f.bpm == Catch::Approx(120.0f));
    CHECK(f.beats == 1.0f);

    // Counting in (stopped, the pre-count running): a pad's take waits for PPQ 0 like REC's.
    rig.timing.preCount = true;
    live.arm(0, 4, 0, true);
    rig.run(2);
    CHECK(live.state() == LiveState::Armed);
    live.disarm();
    rig.step();
    rig.timing.preCount = false;

    // Playing: a pad's take waits for the PATTERN QUANTIZE boundary (the pass start), as REC's does.
    rig.playing = true;
    rig.run(4);
    live.arm(0, 5, 0, true);
    rig.step();
    CHECK(live.state() == LiveState::Armed);
    while (live.state() == LiveState::Armed)
        rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    const std::int64_t blockStart = rig.playFrames - kBlockFrames;
    CHECK(blockStart <= kPassFrames);
    CHECK(rig.playFrames > kPassFrames);

    // Ended by hand inside its 1 beat: the next boundary is the pass's end, so REC LENGTH ends it first.
    live.disarm();
    rig.step();
    CHECK(live.state() == LiveState::Recording);
    rig.run(kBeat / kBlockFrames + 2);
    REQUIRE(live.state() == LiveState::Done);
    REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
    CHECK(f.track == 5);
    CHECK(f.length == kBeat);
    CHECK(f.beats == 1.0f);
}

TEST_CASE("taps.live: a take ended by hand while the transport plays ends on the next PATTERN QUANTIZE boundary, as it "
          "began; STOP ends it at once",
          "[engine][taps][live-stop]")
{
    using engine::seq::SwitchUnit;
    Rig rig(40.0);
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(kLiveManual);
    const auto& lane = [&]() -> auto& { return rig.hub->status.lane(live.track); };
    const auto until = [&](LiveState s) {
        for (int i = 0; i < 4 * kPassFrames / kBlockFrames && live.state() != s; ++i)
            rig.step();
        REQUIRE(live.state() == s);
    };
    base::capture::FinishedTake f;
    rig.playing = true;
    rig.run(10);
    live.arm(0, 2);
    until(LiveState::Recording);
    const auto start = live.take().start;
    CHECK(start == kPassFrames + kBlockFrames); // the pass's first frame, LINE IN's block later

    SECTION("PATTERN: whole passes, named by their beats")
    {
        rig.run(kPassFrames / kBlockFrames + 100); // into its second pass
        live.disarm();
        rig.step();
        CHECK(live.state() == LiveState::Recording);
        CHECK(lane().liveStopping.load() == 1);
        live.disarm(); // the pad again: nothing more
        until(LiveState::Done);
        CHECK(lane().liveStopping.load() == 0);
        REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
        CHECK(f.start == start);
        CHECK(f.length == 2 * kPassFrames);
        CHECK(f.beats == 8.0f);
        CHECK(f.bpm == Catch::Approx(120.0f));
        CHECK(lane().liveBars.load() == 2.0f);
    }
    SECTION("pressed in its first frames: not an empty take, one pass")
    {
        live.disarm();
        until(LiveState::Done);
        CHECK(live.take().length == kPassFrames);
    }
    SECTION("OFF: at once")
    {
        rig.run(20);
        rig.sw.setUnit(SwitchUnit::Off);
        live.disarm();
        rig.step();
        CHECK(live.state() == LiveState::Done);
        CHECK(live.take().length < 23 * kBlockFrames);
    }
    SECTION("STOP before the boundary: at once, and the take is kept")
    {
        rig.run(50);
        live.disarm();
        rig.step();
        REQUIRE(live.state() == LiveState::Recording);
        rig.playing = false;
        rig.step();
        CHECK(live.state() == LiveState::Done);
        REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
        CHECK(f.length > 50 * kBlockFrames);
        CHECK(f.length < 54 * kBlockFrames);
        CHECK(f.beats == 0.0f);
    }
    SECTION("across a tempo change: from line to line, at the tempo that makes it those beats")
    {
        rig.run(kPassFrames / 2 / kBlockFrames);
        rig.setBpm(60.0);
        live.disarm();
        until(LiveState::Done);
        REQUIRE(finishedTake(rig.hub->status, live.seq(), f));
        CHECK(f.beats == 4.0f);
        // About half a pass at 120 BPM and half at 60: 1.5 passes long, so 80 BPM.
        CHECK(std::llabs(f.length - 3 * kPassFrames / 2) < 2 * kBlockFrames);
        CHECK(static_cast<double>(f.bpm) ==
              Catch::Approx(4.0 * 60.0 * kFs / static_cast<double>(f.length)).margin(1e-3));
    }
    SECTION("the next take is not ended by the last one's press")
    {
        live.disarm();
        until(LiveState::Done);
        live.arm(0, 2);
        until(LiveState::Recording);
        rig.run(kPassFrames / kBlockFrames + 50);
        CHECK(live.state() == LiveState::Recording);
        CHECK(lane().liveStopping.load() == 0);
    }
}

TEST_CASE("taps.live: OVERDUB records another track, never the take's own", "[engine][taps][track-source]")
{
    Rig rig;
    Live live {*rig.st};
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    rig.playing = true;
    rig.run(4);
    live.arm(0, 6);
    while (live.state() != LiveState::Done)
        rig.step();
    live.takeReady(6, live.seq());
    while (live.state() != LiveState::Looping)
    {
        rig.notes->router.process();
        rig.step();
    }
    rig.notes->router.process();
    rig.st->setLiveInput(6, model::input::kCodeTrackFirst + 6);
    live.setOverdub(true, 0, 6);
    CHECK_FALSE(live.capturingOverdub()); // it would record the playing loop again
    rig.st->setLiveInput(6, model::input::kCodeSpecial);
    live.setOverdub(true, 0, 6);
    CHECK_FALSE(live.capturingOverdub()); // so would RESAMPLE
    rig.st->setLiveInput(6, model::input::kCodeTrackFirst + 2);
    live.setOverdub(true, 0, 6);
    CHECK(live.capturingOverdub());
}
