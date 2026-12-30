#include "app/LinkAddress.h"

#include "base/Log.h"
#include "base/os/LinkLocal.h"
#include "base/os/Poller.h"
#include "base/os/Time.h"
#include "base/os/WiredLease.h"
#include "base/threads/Spawn.h"

namespace app
{
namespace
{
// WiredLease asks a router after 5 s. The claim starts then as well and takes 4 to 7 s more, in which a router answers.
constexpr std::int64_t kWaitNs = 5'000'000'000;
constexpr std::int64_t kClaimingNs = 250'000'000, kSettledNs = 1'000'000'000;
} // namespace

AddressPlan planAddress(std::span<const base::os::NetInterface> interfaces, bool held, bool waited) noexcept
{
    bool any = false, linkLocal = false;
    AddressPlan plan;
    for (const auto& nic : interfaces)
    {
        if ((nic.name != "eth0" && ! nic.name.starts_with("eth0:")) || nic.name == base::os::kLinkLocalLabel ||
            ! nic.up || nic.address == base::os::Ipv4::any())
            continue;
        any = true;
        if (base::os::isLinkLocal(nic.address))
            linkLocal = true;
        else if (nic.name == "eth0")
            plan.routable = true;
    }
    // Once taken it stays beside a late lease: players that started without the router keep theirs too.
    plan.own = ! linkLocal && (held || (! any && waited));
    return plan;
}

void LinkAddress::want(bool on)
{
    if (on == worker_.joinable())
        return;
    if (! on)
    {
        quit_.store(true, std::memory_order_release);
        event_.signal();
        worker_.join();
        worker_ = base::os::Thread {};
        return;
    }
    quit_.store(false);
    event_.consume();
    if (auto t = base::threads::spawn(map_, base::threads::Role::Worker, [this] { run(); }, "link-address"); t.ok())
        worker_ = std::move(t.value());
    else
        APP_LOG_WARN("sync", "PRO DJ LINK: no wired address: %s", t.error().detail.c_str());
}

void LinkAddress::run()
{
    using namespace base::os;
    Poller poller;
    poller.add(event_.nativeHandle(), kReadable, 0);
    WiredLease lease;
    WiredLinkLocal own;
    const auto began = monotonicNs();
    std::string shown;
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto now = monotonicNs();
        const auto interfaces = networkInterfaces();
        const auto plan = planAddress(interfaces, own.held(), now - began >= kWaitNs);
        lease.poll(now, plan.routable);
        if (plan.own)
            own.poll(now);
        else
            own.stop();
        std::string addresses;
        for (const auto& nic : interfaces)
            if (nic.name.starts_with("eth0") && nic.up && nic.address != Ipv4::any())
                addresses += " " + nic.name + " " + nic.address.text();
        if (addresses != shown)
            APP_LOG_INFO("sync", "PRO DJ LINK: wired address%s", addresses.empty() ? " none" : addresses.c_str());
        shown = std::move(addresses);
        PollReady ready[1];
        poller.wait(ready, plan.own && ! own.held() ? kClaimingNs : kSettledNs);
    }
}
} // namespace app
