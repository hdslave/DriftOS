#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/render/DrawList.h"
#include "gui/screens/utility/SettingsList.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>

TEST_CASE("SHIFT LATCH saves the button preference and starts unshifted", "[shift-latch]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    namespace utility = gui::screens::utility;
    const auto file = std::filesystem::path(APP_ARTIFACT_DIR) / "shift-latch.conf";
    std::filesystem::remove(file);
    edit::CommandBus bus;
    bus.checkpoint();
    double now = 1000;
    const auto tap = [&](app::GuiHost& host, Control key) {
        host.control({Kind::Press, key}, ++now);
        host.control({Kind::Release, key}, ++now);
    };
    {
        app::GuiHost host(bus, nullptr, "", file);
        auto& shell = host.shell();
        host.surface().frame(now, nullptr);
        host.control({Kind::Press, Control::Shift}, ++now);
        CHECK(shell.state().shift);
        host.control({Kind::Release, Control::Shift}, ++now);
        CHECK_FALSE(shell.state().shift);

        utility::forgetUtilityFocus();
        REQUIRE(shell.open("utility.pads"));
        const auto rows = utility::rowLabels("utility.pads", shell.values(), nullptr);
        const auto row = std::ranges::find(rows, "SHIFT LATCH");
        REQUIRE(row != rows.end());
        host.control({Kind::Turn, Control::Selector, static_cast<std::int16_t>(row - rows.begin())}, ++now);
        gui::DrawList dl;
        shell.frame(dl, now += 300);
        CHECK(std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == "SHIFT LATCH";
        }));
        tap(host, Control::SelectorPush);
        host.control({Kind::Turn, Control::Selector, 1}, ++now);
        CHECK(shell.values().get("pads.shiftLatch", 0) == 0);
        tap(host, Control::SelectorPush);
        host.surface().frame(++now, nullptr);
        REQUIRE(shell.values().get("pads.shiftLatch", 0) == 1);
        tap(host, Control::Shift);
        CHECK(shell.state().shift);
        REQUIRE(shell.open("track.sequence"));
        dl.clear();
        shell.frame(dl, now += 100);
        CHECK(shell.strip().model().tab == "SEQUENCE SHIFT");
        CHECK_FALSE(bus.dirty());
    }
    app::GuiHost host(bus, nullptr, "", file);
    host.surface().frame(++now, nullptr);
    CHECK_FALSE(host.shell().state().shift);
    tap(host, Control::Shift);
    CHECK(host.shell().state().shift);
    tap(host, Control::Shift);
    CHECK_FALSE(host.shell().state().shift);
    now += 500; // keep the next tap separate from the MIDI Map triple tap
    tap(host, Control::Shift);
    host.shell().values().set("pads.shiftLatch", 0, 0);
    host.surface().frame(++now, nullptr);
    CHECK_FALSE(host.shell().state().shift);
    tap(host, Control::Shift);
    CHECK_FALSE(host.shell().state().shift);
    CHECK(app::SettingsValues(file).get("pads.shiftLatch", 0) == 0);
}
