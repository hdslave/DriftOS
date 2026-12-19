#pragma once

#include "base/os/Socket.h"

#include <atomic>
#include <optional>

namespace base::os
{
struct NetworkTime
{
    std::int64_t unixNs;     // estimated time at receive
    std::int64_t receivedNs; // monotonic, so it can be applied later
    Ipv4 server;
};

// One bounded SNTP exchange. The explicit port also allows querying a local test server.
std::optional<NetworkTime> queryNetworkTime(Ipv4 server, std::uint16_t port = 123, Ipv4 source = Ipv4::any());

// On a configured wired LAN, prefer the DHCP time server and router before public NTP.
std::optional<NetworkTime> wiredNetworkTime(const std::atomic<bool>& cancelled);
} // namespace base::os
