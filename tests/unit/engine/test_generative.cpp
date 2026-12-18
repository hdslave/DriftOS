// GENERATE: the Euclidean cell, the clocked chaos, and the sequencer playing it on the transport grid.
#include "SeqRig.h"

#include "base/StepMask.h"
#include "engine/seq/Generative.h"
#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdlib>
#include <vector>

using namespace seqtest;
using engine::seq::GenSpec;
using engine::seq::decide;
using engine::seq::genHit;

namespace
{
GenSpec still(int hits, int length, int route = 0, int part = 0)
{
    GenSpec g;
    g.enabled = true;
    g.hits = static_cast<std::uint8_t>(hits);
    g.length = static_cast<std::uint8_t>(length);
    g.woggle = 0;
    g.smooth = 0;
    g.disturb = 0;
    g.burst = 0;
    g.route = static_cast<std::uint8_t>(route);
    g.part = static_cast<std::uint8_t>(part);
    return g;
}
} // namespace

TEST_CASE("generative: euclidean cells put a hit on step 0 and spread the rest", "[seq][generative]")
{
    CHECK_FALSE(genHit(0, 8, 0, 0, 0));
    CHECK(genHit(8, 8, 0, 0, 3));
    // E(3,8) = hits on 0, 3, 6. E(4,16) = 0, 4, 8, 12.
    for (const int i : {0, 3, 6})
        CHECK(genHit(3, 8, 0, 0, i));
    for (const int i : {1, 2, 4, 5, 7})
        CHECK_FALSE(genHit(3, 8, 0, 0, i));
    for (const int i : {0, 4, 8, 12})
        CHECK(genHit(4, 16, 0, 0, i));
    CHECK_FALSE(genHit(4, 16, 0, 0, 1));
    // ECHO is half a cycle later: 0,3,6 turned by 4 → 4, 7, 2.
    CHECK(genHit(3, 8, 0, 1, 4));
    CHECK(genHit(3, 8, 0, 1, 7));
    CHECK(genHit(3, 8, 0, 1, 2));
    CHECK_FALSE(genHit(3, 8, 0, 1, 0));
    // GHOST is the rests. HALF of 4 hits in 16 is the on-beats 0 and 8.
    CHECK(genHit(3, 8, 0, 2, 1));
    CHECK_FALSE(genHit(3, 8, 0, 2, 0));
    CHECK(genHit(4, 16, 0, 3, 0));
    CHECK(genHit(4, 16, 0, 3, 8));
    CHECK_FALSE(genHit(4, 16, 0, 3, 4));
}

TEST_CASE("generative: an own-grid step's clock is its RATE, and a 1/16 track matches the pass clock",
          "[seq][generative]")
{
    using model::PhaseReset;
    using model::TrackRate;
    engine::seq::GenPosition pos{.heard = 2.5};
    const auto eighth = pos.cycle(16, {0, 8}, TrackRate::Eighth, PhaseReset::Free);
    CHECK(eighth.advance(1).sixteenth() == 2);
    CHECK(eighth.advance(5).sixteenth() == 10);
    pos.heard = 5.0;
    pos.patternStart = 4.0;
    const auto reset = pos.cycle(16, {0, 3}, TrackRate::Eighth, PhaseReset::Pattern);
    CHECK(reset.sixteenth() == 16);
    CHECK(reset.advance(1).sixteenth() == 18);
    const auto main = pos.cycle(16, {0, 16}, TrackRate::Sixteenth, PhaseReset::Free);
    for (int phase = 0; phase < 16; ++phase)
        CHECK(main.advance(phase).sixteenth() == 16 + phase);
    pos.heard = 4.4;
    CHECK(pos.cycle(16, {0, 3}, TrackRate::ThirtySecond, PhaseReset::Bar1).tick == 420);
}

TEST_CASE("generative: a free-running preview assigns each hit to its pattern pass", "[seq][generative][condition]")
{
    // A CONTINUE two beats into pass zero. The third pass starts six beats after CONTINUE.
    const engine::seq::GenPosition pos{.heard = 9.0, .runStart = 2.0, .patternStart = 8.0, .patternPass = 2};
    const auto start = engine::seq::GenClock::at(6.0);
    CHECK(pos.passAt(start.advance(-1), 16) == 1);
    CHECK(pos.passAt(start, 16) == 2);
    CHECK(pos.passAt(start.advance(15), 16) == 2);
    CHECK(pos.passAt(start.advance(16), 16) == 3);
}

TEST_CASE("generative: chaos is a function of the clock, and WOGGLE 0 leaves the cell still", "[seq][generative]")
{
    const auto g = still(4, 16);
    const auto a = decide(g, false, 0, 16, 0, 1, 1);
    const auto b = decide(g, false, 0, 16, 0, 1, 1);
    CHECK(a.play);
    CHECK(a.velocity == 100);
    CHECK(a.ratchet == 0);
    CHECK(a.play == b.play);
    auto moved = g;
    moved.woggle = 100;
    moved.smooth = 0;
    moved.disturb = 0;
    const auto first = decide(moved, false, 0, 16, 0, 9, 1);
    const auto again = decide(moved, false, 0, 16, 0, 9, 1);
    const auto restarted = decide(moved, false, 0, 16, 0, 9, 2);
    CHECK(first.play == again.play);
    CHECK(first.velocity == again.velocity);
    // A new transport start draws again. It can land on the same sample; the clock position must not.
    const auto later = decide(moved, false, 0, 16, 64, 9, 1);
    CHECK((later.velocity != first.velocity || later.play != first.play || restarted.velocity != first.velocity));

    // A full-scale sample at WOGGLE 100 must be able to move the cell, not only the velocity.
    bool movedCell = false;
    for (std::uint64_t salt = 1; salt < 40 && ! movedCell; ++salt)
    {
        const auto loud = decide(moved, false, 0, 16, 0, salt, 1);
        const auto stillCell = decide(g, false, 0, 16, 0, salt, 1);
        movedCell = loud.play != stillCell.play;
        for (int step = 1; step < 16 && ! movedCell; ++step)
            movedCell = decide(moved, false, step, 16, 0, salt, 1).play !=
                        decide(g, false, step, 16, 0, salt, 1).play;
    }
    CHECK(movedCell);
}

TEST_CASE("generative: PLAY, GATE and ADD meet the stored steps", "[seq][generative]")
{
    const auto play = still(4, 16, 0);
    CHECK(decide(play, false, 0, 16, 0, 0, 0).bare);   // step 0 is a hit, nothing stored
    CHECK_FALSE(decide(play, true, 1, 16, 0, 0, 0).play); // step 1 is a rest, stored or not
    CHECK(decide(play, true, 0, 16, 0, 0, 0).play);
    CHECK_FALSE(decide(play, true, 0, 16, 0, 0, 0).bare);

    const auto gate = still(4, 16, 1);
    CHECK_FALSE(decide(gate, false, 0, 16, 0, 0, 0).play);
    CHECK(decide(gate, true, 0, 16, 0, 0, 0).play);
    CHECK_FALSE(decide(gate, true, 1, 16, 0, 0, 0).play);

    const auto add = still(4, 16, 2);
    CHECK(decide(add, true, 1, 16, 0, 0, 0).play); // a stored rest-of-the-cell still plays
    CHECK_FALSE(decide(add, true, 1, 16, 0, 0, 0).bare);
    CHECK(decide(add, false, 0, 16, 0, 0, 0).bare);
}

TEST_CASE("generative: an empty track plays four on the floor, on the clock", "[seq][generative]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, still(4, 16));
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(1.0));
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(ons[3].frame == frameOf(3.0));
    CHECK(ons[0].e.velocity == 100);
    if (ons.size() > 4)
        CHECK(ons[4].frame == frameOf(4.0));
}

TEST_CASE("generative: track offsets follow a live exchange on an empty pattern", "[seq][generative][track-exchange]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, still(4, 16));
    r.seq.setTrackOffset(0, 0, 24);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.exchangeTracks(0, 0, 1, true);
    r.runUntilPpq(1.5);
    r.seq.setTrackOffset(0, 1, -24);
    r.runUntilPpq(2.5);
    r.seq.setTrackOffset(0, 1, 0);
    r.runUntilPpq(3.5);

    const auto first = r.of(NoteKind::On, 0);
    const auto second = r.of(NoteKind::On, 1);
    REQUIRE(first.size() == 1);
    CHECK(first[0].frame == frameOf(0.125));
    REQUIRE(second.size() == 3);
    CHECK(second[0].frame == frameOf(1.125));
    CHECK(second[1].frame == frameOf(1.875));
    CHECK(second[2].frame == frameOf(3.0));
}

TEST_CASE("generative: moving and releasing MIDI FX SHIFT takes each hit once", "[seq][generative][midifx]")
{
    for (bool own : {false, true})
        for (bool bypass : {false, true})
        {
            CAPTURE(own, bypass);
            Rig r;
            auto pat = pattern(16, 0, {});
            if (own)
                pat.loops.length[0] = 8;
            r.setPattern(0, 0, pat);
            r.seq.setGenerative(0, 0, own ? still(2, 8) : still(4, 16));
            r.clock.play();
            r.runUntilPpq(0.95);
            const auto now = r.clock.block * engine::kBlockFrames;
            r.seq.setEarlyShift(0, -0.5); // quarter 1 moved behind the playhead
            r.runUntilPpq(1.93);
            if (bypass)
                r.seq.setMidiFxOff(0, 0, 1);
            else
                r.seq.setEarlyShift(0, 0.0);
            r.runUntilPpq(3.1);

            const auto ons = r.of(NoteKind::On, 0);
            REQUIRE(ons.size() == 4);
            CHECK(ons[0].frame == 0);
            CHECK(ons[1].frame == now);
            CHECK(ons[2].frame == frameOf(1.875)); // already heard when SHIFT was removed
            CHECK(ons[3].frame == frameOf(3.0));
        }
}

TEST_CASE("generative: GATE keeps stored steps, ADD fills gaps, PLAY dresses a hit", "[seq][generative]")
{
    std::initializer_list<int> all {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    Rig gate;
    gate.setPattern(0, 0, pattern(16, 0, all, 90));
    gate.seq.setGenerative(0, 0, still(4, 16, 1));
    gate.clock.play();
    gate.runUntilPpq(4.01);
    const auto gated = gate.of(NoteKind::On, 0);
    REQUIRE(gated.size() >= 4);
    CHECK(gated[0].e.velocity == 90);
    CHECK(gated[1].frame == frameOf(1.0));
    CHECK(gated[3].frame == frameOf(3.0));

    Rig added;
    added.setPattern(0, 0, pattern(16, 0, {1}, 70));
    added.seq.setGenerative(0, 0, still(4, 16, 2));
    added.clock.play();
    added.runUntilPpq(4.01);
    const auto ons = added.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 5);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(0.25));
    CHECK(ons[1].e.velocity == 70);
    CHECK(ons[0].e.velocity == 100);

    Rig dressed;
    dressed.setPattern(0, 0, pattern(16, 0, {0}, 40));
    dressed.seq.setGenerative(0, 0, still(4, 16, 0));
    dressed.clock.play();
    dressed.runUntilPpq(4.01);
    const auto play = dressed.of(NoteKind::On, 0);
    REQUIRE(play.size() >= 4);
    CHECK(play[0].e.velocity == 40);
    CHECK(play[1].e.velocity == 100);
    CHECK(play[1].frame == frameOf(1.0));
}

TEST_CASE("generative: a frozen track keeps its printed hits on both grids until MIDI FX is re-enabled",
          "[seq][generative][freeze]")
{
    const bool own = GENERATE(false, true);
    const int route = GENERATE(0, 1, 2); // PLAY, GATE, ADD
    CAPTURE(own, route);
    Rig r;
    auto p = pattern(16, 0, {1}, 87);
    if (own)
        p.loops.length[0] = 8;
    p.midiFxOff[0] = true;
    p.printedGenerator[0] = true;
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, still(1, 8, route));
    r.clock.play();
    r.runUntilPpq(3.95);
    const auto printed = r.of(NoteKind::On, 0);
    REQUIRE(printed.size() == (own ? 2u : 1u));
    CHECK(printed[0].frame == frameOf(0.25));
    CHECK(printed[0].e.velocity == 87);
    if (own)
        CHECK(printed[1].frame == frameOf(2.25));

    p.midiFxOff[0] = false;
    r.setPattern(0, 0, p);
    r.hits.clear();
    r.runUntilPpq(5.95);
    const auto live = r.of(NoteKind::On, 0);
    REQUIRE(live.size() == (route == 1 ? 0u : route == 2 ? 2u : 1u));
    if (route != 1)
        CHECK(live[0].frame == frameOf(4.0));
}

TEST_CASE("generative: a bare hit does not inherit another step's lock", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.setLock({1, 0, model::LockSlot::Volume, 11.0}); // a lock with no trigger, first in the list
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, still(4, 16));
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].e.locks == nullptr);
    CHECK(ons[1].e.locks == nullptr);
}

TEST_CASE("generative: a track loop of its own still steps the cell", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.loops.length[0] = 8; // own grid, 1/16, the first half of the pattern
    r.setPattern(0, 0, p);
    auto g = still(2, 0); // LENGTH 0 follows the 8-step loop: hits on 0 and 4, then again
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(1.0));
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(ons[3].frame == frameOf(3.0));
}

TEST_CASE("GENERATE RANDOM draws on the track grid and HALF alternates actual BODY hits", "[seq][generative]")
{
    auto g = still(8, 16);
    g.cell = model::kGenCellRandom;
    const auto start = engine::seq::GenClock::at(0.0, 0.125);
    for (int depth : {0, 75})
    {
        g.woggle = static_cast<std::uint8_t>(depth);
        g.rate = 0;
        auto half = g;
        half.part = 3;
        int hits = 0;
        bool different = false, previous = false;
        for (int i = 0; i < 256; ++i)
        {
            if (i % 16 == 0)
                hits = 0;
            const auto clock = start.advance(i);
            const bool body = decide(g, false, i % 16, 16, clock, 0, 1).hit;
            if (i > 0 && i % 2 == 0 && previous != body)
                different = true;
            CHECK(decide(half, false, i % 16, 16, clock, 0, 1).hit == (body && hits % 2 == 0));
            hits += body ? 1 : 0;
            previous = body;
        }
        CHECK(different);
    }
}

TEST_CASE("GENERATE RANDOM HALF follows BODY after seeks, grid changes and edits", "[seq][generative]")
{
    using engine::seq::GenClock;
    auto g = still(32, 0, 0, 3);
    g.cell = model::kGenCellRandom;
    g.woggle = 83;
    g.rate = 0;
    g.burst = 90;
    engine::seq::RandomHalf half;
    const auto check = [&](GenClock origin, int span, std::uint64_t seed, std::uint64_t starts)
    {
        auto body = g;
        body.part = 0;
        base::StepMask expected;
        bool keep = true;
        for (int i = 0; i < span; ++i)
        {
            if (decide(body, false, i, span, origin.advance(i), seed, starts).hit)
            {
                expected[static_cast<std::size_t>(i)] = keep;
                keep = ! keep;
            }
        }
        const auto visit = [&](int i)
        {
            CAPTURE(i, span, origin.tick, origin.stride, seed, starts);
            const auto d = decide(g, false, i, span, origin.advance(i), seed, starts, &half);
            CHECK(d.hit == expected[static_cast<std::size_t>(i)]);
        };
        // Start late, repeat a point, then move back across a swing or offset boundary.
        for (int i : {span - 1, span - 1, span - 3, span - 2, 1, 10, 0})
            visit(i);
        for (int i = 0; i < span; ++i)
            visit(i);
    };
    check({-48, 12}, 128, 7, 1);
    check({-48, 16}, 128, 7, 1);
    check({-48, 16}, 128, 7, 2);
    check({-48, 16}, 128, 0, 2);
    check({-48, 16}, 31, 0, 2);
    g.rotate = 13;
    check({-48, 16}, 31, 0, 2);
    check({448, 16}, 31, 0, 2);
    g.woggle = 0;
    g.hits = 12;
    check({448, 16}, 31, 0, 2);
}

TEST_CASE("GENERATE fades a zero-velocity PARAM only when it becomes a note", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.cells[0][6].trig = model::Trig::Param;
    p.setLock({6, 0, model::LockSlot::Velocity, 0.0});
    if (GENERATE(false, true))
        p.loops.length[0] = 8;
    const bool voiced = GENERATE(false, true);
    r.setPattern(0, 0, p);
    if (voiced)
        r.seq.setGenerative(0, 0, still(8, 8));
    r.clock.play();
    // Step 7 and its fade both fall in the same block at 120 BPM.
    r.run(33075 / engine::kBlockFrames + 1);
    CHECK(r.seq.zeroLockFades().size() == (voiced ? 1u : 0u));
}

TEST_CASE("GENERATE and a frozen track with an empty downbeat share the transport grid", "[seq][generative][frozen]")
{
    Rig r;
    const auto p = pattern(16, 1, {});
    engine::seq::PrintRegions prints {};
    prints[1] = {0, 88200, 120.0f};
    const auto* data = engine::seq::buildPattern(p, base::kStepsPerPattern, 1u << 1, prints);
    r.owned.push_back(data);
    r.seq.install(0, 0, data);
    r.sw.setPatternLength(0, 0, p.length);
    r.seq.setGenerative(0, 0, still(4, 16));
    r.clock.play();
    std::vector<std::int64_t> starts;
    while (r.clock.ppqAt(r.clock.block) < 4.01)
    {
        r.step();
        for (const auto& print : r.seq.printStarts())
        {
            CHECK(print.track == 1);
            starts.push_back(r.lastBlockStart + print.frame);
        }
    }
    REQUIRE(starts.size() == 2);
    CHECK(starts[0] == frameOf(0.0));
    CHECK(starts[1] == frameOf(4.0));
    CHECK(r.of(NoteKind::On, 1).empty());
    const auto hits = r.of(NoteKind::On, 0);
    REQUIRE(hits.size() == 5);
    for (std::size_t i = 0; i < hits.size(); ++i)
        CHECK(hits[i].frame == frameOf(static_cast<double>(i)));
}

TEST_CASE("GENERATE SEED 1–16 ignores the session seed and the transport starts; LINK does not", "[seq][generative]")
{
    using engine::seq::woggleAt;
    GenSpec g = still(5, 16);
    g.woggle = 70;
    g.smooth = 40;
    g.disturb = 50;
    g.burst = 60;
    g.rate = 0; // a new sample every sixteenth
    const auto same = [](const engine::seq::GenChaos& a, const engine::seq::GenChaos& b) {
        return a.stepped == b.stepped && a.woggled == b.woggled && a.hitDelta == b.hitDelta &&
               a.rotDelta == b.rotDelta && a.velocity == b.velocity && a.burstRatchet == b.burstRatchet;
    };
    GenSpec r = still(6, 16);
    r.cell = model::kGenCellRandom;
    for (int seed = 0; seed <= 16; ++seed) // lint-ok: LINK and SEED 1–16
    {
        CAPTURE(seed);
        g.seed = r.seed = static_cast<std::uint8_t>(seed);
        int moved = 0, drawn = 0;
        for (long long clock = -8; clock < 256; ++clock) // lint-ok: a sample of sixteenths
        {
            const auto a = woggleAt(g, 16, clock, 1, 1);
            const auto b = woggleAt(g, 16, clock, 0xC0FFEE, 7);
            moved += same(a, b) ? 0 : 1;
            const auto at = engine::seq::GenClock::at(static_cast<double>(clock) * 0.25); // sixteenths to quarters
            const bool x = engine::seq::cellHit(r, 6, 16, 0, 0, static_cast<int>(clock & 15), at, 1, 1);
            const bool y = engine::seq::cellHit(r, 6, 16, 0, 0, static_cast<int>(clock & 15), at, 0xC0FFEE, 7);
            drawn += x == y ? 0 : 1;
        }
        if (seed == 0)
        {
            CHECK(moved > 200); // LINK: another session or another PLAY, another stream
            CHECK(drawn > 40);
        }
        else
        {
            CHECK(moved == 0);
            CHECK(drawn == 0);
        }
    }
    // Each SEED is still its own stream.
    GenSpec three = g, four = g;
    three.seed = 3;
    four.seed = 4;
    int differ = 0;
    for (long long clock = 0; clock < 64; ++clock) // lint-ok: a sample of sixteenths
        differ += woggleAt(three, 16, clock, 0, 0).stepped != woggleAt(four, 16, clock, 0, 0).stepped ? 1 : 0;
    CHECK(differ > 50);
}

TEST_CASE("GENERATE SEED 1–16 plays the same on every PLAY and in another session; LINK draws anew",
          "[seq][generative]")
{
    struct Note
    {
        long long step;
        int velocity, ratchet;
        bool operator== (const Note&) const = default;
    };
    const auto notes = [](const Rig& rig, std::int64_t origin) {
        std::vector<Note> out;
        for (const auto& h : rig.of(NoteKind::On, 0))
            out.push_back({std::llround(static_cast<double>(h.frame - origin) / 5512.5), h.e.velocity, h.e.ratchet});
        return out;
    };
    const auto play = [&](Rig& rig) {
        rig.hits.clear();
        const std::int64_t origin = rig.clock.block * engine::kBlockFrames;
        rig.clock.play();
        rig.runUntilPpq(32.0 - 0.01); // 8 passes of 16 steps
        rig.clock.stop();
        rig.run(4);
        return notes(rig, origin);
    };
    for (const int seed : {0, 3, 16})
    {
        CAPTURE(seed);
        GenSpec g = still(6, 16);
        g.cell = model::kGenCellRandom;
        g.woggle = 60;
        g.burst = 50;
        g.rate = 1;
        g.seed = static_cast<std::uint8_t>(seed);
        Rig a, b;
        b.seq.setChanceSeed(0x5EEDu); // another session
        for (Rig* rig : {&a, &b})
        {
            rig->setPattern(0, 0, pattern(16, 0, {}));
            rig->seq.setGenerative(0, 0, g);
        }
        const auto first = play(a);
        const auto again = play(a);
        const auto other = play(b);
        REQUIRE(first.size() > 16);
        if (seed == 0)
        {
            CHECK(again != first);
            CHECK(other != first);
        }
        else
        {
            CHECK(again == first);
            CHECK(other == first);
        }
    }
}

TEST_CASE("GENERATE FREE SLIDE plays each hit off its step, on the pattern's grid and a track's own",
          "[seq][generative][slide]")
{
    for (const bool own : {false, true})
    {
        CAPTURE(own);
        Rig r;
        auto p = pattern(16, 0, {});
        if (own)
        {
            p.loops.length[0] = 8;
            p.loops.rate[0] = model::TrackRate::Eighth; // a FREE slide counts in the track's own step
        }
        r.setPattern(0, 0, p);
        auto g = still(4, 8);
        g.woggle = 100;
        g.rate = 0;
        g.seed = 3; // a stream of its own: the same chaos in every session
        g.dest = engine::seq::kGenToSlide;
        g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
        r.seq.setGenerative(0, 0, g);
        r.clock.play();
        r.runUntilPpq(3.5);

        const double step = own ? 0.5 : 0.25;
        const int span = own ? 8 : 16;
        std::vector<std::int64_t> expected;
        int offGrid = 0;
        for (int k = 0; k < 24; ++k)
        {
            const auto d = decide(g, false, k % span, span, engine::seq::GenClock::at(k * step, step), 0, 0);
            const double q = (k + static_cast<double>(d.offset) / engine::seq::kGenSlideUnits) * step;
            if (d.play && q >= 0.0 && q < 3.0)
            {
                expected.push_back(frameOf(q));
                offGrid += d.offset != 0 ? 1 : 0;
            }
        }
        CHECK(offGrid > 0);
        std::vector<std::int64_t> played;
        for (const auto& h : r.of(NoteKind::On, 0))
            if (h.frame < frameOf(3.0))
                played.push_back(h.frame);
        std::sort(expected.begin(), expected.end());
        std::sort(played.begin(), played.end());
        REQUIRE(played.size() == expected.size());
        for (std::size_t i = 0; i < played.size(); ++i)
            CHECK(std::llabs(played[i] - expected[i]) <= 1);
    }
}

TEST_CASE("GENERATE FREE SLIDE adds to a track's OFF SET within its range", "[seq][generative][slide]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    auto g = still(16, 16); // every step a hit, so each step's note is the one that slid nearest to it
    g.woggle = 100;
    g.rate = 0;
    g.seed = 5;
    g.dest = engine::seq::kGenToSlide;
    g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
    r.seq.setGenerative(0, 0, g);
    r.seq.setTrackOffset(0, 0, 40);
    r.clock.play();
    r.runUntilPpq(3.5);
    std::vector<std::int64_t> expected;
    for (int k = 0; k < 16; ++k)
    {
        const auto d = decide(g, false, k, 16, engine::seq::GenClock::at(k * 0.25), 0, 0);
        const double off =
            std::clamp(40 + static_cast<double>(d.offset) / engine::seq::kGenSlidePerOffset, -47.0, 47.0);
        if (const double q = (k + off / 48.0) * 0.25; d.play && q < 3.0)
            expected.push_back(frameOf(q));
    }
    std::vector<std::int64_t> played;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.frame < frameOf(3.0))
            played.push_back(h.frame);
    std::sort(expected.begin(), expected.end());
    std::sort(played.begin(), played.end());
    REQUIRE(played.size() == expected.size());
    for (std::size_t i = 0; i < played.size(); ++i)
        CHECK(std::llabs(played[i] - expected[i]) <= 1);
}

TEST_CASE("GENERATE FREE SLIDE keeps a hit on the swing of the step it started on", "[seq][generative][slide]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    auto g = still(4, 8);
    g.woggle = 100;
    g.rate = 0;
    g.seed = 3;
    g.dest = engine::seq::kGenToSlide;
    g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
    r.seq.setGenerative(0, 0, g);
    r.seq.setSwing(150); // half a step late on the odd steps
    r.clock.play();
    r.runUntilPpq(3.5);
    constexpr double step = 0.25, swing = 0.5 * step;
    std::vector<std::int64_t> expected;
    int crossed = 0;
    for (int k = 0; k < 16; ++k)
    {
        const auto d = decide(g, false, k, 16, engine::seq::GenClock::at(k * step), 0, 0);
        // The hit plays where it started (its step and that step's swing) plus its slide: no jump of the swing when it
        // drifts into a neighbour's window.
        const bool swung = ((k + d.from) & 1) != 0;
        const double q =
            k * step + (swung ? swing : 0.0) + static_cast<double>(d.offset) / engine::seq::kGenSlideUnits * step;
        crossed += d.play && d.from != 0 ? 1 : 0;
        if (d.play && q < 3.0)
            expected.push_back(frameOf(q));
    }
    CHECK(crossed > 0);
    std::vector<std::int64_t> played;
    for (const auto& h : r.of(NoteKind::On, 0))
        if (h.frame < frameOf(3.0))
            played.push_back(h.frame);
    std::sort(expected.begin(), expected.end());
    std::sort(played.begin(), played.end());
    REQUIRE(played.size() == expected.size());
    for (std::size_t i = 0; i < played.size(); ++i)
        CHECK(std::llabs(played[i] - expected[i]) <= 1);
}
