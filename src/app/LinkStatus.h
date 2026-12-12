// Ableton Link's routes and peers, for the log and the console's "midi" (app/LinkSync). Link joins its multicast
// group on every running IPv4 interface the kernel lists, so its routes are simply the system's addressed interfaces:
// eth0 (Ethernet) and, where the kernel has a driver, a USB network interface (USB-A adapter or computer, USB-B
// gadget). No locks or allocations reach the audio thread from here; message thread only.
#pragma once

#include "base/os/Socket.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace app
{
struct LinkRoute
{
    std::string name; // "eth0", "eth0:spante", "usb0"
    base::os::Ipv4 address;
    base::os::Ipv4 netmask;
    bool usb = false;
    bool operator==(const LinkRoute&) const = default;
};

// The interfaces Link can use: up, not loopback, with an IPv4 address. `usb` says which a USB device made.
std::vector<LinkRoute> linkRoutes(const std::vector<base::os::NetInterface>& interfaces,
                                  const std::function<bool(const std::string&)>& usb);

// Two different interfaces whose subnets overlap (typically both link-local, 169.254.0.0/16): Link's unicast replies to
// a peer then leave by whichever route the kernel lists first, so peers on the other cable see the session but do not
// measure. "" = none.
std::string linkRouteWarning(const std::vector<LinkRoute>& routes);

// "ABLETON LINK: 1 peer, 120.0 BPM; eth0 169.254.3.7 (Ethernet), usb0 169.254.9.1 (USB)" with "; no network
// interface" when there is none, and the warning appended. Interfaces other than eth* and USB carry no label.
std::string describeLink(std::size_t peers, double bpm, const std::vector<LinkRoute>& routes);
} // namespace app
