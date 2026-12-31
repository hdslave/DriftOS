// Captures for reviewing a THEME by eye (hidden: run it by its tag, `tests_snapshot '[theme-gallery]'`): every
// registered screen, and a popup, in each skin at the unit's 800 × 480, written as <artifacts>/theme-<skin>-<id>.ppm.
// It checks only that each screen opens; the look is for a person to judge.
#include "snapshot/Screens.h"

#include <catch_amalgamated.hpp>

#include <string>

TEST_CASE("snapshot.theme gallery: every screen in every skin at the unit's resolution", "[.][theme-gallery]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}, {Skin::CloudPop, "cloud-pop"}};
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    for (const auto& [skin, name] : skins)
        for (const auto& spec : screens.all())
        {
            CAPTURE(name, spec.id);
            snapshot::ShellFixture fx;
            fx.values.set("ui.theme", 0, static_cast<float>(skin)); // DISPLAY should name the skin being shown.
            fx.shell->state().skin = skin;
            snapshot::selectFixtureTrack(fx, spec.id);
            if (spec.id != "home" && ! fx.shell->open(spec.id))
                continue; // a screen that needs a context the fixture lacks
            const auto& dl = fx.settle();
            const auto file = std::string(APP_ARTIFACT_DIR) + "/theme-" + std::string(name) + "-" +
                              std::string(spec.id) + ".ppm";
            snapshot::writePpm(snapshot::render(dl, 800, 480), file);
        }
    for (const auto& [skin, name] : skins)
        for (const std::string_view popup : {"bpmQuantize", "track.type"})
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            REQUIRE(fx.shell->open(popup));
            const auto file = std::string(APP_ARTIFACT_DIR) + "/theme-" + std::string(name) + "-popup-" +
                              std::string(popup) + ".ppm";
            snapshot::writePpm(snapshot::render(fx.settle(), 800, 480), file);
        }
}
