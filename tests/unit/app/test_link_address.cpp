// app/LinkAddress: when the unit's wired port asks a router for an address and when it takes one of its own.
#include "app/LinkAddress.h"

#include "base/os/WiredLease.h"

#include <catch_amalgamated.hpp>

#include <vector>

using app::AddressPlan;
using app::planAddress;
using base::os::Ipv4;
using base::os::NetInterface;

namespace
{
NetInterface nic(std::string name, Ipv4 address = Ipv4::any())
{
    NetInterface n;
    n.name = std::move(name);
    n.address = address;
    n.up = true;
    return n;
}
constexpr Ipv4 kRouter {{192, 168, 1, 50}}, kStock {{169, 254, 3, 4}}, kOwn {{169, 254, 9, 9}};
} // namespace

TEST_CASE("The wired port takes its own address only when nothing else gave it one")
{
    std::vector<NetInterface> n {nic("lo", Ipv4::loopback()), nic("wlan0", {{10, 0, 0, 2}}), nic("eth0")};
    CHECK(planAddress(n, false, false) == AddressPlan {false, false}); // a router may still answer
    CHECK(planAddress(n, false, true) == AddressPlan {false, true});
    n.push_back(nic(base::os::kLinkLocalLabel, kOwn));
    CHECK(planAddress(n, true, true) == AddressPlan {false, true}); // and keeps it

    // The system's address, left as it is.
    n = {nic("eth0", kRouter)};
    CHECK(planAddress(n, false, true) == AddressPlan {true, false});
    // An address the stock application left: players on a plain switch are reachable, a router's lease still helps.
    n = {nic("eth0", kStock)};
    CHECK(planAddress(n, false, true) == AddressPlan {false, false});
    n = {nic("eth0"), nic("eth0:16", {{169, 254, 16, 16}})};
    CHECK(planAddress(n, false, true) == AddressPlan {false, false});
    // Our lease from a router.
    n = {nic("eth0"), nic(base::os::kLeaseLabel, kRouter)};
    CHECK(planAddress(n, false, true) == AddressPlan {false, false});
}

TEST_CASE("The wired port's own address stays beside a late lease but never in the lease's subnet")
{
    std::vector<NetInterface> n {nic("eth0"), nic(base::os::kLinkLocalLabel, kOwn), nic(base::os::kLeaseLabel, kRouter)};
    CHECK(planAddress(n, true, true) == AddressPlan {false, true});
    n.back().address = kStock;
    CHECK(planAddress(n, true, true) == AddressPlan {false, false});
    // An interface that is down or merely starts the same way says nothing about this port.
    n = {nic("eth0"), nic("eth01", kRouter), nic("eth0:16", kStock)};
    n.back().up = false;
    CHECK(planAddress(n, false, true) == AddressPlan {false, true});
}
