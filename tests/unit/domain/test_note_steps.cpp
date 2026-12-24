// domain/NoteSteps + the ROLL edits of domain/StepEdits (sequence/Commands.md): a note track's steps read as the
// engine sends them (MidiOutGen pitchesOf: the NOTE lock or the track's NOTE, NOTE2–4 as offsets, 0 = OFF, AS-1 the
// root only, a MidiVelocity lock of 0 silent); addStepNote voices a step or a chord member, moveNoteSteps
// (domain/RollEdits) carries one note with its trigger and locks, removeStepNote takes any note out of a chord and
// clears the step with its last. Every edit undoes to the exact pattern.
#include "domain/NoteSteps.h"

#include "domain/Chords.h"
#include "domain/RollEdits.h"
#include "domain/StepChord.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "params/Params.h"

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

TEST_CASE("domain: a note added to a chord that starts before the loop's top starts with it", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    const auto startOf = [&](int step, int pitch) {
        const auto chord = domain::chordOf(pat(bus), trk(bus), 5, step, trk(bus).seq.offset);
        const auto* note = chord.find(pitch);
        REQUIRE(note != nullptr);
        return note->at;
    };
    for (const int step : {0, 4}) // PLAY skips an early chord on the first step: a note on the line would go with it
    {
        CAPTURE(step);
        pat(bus).cells[5][static_cast<std::size_t>(step)] = full(90);
        pat(bus).cells[5][static_cast<std::size_t>(step)].offset = -12;
        pat(bus).setLock({static_cast<std::uint8_t>(step), 5, model::LockSlot::MidiNote, 60.0, {}});
        REQUIRE(domain::addStepNote(bus, kAt, step, 67, model::Trig::Full));
        CHECK(startOf(step, 60) == Catch::Approx(-0.25));
        CHECK(startOf(step, 67) == Catch::Approx(step == 0 ? -0.25 : 0.0));
    }
}

TEST_CASE("domain: a track's early OFF SET does not take the first step from PLAY when a note is added",
          "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    trk(bus).seq.offset = -12;
    for (const int step : {0, 4})
    {
        CAPTURE(step);
        const auto at = static_cast<std::uint8_t>(step);
        pat(bus).cells[5][at] = full(90);
        pat(bus).setLock({at, 5, model::LockSlot::MidiNote, 60.0, {}});
        pat(bus).setLock({at, 5, model::LockSlot::Offset, 0.0, {}}); // recorded on the line
        REQUIRE(domain::addStepNote(bus, kAt, step, 67, model::Trig::Full));
        const auto chord = domain::chordOf(pat(bus), trk(bus), 5, step, trk(bus).seq.offset);
        REQUIRE(chord.count == 2);
        CHECK(chord.find(60)->at == Catch::Approx(0.0));
        CHECK(chord.find(67)->at == Catch::Approx(step == 0 ? 0.0 : -0.25));
    }
}

TEST_CASE("domain: a note keeps a start as late as SWING makes a 1/4 note step", "[domain][roll]")
{
    edit::CommandBus bus;
    trk(bus).type = model::TrackType::Midi;
    pat(bus).cells[5][4] = full(90);
    domain::StepChord chord;
    REQUIRE(chord.add({60, -1, -47.0 / 48.0, 90, 1}));
    REQUIRE(chord.add({67, -1, 6.75, 90, 1}));
    REQUIRE(domain::storeChord(pat(bus), trk(bus), 5, 4, chord, 0));
    const auto kept = domain::chordOf(pat(bus), trk(bus), 5, 4, 0);
    CHECK(kept.find(60)->at == Catch::Approx(-47.0 / 48.0));
    CHECK(kept.find(67)->at == Catch::Approx(6.75).margin(0.005));
    CHECK(params::clampLock(model::LockSlot::NoteDelay1, 7.7) == 7.7);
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

    REQUIRE(domain::moveNoteSteps(bus, kAt, {3, 0}, 4)); // the root alone: what is left has a root of its own
    const auto left = sounding(bus, 3, n);
    REQUIRE(n == 1);
    CHECK(left[0].pitch == 71);
    CHECK(left[0].slot == 0);
    now = 50;
    REQUIRE(domain::moveNoteSteps(bus, kAt, {7, 0}, 1));
    CHECK(bus.history().undoDepth() == 3); // the adds, then the two turns as one
    REQUIRE(domain::moveNoteSteps(bus, kAt, {3, 0}, 5)); // … and the other note joins it there
    sounding(bus, 3, n);
    CHECK(n == 0);
    sounding(bus, 8, n);
    CHECK(n == 2);
    REQUIRE(pat(bus).lock(8, 5, model::LockSlot::MidiNote) != nullptr); // the locks travelled
    REQUIRE(pat(bus).lock(3, 5, model::LockSlot::MidiNote) == nullptr);
    CHECK(bus.history().undoDepth() == 4);
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {8, 0}, 0));
    REQUIRE(domain::addStepNote(bus, kAt, 9, 60, model::Trig::Half));
    CHECK_FALSE(domain::moveNoteSteps(bus, kAt, {8, 0}, 1)); // a step of another trigger type
    REQUIRE(domain::removeStepNote(bus, kAt, 9, 0));

    REQUIRE(domain::removeStepNote(bus, kAt, 8, 0)); // the root of a chord: the lowest note left is NOTE now
    const auto rest = sounding(bus, 8, n);
    REQUIRE(n == 1);
    CHECK(rest[0].pitch == 71);
    CHECK(rest[0].slot == 0);
    REQUIRE(domain::removeStepNote(bus, kAt, 8, 0)); // the last note clears the step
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

    REQUIRE(domain::moveNoteSteps(bus, kAt, {2, 0}, 4));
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

// ---- a chord note's own velocity and length (model::kNoteVelSlots, kNoteLenSlots)
namespace
{
using model::LockSlot;
int velocityOf(edit::CommandBus& bus, int step, int slot)
{
    return domain::stepNoteVelocity(pat(bus), trk(bus), 5, step, slot);
}
int ticksOf(edit::CommandBus& bus, int step, int slot)
{
    return domain::stepNoteLengthTicks(pat(bus), trk(bus).midi, 5, step, slot);
}
int ownLocks(edit::CommandBus& bus, int step)
{
    int n = 0;
    for (const auto& l : pat(bus).locks)
        n += l.track == 5 && l.step == step && model::ownNoteSlot(l.slot) ? 1 : 0;
    return n;
}
// C E G on `step` of a MIDI or PLUGIN track, 120 and 4 steps.
void chord(edit::CommandBus& bus, model::TrackType type, int step)
{
    trk(bus).type = type;
    pat(bus).cells[5][static_cast<std::size_t>(step)] = full(120);
    const auto s = static_cast<std::uint8_t>(step);
    if (type != model::TrackType::Plugin)
        pat(bus).setLock({s, 5, LockSlot::MidiVelocity, 120.0});
    pat(bus).setLock({s, 5, LockSlot::MidiLength, 4.0});
    pat(bus).setLock({s, 5, LockSlot::MidiNote, 60.0});
    pat(bus).setLock({s, 5, LockSlot::Note2, 4.0});
    pat(bus).setLock({s, 5, LockSlot::Note3, 7.0});
}
} // namespace

TEST_CASE("domain: a chord note reads its own velocity and length, else the step's", "[domain][chord-notes]")
{
    edit::CommandBus bus;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    chord(bus, type, 0);
    for (int slot = 0; slot < 3; ++slot)
    {
        CHECK(velocityOf(bus, 0, slot) == 120);
        CHECK(ticksOf(bus, 0, slot) == 480);
    }
    pat(bus).setLock({0, 5, LockSlot::NoteVel2, 1.0 / 3.0});
    pat(bus).setLock({0, 5, LockSlot::NoteLen3, 1.5});
    pat(bus).setLock({0, 5, LockSlot::NoteLen1, 8.0}); // longer than the step: the step's LENGTH
    CHECK(velocityOf(bus, 0, 1) == 40);
    CHECK(velocityOf(bus, 0, 2) == 120);
    CHECK(ticksOf(bus, 0, 2) == 180);
    CHECK(ticksOf(bus, 0, 0) == 480);
    CHECK(velocityOf(bus, 0, -1) == 120); // the step's own values stay the loudest and longest note's
    CHECK(ticksOf(bus, 0, -1) == 480);
    if (type == model::TrackType::Plugin)
    {
        trk(bus).ampEnv.velocitySensitive = false; // VELOCITY OFF: every note at full velocity
        CHECK(velocityOf(bus, 0, 1) == 127);
    }
    else
    {
        pat(bus).setLock({0, 5, LockSlot::MidiVelocity, 60.0}); // a share: the balance follows the step
        CHECK(velocityOf(bus, 0, 1) == 20);
        pat(bus).setLock({0, 5, LockSlot::MidiVelocity, 0.0});
        CHECK(velocityOf(bus, 0, 1) == 0); // locked silent
    }
}

TEST_CASE("domain: setting one chord note's velocity leaves the others as they sound", "[domain][chord-notes]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    chord(bus, type, 0);
    const auto before = pat(bus);
    const auto stepVelocity = [&] { return static_cast<int>(pat(bus).cells[5][0].velocity); };

    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, 40));
    CHECK(velocityOf(bus, 0, 0) == 120);
    CHECK(velocityOf(bus, 0, 1) == 40);
    CHECK(velocityOf(bus, 0, 2) == 120);
    CHECK(ownLocks(bus, 0) == 1); // the notes as loud as the step hold nothing
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 0, 80)); // the root alone
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 2, 60)); // the last note at 120: the step comes down to 80
    CHECK(velocityOf(bus, 0, 0) == 80);
    CHECK(velocityOf(bus, 0, 1) == 40);
    CHECK(velocityOf(bus, 0, 2) == 60);
    CHECK(velocityOf(bus, 0, -1) == 80);
    CHECK(stepVelocity() == 80);
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, 127)); // louder than the step: the step goes up, the others stay
    CHECK(velocityOf(bus, 0, 0) == 80);
    CHECK(velocityOf(bus, 0, 1) == 127);
    CHECK(velocityOf(bus, 0, 2) == 60);
    CHECK(velocityOf(bus, 0, -1) == 127);
    CHECK(stepVelocity() == 127);
    CHECK((pat(bus).lock(0, 5, LockSlot::MidiVelocity) != nullptr) == (type == model::TrackType::Midi));
    CHECK_FALSE(domain::setNoteVelocity(bus, kAt, 0, 1, 127)); // nothing changed
    CHECK_FALSE(domain::setNoteVelocity(bus, kAt, 0, 5, 90));  // a silent slot
    CHECK_FALSE(domain::setNoteVelocity(bus, kAt, 3, 0, 90));  // an empty step

    // A slow drag down and back up keeps the others where they are; without a note the chord's balance is kept.
    now = 10000;
    for (int v = 126; v >= 1; --v)
        REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, v));
    for (int v = 2; v <= 100; ++v)
        REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, v));
    CHECK(velocityOf(bus, 0, 0) == 80);
    CHECK(velocityOf(bus, 0, 1) == 100);
    CHECK(velocityOf(bus, 0, 2) == 60);
    now = 20000;
    const auto depth = bus.history().undoDepth();
    for (int v = 99; v >= 1; --v)
        REQUIRE(domain::setNoteVelocity(bus, kAt, 0, -1, v));
    for (int v = 2; v <= 50; ++v)
        REQUIRE(domain::setNoteVelocity(bus, kAt, 0, -1, v));
    CHECK(velocityOf(bus, 0, 0) == 40);
    CHECK(velocityOf(bus, 0, 1) == 50);
    CHECK(velocityOf(bus, 0, 2) == 30);
    CHECK(bus.history().undoDepth() == depth + 1); // one gesture, one undo step
    CHECK(std::is_sorted(pat(bus).locks.begin(), pat(bus).locks.end(), model::StepLock::before));
    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: setting one chord note's length leaves the others as they sound", "[domain][chord-notes]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    chord(bus, GENERATE(model::TrackType::Midi, model::TrackType::Plugin), 0);
    const auto before = pat(bus);
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 1, 1.0));
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 0, 2.5));
    CHECK(ticksOf(bus, 0, 0) == 300);
    CHECK(ticksOf(bus, 0, 1) == 120);
    CHECK(ticksOf(bus, 0, 2) == 480);
    CHECK(ownLocks(bus, 0) == 2);
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 2, 0.25)); // the longest gets short: LENGTH is the next longest's
    CHECK(ticksOf(bus, 0, -1) == 300);
    CHECK(ticksOf(bus, 0, 0) == 300);
    CHECK(ticksOf(bus, 0, 1) == 120);
    CHECK(ticksOf(bus, 0, 2) == 30);
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 2, 16.0)); // … and longer than all: LENGTH follows it
    CHECK(ticksOf(bus, 0, -1) == 1920);
    CHECK(ticksOf(bus, 0, 0) == 300);
    CHECK(ticksOf(bus, 0, 1) == 120);
    CHECK_FALSE(domain::setNoteLength(bus, kAt, 0, 2, 16.0));
    CHECK_FALSE(domain::setNoteLength(bus, kAt, 0, 6, 1.0)); // a silent slot
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 2, 1000.0)); // LENGTH's range
    CHECK(pat(bus).lock(0, 5, LockSlot::MidiLength)->value == 64.0);
    while (bus.history().undoDepth() > 0)
        REQUIRE(bus.undo());
    CHECK(pat(bus) == before);
}

TEST_CASE("domain: a step of one note keeps its values on the step", "[domain][chord-notes]")
{
    edit::CommandBus bus;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::As1);
    trk(bus).type = type;
    pat(bus).cells[5][0] = full(90);
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 0, 3.0));
    CHECK(pat(bus).lock(0, 5, LockSlot::MidiLength)->value == 3.0);
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 0, 33));
    CHECK(velocityOf(bus, 0, -1) == 33);
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, -1, 44));
    CHECK(velocityOf(bus, 0, 0) == 44);
    CHECK(pat(bus).cells[5][0].velocity == 44);
    CHECK(ownLocks(bus, 0) == 0);
    if (type == model::TrackType::Plugin)
    {
        trk(bus).ampEnv.velocitySensitive = false;
        CHECK_FALSE(domain::setNoteVelocity(bus, kAt, 0, 0, 90)); // every note plays at 127
        CHECK(pat(bus).cells[5][0].velocity == 44);
    }
}

TEST_CASE("domain: a note added, removed or written over keeps no older note's velocity or length",
          "[domain][chord-notes]")
{
    edit::CommandBus bus;
    chord(bus, model::TrackType::Midi, 0);
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, 30));
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 1, 0.5));
    REQUIRE(domain::removeStepNote(bus, kAt, 0, 1));
    CHECK(ownLocks(bus, 0) == 0);
    REQUIRE(domain::addStepNote(bus, kAt, 0, 71, model::Trig::Full)); // into the slot it left
    CHECK(pat(bus).lock(0, 5, LockSlot::Note2)->value == 11.0);
    CHECK(velocityOf(bus, 0, 1) == 120); // as the step
    CHECK(ticksOf(bus, 0, 1) == 480);

    // The loudest and longest note goes: the step's values become what is left, which sounds as before.
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 0, 80));
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, 40));
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 0, 1.0));
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 1, 2.0));
    REQUIRE(domain::removeStepNote(bus, kAt, 0, 2)); // G, at 120 for four steps
    CHECK(velocityOf(bus, 0, -1) == 80);
    CHECK(velocityOf(bus, 0, 0) == 80);
    CHECK(velocityOf(bus, 0, 1) == 40);
    CHECK(ticksOf(bus, 0, -1) == 240);
    CHECK(ticksOf(bus, 0, 0) == 120);
    CHECK(ticksOf(bus, 0, 1) == 240);

    // A slot switched OFF elsewhere (the NOTE page) and used again; an unlit step's leftovers.
    pat(bus).setLock({0, 5, LockSlot::NoteVel4, 0.1});
    pat(bus).setLock({0, 5, LockSlot::NoteLen3, 0.25});
    REQUIRE(domain::addStepNote(bus, kAt, 0, 74, model::Trig::Full));
    REQUIRE(domain::addStepNote(bus, kAt, 0, 76, model::Trig::Full));
    CHECK(velocityOf(bus, 0, 3) == 80);
    CHECK(ticksOf(bus, 0, 2) == 240);
    pat(bus).setLock({9, 5, LockSlot::NoteVel1, 0.1});
    pat(bus).setLock({9, 5, LockSlot::NoteLen1, 0.25});
    pat(bus).setLock({9, 5, LockSlot::NoteVel2, 0.1});
    REQUIRE(domain::addStepNote(bus, kAt, 9, 60, model::Trig::Full));
    CHECK(ownLocks(bus, 9) == 0);

    // Every chord written from the CHORD page plays as one.
    REQUIRE(domain::chords::write(bus, kAt, 0, {60, 64, 67}, 0, 100, 2.0));
    CHECK(ownLocks(bus, 0) == 0);

    // A note takes its own values along, and the notes it leaves keep theirs.
    REQUIRE(domain::setNoteVelocity(bus, kAt, 0, 1, 50));
    REQUIRE(domain::setNoteLength(bus, kAt, 0, 2, 0.5));
    REQUIRE(domain::moveNoteSteps(bus, kAt, {0, 1}, 5));
    CHECK(velocityOf(bus, 5, 0) == 50);
    CHECK(ticksOf(bus, 5, 0) == 240);
    CHECK(ownLocks(bus, 5) == 0); // alone, they are the step's
    CHECK(velocityOf(bus, 0, 2) == 100);
    CHECK(ticksOf(bus, 0, 2) == 60);
    REQUIRE(domain::moveNoteSteps(bus, kAt, {5, 0}, -5)); // and back into the chord
    CHECK(ownLocks(bus, 0) == 2);
    CHECK(pat(bus).cells[5][5].empty());
    REQUIRE(domain::removeStepNote(bus, kAt, 9, 0)); // a lone note clears its step
    CHECK(ownLocks(bus, 9) == 0);
}
