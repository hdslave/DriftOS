// app::TemperatureReadout (UTILITY › CPU TEMP): the platform's temperature into the status row's readout while the
// setting is ON, every 2 s, "N/A" while the sensor fails, nothing read or shown while OFF; CPU TEMP is offered once the
// sensor has answered. The System area runs it once per UI frame and offers the row (app/views/SystemArea).
#include "app/TemperatureReadout.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "edit/CommandBus.h"
#include "gui/core/UiState.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/System.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <optional>

namespace
{
struct FakeSensors final : hal::Sensors
{
    std::optional<float> celsius;
    int reads = 0;
    std::optional<float> socTemperatureC() override
    {
        ++reads;
        return celsius;
    }
};
} // namespace

TEST_CASE("temperature readout: OFF reads nothing once the sensor answered; ON shows it every 2 s")
{
    FakeSensors sensors;
    sensors.celsius = 47.4f;
    app::TemperatureReadout r(&sensors);
    gui::UiState st;
    CHECK_FALSE(r.available());
    r.frame(0, false, st); // the first frame asks whether there is a sensor
    CHECK(r.available());
    CHECK(sensors.reads == 1);
    CHECK(st.cpuTemp.view().empty()); // OFF: nothing shown
    for (double t = 16; t < 10000; t += 16)
        r.frame(t, false, st);
    CHECK(sensors.reads == 1); // OFF: no more reads
    CHECK(st.cpuTemp.view().empty());

    r.frame(10000, true, st); // switched ON: read at once
    CHECK(sensors.reads == 2);
    CHECK(st.cpuTemp.view() == "47\xC2\xB0" "C");
    sensors.celsius = 52.6f;
    r.frame(10000 + app::TemperatureReadout::kReadEveryMs - 16, true, st);
    CHECK(sensors.reads == 2); // not yet due
    CHECK(st.cpuTemp.view() == "47\xC2\xB0" "C");
    r.frame(10000 + app::TemperatureReadout::kReadEveryMs, true, st);
    CHECK(sensors.reads == 3);
    CHECK(st.cpuTemp.view() == "53\xC2\xB0" "C"); // whole degrees, rounded
    sensors.celsius.reset();                        // the read fails
    r.frame(10000 + 2 * app::TemperatureReadout::kReadEveryMs, true, st);
    CHECK(st.cpuTemp.view() == "N/A");
    CHECK(r.available()); // it answered before: still offered
    sensors.celsius = 49.0f;
    r.frame(10000 + 3 * app::TemperatureReadout::kReadEveryMs, true, st);
    CHECK(st.cpuTemp.view() == "49\xC2\xB0" "C");

    r.frame(20000, false, st); // switched OFF: cleared at once, no read
    CHECK(st.cpuTemp.view().empty());
    CHECK(sensors.reads == 5);
    r.frame(20016, true, st); // and ON again: read at once
    CHECK(sensors.reads == 6);
    CHECK(st.cpuTemp.view() == "49\xC2\xB0" "C");
}

TEST_CASE("temperature readout: CPU TEMP is offered once the sensor answers; none, no readout")
{
    FakeSensors sensors; // no reading yet
    app::TemperatureReadout r(&sensors);
    gui::UiState st;
    r.frame(0, false, st);
    CHECK_FALSE(r.available());
    r.frame(app::TemperatureReadout::kReadEveryMs - 16, false, st);
    CHECK(sensors.reads == 1); // asked again every 2 s, not every frame
    sensors.celsius = 40.0f;
    r.frame(app::TemperatureReadout::kReadEveryMs, false, st);
    CHECK(sensors.reads == 2);
    CHECK(r.available());
    CHECK(st.cpuTemp.view().empty()); // still OFF

    app::TemperatureReadout none(nullptr); // a platform without sensors
    none.frame(0, true, st);
    CHECK_FALSE(none.available());
    CHECK(st.cpuTemp.view().empty());
}

TEST_CASE("temperature readout: without a sensor the System area offers no CPU TEMP and shows no readout")
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    context.bus = &bus;
    context.settings = &settings;
    app::registerSystemArea(router, context); // no platform, no host
    REQUIRE(settings.spec("ui.showCpuTemp") != nullptr);
    CHECK(settings.get("ui.showCpuTemp", 0) == 0.0f); // OFF by default
    settings.set("ui.showCpuTemp", 0, 1.0f);
    router.frame(0);
    router.frame(app::TemperatureReadout::kReadEveryMs);
    const auto* v = static_cast<const gui::screens::utility::UtilityView*>(
        router.view(gui::screens::utility::kUtilityView));
    REQUIRE(v != nullptr);
    CHECK_FALSE(v->temperature);
}
