// The knob strip's M badges (MOTION RECORD): the readouts stand nearer the strip's ends than the columns' centres in
// every theme, so the badges of columns 5 and 6 reach a few pixels past their columns' touch areas. A tap anywhere on a
// badge opens its lane, the part past the column included.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/ParamColumn.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
void tap(snapshot::ShellFixture& fx, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    for (const auto value : {gui::touch::kDown, gui::touch::kUp})
    {
        e.value = value;
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
}

int badgeTaps(const snapshot::ShellFixture& fx, int lane)
{
    const auto line = "INPUT motion badge " + std::to_string(lane);
    return static_cast<int>(std::count(fx.log.begin(), fx.log.end(), line));
}
} // namespace

TEST_CASE("snapshot.strip: a tap on the part of an M badge past its column opens the badge's lane", "[snapshot][strip]")
{
    using gui::theme::Skin;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic})
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        fx.values.motionLanes = {{"playback.loop", 1}, {"track.triggerMode", 2}}; // HOME's columns 5 and 6
        fx.settle();
        REQUIRE(fx.shell->current().id == "home");
        const auto& columns = fx.shell->strip().model().columns;
        REQUIRE(columns[4].motionLane == 1);
        REQUIRE(columns[5].motionLane == 2);
        const auto& p = gui::theme::palette(skin);
        for (const int n0 : {4, 5})
        {
            const auto badge = gui::ParamColumn::motionBadge(n0, p);
            const float columnRight = gui::layout::columnX(n0) + gui::layout::columnW;
            REQUIRE(badge.right() > columnRight + 4); // the badge reaches past its column (the case this covers)
            const int lane = columns[static_cast<std::size_t>(n0)].motionLane;
            const int before = badgeTaps(fx, lane);
            tap(fx, (columnRight + badge.right()) / 2, badge.y + badge.h / 2);
            CHECK(badgeTaps(fx, lane) == before + 1);
            fx.shell->home();
            fx.settle();
        }
    }
}
