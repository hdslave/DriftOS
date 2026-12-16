// The touch strip (see CdcStrip.h).
#include "platform/imx6/io/CdcStrip.h"

#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <poll.h>

namespace platform::imx6::io
{
CdcStrip::CdcStrip(const base::threads::ThreadMap& map, std::string device, IoctlFn ioctl, int adoptFd,
                   std::function<void()> afterStart, base::os::Event* inputWake)
    : map_(map), device_("touch strip", std::move(device), ioctl, adoptFd), afterStart_(std::move(afterStart)),
      inputWake_(inputWake)
{
}

CdcStrip::~CdcStrip() { stop(); }

base::Result<void> CdcStrip::start()
{
    if (thread_.joinable())
        return {};
    if (auto r = device_.open(kStripSteps); ! r)
        return r;
    decoder_.reset();
    queue_.releaseOwnership(); // a new reader thread produces (a restart)
    quit_.store(false, std::memory_order_release);
    auto t = base::threads::spawn(map_, base::threads::Role::Strip, [this] { run(); }, "strip");
    if (! t)
    {
        device_.close();
        return base::Result<void>::failure("The touch strip cannot be started", t.error().detail);
    }
    thread_ = std::move(t.value());
    if (afterStart_)
        afterStart_();
    return {};
}

void CdcStrip::stop()
{
    quit_.store(true, std::memory_order_release);
    if (thread_.joinable())
        thread_.join(); // the reader polls with a 100 ms timeout
    device_.close();
}

void CdcStrip::run() noexcept
{
    std::uint8_t frame[kStripFrameBytes];
    while (! quit_.load(std::memory_order_acquire))
    {
        pollfd p {device_.fd(), POLLIN, 0};
        const auto held = decoder_.pendingNs(base::os::monotonicNs());
        const int timeoutMs = held < 0 ? 100 : static_cast<int>(held / 1'000'000) + 1;
        if (::poll(&p, 1, timeoutMs) <= 0)
        {
            if (hal::StripEvent event; decoder_.expire(base::os::monotonicNs(), event))
                publish(event);
            continue;
        }
        const int n = device_.read(frame, kStripFrameBytes);
        if (n != kStripFrameBytes)
        {
            if (n < 0 || (p.revents & POLLHUP))
                base::os::sleepForNs(10'000'000);
            continue;
        }
        frames_.fetch_add(1, std::memory_order_relaxed);
        if (hal::StripEvent e; decoder_.decode(frame, base::os::monotonicNs(), e))
            publish(e);
    }
}

void CdcStrip::publish(const hal::StripEvent& event) noexcept
{
    if (! queue_.push(event))
        dropped_.fetch_add(1, std::memory_order_relaxed);
    else if (inputWake_ != nullptr)
        inputWake_->signal();
}
} // namespace platform::imx6::io
