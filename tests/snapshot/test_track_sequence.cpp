// SEQUENCE against v1's frame (tests/snapshot/v1/track_sequence.dl): track 1, an empty 16-step pattern (no "sequence"
// view: the screen's empty state), BAR1 shown, TRIGGER TYPE FULL focused, the SEQUENCE strip.
#include "snapshot/Screens.h"

#include "gui/screens/sequence/SequenceView.h"

TEST_CASE("snapshot.track_sequence: SEQUENCE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.sequence", "track_sequence");
}

TEST_CASE("snapshot.track_sequence: SHIFT shows condition and probability under active steps", "[snapshot][condition]")
{
    gui::screens::SequenceView seq;
    seq.cells[0].kind = gui::StepKind::Full;
    seq.cells[1].kind = gui::StepKind::Half;
    seq.cells[15].kind = gui::StepKind::Full;
    seq.generative = true;
    snapshot::ShellFixture fx(false);
    fx.views["sequence"] = &seq;
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("seq.condition", scope, 4);
    fx.values.set("seq.probability", scope, 73);
    REQUIRE(fx.shell->open("track.sequence"));
    using Kind = hal::ControlEvent::Kind;
    const auto checkGrid = [&](int expected) {
        const auto& dl = fx.settle();
        int conditions = 0, chances = 0, switches = 0;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && c.rect.y > gui::StepGrid::cell(1).bottom() && c.rect.y < 376)
            {
                conditions += dl.textOf(c) == "2:2";
                chances += dl.textOf(c) == "73%";
                switches += dl.textOf(c) == "GENERATE";
            }
        CHECK(conditions == expected);
        CHECK(chances == expected);
        CHECK(switches == (expected == 0 ? 1 : 0));
    };
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    checkGrid(3);
    fx.shell->dispatch({.kind = Kind::Release, .control = hal::Control::Shift}, fx.now);
    checkGrid(0);
}
