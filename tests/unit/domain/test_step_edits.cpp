// domain/StepEdits: SHIFT rotates one track's cells inside its area with the locks travelling, consecutive detents are
// one undo step; CLEAR TRIGGERS drops cells and their locks; QUANTIZE zeroes offsets (cell and lock); STEP entry
// toggles. Every edit undoes to the exact pattern.
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
model::Pattern& pat(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].patterns[2];
}
model::StepCell full(int velocity = 127)
{
    model::StepCell c;
    c.trig = model::Trig::Full;
    c.velocity = static_cast<std::uint8_t>(velocity);
    return c;
}
constexpr domain::TrackPattern kAt {1, 2, 5};
} // namespace

TEST_CASE("domain: shift ranges follow SHIFT AREA and the pattern length (SEQ-036)", "[domain]")
{
    CHECK(domain::shiftRange(64, -1).count == 64);
    CHECK(domain::shiftRange(40, 1).first == 16);
    CHECK(domain::shiftRange(40, 2).count == 8);
    CHECK(domain::shiftRange(16, 2).count == 0);
    CHECK(domain::barSteps(1, 0x3) == (std::uint64_t {0x3} << 16));
}

TEST_CASE("domain: SHIFT rotates the track's cells and locks, detents coalesce, undo is exact", "[domain]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    pat(bus).length = 32;
    pat(bus).cells[5][0] = full(10);
    pat(bus).cells[5][15] = full(20);
    pat(bus).cells[6][0] = full(30); // another track: untouched
    pat(bus).setLock({0, 5, model::LockSlot::Pitch, 3.0, {}});
    pat(bus).setLock({0, 6, model::LockSlot::Pitch, 4.0, {}});
    const auto before = pat(bus);

    REQUIRE(domain::shiftSteps(bus, kAt, 0, 1)); // BAR 1: steps 0–15
    now = 50;
    REQUIRE(domain::shiftSteps(bus, kAt, 0, 1));
    const auto& p = bus.project().scenes[1].patterns[2];
    CHECK(p.cells[5][2].velocity == 10);
    CHECK(p.cells[5][1].velocity == 20); // 15 wrapped to 0, then 1
    CHECK(p.cells[6][0].velocity == 30);
    REQUIRE(p.lock(2, 5, model::LockSlot::Pitch) != nullptr);
    CHECK(p.lock(0, 5, model::LockSlot::Pitch) == nullptr);
    CHECK(p.lock(0, 6, model::LockSlot::Pitch) != nullptr);
    CHECK(std::is_sorted(p.locks.begin(), p.locks.end(), model::StepLock::before));
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);

    // ALL: the whole 32 steps; a bar past the end does nothing.
    REQUIRE(domain::shiftSteps(bus, kAt, -1, -1));
    CHECK(bus.project().scenes[1].patterns[2].cells[5][31].velocity == 10);
    CHECK_FALSE(domain::shiftSteps(bus, kAt, 3, 1));
}

TEST_CASE("domain: CLEAR TRIGGERS and QUANTIZE on masked steps, one undo step each", "[domain]")
{
    edit::CommandBus bus;
    auto c = full();
    c.offset = 7;
    pat(bus).cells[5][16] = c;
    pat(bus).cells[5][17] = full();
    pat(bus).cells[5][18] = full();
    pat(bus).setLock({17, 5, model::LockSlot::Offset, -5.0, {}});
    pat(bus).setLock({18, 5, model::LockSlot::Volume, 9.0, {}});
    const auto before = pat(bus);

    CHECK(domain::countTriggers(pat(bus), 5, domain::barSteps(1, 0xFFFF)) == 3);
    CHECK(domain::quantizeOffsets(bus, kAt, domain::barSteps(1, 0b111)) == 2);
    CHECK(bus.project().scenes[1].patterns[2].cells[5][16].offset == 0);
    CHECK(bus.project().scenes[1].patterns[2].lock(17, 5, model::LockSlot::Offset) == nullptr);
    CHECK(domain::quantizeOffsets(bus, kAt, domain::barSteps(1, 0b111)) == 0); // nothing left: no command

    CHECK(domain::clearTriggers(bus, kAt, domain::barSteps(1, 0b110)) == 2);
    const auto& p = bus.project().scenes[1].patterns[2];
    CHECK(p.cells[5][17].empty());
    CHECK(p.lock(18, 5, model::LockSlot::Volume) == nullptr);
    CHECK_FALSE(p.cells[5][16].empty());
    CHECK(bus.history().undoDepth() == 2);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);
}

TEST_CASE("domain: STEP entry clears hidden locks and timing only at the target, with exact undo", "[domain][step-fresh]")
{
    edit::CommandBus bus;
    auto& p = pat(bus);
    p.cells[5][20] = {model::Trig::Off, 3, -35, 4};
    p.setLock({20, 5, model::LockSlot::Volume, 12.0});
    p.setLock({20, 5, model::LockSlot::Pitch, -12.0});
    p.setLock({20, 5, model::LockSlot::Velocity, 0.0});
    p.setLock({20, 6, model::LockSlot::Pitch, 7.0});
    p.setLock({21, 5, model::LockSlot::Pitch, 3.0});
    const auto before = p;
    REQUIRE(domain::toggleStep(bus, kAt, 20, model::Trig::Full));
    CHECK(p.cells[5][20] == full());
    CHECK(p.locks.size() == 2);
    CHECK(p.lock(20, 6, model::LockSlot::Pitch));
    CHECK(p.lock(21, 5, model::LockSlot::Pitch));
    REQUIRE(bus.undo());
    CHECK(p == before);
    REQUIRE(bus.redo());
    CHECK(p.locks.size() == 2);
    p.setLock({20, 5, model::LockSlot::Pitch, 8.0});
    const auto programmed = p;
    CHECK_FALSE(domain::toggleStep(bus, kAt, 20, model::Trig::Full));
    CHECK(p.cells[5][20].empty());
    CHECK_FALSE(p.lock(20, 5, model::LockSlot::Pitch));
    REQUIRE(bus.undo());
    CHECK(p == programmed);
}

TEST_CASE("domain: STEP entry sets a trigger of the entry type and clears a set one", "[domain]")
{
    edit::CommandBus bus;
    CHECK(domain::toggleStep(bus, kAt, 20, model::Trig::Half));
    CHECK(bus.project().scenes[1].patterns[2].cells[5][20].trig == model::Trig::Half);
    CHECK_FALSE(domain::toggleStep(bus, kAt, 20, model::Trig::Half));
    CHECK(bus.project().scenes[1].patterns[2].cells[5][20].empty());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2].cells[5][20].trig == model::Trig::Half);
}

TEST_CASE("domain: MOTION clears a step's lock, a lane, or every lane of the track", "[domain]")
{
    edit::CommandBus bus;
    pat(bus).length = 32;
    pat(bus).setLock({3, 5, model::LockSlot::Volume, 1.0, {}});
    pat(bus).setLock({9, 5, model::LockSlot::Volume, 2.0, {}});
    pat(bus).setLock({9, 5, model::LockSlot::Offset, 4.0, {}});
    pat(bus).setLock({40, 5, model::LockSlot::Pan, 4.0, {}}); // beyond the length: not a lane
    pat(bus).setLock({9, 6, model::LockSlot::Volume, 3.0, {}}); // another track
    const auto before = pat(bus);

    base::StepMask steps;
    const auto lanes = domain::lockedSlots(pat(bus), 5, &steps);
    CHECK(lanes == ((std::uint64_t {1} << static_cast<int>(model::LockSlot::Volume))
                    | (std::uint64_t {1} << static_cast<int>(model::LockSlot::Offset))));
    CHECK(steps == ((std::uint64_t {1} << 3) | (std::uint64_t {1} << 9)));

    const int volume = static_cast<int>(model::LockSlot::Volume);
    CHECK(domain::clearLocks(bus, kAt, volume, 3) == 1);
    CHECK(bus.project().scenes[1].patterns[2].lock(3, 5, model::LockSlot::Volume) == nullptr);
    CHECK(domain::clearLocks(bus, kAt, volume, 3) == 0); // nothing there: no command
    CHECK(domain::clearLocks(bus, kAt, volume) == 1);
    CHECK(domain::clearAllLocks(bus, kAt) == 2);
    CHECK(bus.project().scenes[1].patterns[2].lock(9, 6, model::LockSlot::Volume) != nullptr);
    CHECK(bus.history().undoDepth() == 3);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);
}

TEST_CASE("domain: POLYMETER loop, RATE and RESET edits; the whole pattern is stored as no loop", "[domain][polymeter]")
{
    edit::CommandBus bus;
    pat(bus).length = 16;
    const auto before = pat(bus);
    REQUIRE(domain::setTrackLoop(bus, kAt, 0, 12));
    const auto& p = bus.project().scenes[1].patterns[2];
    CHECK(p.loops.start[5] == 0);
    CHECK(p.loops.length[5] == 12);
    REQUIRE(domain::setTrackLoop(bus, kAt, 4, 130)); // clamped at the end of the eight-bar grid
    CHECK(p.loops.start[5] == 4);
    CHECK(p.loops.length[5] == base::kStepsPerPattern - 4);
    REQUIRE(domain::setTrackLoop(bus, kAt, 0, 16)); // the whole pattern: it follows LENGTH again
    CHECK(p.loops.length[5] == 0);
    CHECK_FALSE(domain::setTrackLoop(bus, kAt, 0, 16));
    REQUIRE(domain::setTrackRate(bus, kAt, model::TrackRate::EighthTriplet));
    CHECK(p.loops.rate[5] == model::TrackRate::EighthTriplet);
    CHECK_FALSE(domain::setTrackRate(bus, kAt, model::TrackRate::EighthTriplet));
    REQUIRE(domain::setLoopReset(bus, kAt, model::PhaseReset::Pattern));
    CHECK(p.loops.reset == model::PhaseReset::Pattern);
    CHECK(p.loops.rate[4] == model::TrackRate::Sixteenth); // other tracks untouched
    while (bus.undo())
        ;
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: MOTION lanes past slot 63 (the GRAIN knobs) go to the second word", "[domain][grain]")
{
    edit::CommandBus bus;
    pat(bus).setLock({2, 5, model::LockSlot::GrainSize, 90.0, {}});   // slot 63: first word
    pat(bus).setLock({4, 5, model::LockSlot::GrainSpread, 10.0, {}});  // slot 66: second word
    pat(bus).setLock({4, 5, model::LockSlot::Volume, 1.0, {}});
    base::StepMask steps;
    std::uint64_t high = 0;
    const auto lanes = domain::lockedSlots(pat(bus), 5, &steps, &high);
    constexpr int kWord = 64; // the slots of one mask word
    CHECK(lanes == ((std::uint64_t {1} << static_cast<int>(model::LockSlot::GrainSize))
                    | (std::uint64_t {1} << static_cast<int>(model::LockSlot::Volume))));
    CHECK(high == (std::uint64_t {1} << (static_cast<int>(model::LockSlot::GrainSpread) - kWord)));
    CHECK(steps == ((std::uint64_t {1} << 2) | (std::uint64_t {1} << 4)));
    // Without the out-parameter the first word is unchanged (a caller of slots 0–63 only).
    CHECK(domain::lockedSlots(pat(bus), 5) == lanes);
    const int spread = static_cast<int>(model::LockSlot::GrainSpread);
    CHECK(domain::clearLocks(bus, kAt, spread) == 1);
    CHECK(bus.project().scenes[1].patterns[2].lock(4, 5, model::LockSlot::GrainSpread) == nullptr);
}

TEST_CASE("domain: quantizeNoteStarts snaps micro timing inside each step to the grid and swing", "[domain]")
{
    edit::CommandBus bus;
    pat(bus).length = 32;
    auto& c = pat(bus).cells[5];
    for (int s = 0; s < 6; ++s)
        c[s] = full(); // steps 0–5 (step 5 stays empty below)
    c[0].offset = 5;  // 12.5 ticks: 1/32 grid → 0
    c[1].offset = 18; // 45 ticks: 1/32 grid → 60 ticks = +24 (1/48 steps)
    c[2].offset = 1;
    pat(bus).setLock({2, 5, model::LockSlot::Offset, 30.0, {}}); // 75 ticks: 1/32 grid → +24, lock dropped
    c[3].offset = -10; // −25 ticks: 1/32 grid → 0
    c[4].offset = 15;  // 37.5 ticks: 1/32 grid → 60 ticks = +24
    c[5] = {};         // an empty step is not a note: untouched
    c[5].offset = 17;
    base::StepMask mask;
    for (int s = 0; s < 6; ++s)
        mask.set(static_cast<std::size_t>(s));
    CHECK(domain::snapNoteOffsets(pat(bus), 5, mask, 60, 0) == 5);
    CHECK(c[0].offset == 0);
    CHECK(c[1].offset == 24);
    CHECK(c[2].offset == 24);
    CHECK(pat(bus).lock(2, 5, model::LockSlot::Offset) == nullptr);
    CHECK(c[3].offset == 0);
    CHECK(c[4].offset == 24);
    CHECK(c[5].offset == 17);
    CHECK(domain::snapNoteOffsets(pat(bus), 5, mask, 60, 0) == 0); // already on the grid

    // 1/16T: 40-tick lines, inside the step's ±47/48 range (0, ±16, ±32)
    edit::CommandBus triplet;
    pat(triplet).cells[5][4] = full();
    pat(triplet).cells[5][4].offset = 15; // 37.5 ticks → +40 ticks = +16
    CHECK(domain::snapNoteOffsets(pat(triplet), 5, domain::barSteps(0, 0b10000), 40, 0) == 1);
    CHECK(pat(triplet).cells[5][4].offset == 16);

    // Swing moves every odd grid line (±swing % × grid / 2 ticks): 1/16 grid, +50 % → +30 ticks = +12.
    edit::CommandBus swung;
    for (int s = 0; s < 4; ++s)
        pat(swung).cells[5][s] = full();
    CHECK(domain::snapNoteOffsets(pat(swung), 5, domain::barSteps(0, 0b1111), 120, 50) == 2);
    CHECK(pat(swung).cells[5][0].offset == 0);  // step 0: an even grid line
    CHECK(pat(swung).cells[5][1].offset == 12); // step 1: late
    CHECK(pat(swung).cells[5][2].offset == 0);
    CHECK(pat(swung).cells[5][3].offset == 12);

    // The command is one undo step labelled QUANTIZE, and a no-op when nothing moves.
    edit::CommandBus edit;
    pat(edit).cells[5][1] = full();
    pat(edit).cells[5][1].offset = 18;
    const auto before = pat(edit);
    CHECK(domain::quantizeNoteStarts(edit, kAt, domain::barSteps(0, 0b10), 60, 0) == 1);
    CHECK(pat(edit).cells[5][1].offset == 24);
    CHECK(edit.undoLabel() == "QUANTIZE");
    REQUIRE(edit.undo());
    CHECK(pat(edit) == before);
    CHECK(domain::quantizeNoteStarts(edit, kAt, domain::barSteps(0, 0b10), 60, 0) == 1);
    REQUIRE(edit.undo());
    pat(edit).cells[5][1].offset = 24; // already on the 1/32 grid
    CHECK(domain::quantizeNoteStarts(edit, kAt, domain::barSteps(0, 0b10), 60, 0) == 0);
}
