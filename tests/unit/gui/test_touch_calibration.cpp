// TOUCH PANEL CALIBRATION: three outer points and a separate centre check, then the
// screen sends touch.calibrationPoint × 3 and touch.calibrate; a refused calibration asks for another round.
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

namespace
{
class Values final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0; }
    void set(std::string_view, std::uint16_t, float) override {}
};

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    Values values;
    std::vector<gui::UiCommand> commands;
    std::vector<std::string> ids;
    bool accept = true;
    std::unique_ptr<gui::Shell> shell;
    double now = 1000;

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.push_back(c);
            ids.emplace_back(c.id);
            return c.id != "touch.calibrate" || accept;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~Rig() { shell.reset(); }
    void touch(int phase, int x, int y, int rawX, int rawY)
    {
        hal::ControlEvent e {hal::ControlEvent::Kind::Touch, hal::Control::Screen};
        e.value = static_cast<std::int16_t>(phase);
        e.x = static_cast<std::int16_t>(x);
        e.y = static_cast<std::int16_t>(y);
        e.rawX = static_cast<std::int16_t>(rawX);
        e.rawY = static_cast<std::int16_t>(rawY);
        shell->dispatch(e, now += 50);
    }
    void tap(int x, int y, int rawX, int rawY)
    {
        touch(gui::touch::kDown, x, y, rawX, rawY);
        touch(gui::touch::kUp, x, y, rawX, rawY);
    }
};
} // namespace

TEST_CASE("touch calibration: fit three full-screen targets and check a fourth raw tap", "[gui][touch]")
{
    using gui::screens::touchcal::kTargets;
    Rig r;
    REQUIRE(r.shell->open("utility.touchCalibration"));
    r.tap(400, 240, -1, -1); // desktop / mirror pointer cannot recalibrate the physical panel
    r.tap(0, 0, 900, 200); // the current mapping can land the same target in the header
    r.tap(799, 479, 110, 202); // or the encoder strip
    CHECK(r.ids.empty()); // nothing before the third
    r.tap(0, 0, 500, 740);
    CHECK(r.ids.empty());
    r.tap(0, 0, 501, 470);
    CHECK(r.shell->current().id == "utility.touchCalibration");
    REQUIRE(r.ids.size() == 4);
    for (int i = 0; i < 3; ++i)
    {
        CHECK(r.ids[static_cast<std::size_t>(i)] == "touch.calibrationPoint");
        CHECK(r.commands[static_cast<std::size_t>(i)].a == i);
    }
    CHECK(r.commands[0].b == 900);
    CHECK(r.commands[0].c == 200);
    CHECK(r.commands[1].b == 110);
    CHECK(r.commands[1].c == 202);
    CHECK(r.commands[2].b == 500);
    CHECK(r.commands[2].c == 740);
    CHECK(r.ids[3] == "touch.calibrate");
    CHECK(r.commands[3].b == 501);
    CHECK(r.commands[3].c == 470);
    CHECK(kTargets.front().y < 85);
    CHECK(kTargets.back().y > 390);

    // Refused: the next touch starts another round, three more send again.
    r.accept = false;
    r.tap(400, 240, 500, 500); // leaves the "saved" page
    for (const auto& t : kTargets)
        r.tap(t.x, t.y, t.x, t.y);
    r.tap(400, 240, 500, 500);
    REQUIRE(r.ids.size() == 8);
    CHECK(r.ids[7] == "touch.calibrate");
    r.tap(400, 240, 500, 500); // leaves the "not calibrated" page: no command
    CHECK(r.ids.size() == 8);
}

TEST_CASE("touch calibration: a drag leaves the cross in place and a tap uses the stable contact", "[gui][touch]")
{
    using namespace gui::touch;
    Rig r;
    REQUIRE(r.shell->open("utility.touchCalibration"));
    r.touch(kDown, 0, 0, 900, 200);
    r.touch(kDrag, 0, 0, 900, 300);
    r.touch(kUp, 0, 0, 900, 200); // returning to the cross still counts as a drag
    r.touch(kDown, 0, 0, 900, 200);
    r.touch(kUp, 0, 0, 800, 200); // mapped deadband or clipping can suppress the move
    r.touch(kDown, 0, 0, 900, 200);
    r.touch(kUp, 0, 0, 910, 206); // release wobbled slightly
    r.tap(799, 479, 110, 202);
    REQUIRE(r.ids.empty());
    r.tap(0, 0, 500, 740);
    r.tap(400, 240, 500, 500);
    REQUIRE(r.ids.size() == 4);
    CHECK(r.commands.front().b == 900);
    CHECK(r.commands.front().c == 200);
}
