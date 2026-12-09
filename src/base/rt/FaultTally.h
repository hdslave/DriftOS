// One thread's page faults, period by period, for diagnostics. Single writer; read after the thread stops.
#pragma once

#include <algorithm>
#include <cstdint>

namespace base::rt
{
struct FaultCounts
{
    std::uint64_t minor = 0, major = 0;
};

class FaultTally
{
public:
    // `minor` and `major` are the thread's running counts (base::os::threadPageFaults). The first sample is the start:
    // what came before it is before(). Each later sample closes one period and returns that period's faults. A
    // negative count (unavailable) is ignored and returns none, so the next good sample's period also holds the
    // skipped one's faults.
    FaultCounts sample(std::int64_t minor, std::int64_t major) noexcept
    {
        if (minor < 0 || major < 0)
            return {};
        const FaultCounts now {static_cast<std::uint64_t>(minor), static_cast<std::uint64_t>(major)};
        if (! started_)
        {
            started_ = true;
            before_ = last_ = now;
            return {};
        }
        // Running counts never fall; a reading that does is taken as no new faults.
        const FaultCounts d {now.minor > last_.minor ? now.minor - last_.minor : 0,
                             now.major > last_.major ? now.major - last_.major : 0};
        last_ = {std::max(now.minor, last_.minor), std::max(now.major, last_.major)};
        ++periods_;
        total_.minor += d.minor;
        total_.major += d.major;
        periodsWithMinor_ += d.minor != 0;
        periodsWithMajor_ += d.major != 0;
        most_.minor = std::max(most_.minor, d.minor);
        most_.major = std::max(most_.major, d.major);
        return d;
    }

    bool started() const noexcept { return started_; }
    FaultCounts before() const noexcept { return before_; }       // up to the first sample
    FaultCounts total() const noexcept { return total_; }         // over the periods
    FaultCounts mostInOnePeriod() const noexcept { return most_; }
    std::uint64_t periods() const noexcept { return periods_; }
    std::uint64_t periodsWithMinor() const noexcept { return periodsWithMinor_; }
    std::uint64_t periodsWithMajor() const noexcept { return periodsWithMajor_; }

private:
    bool started_ = false;
    FaultCounts before_ {}, last_ {}, total_ {}, most_ {};
    std::uint64_t periods_ = 0, periodsWithMinor_ = 0, periodsWithMajor_ = 0;
};
} // namespace base::rt
