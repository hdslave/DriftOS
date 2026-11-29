// UTILITY › CPU TEMP in the application: while the setting is ON, the platform's CPU / SoC temperature
// (hal::Sensors::socTemperatureC: an i.MX6 SoC's sensor, a computer's CPU sensor) is read every kReadEveryMs into
// the status row's readout (gui::UiState::cpuTemp: "47°C", "N/A" while the sensor fails); OFF clears the readout and
// reads nothing. available(): the sensor has answered a read, so UTILITY › DISPLAY offers CPU TEMP; until it has, it is
// asked every kReadEveryMs whatever the setting (a platform without a sensor answers at once, without a file). A sysfs
// temperature is one small file, read on the message thread like DISK SPACE's free space (app/views/SystemArea).
#pragma once

namespace gui
{
struct UiState;
}
namespace hal
{
class Sensors;
}

namespace app
{
class TemperatureReadout
{
public:
    static constexpr double kReadEveryMs = 2000.0;

    explicit TemperatureReadout(hal::Sensors* sensors) noexcept : sensors_(sensors) {} // null: no sensor
    // Once per UI frame; `shown` = UTILITY › CPU TEMP is ON. Switching it on reads at once.
    void frame(double nowMs, bool shown, gui::UiState& st);
    bool available() const noexcept { return available_; }

private:
    hal::Sensors* sensors_;
    bool available_ = false, shown_ = false;
    double nextReadMs_ = -1e18;
};
} // namespace app
