// engine::seq::Sequencer at stage level (the v1 suite drove the whole engine; its timing, boundary and record cases are
// re-stated here on the switcher + sequencer + NoteRouter rig): sample-exact step frames, swing, offsets across the
// wrap, the pattern switch split, the pre-count, recording (quantise, "recorded this pass", ERASE, PAD STARTS SEQ), and
// v2's paired Offs (LENGTH, its lock, stop flush, heap overflow).
#include "SeqRig.h"

#include "engine/seq/Quantize.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <span>

using namespace seqtest;
using engine::EngineEvent;

TEST_CASE("clip edges advance on silent steps without playing dormant locks", "[plugin-clips][seq]")
{
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: one bar
    model::PluginClip lane;
    lane.pluginId = "test.synth.clap";
    lane.paramId = 1;
    lane.put({0, 0.25, false});
    p.pluginClips.push_back(lane);
    p.setLock({.step = 0, .track = 0, .slot = model::LockSlot::Volume, .value = 30});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.run(1);
    REQUIRE(r.seq.clips(0).count == 1);
    CHECK(r.seq.clips(0).edges[0].play);
    CHECK(r.seq.clips(0).edges[0].frame == 0);
    CHECK(r.seq.clips(0).edges[0].step == 0);
    r.run(5512 / engine::kBlockFrames);
    REQUIRE(r.seq.clips(0).count == 1);
    CHECK(r.seq.clips(0).edges[0].step == 1);
    CHECK(r.of(NoteKind::On).empty());
    CHECK(r.of(NoteKind::LockOnly).empty());
}

TEST_CASE("seq.timing: a 16-step FULL pattern at 120 BPM / 44.1 kHz fires step n on frame ⌊n × 5512.5⌋, once",
          "[seq]")
{
    Rig r;
    std::initializer_list<int> all {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    r.setPattern(0, 0, pattern(16, 3, all)); // lint-ok: 16 steps
    r.clock.play();
    r.runUntilPpq(8.0 + 0.01); // two passes and step 1 of the third
    const auto ons = r.of(NoteKind::On, 3);
    REQUIRE(ons.size() == 33);
    for (std::size_t i = 0; i < ons.size(); ++i)
    {
        INFO("step " << i);
        CHECK(ons[i].frame == frameOf(static_cast<double>(i) * 0.25));
        CHECK(ons[i].e.source == NoteSource::Sequencer);
        CHECK(ons[i].e.velocity == 100);
        CHECK(ons[i].e.ducks);
    }
    CHECK(r.of(NoteKind::Off).empty()); // a sample track has no gate: no Offs
}

TEST_CASE("seq.timing: steps 64, 65 and 128 play on time and an eight-bar pattern wraps to step 1", "[seq]")
{
    Rig r;
    auto p = pattern(128, 0, {0, 63, 64, 127});
    p.setLock({.step = 127, .track = 0, .slot = model::LockSlot::Volume, .value = 93.0});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(32.02);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 5);
    const std::array<double, 5> ppq {0.0, 15.75, 16.0, 31.75, 32.0};
    for (std::size_t i = 0; i < ppq.size(); ++i)
        CHECK(ons[i].frame == frameOf(ppq[i]));
    REQUIRE(ons[3].e.locks != nullptr);
    float volume = 0;
    CHECK(ons[3].e.locks->get(static_cast<int>(model::LockSlot::Volume), volume));
    CHECK(volume == 93.0f);
    CHECK(r.seq.playStep() == 0);
}

TEST_CASE("seq.frozen: a frozen track's print starts on every downbeat of a pattern with no steps", "[seq][frozen]")
{
    Rig r;
    engine::seq::PrintRegions prints {};
    prints[2] = {.start = 0, .length = 88200, .tempo = 120.0f}; // one pass: 4 beats at 120 BPM
    const auto* d = engine::seq::buildPattern(pattern(16, 0, {}), base::kStepsPerPattern, 1u << 2, prints); // lint-ok: 16 steps
    r.owned.push_back(d);
    r.seq.install(0, 0, d);
    r.sw.setPatternLength(0, 0, 16); // lint-ok: 16 steps
    r.clock.play();
    std::vector<std::int64_t> starts;
    while (r.clock.ppqAt(r.clock.block) < 8.0 + 0.01)
    {
        r.step();
        for (const auto& ps : r.seq.printStarts())
        {
            CHECK(ps.track == 2);
            CHECK(ps.start == 0);
            CHECK(ps.length == 88200);
            CHECK(ps.offset == 0);
            starts.push_back(r.lastBlockStart + ps.frame);
        }
    }
    CHECK(r.hits.empty()); // no steps: no notes
    REQUIRE(starts.size() == 3);
    for (std::size_t i = 0; i < starts.size(); ++i)
        CHECK(starts[i] == frameOf(4.0 * static_cast<double>(i)));
}

TEST_CASE("seq.top: a pattern's top is reported on its every downbeat, steps or none, and where a switch lands; a "
          "pass of the same run wraps, a CONTINUE landing is mid-pass",
          "[seq][frozen]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));  // lint-ok: 16 steps, none set
    r.setPattern(0, 1, pattern(16, 1, {0})); // lint-ok: steps
    r.clock.play();
    std::vector<std::int64_t> tops;
    std::vector<bool> wraps, midPasses;
    const auto until = [&](double ppq)
    {
        while (r.clock.ppqAt(r.clock.block) < ppq)
        {
            r.step();
            if (const auto top = r.seq.top(); top.frame >= 0)
            {
                const auto at = r.lastBlockStart + top.frame;
                CHECK(at == frameOf(top.ppq));
                tops.push_back(at);
                wraps.push_back(top.wrap);
                midPasses.push_back(top.midPass);
            }
        }
    };
    until(8.01);
    r.sw.request(0, 1); // at the pass end: pattern 2 from its top
    until(16.5);
    r.sw.setUnit(model::QuantizeUnit::Beat);
    r.sw.setContinue(true);
    r.sw.request(0, 0); // on the next beat, CONTINUE: pattern 1 in the middle of its pass
    until(20.01);
    const std::vector<std::int64_t> expected {frameOf(0.0),  frameOf(4.0),  frameOf(8.0), frameOf(12.0),
                                              frameOf(16.0), frameOf(17.0), frameOf(20.0)};
    CHECK(tops == expected);
    const std::vector<bool> wrapped {false, true, true, false, true, false, true}; // PLAY, the switches: no
    CHECK(wraps == wrapped);
    const std::vector<bool> midPass {false, false, false, false, false, true, false}; // RESTART's starts a pass
    CHECK(midPasses == midPass);
}

TEST_CASE("seq.stock zero lock: preview the fade across a block without playing the step early", "[seq]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 1});
    p.setLock({1, 0, model::LockSlot::Velocity, 0.0});
    if (GENERATE(false, true))
        p.loops.length[0] = 8; // The same hit on a track with its own grid.
    const int skip = GENERATE(0, 1, 2);
    if (skip == 1)
        p.setLock({1, 0, model::LockSlot::Probability, 0.0});
    if (skip == 2)
        p.setLock({1, 0, model::LockSlot::Condition, 2.0});
    r.setPattern(0, 0, p);
    r.clock.play();

    constexpr int hit = 5512;
    constexpr int fade = hit - 43;
    r.run(fade / engine::kBlockFrames + 1);
    const auto hints = r.seq.zeroLockFades();
    REQUIRE(hints.size() == (skip ? 0u : 1u));
    if (! skip)
    {
        CHECK(hints.front().track == 0);
        CHECK(r.lastBlockStart + hints.front().frame == fade);
    }
    REQUIRE(r.of(NoteKind::On, 0).size() == 1);
    r.step();
    CHECK(r.seq.zeroLockFades().empty());
    const auto hits = r.of(NoteKind::On, 0);
    REQUIRE(hits.size() == (skip ? 1u : 2u));
    if (! skip)
        CHECK(hits.back().frame == hit);
}

TEST_CASE("seq.stock zero lock: the upcoming pattern switch excludes the old pattern from lookahead", "[seq]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 1});
    p.setLock({1, 0, model::LockSlot::Velocity, 0.0});
    r.setPattern(0, 0, p);
    r.setPattern(0, 1, pattern(16, 0, {0}));
    r.sw.setUnit(engine::seq::SwitchUnit::Step);
    r.clock.play();
    r.step();
    r.sw.request(0, 1);
    r.run((5512 - 43) / engine::kBlockFrames);
    CHECK(r.seq.zeroLockFades().empty());
    r.step();
    const auto hits = r.of(NoteKind::On, 0);
    REQUIRE(hits.size() == 2);
    CHECK(hits.back().frame == 5512);
    CHECK(hits.back().e.locks == nullptr);
}

TEST_CASE("seq.timing: swing 150 % delays the even steps by half a step, 225 % by three quarters; 0 is straight",
          "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 1, 2, 3})); // lint-ok: steps
    r.seq.setSwing(150); // the unit's %: swing / 300 of a step
    CHECK(r.seq.swing() == 0.5f);
    r.clock.play();
    r.runUntilPpq(1.1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(0.25 + 0.125));
    CHECK(ons[2].frame == frameOf(0.5));
    CHECK(ons[3].frame == frameOf(0.75 + 0.125));
    r.seq.setSwing(100); // the unit's most: a third of a step
    CHECK(r.seq.swing() == Catch::Approx(1.0 / 3.0));
    r.seq.setSwing(300); // clamped to 225 %
    CHECK(r.seq.swing() == 0.75f);
    r.seq.setSwing(-5);
    CHECK(r.seq.swing() == 0.0f);
}

TEST_CASE("seq.timing: a stock project's SWING 52 % plays the even steps 52/300 of a step late, not 0.52 of a step",
          "[seq]")
{
    // The bug report's groove: an offbeat pattern at the stock unit's SWING 52 %. Release 0.0.6 counted SWING in % of
    // a step and played it 0.52 step late; the unit plays it 52 / 300 = 0.173 step late (stock 1.60, observed).
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {1, 3, 5, 7})); // lint-ok: steps (the offbeat 16ths)
    r.seq.setSwing(52);
    r.clock.play();
    r.runUntilPpq(2.1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 4);
    for (int i = 0; i < 4; ++i)
    {
        const double step = 1 + 2 * i; // lint-ok: steps
        CAPTURE(i);
        CHECK(ons[static_cast<std::size_t>(i)].frame == frameOf((step + 52.0 / 300.0) * 0.25));
        CHECK(ons[static_cast<std::size_t>(i)].frame != frameOf((step + 0.52) * 0.25));
    }
}

TEST_CASE("seq.timing: OFF SET −47/48 on step 1 fires at the end of the previous pass, never before the first",
          "[seq]")
{
    Rig r;
    auto p = pattern(8, 1, {0});
    p.setLock({.step = 0, .track = 1, .slot = model::LockSlot::Offset, .value = -47.0});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(6.0 + 0.01); // 3 passes of 2 quarters
    const auto ons = r.of(NoteKind::On, 1);
    REQUIRE(ons.size() == 3); // the first pass's step 1 would be at −0.25 × 47/48: nothing fires
    CHECK(ons[0].frame == frameOf(2.0 - 0.25 * 47 / 48));
    CHECK(ons[1].frame == frameOf(4.0 - 0.25 * 47 / 48));
    CHECK(ons[2].frame == frameOf(6.0 - 0.25 * 47 / 48));
    // The track's OFF SET applies to steps without their own; a cell's micro timing is its own.
    Rig t;
    auto q = pattern(16, 2, {4, 8}); // lint-ok: steps
    q.cells[2][8].offset = 25; // 1/48 step a unit: odd values play between the 1/24 ticks
    t.setPattern(0, 0, q);
    t.seq.setTrackOffset(0, 2, 7);
    t.clock.play();
    t.runUntilPpq(3.0);
    const auto ons2 = t.of(NoteKind::On, 2);
    REQUIRE(ons2.size() == 2);
    CHECK(ons2[0].frame == frameOf(1.0 + 0.25 * 7 / 48));
    CHECK(ons2[1].frame == frameOf(2.0 + 0.25 * 25 / 48));
}

TEST_CASE("seq.timing: an 8-step pattern wraps after 8 steps; STOP rewinds to step 1", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(8, 0, {0, 7}));
    r.clock.play();
    r.runUntilPpq(4.01);
    auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 5);
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(r.seq.playStep() == 0);
    r.clock.stop();
    r.run(4);
    r.hits.clear();
    r.clock.play();
    const auto start = r.clock.block * engine::kBlockFrames;
    r.run(2);
    ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 1);
    CHECK(ons[0].frame == start); // step 1 on the start frame
}

TEST_CASE("seq.switch: a PATTERN switch plays the old pattern before the boundary and the new one from it", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 15})); // lint-ok: steps
    r.setPattern(0, 1, pattern(16, 1, {0, 1}));  // lint-ok: steps
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 1);
    r.runUntilPpq(4.6);
    const auto old = r.of(NoteKind::On, 0);
    const auto now = r.of(NoteKind::On, 1);
    REQUIRE(old.size() == 2); // steps 1 and 16 of the first pass
    CHECK(old[1].frame == frameOf(3.75));
    REQUIRE(now.size() == 2);
    CHECK(now[0].frame == frameOf(4.0)); // the new pattern's step 1 on the boundary frame
    CHECK(now[1].frame == frameOf(4.25));
}

TEST_CASE("seq.switch: a run plays from its boundary (CONTINUE too) or its start, never from the count-in", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0})); // lint-ok: steps
    r.setPattern(0, 1, pattern(16, 1, {0})); // lint-ok: steps
    r.sw.setUnit(model::QuantizeUnit::Beat);
    r.sw.setContinue(true);
    r.clock.play(-4.0);
    r.clock.preCount = true;
    r.runUntilPpq(-2.0);
    CHECK(r.seq.runStart() == Catch::Approx(0.0).margin(1e-9));
    r.clock.preCount = false;
    r.runUntilPpq(0.5);
    CHECK(r.seq.runStart() == Catch::Approx(0.0).margin(1e-9));
    r.sw.request(0, 1);
    r.runUntilPpq(1.5);
    // CONTINUE: pattern 2's pass began at 0 (its step 5 on the boundary); its run plays from quarter 1.
    CHECK(r.timing.patternStartPpq == Catch::Approx(0.0).margin(1e-9));
    CHECK(r.seq.runStart() == Catch::Approx(1.0));
    r.runUntilPpq(4.5); // its next pass: the same run
    CHECK(r.timing.patternStartPpq == Catch::Approx(4.0));
    CHECK(r.seq.runStart() == Catch::Approx(1.0));
    r.clock.stop();
    r.run(2);
    r.clock.play(6.0); // a start in the middle of a pass
    r.run(1);
    CHECK(r.timing.patternStartPpq == Catch::Approx(4.0));
    CHECK(r.seq.runStart() == Catch::Approx(6.0));
}

TEST_CASE("seq.precount: the count-in plays no pattern; step 1 sounds on PPQ 0", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 4})); // lint-ok: steps
    r.clock.play(-4.0);
    r.clock.preCount = true;
    r.runUntilPpq(-0.01);
    CHECK(r.hits.empty());
    r.clock.preCount = false;
    r.runUntilPpq(1.1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].frame == frameOf(4.0)); // the clock started at −4
}

TEST_CASE("seq.locks: the cell's LockSet travels with the step; PARAM steps are LockOnly and do not duck", "[seq]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 2}); // lint-ok: steps
    p.cells[0][2].trig = model::Trig::Param;
    p.setLock({.step = 2, .track = 0, .slot = model::LockSlot::Pitch, .value = 7.0});
    p.cells[0][4].trig = model::Trig::Half;
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(1.1);
    REQUIRE(r.hits.size() == 3);
    CHECK(r.hits[0].e.locks == nullptr);
    CHECK(r.hits[1].e.kind == NoteKind::LockOnly);
    CHECK_FALSE(r.hits[1].e.ducks);
    float v = 0;
    REQUIRE(r.hits[1].e.locks != nullptr);
    CHECK(r.hits[1].e.locks->get(static_cast<int>(model::LockSlot::Pitch), v));
    CHECK(v == 7.0f);
    CHECK(r.hits[2].e.kind == NoteKind::Half);
    CHECK(r.hits[2].e.ducks);
}

TEST_CASE("seq.record: STEP quantise stores the nearest step; a hit before its step keeps it from sounding twice",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // A pad hit at the block that starts just before step 5 (PPQ 1.0): quantised onto step 5.
    r.runUntilPpq(1.0 - 3 * engine::kBlockFrames * r.clock.ppqPerFrame());
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    r.step({{.pad = 0, .track = 0, .velocity = 0}});
    auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].track == 0);
    CHECK(rec[0].step == 4);
    CHECK(rec[0].offset48 == 0);
    CHECK(rec[0].plays == 0.0f); // on the line, and where it was played
    CHECK(rec[0].played == Catch::Approx((r.clock.ppqAt(r.clock.block - 2) - 1.0) / 0.25).margin(0.0001));
    CHECK(rec[0].value == 90);
    CHECK_FALSE(rec[0].pitched);
    CHECK(r.seq.recordedThisPass(0)[4]);
    // The message thread writes the step; the new pattern object arrives before step 5 plays: it does not sound now.
    r.setPattern(0, 0, pattern(16, 0, {4})); // lint-ok: steps
    r.runUntilPpq(1.5);
    CHECK(r.of(NoteKind::On, 0).size() == 1); // the live hit only
    // … but it does on the next pass.
    r.runUntilPpq(5.5);
    CHECK(r.of(NoteKind::On, 0).size() == 2);
    // OFF stores the exact timing; nothing is recorded while not armed.
    r.events.events.clear();
    r.seq.setRecordQuantize(model::QuantizeUnit::Off);
    r.runUntilPpq(6.1);
    r.step({{.pad = 1, .track = 1, .velocity = 80}});
    rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    const double pos = (r.clock.ppqAt(r.clock.block - 1) - 4.0) / 0.25;
    CHECK(rec[0].step == static_cast<int>(std::floor(pos + 0.5)));
    CHECK(rec[0].offset48 == static_cast<int>(std::lround((pos - rec[0].step) * 48)));
    CHECK(rec[0].played == Catch::Approx(pos - rec[0].step).margin(0.0001)); // exact, not in 1/48 steps
    CHECK(rec[0].plays == rec[0].played);
    r.seq.setRecordArmed(false);
    r.events.events.clear();
    r.step({{.pad = 1, .track = 1, .velocity = 80}});
    CHECK(r.events.events.empty());
}

TEST_CASE("seq.record: heldNotes reports a held recorded key on a note track until its release", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setGateSteps(0, 2, 1.0f);         // track 2 is a note track (a sample track has no gate)
    r.seq.setRecordArmed(true);
    std::array<engine::seq::HeldNote, 4> held;
    const auto count = [&] { return r.seq.heldNotes(0, 0, held); };
    CHECK(count() == 0);
    r.clock.play();
    r.runUntilPpq(0.1);
    NoteEvent pad {};
    pad.kind = NoteKind::On;
    pad.source = NoteSource::Pad;
    pad.track = 2;
    pad.velocity = 90;
    pad.key = 64;
    pad.noteId = 11;
    r.seq.onLiveHit(pad, false);
    REQUIRE(count() == 1);
    CHECK(held[0].track == 2);
    CHECK(held[0].step == 0);
    CHECK(held[0].onPpq == Catch::Approx(0.1).margin(0.02));
    CHECK(r.seq.heldNotes(0, 1, held) == 0); // another pattern's roll shows nothing
    r.runUntilPpq(0.5);
    CHECK(count() == 1); // still held across blocks
    pad.kind = NoteKind::Off;
    pad.velocity = 0;
    r.seq.onLiveRelease(pad);
    CHECK(count() == 0); // the release ends the growing note and records its length
    CHECK(r.events.of(EngineEvent::Kind::RecordedLength).size() == 1);

    // A sample track (no gate) never holds a recorded key for the roll; REC off and STOP clear a held one too.
    NoteEvent sample = pad;
    sample.kind = NoteKind::On;
    sample.velocity = 90;
    sample.track = 0;
    sample.noteId = 12;
    r.seq.onLiveHit(sample, false);
    CHECK(count() == 0);
    sample.track = 2;
    sample.noteId = 13;
    r.seq.onLiveHit(sample, false);
    REQUIRE(count() == 1);
    r.seq.setRecordArmed(false);
    CHECK(count() == 0);
    r.seq.setRecordArmed(true);
    r.seq.onLiveHit(sample, false);
    REQUIRE(count() == 1);
    r.clock.stop();
    r.run(1);
    CHECK(count() == 0); // STOP ends the take's held keys
}

TEST_CASE("seq.record: heldNotes reports every held key of a chord, each until its own release",
          "[seq][record][chord-notes]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setGateSteps(0, 2, 1.0f);
    r.seq.setGateSteps(0, 3, 1.0f);
    r.seq.setRecordArmed(true);
    r.clock.play();
    const auto press = [&](double ppq, int track, int key, int id) {
        r.runUntilPpq(ppq);
        NoteEvent e {};
        e.kind = NoteKind::On;
        e.source = NoteSource::Pad;
        e.track = static_cast<std::uint8_t>(track);
        e.velocity = 90;
        e.key = static_cast<std::uint8_t>(key);
        e.semitones = static_cast<std::int8_t>(key - 60);
        e.noteId = id;
        r.seq.onLiveHit(e, true);
        return e;
    };
    auto first = press(0.10, 2, 60, 11);
    auto second = press(0.11, 2, 64, 12); // the same step: a chord
    (void)press(1.0, 3, 67, 13);          // another track, while the chord is held
    auto later = press(1.5, 2, 72, 14);   // the chord's track again, a later step
    std::array<engine::seq::HeldNote, 8> held;
    REQUIRE(r.seq.heldNotes(0, 0, held) == 4);
    CHECK(held[0].track == 2);
    CHECK(held[0].step == 0);
    CHECK(held[0].pitched);
    CHECK(held[0].semitones == 0);
    CHECK(held[0].onPpq == Catch::Approx(0.10).margin(0.005));
    CHECK(held[1].track == 2);
    CHECK(held[1].step == 0);
    CHECK(held[1].semitones == 4);
    CHECK(held[1].onPpq == Catch::Approx(0.11).margin(0.005));
    CHECK(held[2].track == 3);
    CHECK(held[2].step == 4);
    CHECK(held[3].track == 2);
    CHECK(held[3].step == 6);
    CHECK(r.seq.heldNotes(0, 0, std::span(held).first(2)) == 2); // never past the caller's room
    for (auto* e : {&second, &later})
    {
        e->kind = NoteKind::Off;
        r.seq.onLiveRelease(*e);
    }
    REQUIRE(r.seq.heldNotes(0, 0, held) == 2);
    CHECK(held[0].semitones == 0); // the chord's first key goes on
    const auto lengths = r.events.of(EngineEvent::Kind::RecordedLength); // each release names its key
    REQUIRE(lengths.size() == 2);
    CHECK(lengths[0].pitched);
    CHECK(lengths[0].semitones == 4);
    CHECK(lengths[1].semitones == 12);
    // The same key again on the step, from another source: one note, from its first press.
    first.noteId = 15;
    first.source = NoteSource::Midi;
    r.runUntilPpq(4.02);
    r.seq.onLiveHit(first, true);
    first.noteId = 16;
    first.source = NoteSource::Pad;
    r.runUntilPpq(4.04);
    r.seq.onLiveHit(first, true);
    REQUIRE(r.seq.heldNotes(0, 0, held) == 2);
    CHECK(held[0].onPpq == Catch::Approx(0.10).margin(0.005));
}

TEST_CASE("seq.record: a SLICE-mode pad hit records the slice it played; other hits record none", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setPadStartsSequence(true);
    r.step();
    float values[model::kLockSlotCount] {};
    values[static_cast<int>(model::LockSlot::Slice)] = 9.0f; // slice 10 (voice/SlicePadLocks.h)
    const engine::notes::LockSet slice {std::uint64_t {1} << static_cast<int>(model::LockSlot::Slice), values, nullptr};
    NoteEvent pad {};
    pad.kind = NoteKind::On;
    pad.source = NoteSource::Pad;
    pad.track = 3;
    pad.velocity = 100;
    pad.locks = &slice;
    r.seq.onLiveHit(pad, false);
    pad.locks = nullptr; // a PLAY-mode pad
    pad.track = 4;
    r.seq.onLiveHit(pad, false);
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 2);
    CHECK(rec[0].track == 3);
    CHECK(rec[0].slice == 9);
    CHECK_FALSE(rec[0].pitched);
    CHECK(rec[1].track == 4);
    CHECK(rec[1].slice == -1);
}

TEST_CASE("seq.record: the grid of every PAD QUANTIZE unit", "[seq][record]")
{
    using engine::seq::gridIn48ths;
    using engine::seq::quantizeHit;
    using model::QuantizeUnit;
    CHECK(gridIn48ths(QuantizeUnit::Off, 16) == 1);    // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::Step, 16) == 48);  // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::Beat, 16) == 192); // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::Bar, 16) == 768);  // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::Pattern, 12) == 576);
    CHECK(gridIn48ths(QuantizeUnit::ThirtySecond, 16) == 24);     // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::SixteenthTriplet, 16) == 32); // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::EighthTriplet, 16) == 64);    // lint-ok: length
    CHECK(gridIn48ths(QuantizeUnit::Eighth, 16) == 96);           // lint-ok: length
    auto q = quantizeHit(5.4, 16, 48, 0.0); // lint-ok: length
    CHECK((q.step == 5 && q.offset48 == 0 && ! q.wrapped));
    q = quantizeHit(5.4, 16, 192, 0.0); // BEAT: step 5 → step 4 (beat 2) // lint-ok: length
    CHECK((q.step == 4 && q.offset48 == 0));
    q = quantizeHit(15.7, 16, 48, 0.0); // the next pass's step 1 // lint-ok: length
    CHECK((q.step == 0 && q.wrapped));
    q = quantizeHit(5.4, 16, 32, 0.0); // 1/16T: 5.4 steps → 5 + 16/48 // lint-ok: length
    CHECK((q.step == 5 && q.offset48 == 16));
    q = quantizeHit(3.3, 8, 1, 0.5); // OFF on a swung step: compensated
    CHECK((q.step == 3 && q.offset48 == static_cast<int>(std::lround((3.3 - 3 - 0.5) * 48))));
    CHECK(q.offset48 == -10); // 1/48 step a unit
    q = quantizeHit(4.6, 8, 1, 0.75); // OFF, the full swing: 1.15 steps before step 6, at most 47/48 // lint-ok: length
    CHECK((q.step == 5 && q.offset48 == -47));
}

TEST_CASE("seq.record: a partial last interval snaps to the nearer line or the loop start", "[seq][record][timing-correct]")
{
    // Five sixteenths end halfway through an eighth. The next pass starts a fresh grid.
    const auto before = engine::seq::quantizeHit(4.49, 5, 96, 0);
    CHECK_FALSE(before.wrapped);
    CHECK(before.step == 4);
    CHECK(before.offset48 == 0);
    for (const int grid : {96, 64, 32}) // 1/8, 1/8T, 1/16T
    {
        const auto end = engine::seq::quantizeHit(4.9, 5, grid, 0);
        CHECK(end.wrapped);
        CHECK(end.step == 0);
        CHECK(end.offset48 == 0);
    }
}

TEST_CASE("seq.record: ERASE held removes the track's triggers as the playhead passes", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 5, {0, 4, 8})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.setErase(5, true);
    r.runUntilPpq(2.5);
    r.seq.setErase(5, false);
    r.runUntilPpq(3.9);
    CHECK(r.of(NoteKind::On, 5).size() == 1); // step 1 only
    const auto erased = r.events.of(EngineEvent::Kind::ErasedStep);
    REQUIRE(erased.size() == 2);
    CHECK(erased[0].step == 4);
    CHECK(erased[1].step == 8);
}

TEST_CASE("seq.record: PAD STARTS SEQ — the first hit while stopped and armed is step 1 and starts the transport",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.step({{.pad = 2, .track = 2, .velocity = 100}});
    CHECK(r.events.events.empty()); // off by default
    CHECK_FALSE(r.seq.takeStartRequest());
    r.seq.setPadStartsSequence(true);
    r.step({{.pad = 2, .track = 2, .velocity = 100}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 0);
    CHECK(r.seq.takeStartRequest());
    CHECK_FALSE(r.seq.takeStartRequest());
    // Step 1 does not sound a second time when the pass starts, though the pattern now holds it.
    r.setPattern(0, 0, pattern(16, 2, {0})); // lint-ok: steps
    r.clock.play();
    r.run(4);
    for (const auto& h : r.of(NoteKind::On, 2))
        CHECK(h.e.source == NoteSource::Pad); // the two live hits; no sequencer step
}

TEST_CASE("seq.record: disarming before a corrected hit keeps just the live strike until the next loop",
          "[seq][record][timing-correct]")
{
    const bool own = GENERATE(false, true);
    const bool wrap = GENERATE(false, true);
    INFO("own grid " << own << " wrap " << wrap);
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    if (own)
        p.loops.length[0] = 12;
    const double loop = own ? 3.0 : 4.0;
    const double target = wrap ? loop : 1.0;
    const int step = wrap ? 0 : 4;
    r.setPattern(0, 0, p);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.seq.setRecordArmed(true);
    r.clock.play();
    r.runUntilPpq(target - 0.1); // 50 ms early at 120 BPM
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    REQUIRE(r.hits.size() == 1);
    CHECK(r.hits.front().frame == r.lastBlockStart);
    CHECK(r.hits.front().e.source == NoteSource::Pad);
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    REQUIRE(rec.front().step == step);
    CHECK(rec.front().offset48 == 0);
    r.step({{.pad = 0, .track = 0, .velocity = 0}});
    p.cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(false); // playback continues
    r.runUntilPpq(target + 0.1);
    CHECK(r.of(NoteKind::On).size() == 1);
    r.runUntilPpq(target + loop + 0.1);
    const auto ons = r.of(NoteKind::On);
    REQUIRE(ons.size() == 2);
    CHECK(ons.back().e.source == NoteSource::Sequencer);
    CHECK(ons.back().frame == frameOf(target + loop));
}

TEST_CASE("seq.record: a stop forgets the hits recorded ahead of their steps, take after take", "[seq][record][idle]")
{
    // On the pattern's grid and on a track's own.
    const bool own = GENERATE(false, true);
    Rig r;
    auto p = pattern(16, 0, {}); // lint-ok: steps
    if (own)
        p.loops.length[0] = 12; // lint-ok: the loop's steps
    auto written = p;
    written.cells[0][4].trig = model::Trig::Full;
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    for (int take = 0; take < 3; ++take)
    {
        INFO("own grid " << own << " take " << take);
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(1.0 - 3 * engine::kBlockFrames * r.clock.ppqPerFrame());
        r.events.events.clear();
        r.step({{.pad = 0, .track = 0, .velocity = 90}}); // goes onto step 5, just ahead
        r.step({{.pad = 0, .track = 0, .velocity = 0}});
        const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(rec.size() == 1);
        REQUIRE(rec[0].step == 4);
        r.clock.stop();
        r.run(5);
        // The next pass is a new one: the recorded step sounds in it.
        r.setPattern(0, 0, written);
        r.clock.play();
        const auto before = r.of(NoteKind::On, 0).size();
        r.runUntilPpq(1.2);
        CHECK(r.of(NoteKind::On, 0).size() == before + 1);
        r.clock.stop();
        r.run(3);
    }
}

TEST_CASE("seq.record: a pad's start that never comes leaves step 1 to the next PLAY", "[seq][record][idle]")
{
    // The engine leaves the start to an external clock. On the pattern's grid and on a track's own.
    const bool own = GENERATE(false, true);
    INFO("own grid " << own);
    Rig r;
    auto p = pattern(16, 2, {}); // lint-ok: steps
    if (own)
        p.loops.length[2] = 12; // lint-ok: the loop's steps
    r.setPattern(0, 0, p);
    r.seq.setRecordArmed(true);
    r.seq.setPadStartsSequence(true);
    r.run(3); // stopped blocks: nothing is waiting any more
    r.step({{.pad = 2, .track = 2, .velocity = 90}});
    REQUIRE(r.seq.takeStartRequest());
    p.cells[2][0].trig = model::Trig::Full; // the recorder's step
    r.setPattern(0, 0, p);
    r.run(3); // still stopped
    r.clock.play();
    r.run(4);
    const auto ons = r.of(NoteKind::On, 2);
    CHECK(std::count_if(ons.begin(), ons.end(),
                        [](const auto& h) { return h.e.source == NoteSource::Sequencer; }) == 1);
}

TEST_CASE("seq.gate: a gated track pairs every On with an Off of its noteId LENGTH steps later", "[seq][gate]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 4, {0, 2, 3})); // lint-ok: steps
    r.seq.setGateSteps(0, 4, 1.0f);
    r.seq.setGateSteps(0, 5, 0.0f);
    r.clock.play();
    r.runUntilPpq(1.5);
    const auto ons = r.of(NoteKind::On, 4);
    const auto offs = r.of(NoteKind::Off, 4);
    REQUIRE(ons.size() == 3);
    REQUIRE(offs.size() == 3);
    const auto gate = frameOf(0.25); // a step's frames, rounded down as its start is
    for (std::size_t i = 0; i < ons.size(); ++i)
    {
        INFO("note " << i);
        CHECK(ons[i].e.noteId != engine::notes::kNoNote);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
        CHECK(offs[i].frame == ons[i].frame + gate);
        CHECK(offs[i].e.source == NoteSource::Sequencer);
    }
    // Step 3's Off and step 4's On share a frame: the Off is pushed first (the router's sort is stable).
    const auto it3 = std::find_if(r.hits.begin(), r.hits.end(), [&](const Hit& h) { return h.e.noteId == ons[1].e.noteId && h.e.kind == NoteKind::Off; });
    const auto it4 = std::find_if(r.hits.begin(), r.hits.end(), [&](const Hit& h) { return h.e.noteId == ons[2].e.noteId; });
    CHECK(it3 < it4);
    CHECK(it3->frame == it4->frame);
    CHECK(r.seq.pendingOffs() == 0);
    CHECK(r.seq.gateSteps(0, 4) == 1.0f);
    r.seq.setGateSteps(0, 4, 500.0f);
    CHECK(r.seq.gateSteps(0, 4) == 64.0f);
    r.seq.setGateSteps(0, 4, 0.1f);
    CHECK(r.seq.gateSteps(0, 4) == 0.25f);
}

TEST_CASE("seq.gate: a one-step note ends no later than the next step starts, at every tempo and on either grid",
          "[seq][gate]")
{
    // A monophonic plug-in slides from a note that is still held. A step is 5512.5 frames at 120 BPM: rounded to the
    // nearest frame, the gate ended a frame after every other step's note there.
    const bool own = GENERATE(false, true);
    std::vector<double> tempos {110.0, 120.0, 124.0, 127.0, 174.0};
    for (double bpm = 40.0; bpm <= 300.0; bpm += 2.3)
        tempos.push_back(bpm);
    for (const double bpm : tempos)
    {
        CAPTURE(own, bpm);
        Rig r;
        auto p = pattern(16, 0, {0, 1, 2, 3, 4}); // lint-ok: steps
        if (own)
            p.loops.length[0] = 8; // lint-ok: the loop's steps (engine/seq/SequencerOwnGrid.cpp)
        r.setPattern(0, 0, p);
        r.seq.setGateSteps(0, 0, 1.0f);
        r.clock.bpm = bpm;
        r.clock.play();
        r.runUntilPpq(1.3);
        const auto ons = r.of(NoteKind::On, 0), offs = r.of(NoteKind::Off, 0);
        REQUIRE(ons.size() == 5);
        REQUIRE(offs.size() == 5);
        for (std::size_t i = 0; i + 1 < ons.size(); ++i)
        {
            CAPTURE(i);
            CHECK(offs[i].e.noteId == ons[i].e.noteId);
            const auto gap = ons[i + 1].frame - offs[i].frame;
            CHECK(gap >= 0);
            CHECK(gap <= 1); // the two roundings: never more than a frame early
        }
    }
}

TEST_CASE("seq.gate: a one-step note still ends where the next step starts as the tempo moves", "[seq][gate]")
{
    const bool own = GENERATE(false, true);
    // A followed clock's small corrections, a slow rise, jumps up and down, block by block.
    enum class Tempo
    {
        Follow,
        Ramp,
        Jumps
    };
    const auto kind = GENERATE(Tempo::Follow, Tempo::Ramp, Tempo::Jumps);
    CAPTURE(own, static_cast<int>(kind));
    Rig r;
    auto p = pattern(16, 0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}); // lint-ok: steps
    if (own)
        p.loops.length[0] = 8; // lint-ok: the loop's steps (engine/seq/SequencerOwnGrid.cpp)
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 0, 1.0f);
    r.clock.play();
    const std::array<double, 7> steer {0.3, -0.2, 0.45, 0.0, -0.4, 0.15, -0.3};
    while (r.clock.ppqAt(r.clock.block) < 8.1)
    {
        const auto b = r.clock.block;
        if (kind == Tempo::Follow)
            r.clock.setTempo(120.0 + steer[static_cast<std::size_t>(b) % steer.size()]);
        if (kind == Tempo::Ramp)
            r.clock.setTempo(90.0 + static_cast<double>(b) * 0.05);
        if (kind == Tempo::Jumps && b % 200 == 50) // in the middle of notes
            r.clock.setTempo(b % 400 == 50 ? 170.0 : 100.0);
        r.step();
    }
    const auto ons = r.of(NoteKind::On, 0), offs = r.of(NoteKind::Off, 0);
    REQUIRE(ons.size() == 33);
    REQUIRE(offs.size() >= 32);
    for (std::size_t i = 0; i + 1 < ons.size(); ++i)
    {
        CAPTURE(i);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
        const auto gap = ons[i + 1].frame - offs[i].frame;
        CHECK(gap >= 0);
        CHECK(gap <= 1);
    }
}

TEST_CASE("seq.gate: a locate leaves a sounding note the length it had", "[seq][gate]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0})); // lint-ok: steps
    r.seq.setGateSteps(0, 0, 4.0f);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.clock.locate(8.5); // past the beat its LENGTH ends on
    r.run(4);
    CHECK(r.of(NoteKind::Off, 0).empty());
    r.clock.setTempo(150.0);
    r.run(800);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].frame == frameOf(1.0));
    CHECK(r.seq.pendingOffs() == 0);
}

TEST_CASE("seq.gate: a note a ratchet cuts short keeps the frame it is cut at as the tempo moves", "[seq][gate]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0})); // lint-ok: steps
    r.seq.setGateSteps(0, 0, 4.0f);
    r.clock.play();
    r.run(1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 1);
    r.seq.clampOff(ons[0].e.noteId, 3000);
    r.run(10);
    r.clock.setTempo(90.0);
    r.run(100);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].frame == 3000);
}

TEST_CASE("seq.gate: a step's LENGTH lock overrides the track's; overlapping notes keep their own Offs", "[seq][gate]")
{
    Rig r;
    auto p = pattern(16, 1, {0, 1, 2}); // lint-ok: steps
    p.setLock({.step = 1, .track = 1, .slot = model::LockSlot::MidiLength, .value = 0.5});
    p.setLock(
        {.step = 2, .track = 1, .slot = model::LockSlot::MidiLength, .value = 0.1}); // a take's, under the knob's least
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 1, 8.0f); // 2 quarters: the first note overlaps the others
    r.clock.play();
    r.runUntilPpq(3.0);
    const auto ons = r.of(NoteKind::On, 1);
    REQUIRE(ons.size() == 3);
    std::map<std::int32_t, std::int64_t> offAt;
    for (const auto& h : r.of(NoteKind::Off, 1))
        offAt[h.e.noteId] = h.frame;
    REQUIRE(offAt.size() == 3);
    const double ppf = r.clock.ppqPerFrame();
    CHECK(offAt[ons[0].e.noteId] == ons[0].frame + std::llround(8 * 0.25 / ppf));
    CHECK(offAt[ons[1].e.noteId] == ons[1].frame + std::llround(0.5 * 0.25 / ppf));
    CHECK(std::abs(offAt[ons[2].e.noteId] - ons[2].frame - std::llround(0.1 * 0.25 / ppf)) <= 1);
}

TEST_CASE("seq.gate: the imported 135 BPM groove keeps MIDI note-offs on the straight grid",
          "[seq][gate][stock-midi-gate]")
{
    constexpr double tempo = 135.0, length = 2.0, swing = 52.0 / 300.0;
    constexpr int bars = 4;
    constexpr std::array steps {0, 3, 6, 9, 12};
    model::Pattern p;
    p.length = bars * base::kStepsPerBar;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1, model::TrackType::Plugin);
    const bool stock = GENERATE(false, true);
    const bool straightGate = stock && type != model::TrackType::Plugin;
    CAPTURE(stock, type);
    for (int bar = 0; bar < bars; ++bar)
        for (int s : steps)
        {
            const int step = bar * base::kStepsPerBar + s;
            p.cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
            p.setLock({.step = static_cast<std::uint8_t>(step), .track = 0, .slot = model::LockSlot::MidiLength,
                       .value = length});
        }

    Rig r;
    r.setPattern(0, 0, p);
    r.clock.bpm = tempo;
    r.router.setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(type));
    r.seq.setStockMidiGateTiming(0, stock);
    r.seq.setSwing(52);
    r.seq.setGateSteps(0, 0, 1.0f); // the imported LENGTH lock overrides this
    r.clock.play();
    constexpr double beatPerStep = model::musictime::kQuartersPerStep;
    r.runUntilPpq((p.length - 1) * beatPerStep);
    const auto ons = r.of(NoteKind::On, 0);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(ons.size() == bars * steps.size());
    REQUIRE(offs.size() == ons.size());
    for (std::size_t i = 0; i < ons.size(); ++i)
    {
        const int step = static_cast<int>(i / steps.size()) * base::kStepsPerBar + steps[i % steps.size()];
        const double onDelay = step % 2 == 0 ? 0.0 : swing;
        const double offDelay = straightGate ? 0.0 : onDelay;
        CAPTURE(step);
        CHECK(ons[i].frame == frameOf((step + onDelay) * beatPerStep, tempo));
        CHECK(std::abs(offs[i].frame - frameOf((step + length + offDelay) * beatPerStep, tempo)) <= 1);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
        CHECK(offs[i].frame - ons[i].frame == ons[i].e.gateFrames);
    }
}

TEST_CASE("seq.gate: a short imported note still releases when swing passes its straight end",
          "[seq][gate][stock-midi-gate]")
{
    Rig r;
    r.setPattern(0, 0, pattern(base::kStepsPerBar, 0, {1}));
    r.router.setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    r.seq.setStockMidiGateTiming(0, true);
    r.seq.setSwing(100);
    r.seq.setGateSteps(0, 0, 0.25f);
    r.clock.play();
    r.runUntilPpq(1.0);
    const auto ons = r.of(NoteKind::On, 0);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(ons.size() == 1);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].e.noteId == ons[0].e.noteId);
    CHECK(offs[0].frame - ons[0].frame == frameOf(0.25 * model::musictime::kQuartersPerStep));
}

TEST_CASE("seq.gate: stock MIDI releases include the step's offset",
          "[seq][gate][stock-midi-gate]")
{
    constexpr double beatPerStep = model::musictime::kQuartersPerStep;
    constexpr double length = 2.0;
    constexpr int quarterStep = model::musictime::kOffsetsPerStep / 4;
    struct Case { int step, offset; };
    constexpr std::array cases {
        Case {2, quarterStep},
        Case {5, quarterStep},
        Case {8, -quarterStep},
        Case {11, -quarterStep},
    };
    model::Pattern p;
    p.length = base::kStepsPerBar;
    for (const auto& c : cases)
    {
        p.cells[0][static_cast<std::size_t>(c.step)].trig = model::Trig::Full;
        p.setLock({.step = static_cast<std::uint8_t>(c.step), .track = 0, .slot = model::LockSlot::Offset,
                   .value = static_cast<double>(c.offset)});
    }
    Rig r;
    r.setPattern(0, 0, p);
    r.router.setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    r.seq.setStockMidiGateTiming(0, true);
    r.seq.setSwing(100);
    r.seq.setGateSteps(0, 0, static_cast<float>(length));
    r.clock.play();
    r.runUntilPpq(3.75);
    const auto ons = r.of(NoteKind::On, 0);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(ons.size() == cases.size());
    REQUIRE(offs.size() == cases.size());
    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        const auto& c = cases[i];
        const double offset = static_cast<double>(c.offset) / model::musictime::kOffsetsPerStep;
        CAPTURE(c.step, c.offset);
        CHECK(std::abs(offs[i].frame - frameOf((c.step + length + offset) * beatPerStep)) <= 1);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
    }
}

TEST_CASE("seq.gate: STOP and pause send every pending Off at once; a lone PARAM step gets none", "[seq][gate]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 4}); // lint-ok: steps
    p.cells[0][4].trig = model::Trig::Param;
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 0, 64.0f);
    r.clock.play();
    r.runUntilPpq(1.5);
    CHECK(r.seq.pendingOffs() == 1);
    CHECK(r.of(NoteKind::Off).empty());
    r.clock.stop();
    const auto stopAt = r.clock.block * engine::kBlockFrames;
    r.step();
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].frame == stopAt);
    CHECK(r.seq.pendingOffs() == 0);
}

TEST_CASE("seq.gate: pending STOP releases survive an immediate restart without displacing new steps", "[seq][gate]")
{
    const int steps = GENERATE(5, 16);
    const int queued = GENERATE(0, 32);
    const int bpm = GENERATE(120, 300);
    Rig r;
    model::Pattern p;
    p.length = 16; // lint-ok: steps
    for (int t = 0; t < engine::kTracks; ++t)
    {
        for (int s = 0; s < steps; ++s)
            p.cells[t][s].trig = model::Trig::Full;
        p.cells[t][1].offset = -47; // the second hit falls in block two at 120 BPM, block one at 300
        r.seq.setGateSteps(0, t, 64.0f); // lint-ok: steps
    }
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq((steps - 1) * 0.25 + 0.1);
    const auto firstRun = r.of(NoteKind::On);
    REQUIRE(firstRun.size() == static_cast<std::size_t>(steps * engine::kTracks));
    r.clock.stop();
    r.step();
    REQUIRE(r.of(NoteKind::Off).size() == engine::notes::NoteRouter::kMaxEvents);
    r.clock.bpm = bpm;
    r.clock.play();
    for (int i = 0; i < queued; ++i)
    {
        NoteEvent e;
        e.kind = NoteKind::Expr;
        REQUIRE(r.router.push(e));
    }
    r.run(2);
    CHECK(r.of(NoteKind::On).size() == firstRun.size() + 2 * engine::kTracks);
    r.run(2); // four blocks have room for 192 old Offs, 32 queued events and both hits on every track
    CHECK(r.seq.pendingOffs() == 2 * engine::kTracks);
    const auto offs = r.of(NoteKind::Off);
    REQUIRE(offs.size() == firstRun.size());
    std::map<std::int32_t, int> paired;
    for (const auto& hit : firstRun)
        ++paired[hit.e.noteId];
    for (const auto& off : offs)
    {
        CHECK(off.e.frame == 0);
        --paired[off.e.noteId];
    }
    for (const auto& [id, balance] : paired)
        CHECK(balance == 0);
}

TEST_CASE("seq.gate: repeated STOP and restart keep deferred gates through a track swap and count-in", "[seq][gate]")
{
    Rig r;
    constexpr int capacity = engine::notes::NoteRouter::kMaxEvents;
    const auto fill = [&] {
        while (r.router.pending() < capacity)
        {
            NoteEvent e;
            e.kind = NoteKind::Expr;
            REQUIRE(r.router.push(e));
        }
    };
    r.clock.play();
    r.step();
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < capacity; ++j)
            r.seq.scheduleOff(0, r.router.newNoteId(), 100000, r.router, true);
        r.clock.stop();
        fill();
        r.step(); // no slots to send the old notes
        r.clock.play();
        fill();
        r.step(); // still no slots, start again with the releases pending
        REQUIRE(r.seq.pendingOffs() == (i + 1) * capacity);
    }
    r.seq.exchangeTracks(0, 0, 1, true);
    r.clock.preCount = true;
    r.run(3);
    CHECK(r.seq.pendingOffs() == 0);
    const auto offs = r.of(NoteKind::Off, 1);
    REQUIRE(offs.size() == 3 * capacity);
    std::map<std::int32_t, int> ids;
    for (const auto& off : offs)
    {
        CHECK(off.e.dry);
        CHECK(++ids[off.e.noteId] == 1);
    }
}

TEST_CASE("seq.gate: a full Off heap sends its earliest Off early; every On still gets its Off", "[seq][gate]")
{
    Rig r;
    model::Pattern p;
    p.length = 64; // lint-ok: steps
    for (int t = 0; t < engine::kTracks; ++t)
    {
        for (int s = 0; s < p.length; ++s)
            p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        r.seq.setGateSteps(0, t, 64.0f); // lint-ok: steps
    }
    r.setPattern(0, 0, p);
    r.clock.bpm = 300.0;
    r.clock.play();
    r.runUntilPpq(12.0); // 48 steps × 16 tracks = 768 overlapping notes
    CHECK(r.seq.offsForced() > 0);
    CHECK(r.seq.pendingOffs() <= engine::seq::Sequencer::kMaxPendingOffs);
    r.clock.stop();
    r.run(40); // the router takes 64 events a block
    const auto ons = r.of(NoteKind::On);
    const auto offs = r.of(NoteKind::Off);
    CHECK(r.seq.pendingOffs() == 0);
    std::map<std::int32_t, int> paired;
    for (const auto& h : ons)
        ++paired[h.e.noteId];
    for (const auto& h : offs)
        --paired[h.e.noteId];
    int unpaired = 0;
    for (const auto& [id, n] : paired)
        unpaired += n != 0;
    CHECK(unpaired == 0);
    CHECK(ons.size() == offs.size());
}

TEST_CASE("seq.gate: a full Off heap beside a full router loses no Off", "[seq][gate]")
{
    Rig r;
    model::Pattern p;
    p.length = 64; // lint-ok: steps
    for (int t = 0; t < engine::kTracks; ++t)
    {
        for (int s = 0; s < p.length; ++s)
            p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        r.seq.setGateSteps(0, t, 64.0f); // lint-ok: steps
    }
    r.setPattern(0, 0, p);
    r.clock.bpm = 300.0;
    r.clock.play();
    // Other senders leave the sequencer an odd number of places in each block: its last On finds none for the Off it
    // forces.
    int most = 0;
    const auto crowded = [&]
    {
        for (int k = 0; k <= engine::notes::NoteRouter::kMaxEvents - engine::kTracks; ++k)
        {
            NoteEvent e;
            e.kind = NoteKind::Expr;
            REQUIRE(r.router.push(e));
        }
        r.step();
        most = std::max(most, r.seq.pendingOffs());
    };
    while (r.clock.ppqAt(r.clock.block) < 12.0) // 48 steps x 16 tracks = 768 overlapping notes
        crowded();
    CHECK(most > engine::seq::Sequencer::kMaxPendingOffs);
    CHECK(most <= engine::seq::Sequencer::kMaxPendingOffs + engine::seq::Sequencer::kSpareOffs);
    r.clock.stop();
    r.run(40);
    CHECK(r.seq.pendingOffs() == 0);
    std::map<std::int32_t, int> paired;
    for (const auto& h : r.of(NoteKind::On))
        ++paired[h.e.noteId];
    CHECK(paired.size() > static_cast<std::size_t>(engine::seq::Sequencer::kMaxPendingOffs));
    for (const auto& h : r.of(NoteKind::Off))
        --paired[h.e.noteId];
    int unpaired = 0;
    for (const auto& [id, n] : paired)
        unpaired += n != 0;
    CHECK(unpaired == 0);
}

TEST_CASE("seq.record: a bar 8 overdub suppresses the same step for the current pass", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(128, 0, {}));
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(31.75 - 3 * engine::kBlockFrames * r.clock.ppqPerFrame());
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    const auto recorded = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(recorded.size() == 1);
    CHECK(recorded[0].step == 127);
    CHECK(r.seq.recordedThisPass(0)[127]);
    r.setPattern(0, 0, pattern(128, 0, {127}));
    r.runUntilPpq(32.02);
    CHECK(r.of(NoteKind::On, 0).size() == 1);
    r.runUntilPpq(64.02);
    CHECK(r.of(NoteKind::On, 0).size() == 2);
}

TEST_CASE("seq.pattern: buildPattern compiles the model pattern", "[seq]")
{
    model::Pattern p;
    p.length = 200;
    p.trackMutes[3] = true;
    p.trackSolos[0] = p.trackSolos[15] = true; // lint-ok: track 16
    p.cells[2][5].trig = model::Trig::Half;
    p.cells[2][5].velocity = 0; // clamped to 1
    p.cells[2][6].trig = model::Trig::Full;
    p.cells[2][6].retrig = 3;
    p.cells[2][7].trig = model::Trig::Full;
    p.cells[2][7].offset = 5;
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::Offset, .value = -60.0}); // the lock wins, clamped
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::RetriggerSpeed, .value = 4.0});
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::Volume, .value = 90.0, .change = model::LockChange::Hold});
    p.setLock({.step = 9, .track = 1, .slot = model::LockSlot::Pitch, .value = -3.0});
    const auto* d = engine::seq::buildPattern(p);
    CHECK(d->length == base::kStepsPerPattern);
    CHECK(d->trackMutes == 0x0008);
    CHECK(d->trackSolos == 0x8001);
    CHECK(d->stepTracks[5] == (1u << 2));
    CHECK(d->stepTracks[6] == (1u << 2));
    CHECK(d->stepTracks[7] == (1u << 2));
    CHECK(d->stepTracks[9] == 0); // a lock without a trigger is no content
    CHECK(d->tracksWithSteps == (1u << 2));
    const auto& half = d->cells[5][2];
    CHECK(half.kind == engine::notes::NoteKind::Half);
    CHECK(half.velocity == 1);
    CHECK_FALSE(half.ownOffset());
    CHECK(d->cells[6][2].retrigCount == 3);
    const auto& c = d->cells[7][2];
    CHECK(c.ownOffset());
    CHECK(c.offset48 == -47);
    CHECK(c.retrigSpeed == 5);
    REQUIRE(d->locks.size() == 2);
    const auto* l = d->lockOf(c);
    REQUIRE(l != nullptr);
    float v = 0;
    CHECK(l->get(static_cast<int>(model::LockSlot::Volume), v));
    CHECK(v == 90.0f);
    CHECK(l->change[static_cast<int>(model::LockSlot::Volume)] == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK_FALSE(l->get(static_cast<int>(model::LockSlot::Pitch), v));
    CHECK(d->lockOf(d->cells[9][1]) != nullptr);
    CHECK(d->lockOf(d->cells[0][0]) == nullptr);
    engine::seq::destroyPattern(d);
}

namespace
{
// A live pad hit that was heard `ppqBack` before the block being rendered (the output latency back, as
// Engine::heardOffset says it): its recordFrames.
engine::notes::LiveNote heardHit(Rig& r, int track, double ppqBack)
{
    engine::notes::LiveNote n {.pad = static_cast<std::int8_t>(track), .track = static_cast<std::uint8_t>(track),
                                .velocity = 100};
    n.recordFrames = -static_cast<std::int32_t>(std::lround(ppqBack / r.clock.ppqPerFrame()));
    return n;
}
} // namespace

TEST_CASE("seq.record: a pad hit is recorded on the step that was heard, not the one being rendered", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // The render is at step 6 (PPQ 1.27); the listener heard step 5 (PPQ 1.06) when the pad was hit, 0.21 PPQ
    // (≈ 77 ms at 120 BPM: two 1536-frame periods) earlier.
    r.runUntilPpq(1.27);
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 1.06)});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 4); // step 5, where it was heard (the render's step 6 without the latency)
    CHECK(rec[0].scene == 0);
    CHECK(rec[0].pattern == 0);
}

TEST_CASE("seq.record: a hit heard on the last step before the wrap and taken after it stays on that step",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(4.05); // the second pass has begun
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 3.76)}); // heard on step 16 of the first pass
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1); // was dropped (taken for a count-in hit)
    CHECK(rec[0].step == 15);
}

TEST_CASE("seq.record: a hit heard before a PATTERN switch and taken after it goes to the old pattern",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.setPattern(0, 1, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 1);
    r.runUntilPpq(4.08); // pattern 2 plays from PPQ 4
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 3.78)}); // heard on pattern 1's step 16
    auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].pattern == 0);
    CHECK(rec[0].step == 15);
    // A hit heard in the new pattern is the new pattern's.
    r.events.events.clear();
    r.runUntilPpq(4.6);
    r.step({heardHit(r, 0, r.clock.ppqAt(r.clock.block - 1) - 4.5)});
    rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].pattern == 1);
    CHECK(rec[0].step == 2);
}

// ── step chance (PROBABILITY) ────────────────────────────────────────────────────────────────────────────────────
namespace
{
// The grid steps (0-based, counted from a start at frame `origin`) of the Ons on `track` in hits (120 BPM, 44.1 kHz).
std::vector<long long> onSteps(const Rig& r, int track, std::int64_t origin = 0)
{
    std::vector<long long> out;
    for (const auto& h : r.of(NoteKind::On, track))
        out.push_back(std::llround(static_cast<double>(h.frame - origin) / 5512.5));
    return out;
}
} // namespace

TEST_CASE("seq.chance: a PROBABILITY lock of 0 silences its step (no On, no Off); 100 % and no lock always play",
          "[seq][chance]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 4, 8, 12}); // lint-ok: steps
    p.setLock({.step = 4, .track = 0, .slot = model::LockSlot::Probability, .value = 0.0});
    p.setLock({.step = 8, .track = 0, .slot = model::LockSlot::Probability, .value = 100.0});
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 0, 1.0f); // gated: every On has its Off
    r.clock.play();
    r.runUntilPpq(16.0 + 0.01); // four passes and step 1 of the fifth
    const auto ons = onSteps(r, 0);
    REQUIRE(ons.size() == 13); // steps 1, 9 and 13 of four passes, and step 1 of the fifth
    for (const auto s : ons)
        CHECK(s % 16 != 4);
    r.run(4 * 64); // the last gate ends
    CHECK(r.of(NoteKind::Off, 0).size() == ons.size()); // a silent step leaves no Off behind
    CHECK(r.seq.chanceSkipped() == 4);
}

TEST_CASE("seq.chance: the track's PROBABILITY applies to steps without a lock; a step's lock wins", "[seq][chance]")
{
    Rig r;
    auto p = pattern(16, 2, {0, 4, 8, 12}); // lint-ok: steps
    p.setLock({.step = 8, .track = 2, .slot = model::LockSlot::Probability, .value = 100.0});
    r.setPattern(0, 0, p);
    r.seq.setTrackProbability(0, 2, 0);
    CHECK(r.seq.trackProbability(0, 2) == 0);
    r.clock.play();
    r.runUntilPpq(8.0 - 0.01); // two passes
    const auto ons = onSteps(r, 2);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0] == 8);
    CHECK(ons[1] == 24); // lint-ok: step 9 of the second pass
    r.seq.setTrackProbability(0, 2, -7); // clamped
    CHECK(r.seq.trackProbability(0, 2) == 0);
}

TEST_CASE("seq.chance: out-of-range lock values clamp before rounding on either grid", "[seq][chance]")
{
    const bool polymeter = GENERATE(false, true);
    auto p = pattern(16, 0, {0, 4});
    if (polymeter)
        p.loops.rate[0] = model::TrackRate::Eighth;
    p.setLock({.step = 0, .track = 0, .slot = model::LockSlot::Probability, .value = 1e20});
    p.setLock({.step = 4, .track = 0, .slot = model::LockSlot::Probability, .value = -1e20});
    Rig r;
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(2.02);
    CHECK(onSteps(r, 0) == std::vector<long long> {0});
    CHECK(r.seq.chanceSkipped() == 1);
}

TEST_CASE("seq.chance: 50 % repeats from a fresh start (a render), rolls anew on the next start and lands near half",
          "[seq][chance]")
{
    const auto play = [](Rig& r) {
        r.clock.play();
        r.runUntilPpq(64.0 - 0.01); // 16 passes of 16 steps
    };
    std::initializer_list<int> all {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    Rig a, b;
    for (Rig* r : {&a, &b})
    {
        r->setPattern(0, 0, pattern(16, 5, all)); // lint-ok: 16 steps
        r->seq.setTrackProbability(0, 5, 50);
        play(*r);
    }
    const auto first = onSteps(a, 5);
    CHECK(first == onSteps(b, 5)); // two fresh engines: the same steps
    CHECK(first.size() > 256 * 35 / 100);
    CHECK(first.size() < 256 * 65 / 100);
    CHECK(a.seq.chanceSkipped() == 256 - first.size());

    // The same engine started again: a new roll.
    a.clock.stop();
    a.run(4);
    a.hits.clear();
    const std::int64_t origin = a.clock.block * engine::kBlockFrames;
    play(a);
    const auto again = onSteps(a, 5, origin);
    REQUIRE_FALSE(again.empty());
    CHECK(again.front() >= 0);
    CHECK(again != first);

    // Another seed: another roll.
    Rig c;
    c.setPattern(0, 0, pattern(16, 5, all)); // lint-ok: 16 steps
    c.seq.setTrackProbability(0, 5, 50);
    c.seq.setChanceSeed(0x5EEDu);
    play(c);
    CHECK(onSteps(c, 5) != first);
}

TEST_CASE("seq.chance: the roll is stateless: the same inputs always give the same answer; 0 and 100 are certain",
          "[seq][chance]")
{
    using engine::seq::Sequencer;
    int wins = 0;
    for (long long g = 0; g < 1000; ++g) // lint-ok: a sample of steps
    {
        CHECK(Sequencer::chanceWins(1, 2, g, 3, 25) == Sequencer::chanceWins(1, 2, g, 3, 25));
        CHECK(Sequencer::chanceWins(9, 9, g, 9, 100));
        CHECK_FALSE(Sequencer::chanceWins(9, 9, g, 9, 0));
        wins += Sequencer::chanceWins(1, 2, g, 3, 25) ? 1 : 0;
    }
    CHECK(wins > 180); // about a quarter
    CHECK(wins < 320);
}

TEST_CASE("seq.shift: a MIDI FX SHIFT turned while the pattern plays sounds each step once", "[seq][midifx]")
{
    for (const bool own : {false, true})
    {
        CAPTURE(own); // the pattern's own grid, or a POLYMETER track's (RATE 1/8)
        const auto make = [own] {
            if (! own)
                return pattern(16, 0, {0, 4, 8, 12}); // lint-ok: steps, one per quarter
            auto p = pattern(16, 0, {0, 2});          // lint-ok: steps, at quarters 0 and 1
            p.loops.rate[0] = model::TrackRate::Eighth;
            return p;
        };
        const auto ons = [](const Rig& r) {
            std::vector<std::int64_t> out;
            for (const auto& h : r.of(NoteKind::On, 0))
                out.push_back(h.frame);
            return out;
        };
        using Frames = std::vector<std::int64_t>;
        {
            // Toward 0: the step at quarter 1 sounded half a step early; it does not sound again on its grid point.
            Rig r;
            r.setPattern(0, 0, make());
            r.seq.setEarlyShift(0, -0.5);
            r.clock.play();
            r.runUntilPpq(0.95);
            REQUIRE(ons(r) == Frames {frameOf(0.875)}); // the one at quarter 0 would sound before PLAY: it waits
            r.seq.setEarlyShift(0, 0.0);
            r.runUntilPpq(1.5);
            CHECK(ons(r) == Frames {frameOf(0.875)});
        }
        {
            // Earlier: the step the new SHIFT moved behind the playhead sounds at once instead of never.
            Rig r;
            r.setPattern(0, 0, make());
            r.clock.play();
            r.runUntilPpq(0.95);
            REQUIRE(ons(r) == Frames {0});
            const std::int64_t now = r.clock.block * engine::kBlockFrames; // the next block's first frame
            r.seq.setEarlyShift(0, -0.5);
            r.runUntilPpq(1.5);
            CHECK(ons(r) == Frames {0, now});
        }
    }
}

TEST_CASE("seq.shift: a track exchange takes what a SHIFT already sounded with the track",
          "[seq][midifx][track-exchange]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 4, 8, 12})); // lint-ok: steps, one per quarter
    r.seq.setEarlyShift(0, -0.5);
    r.clock.play();
    r.runUntilPpq(0.95);
    REQUIRE(r.of(NoteKind::On, 0).size() == 1); // the step at quarter 1, half a step early
    // TRACK SETTING's swap of tracks 1 and 2: the steps and the MIDI FX SHIFT go to track 2, and so does what it took.
    r.seq.exchangeTracks(0, 0, 1, true);
    r.setPattern(0, 0, pattern(16, 1, {0, 4, 8, 12})); // lint-ok: steps
    r.seq.setEarlyShift(0, 0.0);
    r.seq.setEarlyShift(1, -0.5);
    r.runUntilPpq(1.5);
    CHECK(r.of(NoteKind::On, 1).empty()); // quarter 1's step sounded before the swap: not again
    CHECK(r.of(NoteKind::On, 0).size() == 1);
}

TEST_CASE("CONDITION and PROBABILITY are independent for track defaults and step locks", "[seq][condition]")
{
    Rig r;
    auto p = pattern(8, 0, {0, 1, 2, 3, 4, 5, 6});
    r.seq.setTrackCondition(0, 0, 1); // 1ST
    p.setLock({1, 0, model::LockSlot::Condition, 2}); // !1ST
    p.setLock({2, 0, model::LockSlot::Condition, 0}); // ALWAYS overrides 1ST
    p.setLock({3, 0, model::LockSlot::Condition, 4}); // 2:2
    p.setLock({4, 0, model::LockSlot::Condition, 4});
    p.setLock({4, 0, model::LockSlot::Probability, 0});
    p.cells[0][5].trig = model::Trig::Param;
    p.cells[0][6].trig = model::Trig::Half;
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 0, 0.25f);
    r.clock.play();
    r.runUntilPpq(7.95);
    CHECK(onSteps(r, 0) == std::vector<long long>{0, 2, 9, 10, 11, 17, 18, 25, 26, 27});
    CHECK(r.of(NoteKind::LockOnly).size() == 1);
    CHECK(r.of(NoteKind::Half).size() == 1);
    CHECK(r.of(NoteKind::Off).size() == 11);
    CHECK(r.seq.chanceSkipped() == 2); // only the eligible passes roll
}

TEST_CASE("CONDITION starts at pass one on PLAY and on a pattern change", "[seq][condition]")
{
    Rig r;
    r.seq.setTrackCondition(0, 0, 1);
    r.setPattern(0, 0, pattern(8, 0, {0}));
    r.setPattern(0, 1, pattern(8, 0, {0}));
    r.clock.play();
    r.runUntilPpq(2.5);
    r.sw.request(0, 1);
    r.runUntilPpq(6.5);
    CHECK(onSteps(r, 0) == std::vector<long long>{0, 16});
    r.clock.stop();
    r.run(2);
    r.hits.clear();
    r.clock.play();
    r.runUntilPpq(2.5);
    CHECK(r.of(NoteKind::On).size() == 1);
}

TEST_CASE("CONDITION uses the pattern pass on both sides of a shifted wrap", "[seq][condition]")
{
    const bool own = GENERATE(false, true);
    Rig r;
    auto p = pattern(8, 0, {0});
    if (own)
        p.loops.length[0] = 4;
    p.setLock({0, 0, model::LockSlot::Condition, 4}); // 2:2
    p.setLock({0, 0, model::LockSlot::Offset, -24});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(6.1);
    const auto hits = r.of(NoteKind::On);
    REQUIRE(hits.size() == (own ? 3u : 2u));
    CHECK(hits.front().frame == frameOf(1.875));
    if (own)
        CHECK(hits[1].frame == frameOf(2.875)); // two loop turns in one pattern pass
    CHECK(hits.back().frame == frameOf(5.875));
}

TEST_CASE("CONDITION keeps the same probability rolls on eligible passes after a track swap", "[seq][condition]")
{
    const auto play = [](bool conditional) {
        Rig r;
        auto p = pattern(4, 1, {0, 1, 2, 3});
        if (conditional)
            r.seq.setTrackCondition(0, 0, 4); // 2:2
        r.seq.exchangeTracks(0, 0, 1, false);
        r.seq.setTrackProbability(0, 1, 50);
        r.setPattern(0, 0, p);
        r.clock.play();
        r.runUntilPpq(16.0 - 0.01);
        return onSteps(r, 1);
    };
    auto every = play(false);
    std::erase_if(every, [](long long step) { return step / 4 % 2 == 0; });
    REQUIRE_FALSE(every.empty());
    CHECK(every.size() < 32);
    CHECK(play(true) == every);
}

TEST_CASE("CONDITION 1ST excludes the count-in and keeps a late last step on its original pass", "[seq][condition]")
{
    Rig r;
    const bool own = GENERATE(false, true);
    const std::uint8_t last = own ? 3 : 7;
    auto p = pattern(8, 0, {0, last});
    if (own)
        p.loops.length[0] = 4;
    r.seq.setTrackCondition(0, 0, 1);
    r.seq.setSwing(150);
    p.setLock({last, 0, model::LockSlot::Offset, 36}); // swing + offset delays the last hit by 1.25 steps
    r.setPattern(0, 0, p);
    r.clock.play(-4.0);
    r.clock.preCount = true;
    r.runUntilPpq(-0.01);
    REQUIRE(r.hits.empty());
    r.clock.preCount = false;
    r.runUntilPpq(4.1);
    const auto hits = r.of(NoteKind::On);
    REQUIRE(hits.size() == (own ? 4u : 2u));
    CHECK(hits.front().frame == frameOf(4.0));
    CHECK(hits.back().frame == frameOf(6.0625));
}

TEST_CASE("A written sample chord keeps its gate open through the strum and releases by ID", "[seq][chord-mode]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 4});
    p.setLock({0, 0, model::LockSlot::MidiNote, 48.0});
    p.setLock({0, 0, model::LockSlot::Note2, 7.0});
    p.setLock({0, 0, model::LockSlot::Strum, -40.0});
    p.setLock({0, 0, model::LockSlot::MidiLength, 0.25});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(1.25);
    const auto ons = r.of(NoteKind::On, 0);
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(ons.size() == 2);
    REQUIRE(offs.size() == 1);
    CHECK(ons[0].e.gate);
    CHECK_FALSE(ons[1].e.gate);
    CHECK(offs.front().e.noteId == ons[0].e.noteId);
    CHECK(offs.front().frame == ons[0].frame + 8820 + frameOf(0.0625));
}

TEST_CASE("Play FX changes one track's grid and honors pattern bypass", "[seq][midifx]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 3, {0, 1, 2, 3})); // lint-ok: one bar
    r.seq.setStretch(3, 2.0);
    SECTION("stretched")
    {
        r.clock.play();
        r.runUntilPpq(1.75);
        const auto ons = r.of(NoteKind::On, 3);
        REQUIRE(ons.size() == 4);
        for (std::size_t i = 0; i < ons.size(); ++i)
            CHECK(ons[i].frame == frameOf(static_cast<double>(i) * 0.5));
    }
    SECTION("bypassed")
    {
        r.seq.setMidiFxOff(0, 0, 1 << 3);
        r.clock.play();
        r.runUntilPpq(1.0);
        const auto ons = r.of(NoteKind::On, 3);
        REQUIRE(ons.size() == 4);
        CHECK(ons[1].frame == frameOf(0.25));
    }
}

TEST_CASE("Play FX can advance a step by 480 clocks", "[seq][midifx]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 3, {4, 6})); // lint-ok: one bar
    r.seq.setEarlyShift(3, -4);
    r.clock.play();
    r.runUntilPpq(1.0);
    const auto ons = r.of(NoteKind::On, 3);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].frame == 0);
    CHECK(ons[1].frame == frameOf(0.5));
}
