// TRACK MENU's SEQUENCE card carries the track's trig PROBABILITY, as the modded stock firmware places it: the card
// shows PROB and the track's default chance, the first tap binds the strip with PROBABILITY on knob 6, and a held
// step turns knob 6 into that step's PROBABILITY lock (the track default stays). The second tap still opens SEQUENCE.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

TEST_CASE("TRACK MENU: the SEQUENCE card shows PROB and puts the track's trig PROBABILITY on knob 6",
          "[app][track-menu][probability]")
{
    using Kind = hal::ControlEvent::Kind;
    using hal::Control;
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
    const auto turn = [&](Control c, int detents)
    {
        host.control({Kind::Turn, c, static_cast<std::int16_t>(detents)}, ++now);
        draw();
    };
    const auto drew = [&](std::string_view text)
    {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd)
                                   { return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text; });
    };
    const auto& track = [&]() -> const model::Track& { return bus.project().scenes[0].tracks[0]; };

    REQUIRE(track().seq.probability == 100);
    REQUIRE(shell.open("track.menu"));
    draw();
    CHECK(drew("PROB 100%")); // shown before the card has the focus

    // The first tap on SEQUENCE focuses it and binds the strip: PROBABILITY on knob 6, knobs 1–5 empty.
    tap(640, 492);
    REQUIRE(shell.current().id == "track.menu");
    const auto& columns = shell.strip().model().columns;
    REQUIRE(columns[5].spec != nullptr);
    CHECK(columns[5].spec->label == "PROBABILITY");
    for (int k = 0; k < 5; ++k)
        CHECK(columns[static_cast<std::size_t>(k)].spec == nullptr);

    // Knob 6 sets the track's default chance and the card follows.
    const int before = track().seq.probability;
    turn(Control::Knob6, -25);
    CHECK(track().seq.probability < before);
    const int chance = track().seq.probability;
    char text[16];
    std::snprintf(text, sizeof text, "PROB %d%%", chance);
    CHECK(drew(text));
    REQUIRE(bus.undo());
    draw();
    CHECK(track().seq.probability == before);
    CHECK(drew("PROB 100%"));

    // A held step (step 3): knob 6 locks that step's PROBABILITY and leaves the track default alone.
    host.control({Kind::Press, Control::Step3}, ++now);
    turn(Control::Knob6, -50);
    host.control({Kind::Release, Control::Step3}, ++now);
    draw();
    CHECK(track().seq.probability == 100);
    const auto& pattern = bus.project().scenes[0].patterns[0];
    CHECK_FALSE(pattern.lock(0, 0, model::LockSlot::Probability)); // only the held step
    const auto lock = pattern.lock(2, 0, model::LockSlot::Probability); // step 3, track 1
    REQUIRE(lock);
    CHECK(lock->value < 100);
    CHECK(drew("PROB 100%"));

    // The second tap still opens SEQUENCE.
    tap(640, 492);
    CHECK(shell.current().id == "track.sequence");
}
