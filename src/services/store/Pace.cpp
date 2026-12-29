#include "services/store/Pace.h"

#include "base/os/Time.h"

namespace services::store
{
Pace::Scope::Scope(Pace& pace) noexcept : before_(current_)
{
    pace.since_ = base::os::monotonicNs();
    pace.bytes_ = 0;
    current_ = &pace;
}

void Pace::check(bool due) noexcept
{
    if (hurry_.load(std::memory_order_relaxed))
    {
        hurried_ = true;
        return;
    }
    if (hurried_) // to rest again: what it did in a hurry is no piece of work
    {
        hurried_ = false;
        since_ = base::os::monotonicNs();
        bytes_ = 0;
        if (! due)
            return;
    }
    const auto worked = base::os::monotonicNs() - since_;
    if (! due && worked < rate_.workNs && bytes_ < rate_.bytes)
        return;
    if (const auto us = static_cast<std::uint32_t>(worked / 1000); us > longestUs())
        longestUs_.store(us, std::memory_order_relaxed); // this thread alone writes it
    current_ = nullptr;
    do
    {
        if (wait_)
            wait_(rate_.restNs);
        else
            base::os::sleepForNs(rate_.restNs);
        rests_.fetch_add(1, std::memory_order_relaxed);
    } while (between_ && between_() && ! hurry_.load(std::memory_order_relaxed));
    current_ = this;
    since_ = base::os::monotonicNs();
    bytes_ = 0;
}
} // namespace services::store
