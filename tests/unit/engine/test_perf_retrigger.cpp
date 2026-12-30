// RetriggerScheduler on its own (SEQ-030, OQ-09; ported from v1 test_perf_retrigger): repeat k of a step at frame t0
// fires at t0 + round(k · fraction · stepSamples), exactly, across block boundaries, for every count 1–16, all nine
// speeds and the step lengths of 60 / 120 / 300 BPM; a new step cancels; locks are copied; gated repeats are paired.
#include "engine/seq/Retrigger.h"

#include "base/rt/RealtimeContract.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

using engine::notes::LockSet;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using engine::seq::RetriggerScheduler;
using engine::seq::RetrigSpec;
namespace seq = engine::seq;

namespace
{
struct Off
{
    int track;
    std::int32_t id;
    long long at;
};
struct Recorder
{
    std::vector<NoteEvent> events;
    std::vector<long long> abs; // absolute frame
    std::vector<Off> offs;
    long long blockStart = 0;
    std::int32_t nextId = 100;
    Recorder()
    {
        events.reserve(64); // no allocation inside the real-time scope
        abs.reserve(64);
        offs.reserve(64);
    }
    bool push(const NoteEvent& e)
    {
        events.push_back(e);
        abs.push_back(blockStart + e.frame);
        return true;
    }
    std::int32_t newNoteId() { return nextId++; }
    void scheduleOff(int track, std::int32_t id, long long at, bool) { offs.push_back({track, id, at}); }
};
struct Counter
{
    int n = 0;
    bool push(const NoteEvent&) noexcept
    {
        ++n;
        return true;
    }
    std::int32_t newNoteId() noexcept { return 1; }
    void scheduleOff(int, std::int32_t, long long, bool) noexcept {}
};

// Runs blocks until nothing is pending; the recorder gets absolute frames.
void drain(RetriggerScheduler& s, Recorder& r, int maxBlocks = 100000)
{
    for (int b = 0; b < maxBlocks && s.pendingMask() != 0; ++b)
    {
        r.blockStart = s.clock();
        base::rt::ScopedRealtimeThread realtime;
        s.emitBlock(r);
    }
}
} // namespace

TEST_CASE("perf.retrig: the speed table follows seq.retriggerSpeed; the default is 1/4 step", "[perf][retrig]")
{
    constexpr double fractions[] = {1.0 / 8,  1.0 / 6, 1.0 / 4, 1.0 / 3, 1.0 / 2, 1.0, 1.0 / 16,
                                    1.0 / 12, 2.0 / 3, 4.0 / 3, 2.0,     8.0 / 3, 4.0};
    REQUIRE(std::size(fractions) == seq::kRetrigSpeeds);
    for (int i = 0; i < seq::kRetrigSpeeds; ++i)
        CHECK(seq::retrigFraction(i) == fractions[i]);
    CHECK(seq::retrigFraction(seq::kDefaultRetrigSpeed) == 0.25); // SEQ-030: default 1/4 step (M p.40)
    CHECK(seq::stepSamplesAt(44100.0, 120.0) == 5512.5);
    const auto& speed = params::spec(params::ParamId::SeqRetriggerSpeed);
    const auto& count = params::spec(params::ParamId::SeqRetriggerCount);
    CHECK(speed.defaultValue == static_cast<double>(seq::kDefaultRetrigSpeed));
    CHECK(speed.maxValue == static_cast<double>(seq::kRetrigSpeeds - 1));
    CHECK(count.defaultValue == 1.0);
    CHECK(count.maxValue == static_cast<double>(seq::kMaxRetrigCount));
    const auto project = model::newProject();
    CHECK(project->scenes[0].tracks[0].seq.retriggerSpeed == seq::kDefaultRetrigSpeed);
    CHECK(project->scenes[0].tracks[0].seq.retriggerCount == 1);
}

TEST_CASE("perf.retrig: every ratchet onset lands on t0 + round(k * speed * step), counts 1-16, all speeds, 60/120/300 BPM",
          "[perf][retrig]")
{
    const double rate = 44100.0;
    for (const double bpm : {60.0, 120.0, 300.0})
        for (int speed = 0; speed < seq::kRetrigSpeeds; ++speed)
            for (int count = 1; count <= seq::kMaxRetrigCount; ++count)
                for (const int offset : {0, 17, 63})
                {
                    INFO("bpm " << bpm << " speed " << speed << " count " << count << " offset " << offset);
                    RetriggerScheduler s;
                    for (int b = 0; b < 3; ++b) // the step lands in block 3, not at clock 0
                        s.endBlock();
                    const long long t0 = s.clock() + offset;
                    const double step = seq::stepSamplesAt(rate, bpm);
                    Recorder r;
                    s.onStep(5, offset, 99, RetrigSpec {static_cast<std::uint8_t>(count), static_cast<std::uint8_t>(speed)},
                             step);
                    CHECK(s.remaining(5) == (count >= 2 ? count - 1 : 0));
                    drain(s, r);
                    REQUIRE(r.events.size() == static_cast<std::size_t>(count - 1));
                    CHECK(r.offs.empty()); // ungated
                    // Exact: 2 · step is whole at these tempos; k · step / divisor rounded half up.
                    const auto step2 = static_cast<long long>(2.0 * step);
                    REQUIRE(static_cast<double>(step2) == 2.0 * step);
                    const auto fraction = base::retrig::rate(speed);
                    const long long d = fraction.denominator;
                    for (int k = 1; k < count; ++k)
                    {
                        const auto& e = r.events[static_cast<std::size_t>(k - 1)];
                        CHECK(r.abs[static_cast<std::size_t>(k - 1)] == t0 + (k * step2 * fraction.numerator + d) / (2 * d));
                        CHECK(e.track == 5);
                        CHECK(e.velocity == 99);
                        CHECK(e.kind == NoteKind::On);
                        CHECK(e.source == NoteSource::Retrigger);
                        CHECK(e.ducks);
                        CHECK(e.noteId == engine::notes::kNoNote);
                        CHECK(e.locks == nullptr);
                    }
                }
}

TEST_CASE("perf.retrig: swing delays alternate repeats and gates follow the swung hits", "[perf][retrig][swing]")
{
    RetriggerScheduler s;
    const NoteEvent e {.track = 2, .velocity = 100, .kind = NoteKind::On, .frame = 17};
    CHECK(s.onStep(e, {5, 2}, 400.0, 200, 0.75) == 192);
    Recorder r;
    drain(s, r);
    REQUIRE(r.abs == std::vector<long long> {192, 217, 392, 417});
    REQUIRE(r.offs.size() == 4);
    CHECK(r.offs[0].at == 217);
    CHECK(r.offs[1].at == 392);
    CHECK(r.offs[2].at == 417);
    CHECK(r.offs[3].at == 617);
    for (std::size_t i = 0; i < r.offs.size(); ++i)
        CHECK(r.offs[i].id == r.events[i].noteId);

    s.reset();
    r = Recorder {};
    s.onStep(e, {5, 6}, 16.0, 0, 0.75); // one frame per repeat interval
    drain(s, r);
    CHECK(r.abs == std::vector<long long> {18, 19, 20, 21});
}

TEST_CASE("perf.retrig: triplets and shaped rolls keep their own timing with swing on", "[perf][retrig][swing]")
{
    RetriggerScheduler s;
    NoteEvent e {.track = 2, .velocity = 100, .kind = NoteKind::On};
    const auto tripletRate = GENERATE(1, 3, 7, 8, 9, 11);
    CHECK(s.onStep(e, {3, static_cast<std::uint8_t>(tripletRate)}, 1200.0, 0, 0.75) ==
          static_cast<std::int64_t>(1200.0 * seq::retrigFraction(tripletRate)));
    s.reset();
    e.rollShape = base::retrig::Turn;
    s.onStep(e, {4, 2}, 400.0, 0, 0.75);
    Recorder r;
    drain(s, r);
    CHECK(r.abs == std::vector<long long> {114, 209, 287});
}

TEST_CASE("perf.retrig: a new step of the track cancels its pending repeats; other tracks keep theirs", "[perf][retrig]")
{
    RetriggerScheduler s;
    const double step = seq::stepSamplesAt(44100.0, 120.0);
    s.onStep(0, 0, 100, {16, 5}, step); // 15 repeats, one step apart
    s.onStep(1, 0, 100, {4, 5}, step);
    Recorder r;
    for (int b = 0; b < 100; ++b) // ≈ 1.16 steps: one repeat of each
    {
        r.blockStart = s.clock();
        s.emitBlock(r);
    }
    CHECK(r.events.size() == 2u);
    s.onStep(0, 10, 100, {1, 5}, step); // count 1: cancels, schedules nothing
    CHECK_FALSE(s.pending(0));
    CHECK(s.pending(1));
    s.onStep(1, 20, 80, {3, 4}, step); // a new ratchet replaces the old one
    CHECK(s.remaining(1) == 2);
    const long long t0 = s.clock() + 20;
    r = Recorder {};
    drain(s, r);
    REQUIRE(r.events.size() == 2u);
    CHECK(r.abs[0] == t0 + static_cast<long long>(std::floor(0.5 * step + 0.5)));
    CHECK(r.abs[1] == t0 + static_cast<long long>(std::floor(1.0 * step + 0.5)));
    CHECK(r.events[0].velocity == 80);
    s.onStep(2, 0, 100, {8, 0}, step);
    s.cancelAll(); // STOP
    CHECK(s.pendingMask() == 0);
}

TEST_CASE("perf.retrig: HALF ratchets stay HALF, PARAM steps never ratchet; the note offset and key are kept",
          "[perf][retrig]")
{
    RetriggerScheduler s;
    NoteEvent e {};
    e.track = 3;
    e.velocity = 64;
    e.semitones = -5;
    e.key = 48;
    e.kind = NoteKind::Half;
    e.source = NoteSource::Sequencer;
    e.frame = 7;
    CHECK(s.onStep(e, {3, 2}, 1000.0, 0) == 7 + 250);
    Recorder r;
    drain(s, r);
    REQUIRE(r.events.size() == 2u);
    CHECK(r.events[0].kind == NoteKind::Half);
    CHECK(r.events[0].semitones == -5);
    CHECK(r.events[0].key == 48);
    CHECK(r.abs[0] == 7 + 250);
    CHECK(r.abs[1] == 7 + 500);
    e.kind = NoteKind::LockOnly;
    CHECK(s.onStep(e, {8, 2}, 1000.0, 0) == -1);
    CHECK_FALSE(s.pending(3));
}

TEST_CASE("perf.retrig: the step's locks are copied, so repeats outlive the pattern object", "[perf][retrig]")
{
    RetriggerScheduler s;
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int pitch = static_cast<int>(model::LockSlot::Pitch);
    values[static_cast<std::size_t>(pitch)] = 12.0f;
    values[seq::kLockSlotRetrigCount] = 4.0f;
    change[static_cast<std::size_t>(pitch)] = 1; // Hold
    const std::uint64_t mask = (1ull << pitch) | (1ull << seq::kLockSlotRetrigCount);
    const LockSet set {mask, values.data(), change.data()};
    NoteEvent e {};
    e.track = 9;
    e.velocity = 127;
    e.kind = NoteKind::On;
    e.source = NoteSource::Sequencer;
    e.frame = 0;
    e.locks = &set;
    s.onStep(e, {4, 0}, 2000.0, 0);
    values.assign(values.size(), -1.0f); // the pattern object is gone (retired) before the repeats fire
    change.assign(change.size(), 9);
    Recorder r;
    drain(s, r);
    REQUIRE(r.events.size() == 3u);
    for (const auto& ev : r.events)
    {
        REQUIRE(ev.locks != nullptr);
        CHECK(ev.locks->mask == mask);
        float v = 0.0f;
        CHECK(ev.locks->get(pitch, v));
        CHECK(v == 12.0f);
        CHECK(ev.locks->change[pitch] == 1);
        CHECK_FALSE(ev.locks->get(static_cast<int>(model::LockSlot::Pan), v));
    }
}

TEST_CASE("perf.retrig: from a switch on, a step's repeats drop its LATCH locks of the switch's slots; a later switch "
          "does not take that back",
          "[perf][retrig][lockend]")
{
    // A step with VOLUME LATCH and PAN STEP; RETRIGGER CNT 2 at 1 step (200 frames): its repeat at frame 200.
    const int volume = static_cast<int>(model::LockSlot::Volume), pan = static_cast<int>(model::LockSlot::Pan);
    const std::uint64_t slots = (1ull << volume) | (1ull << pan);
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    values[static_cast<std::size_t>(volume)] = 0.5f;
    values[static_cast<std::size_t>(pan)] = 0.25f;
    change[static_cast<std::size_t>(volume)] = 1; // Hold (LATCH)
    const LockSet set {slots, values.data(), change.data()};
    struct Sink
    {
        std::vector<std::uint64_t> masks; // each repeat's lock mask when it was pushed
        bool push(const NoteEvent& e)
        {
            masks.push_back(e.locks != nullptr ? e.locks->mask : 0);
            return true;
        }
        std::int32_t newNoteId() { return 1; }
        void scheduleOff(int, std::int32_t, long long, bool) {}
    };
    const auto step = [&](RetriggerScheduler& s, int frame) {
        NoteEvent e {};
        e.track = 3;
        e.velocity = 100;
        e.kind = NoteKind::On;
        e.source = NoteSource::Sequencer;
        e.frame = static_cast<std::uint8_t>(frame);
        e.locks = &set;
        s.onStep(e, {2, 5}, 200.0, 0);
    };
    // first: the frame of a switch in block 1 (−1: none); second: a switch in block 3 at frame 40, after the repeat
    for (const int first : {-1, 10})
    {
        CAPTURE(first);
        RetriggerScheduler s;
        Sink sink;
        step(s, 0);
        for (int b = 0; b < 6; ++b)
        {
            if (b == 1 && first >= 0)
                s.endLatchesAt(first, slots);
            if (b == 3)
                s.endLatchesAt(40, slots);
            s.emitBlock(sink);
        }
        REQUIRE(sink.masks.size() == 1u);
        CHECK(sink.masks[0] == (first < 0 ? slots : 1ull << pan)); // PAN (STEP) always goes with the repeat
    }
    // A step the old pattern still takes in the switch's block, before the switch: its repeat is past it.
    for (const bool switches : {false, true})
    {
        CAPTURE(switches);
        RetriggerScheduler s;
        Sink sink;
        s.emitBlock(sink);
        if (switches)
            s.endLatchesAt(30, slots);
        step(s, 10);
        for (int b = 0; b < 6; ++b)
            s.emitBlock(sink);
        REQUIRE(sink.masks.size() == 1u);
        CHECK(sink.masks[0] == (switches ? 1ull << pan : slots));
    }
}

TEST_CASE("perf.retrig: repeats keep the locks of slots past 63 (LockSet's second word: the GRAIN knobs)",
          "[perf][retrig][grain]")
{
    RetriggerScheduler s;
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int size = static_cast<int>(model::LockSlot::GrainSize), spread = static_cast<int>(model::LockSlot::GrainSpread);
    REQUIRE(size < LockSet::kWordSlots);
    REQUIRE(spread >= LockSet::kWordSlots);
    values[static_cast<std::size_t>(size)] = 99.0f;
    values[static_cast<std::size_t>(spread)] = 55.0f;
    values[seq::kLockSlotRetrigCount] = 3.0f;
    change[static_cast<std::size_t>(spread)] = 1; // Hold
    LockSet set {0, values.data(), change.data(), 0};
    set.set(size);
    set.set(spread);
    set.set(seq::kLockSlotRetrigCount);
    NoteEvent e {};
    e.track = 2;
    e.velocity = 127;
    e.kind = NoteKind::On;
    e.source = NoteSource::Sequencer;
    e.locks = &set;
    s.onStep(e, {3, 0}, 2000.0, 0);
    values.assign(values.size(), -1.0f);
    change.assign(change.size(), 9);
    Recorder r;
    drain(s, r);
    REQUIRE(r.events.size() == 2u);
    for (const auto& ev : r.events)
    {
        REQUIRE(ev.locks != nullptr);
        CHECK(ev.locks->maskHi == set.maskHi);
        float v = 0.0f;
        CHECK(ev.locks->get(size, v));
        CHECK(v == 99.0f);
        CHECK(ev.locks->get(spread, v));
        CHECK(v == 55.0f);
        CHECK(ev.locks->change[spread] == 1);
        CHECK_FALSE(ev.locks->get(static_cast<int>(model::LockSlot::GrainJitter), v));
    }
}

TEST_CASE("perf.retrig: emitUntil stops before a frame; 16 tracks x 15 repeats in one block, no allocation",
          "[perf][retrig]")
{
    RetriggerScheduler s;
    s.onStep(0, 0, 100, {16, 0}, 16.0); // interval 2 frames
    Recorder r;
    CHECK(s.emitUntil(0, 9, r) == 4); // frames 2, 4, 6, 8
    CHECK(s.nextFrame(0) == 10);
    for (int t = 0; t < engine::kTracks; ++t)
        s.onStep(t, 1, 100, {16, 0}, 32.0); // interval 4: 15 repeats at 5 … 61
    Counter c;
    {
        base::rt::ScopedRealtimeThread realtime;
        CHECK(s.emitBlock(c) == engine::kTracks * 15);
    }
    CHECK(s.pendingMask() == 0);
    // Sub-frame intervals are clamped to one frame (our choice).
    s.onStep(0, 0, 100, {16, 0}, 2.0);
    CHECK(s.emitBlock(c) == 15);
}

TEST_CASE("perf.retrig: a gated step pairs every repeat with an Off at min(gate, next repeat)", "[perf][retrig][gate]")
{
    for (const long long gate : {100LL, 250LL, 1000LL})
    {
        INFO("gate " << gate);
        RetriggerScheduler s;
        NoteEvent e {};
        e.track = 4;
        e.velocity = 90;
        e.kind = NoteKind::On;
        e.source = NoteSource::Sequencer;
        e.frame = 3;
        e.noteId = 7;
        CHECK(s.onStep(e, {4, 2}, 1000.0, gate) == 3 + 250); // repeats at 253, 503, 753
        Recorder r;
        drain(s, r);
        REQUIRE(r.events.size() == 3u);
        REQUIRE(r.offs.size() == 3u);
        for (std::size_t k = 0; k < 3; ++k)
        {
            CHECK(r.events[k].noteId == r.offs[k].id);
            CHECK(r.offs[k].track == 4);
            const long long next = k + 1 < 3 ? r.abs[k + 1] : r.abs[k] + gate;
            CHECK(r.offs[k].at == std::min(r.abs[k] + gate, next));
        }
        CHECK(r.events[0].noteId != r.events[1].noteId);
        CHECK(r.events[1].noteId != r.events[2].noteId);
    }
}
