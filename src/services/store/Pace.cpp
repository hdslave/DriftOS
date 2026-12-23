#include "services/store/Pace.h"

#include "base/os/Time.h"

namespace services::store
{
Pace::Scope::Scope(Pace& pace) noexcept : before_(current_)
{
    pace.since_ = base::os::monotonicNs();
    current_ = &pace;
}

void Pace::check() noexcept
{
    if (hurry_.load(std::memory_order_relaxed))
        return;
    const auto worked = base::os::monotonicNs() - since_;
    if (worked < rate_.workNs)
        return;
    if (const auto us = static_cast<std::uint32_t>(worked / 1000); us > longestUs())
        longestUs_.store(us, std::memory_order_relaxed); // this thread alone writes it
    base::os::sleepForNs(rate_.restNs);
    rests_.fetch_add(1, std::memory_order_relaxed);
    since_ = base::os::monotonicNs();
}
} // namespace services::store
