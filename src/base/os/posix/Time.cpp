#include "base/os/Time.h"

#include <cerrno>
#include <ctime>
#include <sys/time.h>

namespace base::os
{
namespace
{
std::int64_t read(clockid_t id, std::int64_t onFailure = 0) noexcept
{
    timespec ts {};
    if (::clock_gettime(id, &ts) != 0)
        return onFailure;
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

timespec toTimespec(std::int64_t ns) noexcept
{
    timespec ts {};
    ts.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
    ts.tv_nsec = static_cast<long>(ns % 1'000'000'000);
    return ts;
}
} // namespace

std::int64_t monotonicNs() noexcept { return read(CLOCK_MONOTONIC); }
std::int64_t rawMonotonicNs() noexcept
{
#ifdef CLOCK_MONOTONIC_RAW
    return read(CLOCK_MONOTONIC_RAW, -1);
#else
    return -1;
#endif
}
std::int64_t threadCpuNs() noexcept { return read(CLOCK_THREAD_CPUTIME_ID, -1); }
std::int64_t wallNs() noexcept { return read(CLOCK_REALTIME); }

bool setWallNs(std::int64_t ns, bool fromNetwork) noexcept
{
    if (! validWallTime(ns))
        return false;
    const auto offset = ns - wallNs();
    if (fromNetwork && offset > -10'000'000'000 && offset < 1'000'000'000)
    {
        // Do not step the clock for routine drift. Realtime-based OS waits can hang across a backward step.
        const timeval correction {static_cast<time_t>(offset / 1'000'000'000),
                                  static_cast<suseconds_t>((offset % 1'000'000'000) / 1'000)};
        return ::adjtime(&correction, nullptr) == 0;
    }
    // Discard any earlier gradual adjustment before an explicit step.
    const timeval zero {};
    if (::adjtime(&zero, nullptr) != 0)
        return false;
    const auto stamp = toTimespec(ns);
    return ::clock_settime(CLOCK_REALTIME, &stamp) == 0;
}

std::tm localWallTime(std::int64_t seconds, std::optional<int> utcOffsetMinutes) noexcept
{
    const auto stamp = static_cast<std::time_t>(seconds + utcOffsetMinutes.value_or(0) * 60);
    std::tm result {};
    if (utcOffsetMinutes)
        ::gmtime_r(&stamp, &result);
    else
        ::localtime_r(&stamp, &result);
    return result;
}

void sleepUntilNs(std::int64_t deadline) noexcept
{
    const timespec ts = toTimespec(deadline);
    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR)
    {
    }
}

void sleepForNs(std::int64_t duration) noexcept
{
    if (duration > 0)
        sleepUntilNs(monotonicNs() + duration);
}
} // namespace base::os
