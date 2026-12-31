// PerfStage (SEQ-030; ported from v1 test_perf_stage / test_perf_engine): per scene/track RETRIGGER values and lock
// overrides, the block's pending events walked in frame order, choke groups, STOP / scene cuts, and — on the
// sequencer rig — ratchets of a gated track paired with Offs so no key overlaps itself and no note is left on.
#include "SeqRig.h"

#include "engine/mix/Mixer.h"
#include "engine/seq/PerfStage.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <memory>
#include <utility>
#include <vector>

using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
namespace seq = engine::seq;

namespace
{
struct Block
{
    engine::BlockContext ctx {};
    engine::BlockBuffers::Timing timing {};
    Block(double bpm, bool playing = true)
    {
        ctx.bpm = bpm;
        ctx.playing = playing;
    }
};

NoteEvent stepEvent(int track, int frame, NoteKind kind = NoteKind::On)
{
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = 100;
    e.kind = kind;
    e.source = NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(frame);
    return e;
}

std::vector<int> retrigFrames(const engine::notes::NoteRouter& router, int track = -1)
{
    std::vector<int> out;
    for (const auto& ev : router.blockEvents())
        if (ev.source == NoteSource::Retrigger && (track < 0 || ev.track == track))
            out.push_back(ev.frame);
    return out;
}
// 1/8 step = 10 frames: a step is 80 frames.
constexpr double kFastBpm = 15.0 * 44100.0 / 80.0;
} // namespace

TEST_CASE("perf.stage: RETRIGGER values per scene and track, clamped; a step's locks override them", "[perf][stage]")
{
    seq::PerfStage s;
    CHECK(s.trackRetrig(0, 0).count == 1);
    CHECK(s.trackRetrig(0, 0).speedIndex == seq::kDefaultRetrigSpeed);
    s.setRetrig(2, 5, 9, seq::kRetrigSpeeds); // one past the highest supported rate
    s.setRetrig(3, 5, 0, -1); // count clamped to 1, speed to 0
    CHECK(s.trackRetrig(2, 5).count == 9);
    CHECK(s.trackRetrig(2, 5).speedIndex == seq::kRetrigSpeeds - 1);
    CHECK(s.trackRetrig(3, 5).count == 1);
    CHECK(s.trackRetrig(3, 5).speedIndex == 0);
    CHECK(s.trackRetrig(0, 5).count == 1);
    s.setRetrig(2, 5, 40, 2);
    CHECK(s.trackRetrig(2, 5).count == seq::kMaxRetrigCount);

    std::vector<float> values(model::kLockSlotCount, 0.0f);
    values[seq::kLockSlotRetrigCount] = 3.0f;
    values[seq::kLockSlotRetrigSpeed] = 0.0f;
    const engine::notes::LockSet set {1ull << seq::kLockSlotRetrigCount | 1ull << seq::kLockSlotRetrigSpeed,
                                      values.data(), nullptr};
    NoteEvent e = stepEvent(5, 0);
    CHECK(s.specOf(2, e).count == 16);
    e.locks = &set;
    CHECK(s.specOf(2, e).count == 3);
    CHECK(s.specOf(2, e).speedIndex == 0);
}

TEST_CASE("perf.stage: pending events in frame order — the previous step's repeats before the new step", "[perf][stage]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    Block b(kFastBpm);
    s.setRetrig(0, 1, 16, 0);
    REQUIRE(router.push(stepEvent(1, 0)));
    s.process(b.ctx, b.timing, router);
    CHECK(s.repeatsThisBlock() == 6); // 10, 20, …, 60
    router.process();
    // Next block: a new step at frame 25 cancels the repeats from 30 on; its own start at 35, 45, 55.
    REQUIRE(router.push(stepEvent(1, 25)));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router) == std::vector<int> {6, 16, 35, 45, 55});
}

TEST_CASE("perf.stage: an On of a choke-group member cuts the others' repeats from its frame; Choke cancels the track",
          "[perf][stage][choke]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    router.setChoke(0, 1, 3);
    router.setChoke(0, 2, 3);
    Block b(kFastBpm);
    s.setRetrig(0, 1, 16, 0);
    s.setRetrig(0, 4, 16, 0);
    REQUIRE(router.push(stepEvent(1, 0)));
    REQUIRE(router.push(stepEvent(4, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK(retrigFrames(router, 1).size() == 6u);

    // A pad hit on track 2 (same group) at frame 0 of the next block: track 1's repeats end; track 4 keeps going.
    NoteEvent pad {};
    pad.track = 2;
    pad.velocity = 100;
    pad.kind = NoteKind::On;
    pad.source = NoteSource::Pad;
    pad.frame = 0;
    REQUIRE(router.push(pad));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router, 1) == std::vector<int> {});
    CHECK(retrigFrames(router, 4) == std::vector<int> {6, 16, 26, 36, 46, 56});
    CHECK_FALSE(s.retrig.pending(1));

    // A Choke event of track 4 at frame 30: its repeats before 30 fire, the rest are cancelled.
    NoteEvent choke {};
    choke.track = 4;
    choke.kind = NoteKind::Choke;
    choke.source = NoteSource::Pad;
    choke.frame = 30;
    REQUIRE(router.push(choke));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router, 4) == std::vector<int> {2, 12, 22});
    CHECK(s.retrig.pendingMask() == 0);
}

TEST_CASE("perf.stage: a repeat that chokes another group member cancels that track's later repeats", "[perf][stage][choke]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    router.setChoke(0, 6, 1);
    router.setChoke(0, 7, 1);
    Block b(kFastBpm);
    s.setRetrig(0, 6, 16, 0); // repeats every 10 frames
    s.setRetrig(0, 7, 16, 5); // repeats every 80 frames
    REQUIRE(router.push(stepEvent(7, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    REQUIRE(router.push(stepEvent(6, 0))); // the On cuts track 7 at once
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK_FALSE(s.retrig.pending(7));
    CHECK(s.retrig.pending(6));
    // Track 7 re-armed by a HALF step (no cut of its own): track 6's next repeat (an On of the group) cancels it from
    // the next block on.
    REQUIRE(router.push(stepEvent(7, 63, NoteKind::Half)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK(s.retrig.pending(7)); // armed at 63, after track 6's repeats of this block
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK_FALSE(s.retrig.pending(7));
}

TEST_CASE("perf.stage: STOP, pause and a start edge drop every ratchet; a scene switch cuts at its boundary",
          "[perf][stage]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    Block b(kFastBpm);
    for (int sc = 0; sc < 2; ++sc)
        s.setRetrig(sc, 3, 16, 0);
    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(s.retrig.pending(3));
    Block stopped(kFastBpm, false);
    s.process(stopped.ctx, stopped.timing, router);
    router.process();
    CHECK(s.retrig.pendingMask() == 0);

    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    Block start(kFastBpm);
    start.ctx.startedThisBlock = true;
    s.process(start.ctx, start.timing, router);
    router.process();
    CHECK(retrigFrames(router).empty());
    CHECK(s.retrig.pendingMask() == 0);

    // Scene 0 → 1 with the boundary at frame 32: the old ratchet fires at 6, 16, 26 only.
    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    Block sw(kFastBpm);
    sw.timing.scene = 1;
    sw.timing.boundary.has = true;
    sw.timing.boundary.frame = 32;
    s.process(sw.ctx, sw.timing, router);
    router.process();
    CHECK(retrigFrames(router) == std::vector<int> {6, 16, 26});
    CHECK(s.scene() == 1);
    CHECK(s.retrig.pendingMask() == 0);
}

TEST_CASE("perf.stage: on the sequencer, a step's RETRIGGER CNT lock ratchets it at 1/4 step", "[perf][stage][seq]")
{
    seqtest::Rig rig;
    seq::PerfStage perf;
    perf.setSequencer(&rig.seq);
    rig.perf = &perf;
    auto p = seqtest::pattern(16, 2, {0, 8});
    p.setLock(model::StepLock {0, 2, model::LockSlot::RetriggerCount, 4.0, model::LockChange::Revert});
    rig.setPattern(0, 0, p);
    rig.clock.play();
    rig.runUntilPpq(3.9); // one pass, not the next pass's step 1
    const auto ons = rig.of(NoteKind::On, 2);
    REQUIRE(ons.size() == 5u); // step 0 + 3 repeats, step 8
    const double step = seq::stepSamplesAt(44100.0, 120.0);
    for (int k = 1; k < 4; ++k)
    {
        CHECK(ons[static_cast<std::size_t>(k)].e.source == NoteSource::Retrigger);
        CHECK(ons[static_cast<std::size_t>(k)].frame == static_cast<std::int64_t>(k * step / 4.0 + 0.5));
    }
    CHECK(ons[4].e.source == NoteSource::Sequencer);
    CHECK(rig.of(NoteKind::Off, 2).empty()); // a sample track: ungated
}

namespace
{
// A step of the hand-over tests, in steps from the start, with its own count, speed, velocity and PITCH lock (0 = none).
struct Given
{
    double at;
    NoteKind kind;
    int count, speed, velocity;
    float pitch;
};
struct Played
{
    std::int64_t frame;
    NoteKind kind;
    int velocity;
    float pitch;
    bool operator== (const Played&) const = default;
};
constexpr int kTie1 = 5, kTie2 = 10, kTie4 = 12; // speed indices: repeats 1, 2 and 4 steps apart

// The repeats the stage adds to `steps` in 32 steps at 120 BPM. `rollShape`: the FULL steps' ROLL.
std::vector<Played> repeatsOf(const std::vector<Given>& steps, int rollShape = 0)
{
    constexpr int pitch = static_cast<int>(model::LockSlot::Pitch);
    const double step = seq::stepSamplesAt(44100.0, 120.0);
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    std::vector<Played> out;
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<engine::notes::LockSet> sets(steps.size());
    for (std::int64_t block = 0; block * engine::kBlockFrames < static_cast<std::int64_t>(32 * step); ++block)
    {
        Block b(120.0);
        const auto start = block * engine::kBlockFrames;
        for (std::size_t i = 0; i < steps.size(); ++i)
        {
            const auto& g = steps[i];
            const auto frame = static_cast<std::int64_t>(g.at * step + 1e-6) - start;
            if (frame < 0 || frame >= engine::kBlockFrames)
                continue;
            auto e = stepEvent(3, static_cast<int>(frame), g.kind);
            e.velocity = static_cast<std::uint8_t>(g.velocity);
            values[seq::kLockSlotRetrigCount] = static_cast<float>(g.count);
            values[seq::kLockSlotRetrigSpeed] = static_cast<float>(g.speed);
            values[pitch] = g.pitch;
            sets[i] = {1ull << seq::kLockSlotRetrigCount | 1ull << seq::kLockSlotRetrigSpeed |
                           (g.pitch != 0.0f ? 1ull << pitch : 0ull),
                       values.data(), nullptr};
            e.locks = &sets[i];
            if (g.kind == NoteKind::On)
                e.rollShape = static_cast<std::uint8_t>(rollShape);
            REQUIRE(router.push(e));
        }
        s.process(b.ctx, b.timing, router);
        for (const auto& e : router.pendingEvents())
            if (e.source == NoteSource::Retrigger)
            {
                float v = 0.0f;
                if (e.locks != nullptr)
                    e.locks->get(pitch, v);
                out.push_back({start + e.frame, e.kind, e.velocity, v});
            }
        router.process();
        s.afterRouter(router);
    }
    return out;
}
std::vector<Played> playedAt(std::initializer_list<double> steps, int velocity, float pitch,
                             NoteKind kind = NoteKind::On)
{
    std::vector<Played> out;
    for (const double at : steps)
        out.push_back({static_cast<std::int64_t>(at * seq::stepSamplesAt(44100.0, 120.0) + 0.5), kind, velocity, pitch});
    return out;
}
std::vector<Played> operator+ (std::vector<Played> a, const std::vector<Played>& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
} // namespace

// Each case is a recording of stock 1.60: the times are where its repeats played, a step being 125 ms.
TEST_CASE("perf.stage: a FULL's repeats carry on past HALF and PARAM steps, with that step's count, speed and locks",
          "[perf][stage][carry]")
{
    const auto On = NoteKind::On, Half = NoteKind::Half, Param = NoteKind::LockOnly;
    const Given full {0, On, 4, kTie4, 100, 0.0f}, low {0, On, 4, kTie4, 100, -5.0f};

    // The count starts again, the times stay, the locks are the later step's. A HALF brings its velocity too.
    CHECK(repeatsOf({low, {2, Half, 4, kTie4, 50, 7.0f}}) == playedAt({4, 8, 12, 16}, 50, 7.0f));
    CHECK(repeatsOf({low, {2, Param, 4, kTie4, 50, 7.0f}}) == playedAt({4, 8, 12, 16}, 100, 7.0f));
    CHECK(repeatsOf({low, {2, Param, 4, kTie4, 50, 0.0f}}) == playedAt({4, 8, 12, 16}, 100, 0.0f));
    CHECK(repeatsOf({low, {2, Half, 1, kTie4, 50, 0.0f}}) == playedAt({4}, 50, 0.0f));
    CHECK(repeatsOf({full, {2, Half, 2, kTie4, 50, 0.0f}, {7, Param, 4, kTie4, 50, 7.0f}}) ==
          playedAt({4}, 50, 0.0f) + playedAt({8, 12, 16, 20}, 50, 7.0f));
    // A new speed spaces the repeats after the next one.
    CHECK(repeatsOf({full, {2, Half, 4, kTie1, 100, 0.0f}}) == playedAt({4, 5, 6, 7}, 100, 0.0f));
    const Given eight {0, On, 8, kTie2, 100, 0.0f};
    for (const auto kind : {Half, Param})
        CHECK(repeatsOf({eight, {5, kind, 4, kTie4, 100, 0.0f}}) == playedAt({2, 4, 6, 10, 14, 18}, 100, 0.0f));
    // A step on a repeat comes first: that repeat is its first one, also when it was to be the last.
    CHECK(repeatsOf({low, {4, Param, 4, kTie4, 50, 7.0f}}) == playedAt({4, 8, 12, 16}, 100, 7.0f));
    CHECK(repeatsOf({low, {4, Half, 4, kTie4, 50, 7.0f}}) == playedAt({4, 8, 12, 16}, 50, 7.0f));
    CHECK(repeatsOf({low, {12, Param, 4, kTie4, 50, 7.0f}}) ==
          playedAt({4, 8}, 100, -5.0f) + playedAt({12, 16, 20, 24}, 100, 7.0f));
    const Given fast {0, On, 4, kTie1, 100, 0.0f};
    CHECK(repeatsOf({fast, {1, Param, 4, kTie1, 100, 7.0f}, {2, Param, 4, kTie1, 100, 0.0f},
                     {3, Param, 4, kTie1, 100, 7.0f}, {4, Param, 4, kTie1, 100, 0.0f}}) ==
          playedAt({1}, 100, 7.0f) + playedAt({2}, 100, 0.0f) + playedAt({3}, 100, 7.0f) +
              playedAt({4, 5, 6, 7}, 100, 0.0f));
    // Once they are over, or where the FULL had none, nothing starts them.
    CHECK(repeatsOf({full, {14, Param, 4, kTie4, 100, 0.0f}}) == playedAt({4, 8, 12}, 100, 0.0f));
    CHECK(repeatsOf({{0, On, 1, kTie4, 100, 0.0f}, {2, Param, 4, kTie4, 100, 0.0f}}).empty());
    // A new FULL still takes the track over.
    CHECK(repeatsOf({low, {2, Param, 4, kTie4, 100, 7.0f}, {5, On, 2, kTie1, 90, 0.0f}}) ==
          playedAt({4}, 100, 7.0f) + playedAt({6}, 90, 0.0f));

    // Ours, as before: a HALF that finds no FULL's repeats plays its own, and a shaped roll keeps to its one step.
    CHECK(repeatsOf({{0, On, 1, kTie4, 100, 0.0f}, {2, Half, 3, kTie2, 50, 0.0f}}) == playedAt({4, 6}, 50, 0.0f, Half));
    CHECK(repeatsOf({{0, Half, 3, kTie4, 50, 0.0f}, {2, Param, 4, kTie1, 100, 7.0f}}) == playedAt({4, 8}, 50, 0.0f, Half));
    const auto roll = repeatsOf({{0, On, 4, kTie2, 100, 0.0f}}, base::retrig::Rise4);
    REQUIRE(roll.size() == 3u);
    CHECK(repeatsOf({{0, On, 4, kTie2, 100, 0.0f}, {1, Param, 4, kTie2, 100, 7.0f}}, base::retrig::Rise4) == roll);
    CHECK(repeatsOf({{0, On, 4, kTie2, 100, 0.0f}, {1, Half, 1, kTie2, 100, 7.0f}}, base::retrig::Rise4).empty());
}

TEST_CASE("perf.stage: a repeat that falls on a HALF or PARAM step is that step's at any tempo", "[perf][stage][seq][carry]")
{
    // The step's frame and the repeat's are rounded on their own and can be a frame apart, also across a block's edge.
    // Twice in two bars: a FULL, then a HALF or PARAM on each of the next six steps, COUNT 3 and one step apart.
    struct Heard
    {
        std::int64_t frame;
        int pitch;
    };
    int twice = 0;
    for (const auto trig : {model::Trig::Param, model::Trig::Half})
        for (double bpm = 61.3; bpm < 200.0; bpm += 0.71)
        {
            seqtest::Rig rig;
            rig.clock.bpm = bpm;
            seq::PerfStage perf;
            perf.setSequencer(&rig.seq);
            perf.setRetrig(0, 2, 3, kTie1);
            rig.perf = &perf;
            auto p = seqtest::pattern(32, 2, {1, 19});
            std::vector<int> expected; // the step whose PITCH each repeat has
            for (const int first : {2, 20})
            {
                for (int s = first; s < first + 6; ++s)
                {
                    p.cells[2][static_cast<std::size_t>(s)].trig = trig;
                    p.setLock(model::StepLock {static_cast<std::uint8_t>(s), 2, model::LockSlot::Pitch,
                                               static_cast<double>(s), model::LockChange::Revert});
                    expected.push_back(s);
                }
                expected.insert(expected.end(), 2, first + 5); // COUNT 3: the one on the last step and two more
            }
            rig.setPattern(0, 0, p);
            rig.clock.play();
            std::vector<Heard> heard;
            for (std::size_t seen = 0; rig.clock.ppqAt(rig.clock.block) < 7.99;)
            {
                rig.step();
                for (; seen < rig.hits.size(); ++seen)
                {
                    const auto& h = rig.hits[seen];
                    float v = 0.0f;
                    if (h.e.source != NoteSource::Retrigger)
                        continue;
                    if (h.e.locks != nullptr)
                        h.e.locks->get(static_cast<int>(model::LockSlot::Pitch), v);
                    if (! heard.empty() && h.frame - heard.back().frame <= 2) // the second is the one that sounds
                    {
                        // Within a block the early one waits for its step.
                        CHECK(h.frame / engine::kBlockFrames != heard.back().frame / engine::kBlockFrames);
                        heard.pop_back();
                        ++twice;
                    }
                    heard.push_back({h.frame, static_cast<int>(v)});
                }
            }
            INFO("bpm " << bpm << (trig == model::Trig::Half ? " HALF" : " PARAM"));
            REQUIRE(heard.size() == expected.size());
            for (std::size_t k = 0; k < heard.size(); ++k)
            {
                INFO("repeat " << k);
                const auto step = seqtest::frameOf(0.25 * (k < 8 ? 2.0 + static_cast<double>(k) : 12.0 + static_cast<double>(k)), bpm);
                CHECK(heard[k].pitch == expected[k]);
                CHECK(std::abs(heard[k].frame - step) <= 1);
                if (k % 8 < 6)
                    CHECK(heard[k].frame >= step); // after the step's own event, which a HALF needs
            }
        }
    CHECK(twice > 0); // a repeat did come in the block before its step, and was played again
}

namespace
{
// One block of `s` with `events`: the repeats it plays, as the router's sinks see them.
std::vector<int> repeatsWith(seq::PerfStage& s, engine::notes::NoteRouter& router, int track,
                             std::initializer_list<NoteEvent> events = {})
{
    Block b(kFastBpm);
    for (const auto& e : events)
        REQUIRE(router.push(e));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    return retrigFrames(router, track);
}
} // namespace

TEST_CASE("perf.stage: a run that is choked at its last repeat is not taken up again", "[perf][stage][choke][carry]")
{
    // Track 2's only repeat comes on the last frame of a block, a frame before the HALF or PARAM step it belongs to. A
    // hit of track 1 on that step, which is first in the block, chokes the group: nothing of track 2 plays after it.
    for (const auto source : {NoteSource::Sequencer, NoteSource::Pad})
        for (const auto kind : {NoteKind::LockOnly, NoteKind::Half})
            for (const bool choke : {false, true})
            {
                CAPTURE(source, kind, choke);
                seq::PerfStage s;
                engine::notes::NoteRouter router;
                router.prepare();
                if (choke)
                {
                    router.setChoke(0, 1, 3);
                    router.setChoke(0, 2, 3);
                }
                s.setRetrig(0, 2, 2, kTie1); // one repeat, a step (80 frames) later
                CHECK(repeatsWith(s, router, 2, {stepEvent(2, 47)}).empty());
                REQUIRE(repeatsWith(s, router, 2) == std::vector<int> {63});
                auto hit = stepEvent(1, 0);
                hit.source = source;
                const auto played = repeatsWith(s, router, 2, {hit, stepEvent(2, 0, kind)});
                CHECK(played == (choke ? std::vector<int> {} : std::vector<int> {0}));
                CHECK(s.retrig.carries(2) == ! choke);
            }

    // The same when the hit that chokes is a repeat itself.
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    for (const int t : {1, 2})
        s.setRetrig(0, t, 2, kTie1);
    CHECK(repeatsWith(s, router, 2, {stepEvent(1, 47), stepEvent(2, 47)}).empty());
    router.setChoke(0, 1, 3);
    router.setChoke(0, 2, 3);
    REQUIRE(repeatsWith(s, router, 2) == std::vector<int> {63});
    CHECK_FALSE(s.retrig.carries(2));
    CHECK(repeatsWith(s, router, 2, {stepEvent(2, 0, NoteKind::LockOnly)}).empty());
}

TEST_CASE("perf.stage: steps that repeats do not carry on past: a DECK track's, a chord's with a length, and those "
          "STOP STEPS silences",
          "[perf][stage][carry]")
{
    const auto count = [](engine::notes::NoteRouter& router, std::int32_t gateFrames = 0) {
        seq::PerfStage s;
        s.setRetrig(0, 3, 5, 0); // 10, 20, 30, 40
        auto half = stepEvent(3, 25, NoteKind::Half);
        half.ratchet = 1;
        half.gateFrames = gateFrames;
        auto param = half;
        param.kind = NoteKind::LockOnly;
        const auto param_ = repeatsWith(s, router, 3, {stepEvent(3, 0), param}).size();
        s.retrig.cancelAll();
        return std::pair {param_, repeatsWith(s, router, 3, {stepEvent(3, 0), half}).size()};
    };
    using Counts = std::pair<std::size_t, std::size_t>;
    const Counts carried {3, 3}, alone {4, 2}; // carried: 10, 20 and the step's one; alone: a PARAM does nothing, a HALF ends them
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->prepare(44100.0, engine::kBlockFrames);
    engine::notes::NoteRouter router;
    router.prepare();
    router.attach(nullptr, mixer.get());
    CHECK(count(router) == carried);
    CHECK(count(router, 100) == alone);
    engine::mix::StripParams strip;
    strip.mute = true;
    mixer->setStrip(0, 3, strip, 0);
    CHECK(count(router) == carried); // its steps go on, without a sound
    strip.stopSteps = true;
    mixer->setStrip(0, 3, strip, 0);
    REQUIRE(router.stepsMuted(3));
    CHECK(count(router) == alone);
    mixer->setStrip(0, 3, {}, 0);
    CHECK(count(router) == carried);
    router.setTrackParam(0, 3, engine::notes::TrackField::Type, static_cast<float>(engine::notes::TrackType::Deck));
    CHECK(count(router) == alone);
}

TEST_CASE("perf.stage: ratchets of a gated track pair every note with an Off; a ratchet never overlaps itself",
          "[perf][stage][seq][gate]")
{
    for (const float gateSteps : {0.25f, 1.0f, 4.0f})
        for (const int speed : {2, 4})
        {
            INFO("gate " << gateSteps << " speed " << speed);
            seqtest::Rig rig;
            seq::PerfStage perf;
            perf.setSequencer(&rig.seq);
            rig.perf = &perf;
            rig.seq.setGateSteps(0, 2, gateSteps);
            perf.setRetrig(0, 2, 4, speed);
            rig.setPattern(0, 0, seqtest::pattern(16, 2, {0, 4, 8, 12}));
            rig.clock.play();
            rig.runUntilPpq(8.0);
            rig.clock.stop();
            rig.run(2); // the stop flushes whatever is still pending
            CHECK(rig.seq.pendingOffs() == 0);

            const auto ons = rig.of(NoteKind::On, 2);
            const auto offs = rig.of(NoteKind::Off, 2);
            CHECK(ons.size() >= 16u);
            REQUIRE(ons.size() == offs.size());
            std::map<std::int32_t, std::int64_t> onAt, offAt;
            for (const auto& h : ons)
            {
                REQUIRE(h.e.noteId != engine::notes::kNoNote);
                CHECK(onAt.emplace(h.e.noteId, h.frame).second);
            }
            for (const auto& h : offs)
                CHECK(offAt.emplace(h.e.noteId, h.frame).second);
            CHECK(onAt.size() == offAt.size());
            // Every note of a ratchet ends before (or as) its next repeat starts, and lasts at most its gate.
            const double gateFrames = static_cast<double>(gateSteps) * seq::stepSamplesAt(44100.0, 120.0);
            for (std::size_t i = 0; i < ons.size(); ++i)
            {
                const auto id = ons[i].e.noteId;
                REQUIRE(offAt.count(id) == 1u);
                const auto end = offAt[id];
                CHECK(end > ons[i].frame);
                CHECK(static_cast<double>(end - ons[i].frame) <= gateFrames + 1.0);
                if (i + 1 < ons.size() && ons[i + 1].e.source == NoteSource::Retrigger)
                    CHECK(end <= ons[i + 1].frame); // inside one ratchet (separate steps may overlap, as without it)
            }
        }
}

TEST_CASE("perf.stage: a pad choke cuts a generated burst armed within the same block", "[perf][generative][choke]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    router.setChoke(0, 1, 3);
    router.setChoke(0, 2, 3);
    Block b(kFastBpm);
    auto step = stepEvent(1, 0);
    step.ratchet = 8;
    s.setRetrig(0, 1, 1, 0);
    NoteEvent pad{};
    pad.track = 2;
    pad.velocity = 100;
    pad.kind = NoteKind::On;
    pad.source = NoteSource::Pad;
    pad.frame = 25;
    if (GENERATE(false, true))
    {
        REQUIRE(router.push(pad));
        REQUIRE(router.push(step));
    }
    else
    {
        REQUIRE(router.push(step));
        REQUIRE(router.push(pad));
    }
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK(retrigFrames(router, 1) == std::vector<int>{10, 20});
    CHECK_FALSE(s.retrig.pending(1));
}
