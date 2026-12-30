// An address for the unit's wired port while PRO DJ LINK is the sync source. Without one the unit neither hears players
// nor can answer them. A router's address comes first (base/os/WiredLease). Where nothing hands addresses out, on a
// plain switch or a direct cable, the port takes one of its own (base/os/LinkLocal), as players do. An address the
// port already has is never changed. A sleeping worker owns both, off the link and message threads.
#pragma once

#include "base/os/Event.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"

#include <atomic>
#include <span>

namespace app
{
struct AddressPlan
{
    bool routable = false; // eth0 has an address from outside 169.254.0.0/16: no lease needed
    bool own = false;      // take or keep a self-assigned address
    bool operator== (const AddressPlan&) const noexcept = default;
};
// `held`: the self-assigned address is on the port. `waited`: a router has had time to answer.
AddressPlan planAddress(std::span<const base::os::NetInterface> interfaces, bool held, bool waited) noexcept;

class LinkAddress
{
public:
    explicit LinkAddress(const base::threads::ThreadMap& map) : map_(map) {}
    ~LinkAddress() { want(false); }
    LinkAddress(const LinkAddress&) = delete;
    LinkAddress& operator= (const LinkAddress&) = delete;
    void want(bool on); // message thread; off gives both addresses back

private:
    void run();

    const base::threads::ThreadMap& map_;
    std::atomic<bool> quit_ {false};
    base::os::Event event_;
    base::os::Thread worker_;
};
} // namespace app
