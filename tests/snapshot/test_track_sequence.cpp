// SEQUENCE against v1's frame (tests/snapshot/v1/track_sequence.dl): track 1, an empty 16-step pattern (no "sequence"
// view: the screen's empty state), BAR1 shown, TRIGGER TYPE FULL focused, the SEQUENCE strip.
#include "snapshot/Screens.h"

#include "gui/screens/sequence/SequenceView.h"
#include "gui/widgets/StepRuler.h"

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

TEST_CASE("STEP keeps early notes and long retriggers in the panel and reports off-bar targets",
          "[snapshot][generative]")
{
    using Kind = hal::ControlEvent::Kind;
    gui::screens::SequenceView seq;
    seq.length = seq.loopLength = 32;
    seq.generative = true;
    seq.genWoggle = 50;
    seq.genBurst = 100;
    seq.cells[0] = {.kind = gui::StepKind::Full, .offset48 = -47};
    seq.cells[15] = {.kind = gui::StepKind::Full, .retrigCount = 16, .retrigSpeed = 5};
    snapshot::ShellFixture fx(false);
    fx.views["sequence"] = &seq;
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.sequence"));
    fx.settle();
    sh.state().bars.setCount(2);
    sh.state().bars.select(1);
    sh.dispatch({Kind::Press, hal::Control::Step1}, fx.now + 10);
    sh.dispatch({Kind::Release, hal::Control::Step1}, fx.now + 20);
    sh.state().bars.select(0);
    sh.dispatch({Kind::Press, hal::Control::Step16}, fx.now + 30);
    sh.dispatch({Kind::Release, hal::Control::Step16}, fx.now + 40);
    const auto& dl = fx.settle();
    bool selected = false, modulation = false, box = false;
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == gui::DrawCmd::Op::Text)
        {
            const auto text = dl.textOf(cmd);
            selected |= text == "2 SELECTED \xC2\xB7 1 HERE";
            modulation |= text.find("WOGGLE 50%") != text.npos && text.find("BURST 100%") != text.npos;
        }
        else if (cmd.rect.y >= gui::StepRuler::kTop - 6 && cmd.rect.y < gui::StepRuler::kBase)
        {
            box |= cmd.op == gui::DrawCmd::Op::Stroke;
            REQUIRE(cmd.rect.x >= gui::StepGrid::kPanel.x);
            REQUIRE(cmd.rect.right() <= gui::StepGrid::kPanel.right());
        }
    }
    CHECK(selected);
    CHECK(modulation);
    CHECK(box);
}
