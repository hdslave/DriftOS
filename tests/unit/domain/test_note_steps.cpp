// domain/NoteSteps + the ROLL edits of domain/StepEdits (sequence/Commands.md): a note track's steps read as the
// engine sends them (MidiOutGen pitchesOf: the NOTE lock or the track's NOTE, NOTE2–4 as offsets, 0 = OFF, AS-1 the
// root only, a MidiVelocity lock of 0 silent); addStepNote voices a step or a chord member, moveStep carries the
// trigger and its locks, removeStepNote switches a chord member OFF or clears a lone root. Every edit undoes to the
// exact pattern.
#include "domain/NoteSteps.h"

#include "domain/StepEdits.h"
#include "domain/RollTiming.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

namespace
{
model::Pattern& pat(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].patterns[2];
}
model::Track& trk(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].tracks[5];
}
model::StepCell full(int velocity = 127)
{
    model::StepCell c;
    c.trig = model::Trig::Full;
    c.velocity = static_cast<std::uint8_t>(velocity);
    return c;
}
constexpr domain::TrackPattern kAt {1, 2, 5};

std::array<domain::StepNote, base::kMidiNotesPerStep> sounding(edit::CommandBus& bus, int step, int& n)
{
    std::array<domain::StepNote, base::kMidiNotesPerStep> out {};
    const auto& t = bus.project().scenes[1].tracks[5];
    n = domain::stepNotes(pat(bus), t.midi, t.type, 5, step, out);
    return out;
}
} // namespace

TEST_CASE("domain: a step reads as its trigger and NOTE locks, the AS-1 mono, silence silent", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][0] = full();
    pat(bus).cells[5][1] = full();
    pat(bus).setLock({1, 5, model::LockSlot::Note2, 7.0, {}});
    pat(bus).setLock({1, 5, model::LockSlot::Note3, 0.0, {}});
    pat(bus).cells[5][2] = full();
    pat(bus).setLock({2, 5, model::LockSlot::MidiVelocity, 0.0, {}});
    pat(bus).cells[5][3].trig = model::Trig::Param;
    pat(bus).cells[5][4].trig = model::Trig::Half;

    int n = 0;
    const auto root = sounding(bus, 0, n);
    REQUIRE(n == 1);
    CHECK(root[0].pitch == 60);
    CHECK(root[0].slot == 0);
    const auto chord = sounding(bus, 1, n);
    REQUIRE(n == 2); // NOTE2 +7 sounds, NOTE3 0 is OFF
    CHECK(chord[1].pitch == 67);
    CHECK(chord[1].slot == 1);
    sounding(bus, 2, n);
    CHECK(n == 0); // locked silent
    sounding(bus, 3, n);
    CHECK(n == 0); // PARAM voices nothing
    sounding(bus, 4, n);
    CHECK(n == 1); // HALF sounds as FULL does

    trk(bus).type = model::TrackType::As1;
    sounding(bus, 1, n);
    CHECK(n == 1); // mono: NOTE2–4 never sent
}

TEST_CASE("domain: chord members out of range or doubled do not sound", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][0] = full();
    pat(bus).setLock({0, 5, model::LockSlot::MidiNote, 120.0, {}});
    pat(bus).setLock({0, 5, model::LockSlot::Note2, 10.0, {}}); // 130: past G8
    pat(bus).setLock({0, 5, model::LockSlot::Note3, -114.0, {}}); // 6: sounds
    int n = 0;
    const auto notes = sounding(bus, 0, n);
    REQUIRE(n == 2);
    CHECK(notes[0].pitch == 120);
    CHECK(notes[1].pitch == 6);

    pat(bus).setLock({0, 5, model::LockSlot::Note2, -114.0, {}}); // the same pitch twice
    sounding(bus, 0, n);
    CHECK(n == 2);
}

TEST_CASE("domain: a step's velocity and gate follow the locks, then the track, then the cell", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][0] = full(90);
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 100); // the track's
    CHECK(domain::stepNoteLengthTicks(pat(bus), trk(bus).midi, 5, 0) == 120);
    pat(bus).setLock({0, 5, model::LockSlot::MidiVelocity, 80.0, {}});
    pat(bus).setLock({0, 5, model::LockSlot::MidiLength, 2.5, {}});
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 80);
    CHECK(domain::stepNoteLengthTicks(pat(bus), trk(bus).midi, 5, 0) == 300);
    trk(bus).midi.velocity = 0; // OFF: the step's own strength
    pat(bus).clearLock(0, 5, model::LockSlot::MidiVelocity);
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 90);
    pat(bus).setLock({0, 5, model::LockSlot::MidiVelocity, 0.0, {}});
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 0);
}

TEST_CASE("domain: ROLL adds a note, moves it with its locks, removes it; undo is exact", "[domain]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    trk(bus).type = model::TrackType::Midi;
    const auto before = pat(bus);

    REQUIRE(domain::addStepNote(bus, kAt, 3, 64, model::Trig::Full));
    int n = 0;
    const auto added = sounding(bus, 3, n);
    REQUIRE(n == 1);
    CHECK(added[0].pitch == 64);
    REQUIRE(domain::addStepNote(bus, kAt, 3, 71, model::Trig::Full)); // the chord's second note
    sounding(bus, 3, n);
    REQUIRE(n == 2);
    const auto* member = pat(bus).lock(3, 5, model::LockSlot::Note2);
    REQUIRE(member != nullptr);
    CHECK(member->value == 7); // the offset from the root
    CHECK_FALSE(domain::addStepNote(bus, kAt, 3, 64, model::Trig::Full)); // already sounds there

    REQUIRE(domain::moveStep(bus, kAt, 3, 7));
    now = 50;
    REQUIRE(domain::moveStep(bus, kAt, 7, 8));
    sounding(bus, 3, n);
    CHECK(n == 0);
    sounding(bus, 8, n);
    CHECK(n == 2);
    REQUIRE(pat(bus).lock(8, 5, model::LockSlot::MidiNote) != nullptr); // the locks travelled
    REQUIRE(pat(bus).lock(3, 5, model::LockSlot::MidiNote) == nullptr);
    CHECK(bus.history().undoDepth() == 3); // the adds, then the two moves as one
    CHECK_FALSE(domain::moveStep(bus, kAt, 8, 8));
    REQUIRE(domain::addStepNote(bus, kAt, 9, 60, model::Trig::Full));
    CHECK_FALSE(domain::moveStep(bus, kAt, 8, 9)); // the target holds a trigger
    REQUIRE(domain::removeStepNote(bus, kAt, 9, 0));

    CHECK_FALSE(domain::removeStepNote(bus, kAt, 8, 0)); // the root of a sounding chord stays
    REQUIRE(domain::removeStepNote(bus, kAt, 8, 1));
    sounding(bus, 8, n);
    REQUIRE(n == 1);
    REQUIRE(domain::removeStepNote(bus, kAt, 8, 0)); // the lone root clears the step
    CHECK(pat(bus).cells[5][8].empty());
    CHECK(pat(bus).lock(8, 5, model::LockSlot::MidiNote) == nullptr);
    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: ROLL voices a PARAM step and refuses a full one", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][0].trig = model::Trig::Param;
    REQUIRE(domain::addStepNote(bus, kAt, 0, 60, model::Trig::Param)); // PARAM entry voices FULL
    CHECK(pat(bus).cells[5][0].trig == model::Trig::Full);
    int n = 0;
    sounding(bus, 0, n);
    CHECK(n == 1);

    trk(bus).type = model::TrackType::As1;
    CHECK_FALSE(domain::addStepNote(bus, kAt, 0, 64, model::Trig::Full)); // mono: one note already
    trk(bus).type = model::TrackType::Midi;
    REQUIRE(domain::addStepNote(bus, kAt, 0, 64, model::Trig::Full));
    REQUIRE(domain::addStepNote(bus, kAt, 0, 67, model::Trig::Full));
    REQUIRE(domain::addStepNote(bus, kAt, 0, 72, model::Trig::Full));
    for (const int pitch : {76, 79, 83, 86})
        REQUIRE(domain::addStepNote(bus, kAt, 0, pitch, model::Trig::Full));
    CHECK_FALSE(domain::addStepNote(bus, kAt, 0, 88, model::Trig::Full)); // all eight occupied
    CHECK_FALSE(domain::addStepNote(bus, kAt, 0, 60, model::Trig::Full)); // the root again
}

TEST_CASE("domain: ROLL moves a note onto a step with leftover locks; the moved locks win, none doubled", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][2] = full();
    pat(bus).setLock({2, 5, model::LockSlot::MidiNote, 64.0, {}});
    pat(bus).setLock({6, 5, model::LockSlot::MidiNote, 50.0, {}}); // the target: no trigger, a NOTE and a chord lock
    pat(bus).setLock({6, 5, model::LockSlot::Note2, 7.0, {}});
    const auto before = pat(bus);

    REQUIRE(domain::moveStep(bus, kAt, 2, 6));
    int locks = 0;
    for (const auto& l : pat(bus).locks)
        locks += l.track == 5 && l.step == 6 && l.slot == model::LockSlot::MidiNote ? 1 : 0;
    CHECK(locks == 1);
    CHECK(std::is_sorted(pat(bus).locks.begin(), pat(bus).locks.end(), model::StepLock::before));
    int n = 0;
    const auto notes = sounding(bus, 6, n);
    REQUIRE(n == 1); // the moved note alone: the target's chord lock gave way
    CHECK(notes[0].pitch == 64);
    REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: ROLL re-adds a note without leftover chord notes or a zero velocity", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][4].trig = model::Trig::Param; // a PARAM step left with chord locks and velocity OFF
    pat(bus).setLock({4, 5, model::LockSlot::Note2, 4.0, {}});
    pat(bus).setLock({4, 5, model::LockSlot::Note3, 7.0, {}});
    pat(bus).setLock({4, 5, model::LockSlot::MidiVelocity, 0.0, {}});
    pat(bus).setLock({4, 5, model::LockSlot::MidiLength, 2.0, {}}); // a lock the note keeps
    pat(bus).setLock({9, 5, model::LockSlot::Note4, 12.0, {}}); // an empty step's leftover chord lock
    pat(bus).setLock({9, 5, model::LockSlot::MidiVelocity, 90.0, {}}); // a velocity the note keeps
    const auto before = pat(bus);

    REQUIRE(domain::addStepNote(bus, kAt, 4, 62, model::Trig::Full));
    int n = 0;
    auto notes = sounding(bus, 4, n);
    REQUIRE(n == 1);
    CHECK(notes[0].pitch == 62);
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 4) == 100);
    CHECK(pat(bus).lock(4, 5, model::LockSlot::MidiLength) != nullptr);

    REQUIRE(domain::addStepNote(bus, kAt, 9, 65, model::Trig::Full));
    notes = sounding(bus, 9, n);
    REQUIRE(n == 1);
    CHECK(notes[0].pitch == 65);
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 9) == 90);

    pat(bus).cells[5][12] = full(); // a trigger silenced by its velocity lock takes the note and sounds
    pat(bus).setLock({12, 5, model::LockSlot::MidiVelocity, 0.0, {}});
    pat(bus).setLock({12, 5, model::LockSlot::Note2, 3.0, {}});
    REQUIRE(domain::addStepNote(bus, kAt, 12, 70, model::Trig::Full));
    notes = sounding(bus, 12, n);
    REQUIRE(n == 1);
    CHECK(notes[0].pitch == 70);

    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: a PLUGIN step's velocity reads as the engine plays it", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Plugin;
    trk(bus).midi.velocity = 100; // MIDI VELOCITY and its lock are a MIDI track's: a plug-in never reads them
    pat(bus).cells[5][0] = full(70);
    pat(bus).setLock({0, 5, model::LockSlot::MidiVelocity, 40.0, {}});
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 70); // the step's own
    pat(bus).setLock({0, 5, model::LockSlot::MidiVelocity, 0.0, {}});
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 70);
    int n = 0;
    sounding(bus, 0, n);
    CHECK(n == 1); // a MidiVelocity lock of 0 does not silence a plug-in
    trk(bus).ampEnv.velocitySensitive = false; // TRACK SETTING VELOCITY OFF: every note at full velocity
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 0) == 127);
    trk(bus).ampEnv.velocitySensitive = true;
    pat(bus).cells[5][1] = full(0); // the sequencer plays a stored 0 as 1
    CHECK(domain::stepNoteVelocity(pat(bus), trk(bus), 5, 1) == 1);
}

TEST_CASE("domain: an AS-1 track is mono only with the AS-1 synth preset", "[domain]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::As1;
    trk(bus).midi.synthPreset = std::string(model::kGenericSynthPreset); // the engine sends the generic profile
    pat(bus).cells[5][0] = full();
    pat(bus).setLock({0, 5, model::LockSlot::Note2, 7.0, {}});
    int n = 0;
    sounding(bus, 0, n);
    CHECK(n == 2); // the chord plays
    REQUIRE(domain::addStepNote(bus, kAt, 0, 64, model::Trig::Full)); // a third note has room
    sounding(bus, 0, n);
    CHECK(n == 3);

    trk(bus).midi.synthPreset = std::string(model::kAs1SynthPreset);
    sounding(bus, 0, n);
    CHECK(n == 1); // the AS-1 profile: the root only
    CHECK_FALSE(domain::addStepNote(bus, kAt, 0, 67, model::Trig::Full));
}

TEST_CASE("Independent roll notes survive quantize, restore, single-note edits and deletion", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    auto& p = pat(bus);
    p.midiNotes = {{5, 65, 75, 38, 15}, {5, 72, 39, 62, 96}};
    p.projectNotes(5, 0);
    p.projectNotes(5, 1);
    const auto original = p;
    domain::RollTiming timing;
    base::StepMask mask;
    mask.set();
    int skipped = 0;
    REQUIRE(timing.edit(p, 5, p.length, mask, 240, 0, skipped));
    CHECK(p.cells[5][1].empty());
    CHECK(p.midiNotes[1].start == 0);
    REQUIRE(timing.edit(p, 5, p.length, mask, 0, 0, skipped));
    CHECK(p.midiNotes[1].start == original.midiNotes[1].start);
    CHECK(p.midiNotes[0].start == original.midiNotes[0].start);
    REQUIRE(domain::addRollEvent(bus, kAt, 0, 51, model::Trig::Full));
    REQUIRE(domain::editNoteEvent(bus, kAt, base::kMidiNotesPerStep, 1, 352));
    CHECK(p.midiNotes[0].length == 352);
    CHECK(p.midiNotes[1].length == 96);
    REQUIRE(domain::removeStepNote(bus, kAt, 0, base::kMidiNotesPerStep));
    CHECK_FALSE(p.cells[5][0].empty());
    CHECK(domain::clearSteps(p, 5, mask) == 2);
    CHECK(p.midiNotes.empty());
}
