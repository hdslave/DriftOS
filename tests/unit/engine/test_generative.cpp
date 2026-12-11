// GENERATE: the Euclidean cell, the clocked chaos, and the sequencer playing it on the transport grid.
#include "SeqRig.h"

#include "engine/seq/Generative.h"
#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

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
    using engine::seq::phaseClock;
    using engine::seq::stepClock;
    // 1/8: two 16ths a step. At 16th 10 the grid point is k = 5; phase 1 of that cycle sounded at 16th 2.
    CHECK(phaseClock(10, 1, 8, 0.5, model::PhaseReset::Free, 16) == 2);
    CHECK(phaseClock(10, 5, 8, 0.5, model::PhaseReset::Free, 16) == 10);
    // RESET PATTERN restarts the count on the pass, so phase 0 of the pass that holds 16th 20 is 16th 16.
    CHECK(phaseClock(20, 0, 3, 0.5, model::PhaseReset::Pattern, 16) == 16);
    CHECK(phaseClock(20, 1, 3, 0.5, model::PhaseReset::Pattern, 16) == 18);
    for (int phase = 0; phase < 16; ++phase)
        CHECK(phaseClock(21, phase, 16, 0.25, model::PhaseReset::Free, 16) == stepClock(21, phase, 16));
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
