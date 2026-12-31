// SEQUENCE ROLL (PianoRoll.h, sequence/Commands.md): on a note track the switcher reads STEP | ROLL | GENERATE;
// ROLL shows the pattern or one bar (ruler, keys, bars, velocity lane, playhead). A tap selects the tapped note
// (a second tap on it deselects), the step keys walk a step's chord, a drag pans the pitches, a tap on the keys
// refits them, a vertical drag in the velocity lane sets a velocity. The edits behind the gestures live in
// test_note_steps (domain).
#include "snapshot/Screens.h"

#include "gui/screens/sequence/SequenceView.h"
#include "gui/widgets/PianoRoll.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace
{
// The roll's geometry over kRollPanel {16, 152, 1248, 300}: inner {32, 158, 1216, 288}, grid {96, 184, 1152, 218},
// lane {96, 406, 1152, 40}, keys {32, 184, 64, 218}. Notes 60–72 fit with two rows of margin (58–74), so a row is
// 218/17 lpx. Aim for the middle of the row.
constexpr float kGridX0 = 96, kGridY0 = 184, kGridW = 1152, kGridH = 218;
constexpr float kRowH = kGridH / 17, kTop = 74;
float noteY(int pitch) { return kGridY0 + (kTop - pitch + 0.5f) * kRowH; }
float tickX(int tick) { return kGridX0 + kGridW * tick / (16 * 120); } // a 16-step pattern

struct RollFixture
{
    gui::screens::SequenceView seq;
    std::vector<gui::RollNote> notes {{60, 100, 0, 120, 0, 0},
                                      {64, 90, 120, 120, 1, 0},
                                      {67, 80, 120, 120, 1, 1},
                                      {72, 100, 240, 240, 2, 0}};
    snapshot::ShellFixture fx {false};
    explicit RollFixture(int drumPadRoot = -1)
    {
        seq.noteTrack = true;
        seq.drumPadRoot = drumPadRoot;
        seq.length = 16;
        seq.notes = notes;
        fx.views["sequence"] = &seq;
        fx.views["sequence.controls"] = &seq;
        REQUIRE(fx.shell->open("track.sequence"));
        fx.settle();
    }
    void touch(float x, float y, std::int16_t value)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = value;
        fx.shell->dispatch(e, fx.now += 10);
    }
    void tap(float x, float y)
    {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
    }
    void drag(float x0, float y0, float x1, float y1)
    {
        touch(x0, y0, gui::touch::kDown);
        touch(x1, y1, gui::touch::kDrag);
        touch(x1, y1, gui::touch::kUp);
    }
    void toRoll()
    {
        tap(1088, 332); // the STEP | ROLL | GENERATE switcher's middle segment
        fx.settle();
    }
    bool textPresent(std::string_view text, bool inTools = false)
    {
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text &&
                (! inTools || (c.rect.y >= 456 && c.rect.y < 512)))
                return true;
        return false;
    }
    std::vector<float> stems() // the middle of each drawn velocity stem, from the left
    {
        std::vector<float> at;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == 8 && c.rect.y > 406 && c.rect.bottom() == 442)
                at.push_back(c.rect.x + 4);
        return at;
    }
    void secondBar(int length = 32)
    {
        seq.length = seq.loopLength = length;
        notes.push_back({64, 97, 17 * 120, 180, 17, 0});
        seq.notes = notes;
        seq.cells[17].kind = gui::StepKind::Full;
        fx.shell->state().bars.setCount(2);
        toRoll();
    }
    int ringStrokes() // the selection ring: strokes inside the grid (buttons focus outside it)
    {
        int n = 0;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.rect.x >= kGridX0 - 2 && c.rect.right() <= kGridX0 + kGridW + 2 &&
                c.rect.y >= kGridY0 - 2 && c.rect.bottom() <= kGridY0 + kGridH + 2)
                ++n;
        return n;
    }
};

TEST_CASE("snapshot.track_sequence.roll: note tracks offer ROLL; the roll draws the pattern's notes",
          "[snapshot][roll]")
{
    RollFixture f;
    CHECK(f.textPresent("ROLL"));
    CHECK(f.textPresent("STEP"));
    CHECK(f.textPresent("GENERATE"));
    f.toRoll();
    CHECK(f.textPresent("ROLL"));
    CHECK(f.textPresent("BAR 1")); // one bar uses the step keys' numbers
    CHECK(f.textPresent("16"));
    CHECK(f.textPresent("C5"));  // the keys' strip labels every C in view (60, 72)
    CHECK(f.textPresent("C6"));
    CHECK(f.ringStrokes() == 0); // nothing selected yet
}

TEST_CASE("snapshot.track_sequence.roll: other tracks keep the STEP switcher", "[snapshot][roll]")
{
    gui::screens::SequenceView seq; // noteTrack false: a sample track's empty pattern
    snapshot::ShellFixture fx {false};
    fx.views["sequence"] = &seq;
    fx.views["sequence.controls"] = &seq;
    REQUIRE(fx.shell->open("track.sequence"));
    const auto& dl = fx.settle();
    bool roll = false;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "ROLL")
            roll = true;
    CHECK(! roll);
}

TEST_CASE("snapshot.track_sequence.roll: Foundry opens on the drum pitches with STEP available", "[snapshot][roll][foundry]")
{
    RollFixture f(36);
    f.notes.clear();
    f.seq.notes = {};
    CHECK(f.textPresent("C3")); // MIDI 36, the bottom drum pad, is visible on the empty roll
    CHECK(f.textPresent("C4")); // MIDI 48 fits as well
    f.tap(983, 478); // STEP in the roll switcher
    CHECK_FALSE(f.textPresent("C3"));
    f.toRoll();
    CHECK(f.textPresent("C3"));
}

TEST_CASE("snapshot.track_sequence.roll: a tap selects the tapped note, the next its chord, then nothing",
          "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    f.tap((tickX(120) + tickX(240)) / 2, noteY(64) + 1); // the step-2 bar of pitch 64
    f.fx.settle();
    CHECK(f.ringStrokes() == 1);
    f.fx.now += 1000; // no double tap
    f.tap((tickX(120) + tickX(240)) / 2, noteY(64) + 1);
    f.fx.settle();
    CHECK(f.ringStrokes() == 2);
    CHECK(f.textPresent("CHORD", true));
    f.fx.now += 1000;
    f.tap((tickX(120) + tickX(240)) / 2, noteY(67) + 1); // any note of it
    f.fx.settle();
    CHECK(f.ringStrokes() == 0);
    f.tap(tickX(360), noteY(72)); // a note on its own
    CHECK(f.ringStrokes() == 1);
    f.fx.now += 1000;
    f.tap(tickX(360), noteY(72));
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a tap that drifts on the resistive panel still selects where it went down",
          "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    const float x = (tickX(120) + tickX(240)) / 2, y = noteY(64) + 1; // the step-2 bar of pitch 64
    f.drag(x, y, x + 12, y + 30); // the unit's panel: the still finger reads 5–30 lpx away by the time it lifts
    f.fx.settle();
    CHECK(f.ringStrokes() == 1); // a tap, not a pan, and on the note under the down point (the up point is empty)
    f.drag(500, 300, 500, 400); // a real drag still pans
    f.fx.settle();
    CHECK(! f.textPresent("C5"));
}

TEST_CASE("snapshot.track_sequence.roll: the step keys take a step's chord, then each note, then nothing",
          "[snapshot][roll]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.toRoll();
    auto key = [&](hal::Control c) {
        f.fx.shell->dispatch({Kind::Press, c}, f.fx.now + 10);
        f.fx.shell->dispatch({Kind::Release, c}, f.fx.now + 20);
        f.fx.settle();
    };
    key(hal::Control::Step2); // step 2's chord, then 64, then 67
    CHECK(f.ringStrokes() == 2);
    key(hal::Control::Step2);
    CHECK(f.ringStrokes() == 1);
    key(hal::Control::Step2);
    CHECK(f.ringStrokes() == 1);
    key(hal::Control::Step2);
    CHECK(f.ringStrokes() == 0);
    key(hal::Control::Step3); // a single note
    CHECK(f.ringStrokes() == 1);
    CHECK_FALSE(f.textPresent("CHORD", true));
    key(hal::Control::Step3);
    CHECK(f.ringStrokes() == 0);
    key(hal::Control::Step4); // an empty step: nothing to select
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a step key selects all eight chord voices before clearing",
          "[snapshot][roll][chord-mode]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.notes = {{48, 90, 120, 120, 1, 0}, {52, 90, 120, 120, 1, 1}, {55, 90, 120, 120, 1, 2},
               {59, 90, 120, 120, 1, 3}, {62, 90, 120, 120, 1, 4}, {65, 90, 120, 120, 1, 5},
               {69, 90, 120, 120, 1, 6}, {72, 90, 120, 120, 1, 7}};
    f.seq.notes = f.notes;
    f.toRoll();
    const auto press = [&] {
        f.fx.shell->dispatch({Kind::Press, hal::Control::Step2}, f.fx.now + 10);
        f.fx.shell->dispatch({Kind::Release, hal::Control::Step2}, f.fx.now + 20);
        f.fx.settle();
    };
    press();
    CHECK(f.ringStrokes() == 8);
    for (auto note : {"C4", "E4", "G4", "B4", "D5", "F5", "A5", "C6"})
    {
        CAPTURE(note);
        press();
        CHECK(f.textPresent(note, true));
    }
    press();
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a drag pans the pitches, a tap on the keys refits them",
          "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    REQUIRE(f.textPresent("C5"));
    f.drag(500, 230, 500, 390); // a row per row's height: C5 scrolls out, C7 in
    f.fx.settle();
    CHECK(! f.textPresent("C5"));
    CHECK(f.textPresent("C7"));
    f.tap(64, 300); // the keys' strip: the notes' range again
    f.fx.settle();
    CHECK(f.textPresent("C5"));
}

namespace
{
// The roll's commands for one note's velocity and length: b = the step | (the chord slot + 1) << 8, 0 = the whole chord.
constexpr int noteArg(int step, int slot) { return step | ((slot + 1) << 8); }
struct RollEdits
{
    std::vector<gui::UiCommand> sent;
    explicit RollEdits(RollFixture& f)
    {
        f.fx.onCommand = [this](const gui::UiCommand& c) {
            sent.push_back(c);
            return true;
        };
    }
};
} // namespace

TEST_CASE("snapshot.track_sequence.roll: a vertical drag in the velocity lane sets the velocity of the step under it",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    RollEdits edits(f);
    const float x = tickX(170), y = 426; // step 2: the chord 90 + 80
    f.tap(x, y);
    f.drag(x, y, x + 30, y - 30); // a still finger on the resistive panel
    f.drag(x, y, x + 90, y);      // along the lane
    f.drag(tickX(4 * 120 + 50), y, tickX(4 * 120 + 50), y - 100); // no note on the step
    CHECK(edits.sent.empty());
    CHECK(f.fx.shell->current().id == "track.sequence"); // nothing opens
    CHECK(f.ringStrokes() == 0);                         // and nothing is selected
    // Past the slop the velocity follows the finger, one for two units, without a jump.
    f.touch(x, y, gui::touch::kDown);
    f.touch(x, y - 36, gui::touch::kDrag);
    CHECK(edits.sent.empty());
    f.touch(x + 200, y - 60, gui::touch::kDrag); // off the step's column: the step it went down on
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].id == "seq.rollVelocity");
    CHECK(edits.sent[0].a == 0);
    CHECK(edits.sent[0].b == noteArg(1, -1)); // the whole chord
    CHECK(edits.sent[0].c == 100);
    f.touch(x, y - 200, gui::touch::kDrag);
    CHECK(edits.sent.back().c == 127);
    f.touch(x, y + 100, gui::touch::kDrag);
    CHECK(edits.sent.back().c == 20);
    f.touch(x, y + 300, gui::touch::kDrag);
    CHECK(edits.sent.back().c == 1); // never silent
    f.touch(x, y - 40, gui::touch::kDrag); // back where it began to follow
    CHECK(edits.sent.back().c == 90);
    const auto n = edits.sent.size();
    f.touch(x + 5, y - 40, gui::touch::kDrag); // held there: nothing new
    CHECK(edits.sent.size() == n);
    f.touch(x, y, gui::touch::kUp);
    f.touch(x, y - 100, gui::touch::kDrag); // after the lift
    CHECK(edits.sent.size() == n);
}

TEST_CASE("snapshot.track_sequence.roll: a velocity drag takes the chord of the stem under the finger, early or late",
          "[snapshot][roll][chord-notes]")
{
    // Ticks off the grid: none, one early note, a negative OFF SET, a positive one.
    const auto off = GENERATE(std::array {0, 0, 0}, std::array {0, -90, 0}, std::array {-60, -60, -60},
                              std::array {60, 60, 60});
    CAPTURE(off);
    RollFixture f;
    const std::array steps {1, 5, 12};
    f.notes = {{64, 90, 120 + off[0], 120, 1, 0},
               {67, 80, 120 + off[0], 120, 1, 1},
               {60, 90, 600 + off[1], 120, 5, 0},
               {60, 90, 1440 + off[2], 120, 12, 0}};
    f.seq.notes = f.notes;
    f.toRoll();
    const auto stems = f.stems();
    REQUIRE(stems.size() == steps.size());
    RollEdits edits(f);
    for (std::size_t i = 0; i < stems.size(); ++i)
        for (const float beside : {-60.0f, -20.0f, 0.0f, 20.0f, 60.0f}) // a step's width, 72 here, still counts
        {
            CAPTURE(i, beside);
            edits.sent.clear();
            f.drag(stems[i] + beside, 426, stems[i] + beside, 426 - 60);
            REQUIRE(edits.sent.size() == 1);
            CHECK(edits.sent[0].b == noteArg(steps[i], -1));
            CHECK(edits.sent[0].c == 100);
        }
}

TEST_CASE("snapshot.track_sequence.roll: a drag in the velocity lane sets the selected note's velocity",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    f.tap(tickX(180), noteY(67)); // the chord's second note, 80
    REQUIRE(f.ringStrokes() == 1);
    RollEdits edits(f);
    // On its stem and as near as a finger reads it, even nearer another's, on the VEL label, and with no stem near.
    const float x = GENERATE(172.0f, 172.0f - 38, 172.0f + 38, 50.0f, 700.0f);
    CAPTURE(x);
    f.drag(x, 426, x, 426 - 60);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].id == "seq.rollVelocity");
    CHECK(edits.sent[0].b == noteArg(1, 1));
    CHECK(edits.sent[0].c == 90);
    CHECK(f.ringStrokes() == 1); // still selected
}

TEST_CASE("snapshot.track_sequence.roll: a velocity drag on another chord's stem takes that chord and drops the "
          "selection",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    f.tap(tickX(180), noteY(67)); // step 2's second note
    REQUIRE(f.ringStrokes() == 1);
    RollEdits edits(f);
    const float x = 244; // step 3's stem
    f.drag(x, 426, x + 10, 426 - 30); // a still finger changes nothing
    CHECK(edits.sent.empty());
    CHECK(f.ringStrokes() == 1);
    f.drag(x, 426, x, 426 - 60);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].b == noteArg(2, -1));
    CHECK(edits.sent[0].c == 110);
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a velocity drag never changes a selected note of a bar not shown",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.notes.push_back({64, 90, 16 * 120, 120, 16, 0}); // bar 2, step 1: next to bar 1's right edge
    f.secondBar();
    f.tap(tickX(17 * 60 + 30), noteY(64)); // bar 2, step 2, in the 32-step view
    REQUIRE(f.ringStrokes() == 1);
    f.tap(468, 484); // 1 BAR
    f.tap(565, 580); // BAR1
    REQUIRE(f.textPresent("BAR 1"));
    REQUIRE(f.textPresent("BAR 2", true)); // the selection, elsewhere
    RollEdits edits(f);
    f.drag(700, 426, 700, 426 - 60); // no stem near
    f.drag(1240, 426, 1240, 426 - 60);
    CHECK(edits.sent.empty());
    CHECK(f.textPresent("BAR 2", true)); // still selected
    f.drag(50, 426, 50, 426 - 60); // the VEL label
    for (const auto& c : edits.sent)
        CHECK((c.b & 0xFF) < 16);
    edits.sent.clear();
    f.drag(172, 426, 172, 426 - 60); // step 2's stem
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].b == noteArg(1, -1));
}

TEST_CASE("snapshot.track_sequence.roll: a selected early note on the first step still takes a velocity drag",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.notes[0].start = -30; // sounds before the pattern's first step: no stem in the lane
    f.seq.notes = f.notes;
    f.toRoll();
    f.tap(tickX(40), noteY(60));
    REQUIRE(f.ringStrokes() == 1);
    RollEdits edits(f);
    f.drag(50, 426, 50, 426 - 60);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].b == noteArg(0, 0));
}

TEST_CASE("snapshot.track_sequence.roll: a whole-chord velocity drag shows its step and value until the finger lifts",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    RollEdits edits(f);
    f.touch(172, 426, gui::touch::kDown);
    CHECK(f.textPresent("TAP TO ADD OR SELECT"));
    f.touch(172, 426 - 60, gui::touch::kDrag);
    CHECK(f.textPresent("BAR 1", true));
    CHECK(f.textPresent("STEP 02", true));
    CHECK(f.textPresent("VEL 100", true));
    CHECK_FALSE(f.textPresent("TAP TO ADD OR SELECT"));
    f.touch(172, 426 - 80, gui::touch::kDrag);
    CHECK(f.textPresent("VEL 110", true));
    f.touch(172, 426 - 80, gui::touch::kUp);
    CHECK(f.textPresent("TAP TO ADD OR SELECT"));
    CHECK_FALSE(f.textPresent("VEL 110", true));
    f.touch(700, 426, gui::touch::kDown); // no chord there: nothing to show
    f.touch(700, 326, gui::touch::kDrag);
    CHECK(f.textPresent("TAP TO ADD OR SELECT"));
    f.touch(700, 326, gui::touch::kUp);
}

TEST_CASE("snapshot.track_sequence.roll: a selection costs a frame one more read of the pattern, none without",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    const auto reads = [&] {
        f.fx.settle();
        f.fx.reads.clear();
        f.fx.settle(1);
        return f.fx.reads["sequence"];
    };
    const int plain = reads();
    f.tap(tickX(180), noteY(67));
    REQUIRE(f.ringStrokes() == 1);
    CHECK(plain == 1);
    CHECK(reads() == 2);
}

TEST_CASE("snapshot.track_sequence.roll: a PLUGIN track with VELOCITY OFF says why the velocity lane does nothing",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    const auto scope = f.fx.shell->state().trackScope();
    f.fx.values.set("track.type", scope, 4); // PLUGIN
    f.fx.values.set("env.velocitySensitive", scope, 0);
    f.toRoll();
    RollEdits edits(f);
    f.drag(tickX(170), 426, tickX(170), 326);
    CHECK(edits.sent.empty());
    CHECK(f.textPresent("Track VELOCITY is OFF"));
    f.fx.values.set("env.velocitySensitive", scope, 1);
    f.drag(tickX(170), 426, tickX(170), 326);
    CHECK(edits.sent.size() == 1);
}

TEST_CASE("snapshot.track_sequence.roll: LENGTH shows and turns the selected chord note's own length",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.notes[2].length = 60; // the chord's second note
    f.seq.notes = f.notes;
    f.toRoll();
    RollEdits edits(f);
    const auto turn = [&](int detents) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = hal::Control::Knob5;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
    };
    turn(1); // nothing selected: the track's LENGTH
    CHECK(edits.sent.empty());
    f.tap(tickX(150), noteY(67));
    REQUIRE(f.ringStrokes() == 1);
    CHECK(f.textPresent("0.50"));
    CHECK(f.textPresent("LEN 0.50", true));
    turn(1);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].id == "seq.rollLength");
    CHECK(edits.sent[0].a == 0);
    CHECK(edits.sent[0].b == noteArg(1, 1));
    CHECK(edits.sent[0].c == 6); // quarter steps: 0.5 + 1
    f.tap(tickX(180), noteY(64)); // the root, as any other note
    turn(-4);
    REQUIRE(edits.sent.size() == 2);
    CHECK(edits.sent[1].b == noteArg(1, 0));
    CHECK(edits.sent[1].c == 1); // 0.25, the shortest

    // A length as it was played goes to the knob's quarter steps, never back up on the way down.
    struct Case
    {
        int ticks, detents;
        bool shift;
        int quarters; // 0: no edit
    };
    f.tap(820, 484); // DONE
    for (const auto& c : {Case{164, 1, true, 6}, Case{164, -1, true, 5}, Case{164, 1, false, 9},
                          Case{164, -1, false, 2}, Case{12, 1, true, 1}, Case{12, -1, true, 0}, Case{12, -1, false, 0}})
    {
        CAPTURE(c.ticks, c.detents, c.shift);
        f.notes[2].length = c.ticks;
        f.seq.notes = f.notes;
        f.fx.settle();
        f.tap(tickX(120) + 2, noteY(67));
        REQUIRE(f.ringStrokes() == 1);
        edits.sent.clear();
        f.fx.shell->state().shift = c.shift;
        turn(c.detents);
        f.fx.shell->state().shift = false;
        REQUIRE(edits.sent.size() == (c.quarters > 0 ? 1u : 0u));
        if (c.quarters > 0)
            CHECK(edits.sent[0].c == c.quarters);
        f.tap(820, 484);
    }
}

TEST_CASE("piano roll: each note of a chord has its own velocity mark, the selected one's stem in the accent",
          "[roll][chord-notes]")
{
    gui::PianoRollModel m;
    std::vector<gui::RollNote> notes {{60, 127, 0, 120, 0, 0}, {64, 64, 0, 60, 0, 1}, {67, 32, 0, 30, 0, 2},
                                      {60, 100, 480, 120, 4, 0}, {64, 100, 480, 120, 4, 1}};
    m.notes = notes;
    const auto fills = [&](float x) { // the lane's marks at a step's stem: {height above the base line, ink}, by height
        gui::DrawList dl;
        gui::FocusState focus;
        const gui::TextMeasure measure;
        const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
        gui::PianoRoll::draw(dl, ctx, m);
        const auto lane = m.laneRect();
        std::vector<std::pair<float, std::uint32_t>> marks;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == 8 && c.rect.y > lane.y && c.rect.x == x)
                marks.push_back({lane.bottom() - 4 - c.rect.y, c.argb});
        std::sort(marks.begin(), marks.end(), std::greater<> {});
        return marks;
    };
    const auto level = [](int velocity) { return 32.0f * static_cast<float>(velocity) / 127.0f; };
    const auto accent = gui::theme::palette().accent;
    auto chord = fills(m.xOfTick(0));
    REQUIRE(chord.size() == 3); // the loudest note's stem and a mark across it for each softer one
    for (std::size_t i = 0; i < 3; ++i)
        CHECK(chord[i].first == Catch::Approx(level(notes[i].velocity)).margin(0.01));
    CHECK(fills(m.xOfTick(480)).size() == 1); // equal notes: one stem
    m.selected = 1;
    chord = fills(m.xOfTick(0));
    CHECK(std::count_if(chord.begin(), chord.end(), [&](const auto& c) { return c.second == accent; }) == 1);
    CHECK(std::any_of(chord.begin(), chord.end(), [&](const auto& c) {
        return c.second == accent && c.first == Catch::Approx(level(64)).margin(0.01);
    }));
    CHECK(chord.front().second != accent); // the louder note's stem stays behind it
}

TEST_CASE("piano roll: a tap on a bar hits its own row, not the one above", "[roll]")
{
    gui::PianoRollModel m;
    m.panel = {16, 152, 1248, 300};
    m.lengthSteps = 16;
    m.topNote = 83;
    m.rowH = 218.0f / 26; // a dense pitch view
    const gui::RollNote note {64, 90, 120, 120, 1, 0};
    m.notes = std::span<const gui::RollNote>(&note, 1);
    const float x = (m.xOfTick(120) + m.xOfTick(240)) / 2;
    const float y = m.noteY(64) + m.rowH / 2; // the middle of pitch 64's bar
    CHECK(m.noteAt(x, m.gridRect().y) == 83); // the pixel on the top boundary belongs to its own row
    CHECK(m.noteAt(x, y) == 64);
    CHECK(m.pick(x, y) == 0);
}

TEST_CASE("snapshot.track_sequence.roll: zoom centres a selection, FIT restores pitch range and row height",
          "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    CHECK(f.textPresent("TAP TO ADD OR SELECT"));
    CHECK(f.textPresent("VEL"));
    f.tap(tickX(180), noteY(64));
    CHECK(f.textPresent("E5", true));
    CHECK(f.textPresent("BAR 1", true));
    CHECK(f.textPresent("STEP 02", true));
    CHECK(f.textPresent("VEL 90", true));
    CHECK(f.textPresent("LEN 1.00", true));
    f.tap(264, 484); // ZOOM +
    CHECK(f.ringStrokes() == 1);
    CHECK_FALSE(f.textPresent("C6"));
    CHECK(f.textPresent("F#5")); // the larger keys have labels between Cs
    f.tap(65, 484); // ZOOM -
    f.fx.settle();
    f.tap(264, 484);
    f.fx.settle();
    f.tap(166, 484); // FIT
    CHECK(f.textPresent("C6"));
    CHECK(f.textPresent("C5"));
    f.tap(820, 484); // DONE leaves the note intact
    CHECK(f.ringStrokes() == 0);
    f.tap(tickX(180), noteY(64)); // the original geometry is back
    CHECK(f.ringStrokes() == 1);
    f.drag(64, 300, 64, 200); // zoom by dragging the keys
    f.fx.settle();
    f.tap(64, 300);
    CHECK(f.textPresent("C6"));
    CHECK(f.textPresent("C5"));
    f.tap(tickX(180), noteY(64)); // the chord, then nothing
    CHECK(f.ringStrokes() == 2);
    f.fx.now += 1000;
    f.tap(tickX(180), noteY(64));
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: one bar magnifies the selection, bar keys page and ALL restores the overview",
          "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar();
    REQUIRE(f.textPresent("1 BAR"));
    f.tap(tickX(17 * 60 + 30), noteY(64)); // step 18 in a 32-step grid
    REQUIRE(f.textPresent("E5", true));
    CHECK(f.textPresent("BAR 2", true));
    CHECK(f.textPresent("STEP 02", true));
    f.tap(468, 484);
    CHECK(f.textPresent("BAR 2"));
    CHECK_FALSE(f.textPresent("BAR 1"));
    CHECK(f.ringStrokes() == 1);
    f.tap(tickX(180), noteY(64));
    CHECK(f.ringStrokes() == 0);
    f.tap(565, 580); // BAR1
    CHECK(f.textPresent("BAR 1"));
    CHECK_FALSE(f.textPresent("BAR 2"));
    f.tap(374, 484); // ALL
    CHECK(f.textPresent("2.1"));
}

TEST_CASE("snapshot.track_sequence.roll: an edit on a partial last bar addresses the absolute step and pitch",
          "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar(20);
    f.tap(684, 580); // BAR2
    f.fx.settle();
    f.tap(468, 484);
    REQUIRE(f.textPresent("BAR 2"));
    CHECK_FALSE(f.textPresent("16"));
    gui::UiCommand add {};
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.rollAdd")
            add = c;
        return false;
    };
    f.tap(kGridX0 + kGridW * 0.875f, noteY(69));
    CHECK(add.id == "seq.rollAdd");
    CHECK(add.b == 19);
    CHECK(add.c == 69);
}

TEST_CASE("snapshot.track_sequence.roll: CLEAR and QUANTIZE act on the selected note across bars", "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar();
    f.tap(tickX(17 * 60 + 30), noteY(64));
    REQUIRE(f.ringStrokes() == 1);
    gui::UiCommand edit {};
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.confirmClear" || c.id == "seq.quantize" || c.id == "seq.quantizeNotes")
            edit = c;
        return true;
    };
    f.tap(1068, 580);
    CHECK(edit.id == "seq.confirmClear");
    CHECK(edit.b == 1);
    CHECK(edit.c == 2);
    f.tap(1204, 580); // QUANTIZE in ROLL opens the dialog
    CHECK(f.textPresent("APPLY"));
    CHECK(f.textPresent("SWING"));
    CHECK(edit.id == "seq.confirmClear"); // nothing sent yet
    f.tap(830, 284); // grid 1/32
    f.tap(880, 450); // SWING +
    f.tap(840, 514); // APPLY
    CHECK(edit.id == "seq.quantizeNotes");
    CHECK(edit.a == 0);
    CHECK(edit.b == (60 | ((5 + 50) << 8))); // 1/32 = 60 ticks, swing +5 %
    CHECK(edit.c == ((1 << 16) | 2));       // bar 2, the selected step 17's bar bit
    CHECK_FALSE(f.textPresent("APPLY"));    // APPLY closed the dialog
}

TEST_CASE(
    "snapshot.track_sequence.roll: QUANTIZE without a selection takes every bar, in STEP too; ORIGINAL and CANCEL",
    "[snapshot][roll]")
{
    const bool roll = GENERATE(true, false);
    CAPTURE(roll);
    RollFixture f;
    f.fx.shell->state().bars.setCount(2);
    if (roll)
        f.toRoll();
    RollEdits edits(f);
    f.tap(1204, 580);
    for (auto text : {"QUANTIZE  /  ALL BARS", "1/1", "1/32", "1/8T", "1/32T", "ORIGINAL", "CANCEL", "APPLY"})
    {
        CAPTURE(text);
        CHECK(f.textPresent(text));
    }
    f.tap(648, 514); // CANCEL
    CHECK_FALSE(f.textPresent("ORIGINAL"));
    CHECK(edits.sent.empty());
    f.tap(1204, 580);
    f.tap(452, 514); // ORIGINAL: at once, no APPLY
    CHECK_FALSE(f.textPresent("ORIGINAL"));
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].id == "seq.quantizeNotes");
    CHECK(edits.sent[0].b == 50 << 8);
    CHECK(edits.sent[0].c == -1);
    f.tap(1204, 580);
    const auto turn = [&](hal::Control knob, int detents) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = knob;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
    };
    turn(hal::Control::Knob1, -9); // the dialog opens as it was last applied
    turn(hal::Control::Knob1, 4);
    turn(hal::Control::Knob2, -20);
    turn(hal::Control::Knob2, 10);
    f.tap(840, 514); // APPLY: 1/16, no swing
    REQUIRE(edits.sent.size() == 2);
    CHECK(edits.sent[1].b == (120 | 50 << 8));
    CHECK(edits.sent[1].c == -1);
}

TEST_CASE("snapshot.track_sequence.roll: the knobs are AREA, VELOCITY, SHIFT, LENGTH and NOTE of the selected note",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    RollEdits edits(f);
    const auto label = [&](std::size_t column) {
        f.fx.settle();
        const auto* spec = f.fx.shell->strip().model().columns[column].spec;
        return spec != nullptr ? std::string(spec->label) : std::string();
    };
    const auto turn = [&](hal::Control knob, int detents) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = knob;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
    };
    const auto last = [&](std::string_view id, int b, int c) {
        REQUIRE_FALSE(edits.sent.empty());
        const auto cmd = edits.sent.back();
        CAPTURE(id, cmd.id, cmd.b, cmd.c);
        CHECK((cmd.id == id && cmd.a == 0 && cmd.b == b && cmd.c == c));
    };
    auto& shift = f.fx.shell->state().shift;
    const auto scope = f.fx.shell->state().trackScope();
    CHECK(label(0) == "AREA");
    CHECK(label(1) != "VELOCITY"); // no note yet
    turn(hal::Control::Knob1, 1);
    CHECK(f.fx.values.get("midi.scale.degreeOffset", scope) != 0);
    CHECK(edits.sent.empty());
    turn(hal::Control::Knob4, 2);
    last("seq.shift", -1, 2); // no selection: the whole pattern
    shift = true;
    CHECK(label(0) == "ROTATE");
    CHECK(label(3) == "TRANSPOSE");
    turn(hal::Control::Knob1, -1);
    last("seq.shift", -1, -1);
    turn(hal::Control::Knob4, 3);
    last("seq.transposeNotes", 0, 3);
    shift = false;

    f.tap(tickX(180), noteY(67)); // the chord's second note
    REQUIRE(f.ringStrokes() == 1);
    CHECK(label(1) == "VELOCITY");
    CHECK(f.fx.shell->strip().model().columns[1].value == 80);
    turn(hal::Control::Knob2, 3);
    last("seq.rollVelocity", noteArg(1, 1), 83);
    turn(hal::Control::Knob4, 1);
    last("seq.rollShift", noteArg(1, 1), 1);
    turn(hal::Control::Knob6, 2);
    last("seq.rollPitch", noteArg(1, 1), 2);
    shift = true;
    CHECK(label(3) == "SHIFT");
    turn(hal::Control::Knob4, -1);
    last("seq.rollShift", noteArg(1, 1) | 1 << 16, -1); // ticks
    shift = false;
    f.fx.shell->state().stepHeld = 2; // a held step: its RETRIGGER CNT
    CHECK(label(1) != "VELOCITY");
}

TEST_CASE("snapshot.track_sequence.roll: with a chord selected the knobs, the drag and the push take all of its notes",
          "[snapshot][roll][chord-notes]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.notes[1].length = 60; // the second note is the longer one
    f.seq.notes = f.notes;
    f.toRoll();
    RollEdits edits(f);
    const auto send = [&](Kind kind, hal::Control control, int value) {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = control;
        e.value = static_cast<std::int16_t>(value);
        f.fx.shell->dispatch(e, f.fx.now += 10);
        f.fx.settle();
    };
    const auto last = [&](std::string_view id, int b, int c) {
        REQUIRE_FALSE(edits.sent.empty());
        const auto cmd = edits.sent.back();
        CAPTURE(id, cmd.id, cmd.b, cmd.c);
        CHECK((cmd.id == id && cmd.a == 0 && cmd.b == b && cmd.c == c));
    };
    const auto chord = [&] {
        send(Kind::Press, hal::Control::Step2, 0);
        send(Kind::Release, hal::Control::Step2, 0);
        REQUIRE(f.ringStrokes() == 2);
    };
    chord();
    CHECK(f.textPresent("VEL 90", true)); // the loudest
    CHECK(f.textPresent("LEN 1.00", true)); // the longest
    CHECK(f.fx.shell->strip().model().columns[1].value == 90);
    CHECK(f.fx.shell->strip().model().columns[4].value == 1.0f);
    send(Kind::Turn, hal::Control::Knob2, 3);
    last("seq.rollVelocity", noteArg(1, -1), 93);
    send(Kind::Turn, hal::Control::Knob5, 1);
    last("seq.rollLength", noteArg(1, -1), 8);
    send(Kind::Turn, hal::Control::Knob6, -2);
    last("seq.rollPitch", noteArg(1, -1), -2);
    CHECK(f.ringStrokes() == 2);
    f.fx.shell->state().shift = true;
    send(Kind::Turn, hal::Control::Knob4, 5);
    last("seq.rollShift", noteArg(1, -1) | 1 << 16, 5); // ticks
    f.fx.shell->state().shift = false;
    CHECK(f.ringStrokes() == 2);
    send(Kind::Turn, hal::Control::Knob4, 1);
    last("seq.rollShift", noteArg(1, -1), 1);
    CHECK(f.ringStrokes() == 2);
    const auto stems = f.stems();
    f.drag(stems[1], 426, stems[1], 426 - 60);
    last("seq.rollVelocity", noteArg(1, -1), 100);
    CHECK(f.ringStrokes() == 2); // still selected

    // The SELECTOR goes on to its notes, or back to the note before it. Its push removes the chord.
    send(Kind::Turn, hal::Control::Selector, 1);
    CHECK(f.ringStrokes() == 1);
    CHECK(f.textPresent("E5", true));
    f.tap(820, 484); // DONE
    chord();
    send(Kind::Turn, hal::Control::Selector, -1);
    CHECK(f.textPresent("C5", true));
    f.tap(820, 484);
    chord();
    send(Kind::Press, hal::Control::SelectorPush, 0);
    send(Kind::Release, hal::Control::SelectorPush, 0);
    CHECK(edits.sent.back().id == "seq.rollDelete");
    CHECK(edits.sent.back().b == 1);
    CHECK(edits.sent.back().c == -1);
    CHECK(f.textPresent("C6", true)); // the next note after it
}

TEST_CASE("snapshot.track_sequence.roll: ROTATE takes the selected note along, around the pattern's end",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.toRoll();
    std::vector<gui::UiCommand> sent;
    f.fx.onCommand = [&](const gui::UiCommand& c) {
        sent.push_back(c);
        if (c.id == "seq.shift")
            for (auto& n : f.notes)
            {
                const int step = ((n.step + c.c) % f.seq.length + f.seq.length) % f.seq.length;
                n.start += (step - n.step) * 120;
                n.step = static_cast<decltype(n.step)>(step);
            }
        std::ranges::stable_sort(f.notes, {}, [](const auto& n) { return n.start; });
        f.seq.notes = f.notes;
        return true;
    };
    const auto turn = [&](hal::Control knob, int detents) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = knob;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
        f.fx.settle();
    };
    const auto rotate = [&](int detents) {
        f.fx.shell->state().shift = true;
        turn(hal::Control::Knob1, detents);
        f.fx.shell->state().shift = false;
        REQUIRE(sent.back().id == "seq.shift");
    };
    f.tap(tickX(180), noteY(67)); // step 2's second note
    REQUIRE(f.ringStrokes() == 1);
    int step = 1;
    for (const int detents : {1, -3, 5, -20})
    {
        rotate(detents);
        step = ((step + detents) % 16 + 16) % 16;
        CAPTURE(detents, step);
        CHECK(f.ringStrokes() == 1);
        turn(hal::Control::Knob2, 1);
        CHECK(sent.back().id == "seq.rollVelocity");
        CHECK(sent.back().b == noteArg(step, 1));
    }
}

TEST_CASE("snapshot.track_sequence.roll: the selection follows the note that SHIFT moved, past others of its pitch",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.notes = {{60, 100, 0, 120, 0, 0},
               {67, 90, 120, 120, 1, 0},
               {67, 90, 480, 120, 4, 0},
               {67, 90, 840, 120, 7, 0},
               {72, 100, 1800, 120, 15, 0}}; // the first and last hold the pitches in view
    f.seq.notes = f.notes;
    f.toRoll();
    std::vector<gui::UiCommand> sent;
    bool room = true;
    f.fx.onCommand = [&](const gui::UiCommand& c) {
        sent.push_back(c);
        if (c.id != "seq.rollShift" || ! room)
            return false;
        for (auto& n : f.notes)
            if (n.step == (c.b & 0xFF))
            {
                n.step += c.c;
                n.start += c.c * 120;
                break;
            }
        f.seq.notes = f.notes;
        return true;
    };
    const auto turn = [&](hal::Control knob, int detents) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = knob;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
        f.fx.dl.clear();
        f.fx.shell->frame(f.fx.dl, f.fx.now += 100); // a toast still shows here
        const bool occupied = std::ranges::any_of(f.fx.dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && f.fx.dl.textOf(c) == "Step occupied";
        });
        f.fx.settle();
        return occupied;
    };
    const auto selected = [&] { // the step a knob acts on
        turn(hal::Control::Knob6, 1);
        REQUIRE(sent.back().id == "seq.rollPitch");
        return sent.back().b & 0xFF;
    };
    f.tap(tickX(540), noteY(67)); // the middle one
    REQUIRE(selected() == 4);
    CHECK_FALSE(turn(hal::Control::Knob4, 2));
    CHECK(selected() == 6);
    turn(hal::Control::Knob4, -4);
    CHECK(selected() == 2);
    // No room: it says why.
    room = false;
    f.seq.cells[3].kind = gui::StepKind::Full;
    f.seq.programmed.set(3);
    f.fx.settle();
    CHECK(turn(hal::Control::Knob4, 1));
    CHECK(selected() == 2);
}

TEST_CASE("snapshot.track_sequence.roll: the QUANTIZE dialog never reaches a pattern that came on behind it",
          "[snapshot][roll]")
{
    for (const float button : {840.0f, 452.0f}) // APPLY, ORIGINAL
        for (const bool scene : {false, true})
        {
            CAPTURE(button, scene);
            RollFixture f;
            f.toRoll();
            RollEdits edits(f);
            f.tap(1204, 580);
            REQUIRE(f.textPresent("APPLY"));
            auto& state = f.fx.shell->state();
            (scene ? state.scene : state.pattern) = 2;
            f.tap(button, 514);
            CHECK(edits.sent.empty());
            constexpr std::string_view why = "Another pattern is on now. Nothing was quantized";
            CHECK(snapshot::measure(gui::TextStyleId::Body, why) + 32.0f <= gui::layout::toastMaxW);
            const auto& dl = f.fx.settle(1); // (one frame: the message goes after two seconds)
            const auto drawn = [&](std::string_view text) {
                return std::ranges::any_of(dl.commands(), [&](const auto& c) {
                    return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text;
                });
            };
            CHECK(drawn(why));
            CHECK_FALSE(drawn("APPLY"));
        }
}

TEST_CASE("snapshot.track_sequence.roll: QUANTIZE takes the targets of every bar", "[snapshot][roll]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.seq.length = f.seq.loopLength = 32;
    f.fx.shell->state().bars.setCount(2);
    RollEdits edits(f);
    const auto target = [&](int bar, hal::Control key) {
        f.fx.shell->state().bars.select(bar);
        f.fx.shell->dispatch({Kind::Press, key}, f.fx.now += 10);
        f.fx.shell->dispatch({Kind::Release, key}, f.fx.now += 10);
        f.fx.settle();
    };
    const auto apply = [&] {
        edits.sent.clear();
        f.tap(1204, 580); // QUANTIZE
        CHECK(f.textPresent("QUANTIZE  /  SELECTION"));
        f.tap(840, 514); // APPLY
        REQUIRE(edits.sent.size() == 1);
        CHECK(edits.sent[0].id == "seq.quantizeNotes");
        return edits.sent[0].c;
    };
    target(1, hal::Control::Step3);
    CHECK(apply() == (1 << 16 | 1 << 2)); // one bar's
    target(0, hal::Control::Step2);
    CHECK(apply() == -2);
    CHECK(f.fx.shell->state().quantizeSteps == (base::stepBit(1) | base::stepBit(18)));
}

TEST_CASE("snapshot.track_sequence.roll: a drum plug-in's roll has no AREA", "[snapshot][roll][foundry]")
{
    RollFixture f(36);
    f.fx.settle();
    const auto& column = f.fx.shell->strip().model().columns[0];
    REQUIRE(column.spec != nullptr);
    CHECK(column.spec->label == "AREA");
    CHECK(column.disabled);
}

TEST_CASE("snapshot.track_sequence.roll: the SELECTOR walks the notes and removes any of them, a chord's root too",
          "[snapshot][roll][chord-notes]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.toRoll();
    RollEdits edits(f);
    const auto turn = [&](int detents) {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = hal::Control::Selector;
        e.value = static_cast<std::int16_t>(detents);
        f.fx.shell->dispatch(e, f.fx.now += 10);
        f.fx.settle();
    };
    turn(3); // QUANTIZE, the last button
    CHECK(f.ringStrokes() == 0);
    for (auto note : {"C5", "E5", "G5", "C6"})
    {
        CAPTURE(note);
        turn(1);
        CHECK(f.ringStrokes() == 1);
        CHECK(f.textPresent(note, true));
    }
    turn(-2);
    CHECK(f.textPresent("E5", true));
    f.fx.shell->dispatch({Kind::Press, hal::Control::SelectorPush}, f.fx.now += 10);
    f.fx.shell->dispatch({Kind::Release, hal::Control::SelectorPush}, f.fx.now += 10);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].id == "seq.rollDelete");
    CHECK(edits.sent[0].b == 1);
    CHECK(edits.sent[0].c == 0); // the root
    f.tap(tickX(360), noteY(72));
    REQUIRE(f.textPresent("C6", true));
    turn(1); // past the last note
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a batch crosses from the buttons into the notes", "[snapshot][roll]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    const bool shift = GENERATE(false, true);
    RollFixture f;
    f.toRoll();
    RollEdits edits(f);
    if (shift)
        f.fx.shell->dispatch({Kind::Press, Control::Shift, 1}, ++f.fx.now);
    f.fx.shell->dispatch({Kind::Turn, Control::Selector, 6}, ++f.fx.now);
    if (shift)
        f.fx.shell->dispatch({Kind::Release, Control::Shift}, ++f.fx.now);
    f.fx.shell->dispatch({Kind::Press, Control::SelectorPush}, ++f.fx.now);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent.front().id == "seq.rollDelete");
    CHECK(edits.sent.front().b == 1);
    CHECK(edits.sent.front().c == 1);
}

TEST_CASE("snapshot.track_sequence.roll: a chord's notes that start apart have stems, and velocity drags, of their own",
          "[snapshot][roll][chord-notes]")
{
    RollFixture f;
    f.notes[2].start = 180; // the chord's second note half a step late
    f.seq.notes = f.notes;
    f.toRoll();
    const auto stems = f.stems();
    REQUIRE(stems.size() == 4);
    CHECK(stems[2] - stems[1] == Catch::Approx(tickX(180) - tickX(120)).margin(1.0));
    RollEdits edits(f);
    f.drag(stems[2], 426, stems[2], 426 - 60);
    REQUIRE(edits.sent.size() == 1);
    CHECK(edits.sent[0].b == noteArg(1, 1));
    f.drag(stems[1], 426, stems[1], 426 - 60);
    CHECK(edits.sent.back().b == noteArg(1, 0));
    f.drag(stems[0], 426, stems[0], 426 - 60);
    CHECK(edits.sent.back().b == noteArg(0, -1)); // a single note: its step
}

TEST_CASE("snapshot.track_sequence.roll: SHIFT + CLEAR clears every bar of the pattern", "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar();
    f.fx.shell->state().shift = true;
    gui::UiCommand clear {};
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.confirmClear")
            clear = c;
        return true;
    };
    f.tap(1068, 580);
    CHECK(clear.id == "seq.confirmClear");
    CHECK(clear.a == 0);
    CHECK(clear.b == -1); // every bar
    CHECK(clear.c == 0);
    f.fx.shell->state().shift = false;
}

TEST_CASE("snapshot.track_sequence.roll: a recorded held note's bar grows in the roll", "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    const std::array held {gui::RollHold {4, 240}, gui::RollHold {0, 90}};
    f.seq.held = held;
    f.tap(tickX(60), noteY(60)); // select the note on the recorded step
    REQUIRE(f.ringStrokes() == 1);
    CHECK(f.textPresent("LEN 0.75", true)); // its drawn length grows with the hold, not the stored 1.00
}

TEST_CASE("piano roll: displayLength uses the held length on each step being recorded", "[roll]")
{
    std::vector<gui::RollNote> notes {{60, 100, 0, 120, 0, 0}, {64, 100, 120, 120, 1, 0}};
    gui::PianoRollModel m;
    m.notes = notes;
    CHECK(m.displayLength(notes[0]) == 120);
    std::array held {gui::RollHold {0, 40}, gui::RollHold {1, 360}};
    m.held = std::span(held).first(1);
    CHECK(m.displayLength(notes[0]) == 40);
    CHECK(m.displayLength(notes[1]) == 120);
    m.held = held; // two keys down: both notes grow
    CHECK(m.displayLength(notes[0]) == 40);
    CHECK(m.displayLength(notes[1]) == 360);
    held[0].length = 10;
    CHECK(m.displayLength(notes[0]) == gui::PianoRollModel::kMinHoldTicks);
    // A hold with a pitch grows that note alone: each of a chord's keys has its own length.
    notes = {{60, 100, 0, 120, 0, 0}, {64, 100, 0, 120, 0, 1}, {67, 100, 0, 90, 0, 2}};
    m.notes = notes;
    const std::array keys {gui::RollHold {0, 300, 64}, gui::RollHold {0, 240, 60}};
    m.held = keys;
    CHECK(m.displayLength(notes[0]) == 240);
    CHECK(m.displayLength(notes[1]) == 300);
    CHECK(m.displayLength(notes[2]) == 90); // up already
}

TEST_CASE("snapshot.track_sequence.roll: bar follow during touch cannot add to another page", "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar();
    f.tap(468, 484);
    REQUIRE(f.textPresent("BAR 1"));
    int edits = 0;
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.rollAdd")
            ++edits;
        return true;
    };
    f.touch(tickX(540), noteY(68), gui::touch::kDown);
    f.fx.shell->state().bars.followStep(16, false);
    REQUIRE(f.textPresent("BAR 2"));
    f.touch(tickX(540), noteY(68), gui::touch::kUp);
    CHECK(edits == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a high isolated note fits and empty patterns explain the first tap",
          "[snapshot][roll]")
{
    RollFixture f;
    f.seq.notes = {};
    f.toRoll();
    CHECK(f.textPresent("TAP GRID TO ADD A NOTE"));
    const gui::RollNote high {127, 127, 0, 120, 0, 0};
    f.seq.notes = {&high, 1};
    f.fx.settle();
    f.tap(tickX(60), kGridY0 + 6);
    CHECK(f.textPresent("G10", true));
    CHECK(f.textPresent("BAR 1", true));
    CHECK(f.textPresent("STEP 01", true));
    CHECK(f.textPresent("VEL 127", true));
    CHECK(f.ringStrokes() == 1);
    f.seq.notes = {};
    CHECK_FALSE(f.textPresent("DONE"));
}

TEST_CASE("snapshot.track_sequence.roll: DONE cancels a double tap without removing the note", "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    int deletes = 0;
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.rollDelete")
            ++deletes;
        return false;
    };
    f.tap(tickX(60), noteY(60));
    f.tap(820, 484);
    f.tap(tickX(60), noteY(60));
    CHECK(deletes == 0);
    f.tap(tickX(60), noteY(60));
    CHECK(deletes == 1);
}

TEST_CASE("snapshot.track_sequence.roll: double tap also removes an already selected note", "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    int deletes = 0;
    f.fx.onCommand = [&](const auto& c) {
        if (c.id == "seq.rollDelete")
            ++deletes;
        return false;
    };
    const auto tapNote = [&] { f.tap(tickX(60), noteY(60)); };
    tapNote();
    REQUIRE(f.ringStrokes() == 1);
    f.fx.now += 600; // the selection is older than the double-tap window
    tapNote();
    CHECK(deletes == 0);
    // Draw one frame between taps. settle() would advance two seconds past the double-tap window.
    f.fx.dl.clear();
    f.fx.shell->frame(f.fx.dl, f.fx.now += 32);
    tapNote();
    CHECK(deletes == 1);
}

TEST_CASE("snapshot.track_sequence.roll: a pinned bar only draws its own playhead", "[snapshot][roll]")
{
    RollFixture f;
    f.secondBar();
    f.tap(684, 580);
    f.fx.settle();
    f.tap(468, 484);
    REQUIRE(f.textPresent("BAR 2"));
    f.fx.shell->state().playing = true;
    const auto playhead = [&](int step) {
        f.seq.playStep = step;
        f.seq.playFraction = 0.5f;
        for (const auto& c : f.fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.y == 158 && c.rect.w == 2 && c.rect.bottom() == 446)
                return c.rect.x + 1;
        return -1.0f;
    };
    CHECK(playhead(1) < 0);
    CHECK(playhead(17) == tickX(60));
    CHECK(playhead(32) == tickX(15 * 120 + 60));
}

TEST_CASE("piano roll: key and inspector labels span the complete MIDI range", "[roll]")
{
    CHECK(gui::PianoRoll::noteName(0) == "C0");
    CHECK(gui::PianoRoll::noteName(61) == "C#5");
    CHECK(gui::PianoRoll::noteName(119) == "B9");
    CHECK(gui::PianoRoll::noteName(120) == "C10");
    CHECK(gui::PianoRoll::noteName(126) == "F#10");
    CHECK(gui::PianoRoll::noteName(127) == "G10");
}

TEST_CASE("piano roll: selection lines up across ruler, overlapping notes and velocity lane", "[roll]")
{
    gui::PianoRollModel m;
    m.firstStep = 16;
    m.lengthSteps = 16;
    const gui::RollNote notes[] = {{66, 100, 2040, 360, 17, 0}, {66, 90, 2160, 120, 18, 0}};
    m.notes = notes;
    m.selected = 0;
    gui::DrawList dl;
    gui::FocusState focus;
    const gui::TextMeasure measure;
    const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    gui::PianoRoll::draw(dl, ctx, m);

    const float x = m.xOfTick(notes[0].start);
    const float stepW = m.xOfTick(notes[1].start) - x;
    const float y = m.noteY(notes[0].note);
    bool ruler = false, lane = false, laterNote = false, outline = false, labelled = false;
    for (const auto& c : dl.commands())
    {
        const auto& r = c.rect;
        if (c.op == gui::DrawCmd::Op::Fill)
        {
            if (r.y == m.inner().y && c.argb == ctx.palette.accent)
                ruler = r.x + r.w / 2 == x + stepW / 2;
            if (r.y == m.laneRect().y && r.x == x && r.w == stepW)
                lane = true;
            if (r.x == x + stepW && r.y > y && r.bottom() < y + m.rowH)
                laterNote = true;
        }
        if (c.op == gui::DrawCmd::Op::Stroke && r.x < x && r.right() > x + stepW)
            outline = laterNote;
        if (c.op == gui::DrawCmd::Op::Text && r.x < m.gridRect().x && dl.textOf(c) == "F#5")
            labelled = true;
    }
    CHECK(labelled);
    CHECK(ruler);
    CHECK(lane);
    CHECK(outline);
}

TEST_CASE("SEQUENCE opens a note track in the view NOTE TRACKS OPEN IN names", "[snapshot][roll]")
{
    const bool drum = GENERATE(false, true), roll = GENERATE(false, true);
    CAPTURE(drum, roll);
    RollFixture f(drum ? 36 : -1);
    auto& shell = *f.fx.shell;
    const auto onRoll = [&] { return f.textPresent("ZOOM +"); };
    f.fx.values.set("seq.noteStart", 0, roll ? 1.0f : 0.0f);
    CHECK(onRoll() == drum); // the open screen stays as it is
    REQUIRE(shell.open("home"));
    REQUIRE(shell.open("track.sequence"));
    CHECK(onRoll() == (drum || roll));
    REQUIRE(shell.open("track.generate"));
    f.fx.settle();
    f.tap(1204, 180); // GENERATE's STEP button
    REQUIRE(shell.current().id == "track.sequence");
    CHECK(onRoll() == drum);
    REQUIRE(shell.open("home")); // that was for once
    REQUIRE(shell.open("track.sequence"));
    CHECK(onRoll() == (drum || roll));
    f.seq.noteTrack = false; // a SAMPLE track has its steps only
    CHECK_FALSE(onRoll());
}

TEST_CASE("piano roll: clipped notes and close neighbours in a later bar", "[roll]")
{
    gui::PianoRollModel m;
    m.firstStep = 16;
    m.lengthSteps = 16;
    m.topNote = 70;
    const gui::RollNote notes[] = {{60, 100, 1800, 180, 15, 0}, {60, 100, 1980, 120, 16, 0},
                                   {60, 100, 3840, 120, 32, 0}};
    m.notes = notes;
    const float y = m.noteY(60) + m.rowH / 2;
    CHECK(m.tickAt(kGridX0) == 1920);
    CHECK(m.pick(kGridX0 + 1, y) == 0);
    CHECK(m.pick(m.xOfTick(1980) - 1, y) == 0);
    CHECK(m.pick(m.xOfTick(1980) + 1, y) == 1);
    CHECK(m.pick(m.gridRect().right() - 1, y) == -1);
    CHECK(m.noteAt(m.gridRect().right(), y) == -1);
}
} // namespace
