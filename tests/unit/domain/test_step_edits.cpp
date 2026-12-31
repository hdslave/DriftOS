// domain/StepEdits: SHIFT rotates one track's cells inside its area with the locks travelling, consecutive detents are
// one undo step; CLEAR TRIGGERS drops cells and their locks; QUANTIZE zeroes offsets (cell and lock); STEP entry
// toggles. Every edit undoes to the exact pattern.
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "model/DrumPads.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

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

TEST_CASE("domain: a slice goes on steps as one undo step and keeps what the steps already have",
          "[domain][step-slice]")
{
    using model::LockSlot;
    edit::CommandBus bus;
    auto& p = pat(bus);
    p.length = 24;
    auto& cells = p.cells[5];
    cells[2] = {model::Trig::Off, 3, -35, 4}; // an unlit step with an old pattern's timing and locks
    p.setLock({2, 5, LockSlot::Pitch, -12.0});
    p.setLock({2, 5, LockSlot::Slice, 9.0, model::LockChange::Hold});
    cells[3] = {model::Trig::Param, 80, 6, 0};
    p.setLock({3, 5, LockSlot::Volume, 40.0});
    cells[4] = {model::Trig::Half, 81, 7, 2};
    cells[6] = {model::Trig::Full, 82, -8, 3};
    p.setLock({6, 5, LockSlot::Slice, 1.0, model::LockChange::Hold});
    p.setLock({6, 5, LockSlot::Pan, 5.0});
    cells[7] = full(70);
    p.setLock({7, 5, LockSlot::Slice, 11.0}); // has the slice already
    p.setLock({2, 6, LockSlot::Pitch, 7.0});  // another track
    const auto before = p;

    base::StepMask steps;
    for (int s : {1, 2, 3, 4, 6, 7, 24, 127}) // 25 and 128 are past the pattern's length
        steps[static_cast<std::size_t>(s)] = true;
    CHECK(domain::setStepSlice(bus, kAt, steps, 11) == 5);
    const auto sliceAt = [&](int step) {
        const auto* l = p.lock(step, 5, LockSlot::Slice);
        return l != nullptr ? l->value : -1.0;
    };
    for (int s : {1, 2, 3, 4, 6, 7})
    {
        CAPTURE(s);
        CHECK(cells[static_cast<std::size_t>(s)].trig == model::Trig::Full);
        CHECK(sliceAt(s) == 11.0);
    }
    CHECK(cells[1] == full());
    CHECK(cells[2] == full()); // fresh
    CHECK(p.lock(2, 5, LockSlot::Pitch) == nullptr);
    CHECK(p.lock(2, 5, LockSlot::Slice)->change == model::LockChange::Revert);
    CHECK(cells[3] == model::StepCell {model::Trig::Full, 80, 6, 0});
    CHECK(p.lock(3, 5, LockSlot::Volume) != nullptr);
    CHECK(cells[4] == model::StepCell {model::Trig::Full, 81, 7, 2});
    CHECK(cells[6] == before.cells[5][6]);
    CHECK(p.lock(6, 5, LockSlot::Pan) != nullptr);
    CHECK(p.lock(6, 5, LockSlot::Slice)->change == model::LockChange::Hold);
    CHECK(cells[24].empty());
    CHECK(cells[127].empty());
    CHECK(p.lock(2, 6, LockSlot::Pitch) != nullptr);
    const auto after = p;
    CHECK(domain::setStepSlice(bus, kAt, steps, 11) == 0); // nothing left to change
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(bus.undo());
    CHECK(p == before);
    REQUIRE(bus.redo());
    CHECK(p == after);

    CHECK(domain::setStepSlice(bus, kAt, steps, -1) == 0);
    CHECK(domain::setStepSlice(bus, kAt, steps, base::kSlices) == 0);
    CHECK(domain::setStepSlice(bus, kAt, {}, 3) == 0);
    const_cast<model::Project&>(bus.project()).scenes[1].tracks[5].type = model::TrackType::Midi;
    CHECK(domain::setStepSlice(bus, kAt, steps, 3) == 0); // only a SAMPLE track has slices
    CHECK(p == after);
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

TEST_CASE("domain: setStepPitches keeps what a lit step has and writes nothing it cannot hold", "[domain][step-scale]")
{
    using model::LockSlot;
    edit::CommandBus bus;
    auto& p = pat(bus);
    auto& track = const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
    track.type = model::TrackType::Midi;
    p.length = 8;
    const auto steps = [](std::initializer_list<int> list) {
        base::StepMask mask;
        for (const int s : list)
            mask |= base::stepBit(s);
        return mask;
    };
    const auto pads = [](std::initializer_list<int> list) {
        domain::PadPitches out;
        for (const int semitones : list)
            out.add(semitones);
        return out;
    };
    const auto value = [&](int step, LockSlot slot) {
        const auto* lock = p.lock(step, 5, slot);
        return lock != nullptr ? lock->value : -1.0;
    };
    auto param = full(50);
    param.trig = model::Trig::Param;
    p.cells[5][1] = full(40);
    p.cells[5][2] = param;
    p.setLock({1, 5, LockSlot::Pan, 0.25});
    p.setLock({1, 5, LockSlot::MidiNote, 40.0, model::LockChange::Hold});
    p.setLock({2, 5, LockSlot::Pan, 0.5});
    p.setLock({3, 5, LockSlot::Pan, 0.75}); // hidden: step 4 is unlit
    const auto before = p;

    CHECK(domain::setStepPitches(bus, kAt, steps({1, 2, 3, 9}), pads({7}), model::Trig::Half) == 3);
    CHECK(p.cells[5][1] == full(40));
    CHECK(value(1, LockSlot::Pan) == 0.25);
    CHECK(value(1, LockSlot::MidiNote) == 67.0);
    CHECK(p.lock(1, 5, LockSlot::MidiNote)->change == model::LockChange::Hold);
    CHECK(p.cells[5][2].trig == model::Trig::Half); // PARAM becomes the entry type and keeps the rest
    CHECK(p.cells[5][2].velocity == 50);
    CHECK(value(2, LockSlot::Pan) == 0.5);
    CHECK(p.cells[5][3].trig == model::Trig::Half);
    CHECK(value(3, LockSlot::Pan) == -1.0); // a fresh step
    CHECK(p.cells[5][9].empty()); // past the pattern's length
    const auto written = p;
    CHECK(domain::setStepPitches(bus, kAt, steps({1, 2, 3}), pads({7}), model::Trig::Full) == 0); // the same again
    REQUIRE(bus.undo());
    CHECK(p == before); // one undo step
    REQUIRE(bus.redo());
    CHECK(p == written);

    // Eight notes at most, and none out of a step's range.
    CHECK(domain::setStepPitches(bus, kAt, steps({4}), pads({0, 1, 2, 3, 4, 5, 6, 7, 8}), model::Trig::Full) == 1);
    CHECK(value(4, LockSlot::MidiNote) == 60.0);
    CHECK(value(4, LockSlot::Note8) == 7.0);
    CHECK(domain::setStepPitches(bus, kAt, steps({5}), pads({60, 0}), model::Trig::Full) == 1);
    CHECK(value(5, LockSlot::MidiNote) == 60.0);
    CHECK(value(5, LockSlot::Note2) == -1.0);
    CHECK(domain::setStepPitches(bus, kAt, steps({6}), pads({60}), model::Trig::Full) == 0);
    CHECK(domain::setStepPitches(bus, kAt, steps({6}), {}, model::Trig::Full) == 0);
    CHECK(p.cells[5][6].empty());

    // A lit step taps off whatever the pads are; an unlit one gets their pitch.
    CHECK_FALSE(domain::toggleStep(bus, kAt, 4, model::Trig::Full, pads({2})));
    CHECK(p.cells[5][4].empty());
    CHECK(value(4, LockSlot::MidiNote) == -1.0);
    CHECK(domain::toggleStep(bus, kAt, 4, model::Trig::Full, pads({2})));
    CHECK(value(4, LockSlot::MidiNote) == 62.0);
    CHECK(domain::toggleStep(bus, kAt, 6, model::Trig::Param, pads({2})));
    CHECK(value(6, LockSlot::MidiNote) == -1.0);

    // THRU and a frozen plug-in play no pitch.
    track.type = model::TrackType::Thru;
    CHECK(domain::setStepPitches(bus, kAt, steps({7}), pads({2}), model::Trig::Full) == 0);
    CHECK_FALSE(domain::scalePadSemitones(track, 0));
    track.type = model::TrackType::Plugin;
    track.plugin.frozen.emplace();
    CHECK(domain::setStepPitches(bus, kAt, steps({7}), pads({2}), model::Trig::Full) == 0);
    CHECK_FALSE(domain::scalePadSemitones(track, 0));
}

TEST_CASE("domain: a pad's pitch replaces a PLUGIN step's PITCH lock, which would move it", "[domain][step-scale]")
{
    using model::LockSlot;
    edit::CommandBus bus;
    auto& p = pat(bus);
    auto& track = const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
    track.type = model::TrackType::Plugin;
    p.cells[5][0].trig = model::Trig::Full;
    p.setLock({0, 5, LockSlot::Pitch, 4.0});
    domain::PadPitches pitch;
    pitch.add(2);
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), pitch, model::Trig::Full) == 1);
    CHECK(p.lock(0, 5, LockSlot::MidiNote)->value == track.midi.notes[0] + 2.0);
    CHECK((p.lock(0, 5, LockSlot::Pitch) == nullptr));
    REQUIRE(bus.undo());
    CHECK(p.lock(0, 5, LockSlot::Pitch)->value == 4.0);
}

TEST_CASE("domain: pads on a held step leave the notes that a plug-in keeps", "[domain][step-scale]")
{
    using model::LockSlot;
    edit::CommandBus bus;
    auto& p = pat(bus);
    auto& track = const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
    track.type = model::TrackType::Plugin;
    const domain::NoteKeeper keeper = [](int scene, int t, int played, int held) {
        CHECK(scene == 1);
        CHECK(t == 5);
        CHECK(held <= 60); // the pads come later
        return (played < 36) != (held < 36); // drums below, the synth above
    };
    const auto put = [&](std::initializer_list<int> keys, base::StepMask overdub) {
        domain::PadPitches pads;
        for (const int k : keys)
            pads.add(k - track.midi.notes[0]);
        return domain::setStepPitches(bus, kAt, base::stepBit(0), pads, model::Trig::Full, overdub, keeper);
    };
    const auto value = [&](LockSlot slot) { return p.lock(0, 5, slot) != nullptr ? p.lock(0, 5, slot)->value : -1.0; };
    REQUIRE(put({60}, base::stepBit(0)) == 1);
    p.setLock({0, 5, LockSlot::NoteVel1, 0.5});
    REQUIRE(put({24}, base::stepBit(0)) == 1);
    CHECK(value(LockSlot::MidiNote) == 24.0);
    CHECK(value(LockSlot::Note2) == 36.0); // 60
    CHECK(value(LockSlot::NoteVel2) == 0.5);
    REQUIRE(put({24, 64, 67}, base::stepBit(0)) == 1); // two more pads while the step is held
    CHECK(value(LockSlot::MidiNote) == 24.0);
    CHECK(value(LockSlot::Note2) == 40.0);
    CHECK(value(LockSlot::Note3) == 43.0);
    CHECK(value(LockSlot::Note4) == 0.0);
    REQUIRE(put({62}, {}) == 1); // not asked: the pads alone
    CHECK(value(LockSlot::MidiNote) == 62.0);
    CHECK(p.lock(0, 5, LockSlot::Note2) == nullptr);
}

TEST_CASE("domain: pads add to a Foundry step's drums only where asked", "[domain][step-scale][foundry]")
{
    using model::LockSlot;
    edit::CommandBus bus;
    auto& p = pat(bus);
    auto& track = const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "com.hdslave.foundry";
    track.midiScale = model::drums::foundryPadMap();
    domain::PadPitches snare, hat;
    snare.add(*domain::scalePadSemitones(track, 1));
    hat.add(*domain::scalePadSemitones(track, 3));
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), snare, model::Trig::Full) == 1);
    const auto value = [&](LockSlot slot) { return p.lock(0, 5, slot) != nullptr ? p.lock(0, 5, slot)->value : -1.0; };
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), hat, model::Trig::Full, base::stepBit(0)) == 1);
    CHECK(value(LockSlot::MidiNote) == 37.0);
    CHECK(value(LockSlot::Note2) == 2.0);
    // The drums that stay keep their own velocity and length, also when a lower drum takes the first place.
    p.setLock({0, 5, LockSlot::NoteLen1, 0.5});
    p.setLock({0, 5, LockSlot::NoteVel2, 0.25});
    domain::PadPitches bass;
    bass.add(*domain::scalePadSemitones(track, 0));
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), bass, model::Trig::Full, base::stepBit(0)) == 1);
    CHECK(value(LockSlot::MidiNote) == 36.0);
    CHECK(value(LockSlot::Note2) == 1.0);
    CHECK(value(LockSlot::Note3) == 3.0);
    CHECK(value(LockSlot::NoteLen1) == -1.0);
    CHECK(value(LockSlot::NoteLen2) == 0.5);
    CHECK(value(LockSlot::NoteVel2) == -1.0);
    CHECK(value(LockSlot::NoteVel3) == 0.25);
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), hat, model::Trig::Full) == 1);
    CHECK(value(LockSlot::MidiNote) == 39.0);
    CHECK(value(LockSlot::Note2) == 0.0);
    CHECK(value(LockSlot::NoteLen2) == -1.0); // another note's
    CHECK(value(LockSlot::NoteVel3) == -1.0);
    // A drum that the step's PITCH moved stays where it sounded.
    p.setLock({0, 5, LockSlot::Pitch, 2.0});
    p.setLock({0, 5, LockSlot::NoteDelay1, 0.25});
    REQUIRE(domain::setStepPitches(bus, kAt, base::stepBit(0), bass, model::Trig::Full, base::stepBit(0)) == 1);
    CHECK(value(LockSlot::MidiNote) == 36.0);
    CHECK(value(LockSlot::Note2) == 5.0);
    CHECK(value(LockSlot::NoteDelay1) == -1.0);
    CHECK(value(LockSlot::NoteDelay2) == 0.25); // … and when it did
    CHECK(p.lock(0, 5, LockSlot::Pitch) == nullptr);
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
    CHECK(domain::clearLocks(bus, kAt, volume, base::kStepsPerPattern) == 0);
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
    REQUIRE(domain::setTrackDirection(bus, kAt, model::TrackDirection::Reverse));
    REQUIRE(domain::setTrackDirection(bus, kAt, model::TrackDirection::Pendulum));
    CHECK_FALSE(domain::setTrackDirection(bus, kAt, model::TrackDirection::Pendulum));
    CHECK(p.loops.direction[5] == model::TrackDirection::Pendulum);
    CHECK(p.loops.direction[4] == model::TrackDirection::Forward);
    REQUIRE(bus.undo());
    CHECK(p.loops.direction[5] == model::TrackDirection::Forward);
    CHECK(p.loops.reset == model::PhaseReset::Pattern);
    REQUIRE(bus.redo());
    CHECK(p.loops.direction[5] == model::TrackDirection::Pendulum);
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
