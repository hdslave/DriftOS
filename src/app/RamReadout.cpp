// UTILITY › RAM USAGE's status-row readout (app/RamReadout.h).
#include "app/RamReadout.h"

#include "base/os/Memory.h"
#include "gui/core/UiState.h"

#include <algorithm>
#include <cmath>

namespace app
{
RamReadout::Reading RamReadout::system()
{
    return {base::os::totalMemory(), base::os::availableMemory()};
}

void RamReadout::frame(double nowMs, bool shown, gui::UiState& st)
{
    if (shown != shown_)
    {
        shown_ = shown;
        nextReadMs_ = nowMs;
        st.ram.set({});
        st.ramHigh = false;
    }
    if (! shown || nowMs < nextReadMs_)
        return;
    nextReadMs_ = nowMs + kReadEveryMs;
    const auto now = source_();
    if (now.total == 0 || now.available == 0)
    {
        st.ram.set("N/A");
        st.ramHigh = false;
        return;
    }
    const auto used = now.total - std::min(now.available, now.total);
    const auto percent = std::lround(100.0 * static_cast<double>(used) / static_cast<double>(now.total));
    st.ram.format("%ld%%", percent);
    st.ramHigh = percent >= kHighPercent;
}
} // namespace app
