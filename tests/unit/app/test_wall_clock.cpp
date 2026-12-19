#include "app/SettingsValues.h"
#include "app/WallClock.h"
#include "gui/core/UiState.h"
#include "hal/Clock.h"

#include <catch_amalgamated.hpp>

namespace
{
struct FakeClock final : hal::Clock
{
    std::int64_t mono = 0, wall = 0;
    bool trusted = false;

    std::int64_t monotonicNs() const noexcept override { return mono; }
    std::int64_t wallNs() const noexcept override { return wall; }
    bool wallTrusted() const noexcept override { return trusted; }
    bool canSetWall() const noexcept override { return true; }
    void sleepUntilNs(std::int64_t) noexcept override {}
};
} // namespace

TEST_CASE("wall clock converts local date and time to UTC and checks the calendar", "[wall-clock]")
{
    const auto utc = app::parseClockTime("2026-12-19 1500", 0);
    REQUIRE(utc);
    CHECK(app::parseClockTime("2026-12-19 0900", -360) == utc);
    CHECK(app::parseClockTime("2026-12-19 2045", 345) == utc);
    CHECK_FALSE(app::parseClockTime("2026-02-29 1200", 0));
    CHECK(app::parseClockTime("2028-02-29 1200", 0));
    CHECK_FALSE(app::parseClockTime("2026-12-19 2400", 0));
    CHECK_FALSE(app::parseClockTime("2038-01-19 0315", 0));
}

TEST_CASE("wall clock shows AM/PM, 24-hour time or nothing and refreshes by the minute", "[wall-clock]")
{
    FakeClock clock;
    app::SettingsValues prefs;
    app::WallClock readout(&clock, &prefs, nullptr);
    gui::UiState state;
    clock.trusted = true;
    clock.wall = app::parseClockTime("2026-12-19 0000", 0).value();
    readout.frame(state);
    CHECK(state.wallClock.view().empty());

    clock.trusted = false;
    prefs.set(app::kClockFormat, 0, 1);
    readout.frame(state);
    CHECK(state.wallClock.view().empty());

    clock.trusted = true;
    clock.mono += 1'000'000'000;
    readout.frame(state);
    CHECK(state.wallClock.view() == "12:00 AM");
    prefs.set(app::kClockOffset, 0, 720);
    readout.frame(state);
    CHECK(state.wallClock.view() == "12:00 PM");
    prefs.set(app::kClockFormat, 0, 2);
    readout.frame(state);
    CHECK(state.wallClock.view() == "12:00");
    clock.wall += 60'000'000'000;
    clock.mono += 60'000'000'000;
    readout.frame(state);
    CHECK(state.wallClock.view() == "12:01");
    prefs.set(app::kClockFormat, 0, 0);
    readout.frame(state);
    CHECK(state.wallClock.view().empty());
}
