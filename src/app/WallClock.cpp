#include "app/WallClock.h"

#include "app/SettingsValues.h"
#include "base/Log.h"
#include "base/os/NetworkTime.h"
#include "base/os/Time.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "hal/Clock.h"
#include "services/library/Workers.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <ctime>

namespace app
{
namespace
{
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kRetry = 30 * kSecond;
constexpr std::int64_t kRefresh = 6 * 60 * 60 * kSecond;
constexpr std::int64_t kMinQueryInterval = 5 * kSecond;

enum class DateFormat
{
    Clock24,
    Clock12,
    Edit
};

std::string formatTime(std::int64_t wallNs, std::optional<int> offset, DateFormat format)
{
    const auto local = base::os::localWallTime(wallNs / kSecond, offset);
    char result[32]{};
    std::size_t length = 0;
    switch (format)
    {
    case DateFormat::Clock24:
        length = std::strftime(result, sizeof result, "%Y-%m-%d %H:%M", &local);
        break;
    case DateFormat::Clock12:
        length = std::strftime(result, sizeof result, "%Y-%m-%d %I:%M %p", &local);
        break;
    case DateFormat::Edit:
        length = std::strftime(result, sizeof result, "%Y-%m-%d %H%M", &local);
        break;
    }
    return std::string(result, length);
}
} // namespace

std::optional<std::int64_t> parseClockTime(std::string_view local, int utcOffsetMinutes) noexcept
{
    using namespace std::chrono;
    if (local.size() != 15 || local[4] != '-' || local[7] != '-' || local[10] != ' ')
        return std::nullopt;
    const auto number = [local](std::size_t start, std::size_t width)
    {
        const auto field = local.substr(start, width);
        unsigned n = 0;
        const auto end = field.data() + field.size();
        const auto r = std::from_chars(field.data(), end, n);
        return r.ec == std::errc{} && r.ptr == end ? n : 10'000u;
    };
    const auto yyyy = number(0, 4), mm = number(5, 2), dd = number(8, 2);
    const auto hh = number(11, 2), min = number(13, 2);
    if (yyyy < 2020 || yyyy > 2038 || mm > 12 || dd > 31 || hh > 23 || min > 59)
        return std::nullopt;
    const year_month_day date{year(static_cast<int>(yyyy)), month(mm), day(dd)};
    if (! date.ok())
        return std::nullopt;
    const auto time = sys_days(date) + hours(hh) + minutes(min) - minutes(utcOffsetMinutes);
    const auto ns = duration_cast<nanoseconds>(time.time_since_epoch()).count();
    return base::os::validWallTime(ns) ? std::optional<std::int64_t>(ns) : std::nullopt;
}

struct WallClock::Query
{
    std::optional<base::os::NetworkTime> result;
    std::atomic<bool> done{false};
    std::atomic<bool> cancelled{false};
    bool automatic = true;
};

WallClock::WallClock(hal::Clock* clock, SettingsValues* prefs, services::library::Workers* workers)
    : clock_(clock), prefs_(prefs), workers_(workers)
{
}

WallClock::~WallClock()
{
    if (query_)
        query_->cancelled.store(true, std::memory_order_relaxed);
}

bool WallClock::canSet() const noexcept
{
    return clock_ && clock_->canSetWall();
}

int WallClock::offset() const
{
    return prefs_ ? static_cast<int>(prefs_->get(kClockOffset, 0)) : 0;
}

std::string WallClock::dateTime() const
{
    if (! clock_ || ! clock_->wallTrusted())
        return "NOT SET";
    const auto zone = canSet() ? std::optional<int>(offset()) : std::nullopt;
    const bool amPm = prefs_ && prefs_->get(kClockFormat, 0) == 1;
    return formatTime(clock_->wallNs(), zone, amPm ? DateFormat::Clock12 : DateFormat::Clock24);
}

bool WallClock::syncing() const noexcept
{
    return query_ && ! query_->cancelled.load(std::memory_order_relaxed);
}

std::string WallClock::status() const
{
    if (! canSet())
        return "SYSTEM CLOCK";
    if (syncing())
        return "SYNCING...";
    if (! syncStatus_.empty())
        return syncStatus_;
    if (manual_)
        return "SET MANUALLY";
    if (synced_)
        return "SYNCHRONIZED";
    return networkOn_ ? "WAITING FOR NETWORK" : "NETWORK TIME OFF";
}

void WallClock::sync(bool automatic)
{
    if (! canSet() || ! workers_ || ! workers_->threads() || query_)
        return;
    const auto now = base::os::monotonicNs();
    if (lastAttempt_ >= 0 && now - lastAttempt_ < kMinQueryInterval)
        return;
    lastAttempt_ = now;
    nextSync_ = now + kRetry;
    syncStatus_.clear();
    query_ = std::make_shared<Query>();
    workers_->run(
        [query = query_]
        {
            query->result = base::os::wiredNetworkTime(query->cancelled);
            query->done.store(true, std::memory_order_release);
        });
    query_->automatic = automatic;
}

void WallClock::syncNow(gui::ScreenHost& host)
{
    if (query_ && ! query_->cancelled.load(std::memory_order_relaxed))
        query_->automatic = false; // this request applies even if NETWORK TIME is switched off
    else
        sync(false);
    host.showToast(query_ && ! query_->cancelled.load(std::memory_order_relaxed)
                       ? "Syncing clock..."
                       : "Clock sync unavailable. Try again shortly.");
}

void WallClock::setTime(gui::ScreenHost& host)
{
    if (! canSet())
        return;
    const int zone = offset();
    gui::DialogRequest dialog;
    dialog.title = "SET DATE & TIME";
    dialog.prompt = "Local date and time (24-hour)";
    dialog.hint = "YYYY-MM-DD HHMM";
    if (clock_->wallTrusted())
        dialog.text = formatTime(clock_->wallNs(), zone, DateFormat::Edit);
    dialog.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"SET", gui::ButtonStyle::Primary}};
    dialog.validate = [zone](std::string_view input)
    { return parseClockTime(input, zone) ? "" : "Enter a valid date and time (YYYY-MM-DD HHMM)"; };
    dialog.onResult = [this, &host, zone](int button, std::string_view input)
    {
        if (button != 1)
            return;
        const auto when = parseClockTime(input, zone);
        const bool ok = when && clock_->setWallNs(*when, false);
        if (ok)
        {
            if (query_)
                query_->cancelled.store(true, std::memory_order_relaxed);
            manual_ = true;
            synced_ = false;
            syncStatus_.clear();
            nextRead_ = 0;
        }
        host.showToast(ok ? "Clock set" : "Could not set the system clock");
    };
    host.showDialog(std::move(dialog));
}

void WallClock::frame(gui::UiState& state)
{
    const bool enabled = canSet() && prefs_ && prefs_->get(kNetworkTime, 0) >= 0.5f;
    if (networkOn_ != enabled)
    {
        networkOn_ = enabled;
        syncStatus_.clear();
        nextSync_ = 0;
        if (! enabled && query_ && query_->automatic)
            query_->cancelled.store(true, std::memory_order_relaxed);
    }
    if (query_ && query_->done.load(std::memory_order_acquire))
    {
        const auto now = base::os::monotonicNs();
        lastAttempt_ = now;
        if (! query_->cancelled.load(std::memory_order_relaxed))
        {
            nextSync_ = now + kRetry;
            if (const auto stamp = query_->result)
            {
                if (clock_->setWallNs(stamp->unixNs + (now - stamp->receivedNs), true))
                {
                    APP_LOG_INFO("clock", "synchronized from %s", stamp->server.text().c_str());
                    nextSync_ = now + kRefresh;
                    nextRead_ = 0;
                    synced_ = true;
                    manual_ = false;
                }
                else
                    syncStatus_ = "COULD NOT SET SYSTEM CLOCK";
            }
            else
                syncStatus_ = "NO TIME SERVER";
        }
        query_.reset();
    }
    if (enabled && base::os::monotonicNs() >= nextSync_)
        sync(true);
    updateReadout(state);
}

void WallClock::updateReadout(gui::UiState& state)
{
    const int format = prefs_ ? static_cast<int>(prefs_->get(kClockFormat, 0)) : 0;
    if (! clock_ || format == 0)
    {
        lastFormat_ = 0;
        state.wallClock.set({});
        return;
    }
    const int zone = offset();
    const auto now = clock_->monotonicNs();
    if (now < nextRead_ && format == lastFormat_ && zone == lastOffset_)
        return;
    nextRead_ = now + kSecond;
    lastFormat_ = format;
    lastOffset_ = zone;
    if (! clock_->wallTrusted())
        state.wallClock.set("--:--");
    else
    {
        const auto local =
            base::os::localWallTime(clock_->wallNs() / kSecond, canSet() ? std::optional<int>(zone) : std::nullopt);
        if (format == 1)
        {
            const int hour = local.tm_hour % 12;
            state.wallClock.format("%d:%02d %s", hour == 0 ? 12 : hour, local.tm_min, local.tm_hour < 12 ? "AM" : "PM");
        }
        else
            state.wallClock.format("%02d:%02d", local.tm_hour, local.tm_min);
    }
}
} // namespace app
