// POLYMETER (engine/seq/SequencerOwnGrid.cpp, model/TrackLoop.h): a track's own loop, rate and RESET on the
// switcher + sequencer + NoteRouter rig. The pattern still ends on its own LENGTH; each own-grid track wraps on its own.
#include "SeqRig.h"

#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <vector>

using namespace seqtest;
using engine::EngineEvent;

namespace
{
std::vector<std::int64_t> onFrames(const Rig& r, int track)
{
    std::vector<std::int64_t> out;
    for (const auto& h : r.of(NoteKind::On, track))
        out.push_back(h.frame);
    return out;
}
std::vector<std::int64_t> framesAt(std::initializer_list<double> ppqs)
{
    std::vector<std::int64_t> out;
    for (const double q : ppqs)
        out.push_back(frameOf(q));
    return out;
}
} // namespace

TEST_CASE("poly: a 12-step loop in a 16-step pattern plays its step 1 again after 12 steps", "[seq][poly]")
{
    Rig r;
    auto p = pattern(16, 0, {0}); // lint-ok: steps
    p.loops.length[0] = 12;       // lint-ok: the loop's steps
    auto q = pattern(16, 1, {0}); // the pattern's own track for comparison
    p.cells[1] = q.cells[1];
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(9.01);
    CHECK(onFrames(r, 0) == framesAt({0.0, 3.0, 6.0, 9.0}));
    CHECK(onFrames(r, 1) == framesAt({0.0, 4.0, 8.0})); // the pattern still ends on its own LENGTH
}

TEST_CASE("poly: default loops play exactly as a pattern without them, whatever the RESET", "[seq][poly]")
{
    const auto run = [](model::PhaseReset reset) {
        Rig r;
        auto p = pattern(12, 2, {0, 3, 5, 11}); // lint-ok: steps
        p.loops.reset = reset;
        r.seq.setSwing(90);
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(13.0);
        return onFrames(r, 2);
    };
    const auto base = run(model::PhaseReset::Free);
    REQUIRE(base.size() == 18); // 4 passes of 3 quarters (4 steps each), then steps 1 and 4 of the fifth
    CHECK(run(model::PhaseReset::Bar1) == base);
    CHECK(run(model::PhaseReset::Pattern) == base);
    CHECK(run(model::PhaseReset::Bars16) == base);
}

TEST_CASE("poly: RATE 1/8 steps every eighth note and wraps after its own loop", "[seq][poly]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 1}); // lint-ok: steps
    p.loops.rate[0] = model::TrackRate::Eighth;
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(8.6);
    CHECK(onFrames(r, 0) == framesAt({0.0, 0.5, 8.0, 8.5})); // 16 steps × 1/8 = 8 quarters, the pattern's pass is 4
}

TEST_CASE("poly: RESET PATTERN starts the loop again at every pass; 1 BAR every 4 quarters of the run", "[seq][poly]")
{
    {
        Rig r;
        auto p = pattern(16, 0, {0}); // lint-ok: steps
        p.loops.length[0] = 12;       // lint-ok: the loop's steps
        p.loops.reset = model::PhaseReset::Pattern;
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(8.01);
        CHECK(onFrames(r, 0) == framesAt({0.0, 3.0, 4.0, 7.0, 8.0}));
    }
    {
        Rig r;
        auto p = pattern(16, 0, {0}); // lint-ok: steps
        p.loops.rate[0] = model::TrackRate::Eighth;
        p.loops.reset = model::PhaseReset::Bar1;
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(8.01);
        CHECK(onFrames(r, 0) == framesAt({0.0, 4.0, 8.0})); // FREE would play 0 and 8 only
    }
}

TEST_CASE("poly: a loop of steps 5–8 plays only those steps; swing and triplets on the track's grid", "[seq][poly]")
{
    {
        Rig r;
        auto p = pattern(16, 0, {0, 4}); // lint-ok: steps
        p.loops.start[0] = 4;
        p.loops.length[0] = 4;
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(2.01);
        CHECK(onFrames(r, 0) == framesAt({0.0, 1.0, 2.0})); // step 5 at every loop start; step 1 never
    }
    {
        Rig r;
        auto p = pattern(16, 0, {0, 1, 2}); // lint-ok: steps
        p.loops.rate[0] = model::TrackRate::Eighth;
        auto t = pattern(16, 1, {0, 1, 2}); // lint-ok: steps
        p.cells[1] = t.cells[1];
        p.loops.rate[1] = model::TrackRate::SixteenthTriplet;
        r.seq.setSwing(150);
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(1.2);
        CHECK(onFrames(r, 0) == framesAt({0.0, 0.5 + 0.25, 1.0}));      // the odd eighth waits half an eighth
        CHECK(onFrames(r, 1) == framesAt({0.0, 1.0 / 6.0, 2.0 / 6.0})); // triplets stay straight
    }
}

TEST_CASE("poly: track and step offsets play across the fast grid's lookaround window", "[seq][poly]")
{
    Rig r;
    auto p = pattern(16, 0, {2, 6}); // lint-ok: steps
    p.cells[0][2].offset = -47; // the furthest OFF SET: 47/48 of a 1/16
    p.cells[0][6].offset = 47;
    p.cells[1][4].trig = model::Trig::Full;
    p.loops.rate[0] = p.loops.rate[1] = model::TrackRate::ThirtySecond;
    p.loops.reset = model::PhaseReset::Pattern;
    r.seq.setTrackOffset(0, 1, -47);
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(4.01);
    constexpr double d = 0.25 / 48; // the 1/48 of a 1/16 that ±47 falls short of a whole 1/16
    CHECK(onFrames(r, 0) == framesAt({d, 1.0 - d, 2.0 + d, 3.0 - d, 4.0 + d}));
    CHECK(onFrames(r, 1) == framesAt({0.25 + d, 2.25 + d}));
}

TEST_CASE("poly: a PATTERN switch starts the new pattern's own loops at the boundary", "[seq][poly]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0})); // lint-ok: steps
    auto p = pattern(16, 1, {0}); // lint-ok: steps
    p.loops.length[1] = 6;        // lint-ok: the loop's steps
    r.setPattern(0, 1, p);
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 1);
    r.runUntilPpq(7.1);
    CHECK(onFrames(r, 1) == framesAt({4.0, 5.5, 7.0}));
    CHECK(r.seq.phaseOrigin() == Catch::Approx(4.0));
}

TEST_CASE("poly: recording on an own-grid track uses its grid; the hit does not sound twice", "[seq][poly][record]")
{
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    p.loops.length[0] = 12;      // lint-ok: the loop's steps
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // Just before PPQ 3.0: the loop's 13th point, its step 1 again (the pattern's grid would say step 12).
    r.runUntilPpq(3.0 - 3 * engine::kBlockFrames * r.clock.ppqPerFrame());
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    r.step({{.pad = 0, .track = 0, .velocity = 0}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 0);
    CHECK(rec[0].offset48 == 0);
    // The message thread writes it; at 3.0 it does not sound a second time, at 6.0 it plays.
    auto written = p;
    written.cells[0][0].trig = model::Trig::Full;
    r.setPattern(0, 0, written);
    r.runUntilPpq(6.1);
    std::vector<std::int64_t> seqOns;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.e.source == NoteSource::Sequencer)
            seqOns.push_back(h.frame);
    CHECK(seqOns == framesAt({6.0}));
}

TEST_CASE("poly: recording snaps to an early pattern reset when it is the nearest grid point", "[seq][poly][record]")
{
    const auto [hit, expected] = GENERATE(table<double, int>({{1.10, 1}, {1.20, 0}}));
    Rig r;
    auto p = pattern(5, 0, {});
    p.loops.rate[0] = model::TrackRate::Quarter;
    p.loops.reset = model::PhaseReset::Pattern;
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(hit);
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == expected); // the last quarter at 1.0, or the next pass's start at 1.25
    CHECK(rec[0].offset48 == 0);
    p.cells[0][expected].trig = model::Trig::Full;
    r.setPattern(0, 0, p);
    r.runUntilPpq(2.52);
    const double next = expected == 0 ? 2.5 : 2.25;
    REQUIRE(r.of(NoteKind::On, 0).size() == 2);
    CHECK(r.of(NoteKind::On, 0).back().frame == frameOf(next));
}

TEST_CASE("poly: unquantized recording can pick a closer swung point across a reset", "[seq][poly][record]")
{
    const auto [reset, length, ppq] = GENERATE(table<model::PhaseReset, int, double>({
        {model::PhaseReset::Free, 16, 1.625}, // lint-ok: steps
        {model::PhaseReset::Pattern, 5, 1.625},
        {model::PhaseReset::Pattern, 5, 1.8}
    }));
    Rig r;
    auto p = pattern(length, 0, {});
    p.loops.rate[0] = model::TrackRate::Quarter;
    p.loops.reset = reset;
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Off);
    r.seq.setSwing(225);
    r.clock.play();
    r.runUntilPpq(ppq);
    const double hit = r.clock.ppqAt(r.clock.block);
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 1); // swung to 1.75, even across the short pattern's reset at 1.25
    constexpr double offsetUnit = engine::seq::Sequencer::kStepPpq / engine::seq::kOffsetsPerStep;
    CHECK(1.75 + rec[0].offset48 * offsetUnit == Catch::Approx(hit).margin(offsetUnit / 2));
}

TEST_CASE("poly: at a slow RATE a note track's hit out of OFF SET's reach belongs to the point before it",
          "[seq][poly][record]")
{
    struct Case
    {
        bool notes;     // a note track: its notes can start steps late
        double before;  // 1/16 notes before the grid point at `point`
        double point;   // quarter notes
        int step;       // recorded there …
        double played;  // … so many 1/16 notes after it
    };
    const auto c = GENERATE(Case {true, 1.5, 2.0, 1, 2.5}, Case {true, 0.9, 2.0, 2, -0.9},
                            Case {true, 1.5, 4.0, 3, 2.5}, // the loop's first step is the next point
                            Case {false, 1.5, 2.0, 2, -1.5});
    CAPTURE(c.notes, c.before, c.point);
    const auto reset = GENERATE(model::PhaseReset::Free, model::PhaseReset::Pattern);
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    p.loops.rate[0] = model::TrackRate::Quarter;
    p.loops.length[0] = 4;
    p.loops.reset = reset;
    r.setPattern(0, 0, p);
    if (c.notes)
        r.seq.setGateSteps(0, 0, 1.0f);
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Off);
    r.clock.play();
    r.runUntilPpq(c.point - c.before * 0.25);
    const double hit = r.clock.ppqAt(r.clock.block);
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == c.step % 4);
    CHECK(static_cast<double>(rec[0].played) ==
          Catch::Approx((hit - c.point) / engine::seq::Sequencer::kStepPpq + (c.played > 0 ? 4 : 0)).margin(0.001));
    CHECK(static_cast<double>(rec[0].played) == Catch::Approx(c.played).margin(0.02));
}

TEST_CASE("poly: hits recorded before the points they land on play (OFF SET late) each sound once", "[seq][poly][record]")
{
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    p.loops.rate[0] = model::TrackRate::ThirtySecond;
    r.setPattern(0, 0, p);
    r.seq.setTrackOffset(0, 0, 47); // 47/48 of a 1/16 late: each recorded point plays that long after its grid time
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    const double early = 3 * engine::kBlockFrames * r.clock.ppqPerFrame();
    for (const double point : {1.0, 1.125, 1.25}) // a roll: each hit lands before the last one's point has played
    {
        r.runUntilPpq(point - early);
        r.step({{.pad = 0, .track = 0, .velocity = 90}});
        r.step({{.pad = 0, .track = 0, .velocity = 0}});
    }
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 3);
    auto written = p; // the message thread writes them before the first one plays
    for (const auto& hit : rec)
    {
        CHECK(hit.offset48 == 0);
        written.cells[0][static_cast<std::size_t>(hit.step)].trig = model::Trig::Full;
    }
    CHECK(rec[0].step == 8);
    CHECK(rec[2].step == 10);
    r.setPattern(0, 0, written);
    r.runUntilPpq(3.6); // the loop (16 × 1/32 = 2 quarters) plays them from 3.0 + 0.25 × 47/48
    std::vector<std::int64_t> seqOns;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.e.source == NoteSource::Sequencer)
            seqOns.push_back(h.frame);
    constexpr double d = 0.25 / 48; // the 1/48 of a 1/16 that +47 falls short of a whole one
    CHECK(seqOns == framesAt({3.25 - d, 3.375 - d, 3.5 - d}));
}

TEST_CASE("poly: two hits on one waiting point keep one place, so the earlier points still sound once",
          "[seq][poly][record]")
{
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    p.loops.rate[0] = model::TrackRate::ThirtySecond;
    r.setPattern(0, 0, p);
    r.seq.setTrackOffset(0, 0, 47);
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // Each point's hits end a block before it; the written pattern is in before the first point plays (at 1.25).
    const double early = 5 * engine::kBlockFrames * r.clock.ppqPerFrame();
    double last = -1.0;
    for (const double point : {1.0, 1.125, 1.125, 1.25, 1.25}) // a flam on the 2nd and the 3rd point
    {
        if (point != last)
            r.runUntilPpq(point - early);
        last = point;
        r.step({{.pad = 0, .track = 0, .velocity = 90}});
        r.step({{.pad = 0, .track = 0, .velocity = 0}});
    }
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 5);
    auto written = p;
    for (const auto& hit : rec)
        written.cells[0][static_cast<std::size_t>(hit.step)].trig = model::Trig::Full;
    CHECK(rec[0].step == 8);
    CHECK(rec[2].step == 9);
    CHECK(rec[4].step == 10);
    r.setPattern(0, 0, written);
    r.runUntilPpq(3.6);
    std::vector<std::int64_t> seqOns;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.e.source == NoteSource::Sequencer)
            seqOns.push_back(h.frame);
    constexpr double d = 0.25 / 48; // the 1/48 of a 1/16 that +47 falls short of a whole one
    CHECK(seqOns == framesAt({3.25 - d, 3.375 - d, 3.5 - d}));
}

TEST_CASE("poly: a 1-step pattern with RESET PATTERN plays a 1/4 track at every pass, whatever the SWING", "[seq][poly]")
{
    const int swing = GENERATE(0, 180, 225);
    CAPTURE(swing);
    Rig r;
    auto p = pattern(1, 0, {0}); // lint-ok: a pattern read from a file (the UI's shortest LENGTH is 4)
    p.loops.rate[0] = model::TrackRate::Quarter;
    p.loops.reset = model::PhaseReset::Pattern;
    r.seq.setSwing(swing);
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(1.01);
    CHECK(onFrames(r, 0) == framesAt({0.0, 0.25, 0.5, 0.75, 1.0})); // the loop starts again at every 1/16 pass
}

TEST_CASE("poly: PAD STARTS SEQ records on the loop's first step", "[seq][poly][record]")
{
    Rig r;
    auto p = pattern(16, 2, {}); // lint-ok: steps
    p.loops.start[2] = 8;
    p.loops.length[2] = 4;
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(true);
    r.seq.setPadStartsSequence(true);
    r.step({{.pad = 2, .track = 2, .velocity = 100}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 8);
    CHECK(r.seq.takeStartRequest());
    auto written = p;
    written.cells[2][8].trig = model::Trig::Full;
    r.setPattern(0, 0, written);
    r.clock.play();
    const auto start = r.clock.block * engine::kBlockFrames;
    r.runUntilPpq(2.1);
    std::vector<std::int64_t> seqOns;
    for (const auto& h : r.of(NoteKind::On, 2))
        if (h.e.source == NoteSource::Sequencer)
            seqOns.push_back(h.frame - start);
    CHECK(seqOns == framesAt({1.0, 2.0})); // not at the start (the live hit sounded it), then every loop
}

TEST_CASE("poly: PAD STARTS SEQ keeps a MIDI key's origin and held length on an own-grid note track",
          "[seq][poly][record]")
{
    Rig r;
    auto p = pattern(16, 2, {}); // lint-ok: steps
    p.loops.start[2] = 8;
    p.loops.length[2] = 4;
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 2, 1.0f); // a note track (MIDI / AS-1 / PLUGIN)
    r.seq.setRecordArmed(true);
    r.seq.setPadStartsSequence(true);
    r.step();
    NoteEvent key {};
    key.kind = NoteKind::On;
    key.source = NoteSource::Midi;
    key.track = 2;
    key.velocity = 90;
    key.semitones = 4;
    key.noteId = 7;
    r.seq.onLiveHit(key, true);
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 8);
    CHECK(rec[0].origin == EngineEvent::kOriginMidi); // the recorder writes its NOTE, not a pad hit
    REQUIRE(r.seq.takeStartRequest());
    r.clock.play();
    r.runUntilPpq(0.75); // three 1/16 steps into the pass
    key.kind = NoteKind::Off;
    key.velocity = 0;
    r.seq.onLiveRelease(key);
    const auto len = r.events.of(EngineEvent::Kind::RecordedLength);
    REQUIRE(len.size() == 1);
    CHECK(len[0].step == 8);
    CHECK(len[0].amount == Catch::Approx(3.0).margin(0.1));
}

TEST_CASE("poly: a track's own grid rolls STEP PROBABILITY where it always did (OFF SET's unit does not move it)",
          "[seq][poly][chance]")
{
    // Pinned: which of 32 points at 1/8 play at 50 % (scene 1, track 1). Each roll hashes its point's place since the
    // start in 1/24 of a 1/16, so projects keep their rolls now that OFF SET counts 1/48.
    auto p = pattern(16, 0, {0, 1, 2, 3}); // lint-ok: steps
    p.loops.length[0] = 4;
    p.loops.rate[0] = model::TrackRate::Eighth;
    Rig r;
    r.setPattern(0, 0, p);
    r.seq.setTrackProbability(0, 0, 50);
    r.clock.play();
    r.runUntilPpq(16.0 - 0.1);
    std::uint32_t played = 0;
    for (const auto f : onFrames(r, 0))
        played |= 1u << std::lround(static_cast<double>(f) / static_cast<double>(frameOf(0.5)));
    CHECK(played == 0x58266f39u); // 16 of the 32
}

TEST_CASE("poly: STEP PROBABILITY, MIDI FX OFF and MIDI FX SHIFT reach a track's own grid", "[seq][poly][chance]")
{
    const auto own = [] {
        auto p = pattern(16, 0, {0, 1, 2, 3}); // lint-ok: steps
        p.loops.length[0] = 4;
        p.loops.rate[0] = model::TrackRate::Eighth;
        return p;
    };
    {
        Rig r;
        r.setPattern(0, 0, own());
        r.seq.setTrackProbability(0, 0, 0);
        r.clock.play();
        r.runUntilPpq(8.1);
        CHECK(onFrames(r, 0).empty()); // 0 %: no point plays
        CHECK(r.seq.chanceSkipped() >= 16);
    }
    {
        Rig r;
        r.setPattern(0, 0, own());
        r.seq.setTrackProbability(0, 0, 50);
        r.clock.play();
        r.runUntilPpq(64.0 - 0.1); // 128 points at 1/8
        const auto n = onFrames(r, 0).size();
        CHECK(n + r.seq.chanceSkipped() == 128);
        CHECK((n > 40 && n < 88)); // each point rolled on its own
    }
    for (const bool off : {false, true})
    {
        CAPTURE(off);
        Rig r;
        r.setPattern(0, 0, own());
        r.seq.setMidiFxOff(0, 0, off ? 1u : 0u);
        r.seq.setEarlyShift(0, -0.5); // a MIDI FX SHIFT of half a step early
        r.clock.play();
        r.runUntilPpq(2.1);
        const auto ons = r.of(NoteKind::On, 0);
        REQUIRE(ons.size() >= 4);
        for (const auto& h : ons)
            CHECK(h.e.dry == off); // MIDI FX OFF: the steps pass the chain by
        // the point at 1/8 (PPQ 0.5) plays half a 1/16 step early unless the pattern's MIDI FX are OFF
        const auto at = framesAt({off ? 0.5 : 0.5 - 0.125})[0];
        const auto frames = onFrames(r, 0);
        CHECK(std::find(frames.begin(), frames.end(), at) != frames.end());
    }
}

TEST_CASE("poly: model::trackloop arithmetic", "[seq][poly]")
{
    namespace tl = model::trackloop;
    CHECK(tl::effectiveLoop(16, 0, 0) == tl::Loop {0, 16});
    CHECK(tl::effectiveLoop(16, 4, 8) == tl::Loop {4, 8});
    CHECK(tl::effectiveLoop(8, 4, 8) == tl::Loop {0, 8}); // a loop past a shortened pattern plays the whole pattern
    CHECK(tl::effectiveLoop(16, 0, 17) == tl::Loop {0, 16});
    CHECK_FALSE(tl::ownGrid(16, tl::effectiveLoop(16, 0, 0), model::TrackRate::Sixteenth));
    CHECK(tl::ownGrid(16, tl::effectiveLoop(16, 0, 12), model::TrackRate::Sixteenth));
    CHECK(tl::ownGrid(16, tl::effectiveLoop(16, 0, 0), model::TrackRate::Quarter));
    CHECK(tl::pointsIn(4.0, 1.0 / 3.0) == 12);
    CHECK(tl::pointsIn(3.0, 0.5) == 6);
    CHECK(tl::pointsIn(0.75, 0.5) == 2); // a partial last step still starts inside the segment
    const auto g = tl::gridOf(16, 0, 12, model::TrackRate::Sixteenth, model::PhaseReset::Free);
    CHECK(tl::stepAt(g, model::PhaseReset::Free, 3.1, 0.0, 0.0) == 0);
    CHECK(tl::stepAt(g, model::PhaseReset::Free, 2.9, 0.0, 0.0) == 11);
    const auto b = tl::gridOf(16, 0, 0, model::TrackRate::Eighth, model::PhaseReset::Bar1);
    CHECK(tl::stepAt(b, model::PhaseReset::Bar1, 4.1, 0.0, 4.0) == 0);
    CHECK(tl::stepAt(b, model::PhaseReset::Bar1, 3.9, 0.0, 0.0) == 7);
}
