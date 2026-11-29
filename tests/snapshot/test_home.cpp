// HOME against v1's frame (tests/snapshot/v1/home.dl): the v2 shell, the TrackTile grid, the MASTER meter and the
// HOME knob strip of track 1 with v1's demo tracks, pixel for pixel.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

TEST_CASE("snapshot.home: HOME is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto d = fx.against("home");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.home: MUTE shows a status badge without the default STOP SOUND label", "[snapshot]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.padMuteView = gui::UiState::PadMuteView::Mute;
    const auto hasStatusText = [&fx](std::string_view text) {
        return std::ranges::any_of(fx.dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && c.rect.y < gui::layout::statusH && fx.dl.textOf(c) == text;
        });
    };

    fx.settle();
    CHECK(hasStatusText("MUTE"));
    CHECK_FALSE(hasStatusText("STOP SOUND"));

    fx.values.set("track.muteMode", state.trackScope(1), 1);
    fx.settle();
    CHECK(hasStatusText("SOUND 15 \xC2\xB7 STEPS 1"));
}
