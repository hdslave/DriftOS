#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace gui
{
class ScreenHost;
struct UiState;
} // namespace gui
namespace hal
{
class Clock;
}
namespace services::library
{
class Workers;
}
namespace app
{
class SettingsValues;

inline constexpr std::string_view kClockFormat = "clock.format";
inline constexpr std::string_view kNetworkTime = "clock.network";
inline constexpr std::string_view kClockOffset = "clock.utcOffset";

std::optional<std::int64_t> parseClockTime(std::string_view local, int utcOffsetMinutes) noexcept;

class WallClock
{
public:
    WallClock(hal::Clock* clock, SettingsValues* prefs, services::library::Workers* workers);
    ~WallClock();
    void frame(gui::UiState& state);
    bool canSet() const noexcept;
    bool syncing() const noexcept;
    std::string status() const;
    std::string dateTime() const;
    void syncNow(gui::ScreenHost& host);
    void setTime(gui::ScreenHost& host);

private:
    struct Query;
    void sync(bool automatic);
    void updateReadout(gui::UiState& state);
    int offset() const;

    hal::Clock* clock_;
    SettingsValues* prefs_;
    services::library::Workers* workers_;
    std::shared_ptr<Query> query_;
    bool networkOn_ = false, manual_ = false, synced_ = false;
    std::string syncStatus_;
    std::int64_t nextSync_ = 0, nextRead_ = 0, lastAttempt_ = -1;
    int lastOffset_ = 0, lastFormat_ = -1;
};
} // namespace app
