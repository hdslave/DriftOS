// UTILITY › RAM USAGE in the application: while the setting is ON, the share of the system's memory that is in use is
// read every kReadEveryMs into the status row's readout (gui::UiState::ram: "63%", "N/A" where the system does not
// tell); OFF clears the readout and reads nothing. In use is what programs can no longer get (base::os::availableMemory),
// so files the kernel only keeps until the room is needed do not count. From kHighPercent the readout warns: on the
// SP-16 about 96 MB are left then, what the sample pool keeps free for everything else (services::library::SamplePool;
// its own limit can stop it earlier).
// A reading is one small file of the kernel's, read on the message thread like CPU TEMP's (app/TemperatureReadout).
#pragma once

#include <cstdint>

namespace gui
{
struct UiState;
}

namespace app
{
class RamReadout
{
public:
    static constexpr double kReadEveryMs = 2000.0;
    static constexpr int kHighPercent = 90;

    struct Reading
    {
        std::uint64_t total = 0, available = 0; // bytes; 0 = the system does not tell
    };
    using Source = Reading (*)();
    static Reading system(); // this machine's

    explicit RamReadout(Source source = &system) noexcept : source_(source) {}
    // Once per UI frame; `shown` = UTILITY › RAM USAGE is ON. Switching it on reads at once.
    void frame(double nowMs, bool shown, gui::UiState& st);

private:
    Source source_;
    bool shown_ = false;
    double nextReadMs_ = -1e18;
};
} // namespace app
