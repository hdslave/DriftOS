// UTILITY › CPU TEMP's status-row readout (app/TemperatureReadout.h).
#include "app/TemperatureReadout.h"

#include "gui/core/UiState.h"
#include "hal/System.h"

#include <cmath>

namespace app
{
namespace
{
constexpr const char* kCelsius = "\xC2\xB0"
                                 "C"; // °C
} // namespace

void TemperatureReadout::frame(double nowMs, bool shown, gui::UiState& st)
{
    if (shown != shown_)
    {
        shown_ = shown;
        nextReadMs_ = nowMs;
    }
    if (! shown)
        st.cpuTemp.set({});
    if (sensors_ == nullptr || (! shown && available_) || nowMs < nextReadMs_)
        return;
    nextReadMs_ = nowMs + kReadEveryMs;
    const auto c = sensors_->socTemperatureC();
    available_ = available_ || c.has_value();
    if (! shown)
        return;
    if (c)
        st.cpuTemp.format("%ld%s", std::lround(*c), kCelsius);
    else
        st.cpuTemp.set("N/A");
}
} // namespace app
