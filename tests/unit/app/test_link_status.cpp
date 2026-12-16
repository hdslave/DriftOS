// Ableton Link's routes and peers line (app/LinkStatus): which interfaces Link can use, the USB label and the warning
// for two cables on one subnet.
#include "app/LinkStatus.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

using app::LinkRoute;
using base::os::Ipv4;
using base::os::NetInterface;

namespace
{
NetInterface nic(const char* name, Ipv4 address, Ipv4 mask, bool up = true, bool loopback = false)
{
    NetInterface n;
    n.name = name;
    n.address = address;
    n.netmask = mask;
    n.up = up;
    n.running = up;
    n.loopback = loopback;
    return n;
}

constexpr Ipv4 kSlash16{{255, 255, 0, 0}};
constexpr Ipv4 kSlash24{{255, 255, 255, 0}};
} // namespace

TEST_CASE("Link routes: addressed, running, not loopback; USB marked", "[link]")
{
    auto unplugged = nic("eth2", {{10, 0, 0, 9}}, kSlash24);
    unplugged.running = false; // The configured address can survive cable removal.
    const std::vector<NetInterface> list{
        unplugged,
        nic("lo", Ipv4::loopback(), {{255, 0, 0, 0}}, true, true),
        nic("eth0", {{169, 254, 3, 7}}, kSlash16),
        nic("usb0", {{169, 254, 9, 1}}, kSlash16),
        nic("eth1", Ipv4::any(), {}),                      // a USB adapter with no address yet
        nic("wlan0", {{192, 168, 1, 4}}, kSlash24, false), // down
    };
    const auto routes = app::linkRoutes(list, [](const std::string& n) { return n == "usb0" || n == "eth1"; });
    REQUIRE(routes.size() == 2);
    CHECK(routes[0] == LinkRoute{"eth0", {{169, 254, 3, 7}}, kSlash16, false});
    CHECK(routes[1] == LinkRoute{"usb0", {{169, 254, 9, 1}}, kSlash16, true});
    CHECK(app::linkRoutes(list, nullptr)[1].usb == false);
}

TEST_CASE("Link routes: overlapping subnets on two devices are flagged, aliases of one device are not", "[link]")
{
    using app::linkRouteWarning;
    const LinkRoute eth{"eth0", {{169, 254, 3, 7}}, kSlash16, false};
    const LinkRoute usb{"usb0", {{169, 254, 9, 1}}, kSlash16, true};
    const LinkRoute lease{"eth0:driftnet", {{169, 254, 200, 2}}, kSlash16, false};
    const LinkRoute lan{"eth0", {{192, 168, 1, 20}}, kSlash24, false};
    const LinkRoute usbLan{"eth1", {{192, 168, 1, 30}}, {{255, 255, 0, 0}}, true}; // wider mask contains the /24

    CHECK(linkRouteWarning({}).empty());
    CHECK(linkRouteWarning({eth}).empty());
    CHECK(linkRouteWarning({eth, lease}).empty());
    CHECK(linkRouteWarning({lan, usb}).empty());
    const auto both = linkRouteWarning({eth, usb});
    CHECK(both.rfind("eth0 and usb0 share a subnet", 0) == 0);
    CHECK(linkRouteWarning({lease, usb}).rfind("eth0 and usb0", 0) == 0);
    CHECK(linkRouteWarning({lan, usbLan}).rfind("eth0 and eth1", 0) == 0);
    CHECK(linkRouteWarning({LinkRoute{"eth0", {{10, 0, 0, 1}}, {}, false}, usb}).empty()); // no mask: no claim
}

TEST_CASE("Link status line: peers, tempo, routes and labels", "[link]")
{
    const LinkRoute eth{"eth0", {{169, 254, 3, 7}}, kSlash16, false};
    const LinkRoute usb{"usb0", {{10, 1, 0, 2}}, kSlash24, true};
    const LinkRoute wifi{"wlp2s0", {{192, 168, 1, 4}}, kSlash24, false};
    CHECK(app::describeLink(0, 120.0, {}) == "ABLETON LINK: 0 peers, 120.0 BPM; no network interface");
    CHECK(app::describeLink(1, 98.24, {eth}) == "ABLETON LINK: 1 peer, 98.2 BPM; eth0 169.254.3.7 (Ethernet)");
    CHECK(app::describeLink(2, 120.0, {eth, usb, wifi}) ==
          "ABLETON LINK: 2 peers, 120.0 BPM; eth0 169.254.3.7 (Ethernet), usb0 10.1.0.2 (USB), wlp2s0 192.168.1.4");
    const auto clash = app::describeLink(1, 120.0, {eth, LinkRoute{"usb0", {{169, 254, 9, 1}}, kSlash16, true}});
    CHECK(clash.find("; eth0 and usb0 share a subnet") != std::string::npos);
}
