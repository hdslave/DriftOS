// SEQUENCE ROLL (PianoRoll.h, sequence/Commands.md): on a note track the switcher reads STEP | ROLL | GENERATE;
// ROLL shows the whole pattern's notes (ruler, keys, bars, velocity lane, playhead). A tap selects the tapped note
// (a second tap on it deselects), the step keys walk a step's chord, a drag pans the pitches, a tap on the keys
// refits them, the velocity lane opens MOTION. The edits behind the gestures live in test_note_steps (domain).
#include "snapshot/Screens.h"

#include "gui/screens/sequence/SequenceView.h"
#include "gui/widgets/PianoRoll.h"

#include <cmath>
#include <vector>

namespace
{
// The roll's geometry over kRollPanel {16, 152, 1248, 300}: inner {32, 158, 1216, 288}, grid {96, 184, 1152, 218},
// lane {96, 406, 1152, 40}, keys {32, 184, 64, 218}. Notes 60–72 fit two octaves plus margin (58–83), so a row is
// 218/26 lpx and pitch p's bar stands at y 184 + (83 − p) * 218/26 + 2.
constexpr float kGridX0 = 96, kGridY0 = 184, kGridW = 1152, kGridH = 218;
constexpr float kRowH = kGridH / 26, kTop = 83;
float noteY(int pitch) { return kGridY0 + (kTop - pitch) * kRowH + 2; }
float tickX(int tick) { return kGridX0 + kGridW * tick / (16 * 120); } // a 16-step pattern

struct RollFixture
{
    gui::screens::SequenceView seq;
    std::vector<gui::RollNote> notes {{60, 100, 0, 120, 0, 0},
                                      {64, 90, 120, 120, 1, 0},
                                      {67, 80, 120, 120, 1, 1},
                                      {72, 100, 240, 240, 2, 0}};
    snapshot::ShellFixture fx {false};
    RollFixture()
    {
        seq.noteTrack = true;
        seq.length = 16;
        seq.notes = notes;
        fx.views["sequence"] = &seq;
        fx.views["sequence.controls"] = &seq;
        REQUIRE(fx.shell->open("track.sequence"));
        fx.settle();
    }
    void tap(float x, float y)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now + 10);
    }
    void drag(float x0, float y0, float x1, float y1)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = gui::touch::kDown;
        e.x = static_cast<std::int16_t>(std::lround(x0 / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y0 / gui::touch::kToCanvas));
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kDrag;
        e.x = static_cast<std::int16_t>(std::lround(x1 / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y1 / gui::touch::kToCanvas));
        fx.shell->dispatch(e, fx.now + 10);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now + 20);
    }
    void toRoll()
    {
        tap(1088, 332); // the STEP | ROLL | GENERATE switcher's middle segment
        fx.settle();
    }
    bool textPresent(std::string_view text)
    {
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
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
    CHECK(f.textPresent("1.1")); // the ruler's first bar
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

TEST_CASE("snapshot.track_sequence.roll: a tap selects the tapped note, again deselects it", "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    f.tap((tickX(120) + tickX(240)) / 2, noteY(64) + 1); // the step-2 bar of pitch 64
    f.fx.settle();
    CHECK(f.ringStrokes() == 1);
    f.tap((tickX(120) + tickX(240)) / 2, noteY(64) + 1);
    f.fx.settle();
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

TEST_CASE("snapshot.track_sequence.roll: the step keys walk a step's chord, then nothing", "[snapshot][roll]")
{
    using Kind = hal::ControlEvent::Kind;
    RollFixture f;
    f.toRoll();
    auto key = [&](hal::Control c) {
        f.fx.shell->dispatch({Kind::Press, c}, f.fx.now + 10);
        f.fx.shell->dispatch({Kind::Release, c}, f.fx.now + 20);
        f.fx.settle();
    };
    key(hal::Control::Step2); // step 2's chord: 64, then 67
    CHECK(f.ringStrokes() == 1);
    key(hal::Control::Step2);
    CHECK(f.ringStrokes() == 1);
    key(hal::Control::Step2);
    CHECK(f.ringStrokes() == 0);
    key(hal::Control::Step4); // an empty step: nothing to select
    CHECK(f.ringStrokes() == 0);
}

TEST_CASE("snapshot.track_sequence.roll: a drag pans the pitches, a tap on the keys refits them",
          "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    REQUIRE(f.textPresent("C5"));
    f.drag(500, 300, 500, 400); // a row per row's height: C5 scrolls out, C7 in
    f.fx.settle();
    CHECK(! f.textPresent("C5"));
    CHECK(f.textPresent("C7"));
    f.tap(64, 300); // the keys' strip: the notes' range again
    f.fx.settle();
    CHECK(f.textPresent("C5"));
}

TEST_CASE("snapshot.track_sequence.roll: the velocity lane opens MOTION", "[snapshot][roll]")
{
    RollFixture f;
    f.toRoll();
    f.tap(500, 426);
    CHECK(f.fx.shell->current().id == "track.motion");
}

TEST_CASE("piano roll: a tap on a bar hits its own row, not the one above", "[roll]")
{
    gui::PianoRollModel m;
    m.panel = {16, 152, 1248, 300};
    m.lengthSteps = 16;
    m.topNote = 83;
    m.rowH = 218.0f / 26; // the fit for notes 60–72 (two octaves plus margin: 58–83)
    const gui::RollNote note {64, 90, 120, 120, 1, 0};
    m.notes = std::span<const gui::RollNote>(&note, 1);
    const float x = (m.xOfTick(120) + m.xOfTick(240)) / 2;
    const float y = m.noteY(64) + m.rowH / 2; // the middle of pitch 64's bar
    CHECK(m.noteAt(x, y) == 64);
    CHECK(m.pick(x, y) == 0);
}
} // namespace
