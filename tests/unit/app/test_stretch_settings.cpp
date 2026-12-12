#include "app/SettingsValues.h"
#include "app/UiSync.h"
#include "gui/core/UiState.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

TEST_CASE("SettingsValues: STRETCH ENGINE preserves its saved indices and HOME shows TWO BAND", "[stretch]")
{
    const auto file = std::filesystem::path(APP_ARTIFACT_DIR) / "app" / "stretch" / "settings.txt";
    std::filesystem::remove(file);
    app::SettingsValues settings(file);
    const auto* column = settings.spec("audio.stretchBackend");
    REQUIRE(column != nullptr);
    CHECK(app::stretchBackend(&settings) == "wsola");
    int index = 0;
    for (const char* backend : {"wsola", "pvoc", "none", "two-band"})
    {
        settings.set("audio.stretchBackend", 0, static_cast<float>(index++));
        CHECK(app::stretchBackend(&settings) == backend);
    }
    char text[32]{};
    column->formatValue(3, text, sizeof text);
    CHECK(std::string_view(text) == "TWO BAND");
    const app::SettingsValues reloaded(file);
    CHECK(app::stretchBackend(&reloaded) == "two-band");

    auto p = model::newProject();
    p->scenes[0].tracks[2].playback.stretch = model::StretchMode::TwoBand;
    gui::UiState state;
    app::fillUiState(state, *p, nullptr);
    CHECK(state.tracks[2].stretchBadge == "2BAND");
}
