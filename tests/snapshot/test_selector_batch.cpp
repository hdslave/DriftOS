#include "snapshot/Fixture.h"

#include "gui/popups/PadPicker.h"

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

void turn(snapshot::ShellFixture& fx, std::int16_t detents, bool shift)
{
    if (shift)
        fx.shell->dispatch({Kind::Press, Control::Shift, 1}, ++fx.now);
    fx.shell->dispatch({Kind::Turn, Control::Selector, detents}, ++fx.now);
    if (shift)
        fx.shell->dispatch({Kind::Release, Control::Shift}, ++fx.now);
    fx.settle();
}

void push(snapshot::ShellFixture& fx)
{
    fx.shell->dispatch({Kind::Press, Control::SelectorPush, 1}, ++fx.now);
    fx.settle();
}
} // namespace

TEST_CASE("A batched selector turn enters PLAYBACK's rail and continues to SET SCALE", "[snapshot][selector-batch]")
{
    const bool shift = GENERATE(false, true);
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.playback"));
    fx.settle();
    turn(fx, 2, shift);
    push(fx);
    CHECK(fx.shell->current().id == "track.playback.setScale");
}

TEST_CASE("A batched selector turn crosses OUTPUT SETTING's rail in either direction", "[snapshot][selector-batch]")
{
    const bool shift = GENERATE(false, true);
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    fx.settle();
    fx.shell->selectTrack(2);
    turn(fx, -3, shift); // track 1, HP CUE, then the preceding rail button
    CHECK(fx.shell->state().selectedTrack == 1);
    CHECK(fx.shell->focus().focused == 2);
    turn(fx, 3, shift); // HP CUE, track 1, then track 2
    CHECK(fx.shell->focus().focused == -1);
    CHECK(fx.shell->state().selectedTrack == 2);
}

TEST_CASE("SEND TO PAD counts available pads and wraps on a batched selector turn", "[snapshot][selector-batch]")
{
    const bool shift = GENERATE(false, true);
    int picked = -1;
    snapshot::ShellFixture fx;
    for (auto& track : fx.shell->state().tracks)
        track.typeBadge = "SMPL";
    fx.shell->state().tracks[3].typeBadge = "THRU";
    for (const auto detents : {2, 16, -2})
    {
        CAPTURE(detents, shift);
        picked = -1;
        fx.shell->showPopup(gui::popups::padPicker({"SEND TO PAD", 2, [&](int pad) { picked = pad + 1; }}));
        fx.settle();
        turn(fx, static_cast<std::int16_t>(detents), shift);
        push(fx);
        CHECK(picked == (detents < 0 ? 15 : 3));
    }
}
