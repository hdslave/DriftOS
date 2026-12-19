#include "platform/imx6/system/Imx6Clock.h"

#include "base/Log.h"
#include "base/os/Time.h"

#include <chrono>
#include <ctime>
#include <fcntl.h>
#include <linux/rtc.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace platform::imx6
{
namespace
{
constexpr std::int64_t kSecond = 1'000'000'000;

std::int64_t readRtc() noexcept
{
    const int fd = ::open("/dev/rtc0", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    rtc_time value {};
    const bool ok = ::ioctl(fd, RTC_RD_TIME, &value) == 0;
    ::close(fd);
    if (! ok || value.tm_year < 120 || value.tm_year > 138 || value.tm_mon < 0 || value.tm_mon > 11 ||
        value.tm_mday < 1 || value.tm_mday > 31 || value.tm_hour < 0 || value.tm_hour > 23 ||
        value.tm_min < 0 || value.tm_min > 59 ||
        value.tm_sec < 0 || value.tm_sec > 59)
        return 0;
    using namespace std::chrono;
    const year_month_day date {year(value.tm_year + 1900), month(static_cast<unsigned>(value.tm_mon + 1)),
                               day(static_cast<unsigned>(value.tm_mday))};
    if (! date.ok())
        return 0;
    const auto seconds = duration_cast<std::chrono::seconds>(sys_days(date).time_since_epoch()).count() +
                         value.tm_hour * 3600 + value.tm_min * 60 + value.tm_sec;
    const auto ns = seconds * kSecond;
    return base::os::validWallTime(ns) ? ns : 0;
}

bool writeRtc(std::int64_t ns) noexcept
{
    const auto seconds = static_cast<std::time_t>(ns / kSecond);
    std::tm utc {};
    if (! ::gmtime_r(&seconds, &utc))
        return false;
    rtc_time value {};
    value.tm_sec = utc.tm_sec;
    value.tm_min = utc.tm_min;
    value.tm_hour = utc.tm_hour;
    value.tm_mday = utc.tm_mday;
    value.tm_mon = utc.tm_mon;
    value.tm_year = utc.tm_year;
    const int fd = ::open("/dev/rtc0", O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::ioctl(fd, RTC_SET_TIME, &value) == 0;
    ::close(fd);
    return ok;
}
} // namespace

Imx6Clock::Imx6Clock() noexcept
{
    const auto rtc = readRtc();
    // The launcher may have set a newer valid time. Keep it when the RTC is stale.
    if (rtc > system_.wallNs() && ! system_.setWallNs(rtc, false))
        APP_LOG_WARN("clock", "could not restore the system clock from the RTC");
}

bool Imx6Clock::setWallNs(std::int64_t ns, bool fromNetwork) noexcept
{
    if (! system_.setWallNs(ns, fromNetwork))
        return false;
    // The clock is running again, so use its current value after a step or slew.
    if (! writeRtc(fromNetwork && ns < system_.wallNs() ? system_.wallNs() : ns))
        APP_LOG_WARN("clock", "RTC update failed");
    return true;
}
} // namespace platform::imx6
