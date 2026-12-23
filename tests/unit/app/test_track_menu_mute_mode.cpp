// TRACK MENU's MUTE MODE button reads "MUTE SOUND" / "MUTE STEPS", like a mute of its own: changing it says what MUTE
// does to the track from now on.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string_view>

TEST_CASE("TRACK MENU: the MUTE MODE button says what MUTE now does to the track", "[app][track-menu][mute]")
{
    edit::CommandBus bus(model::newProject());
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&]
    {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto tap = [&](float x, float y)
    {
        const int px = static_cast<int>(std::lround(x / gui::touch::kToCanvas));
        const int py = static_cast<int>(std::lround(y / gui::touch::kToCanvas));
        host.touch({hal::TouchEvent::Kind::Down, px, py}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, px, py}, ++now);
        draw();
    };
    const auto drew = [&](std::string_view text)
    {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd)
                                   { return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text; });
    };
    const auto mode = [&] { return bus.project().scenes[0].tracks[0].muteMode; };
    constexpr std::string_view kSteps = "STOP STEPS: MUTE stops only the steps";
    constexpr std::string_view kSound = "STOP SOUND: MUTE silences the track";

    REQUIRE(shell.open("track.menu"));
    draw();
    REQUIRE(mode() == model::MuteMode::Sound);
    CHECK_FALSE(drew(kSteps));

    tap(512, 184); // the first tap takes the focus, as on every card
    CHECK(mode() == model::MuteMode::Sound);
    CHECK_FALSE(drew(kSound));

    tap(512, 184);
    CHECK(mode() == model::MuteMode::Steps);
    CHECK(drew(kSteps));

    tap(512, 184);
    CHECK(mode() == model::MuteMode::Sound);
    CHECK(drew(kSound));
    CHECK_FALSE(drew(kSteps)); // the last message only
}
