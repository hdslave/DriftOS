#include "base/os/NetworkTime.h"

#include "base/os/Poller.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "base/os/WiredLease.h"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <net/route.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace base::os
{
namespace
{
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kNtpEpoch = 2'208'988'800;
constexpr Ipv4 kPublicServer{{129, 6, 15, 28}}; // time-a-g.nist.gov, usable without a system DNS resolver

std::uint32_t readWord(std::span<const std::byte> bytes)
{
    std::uint32_t value = 0;
    for (auto b : bytes.first<4>())
        value = (value << 8) | std::to_integer<unsigned>(b);
    return value;
}

std::int64_t unixNs(std::span<const std::byte> stamp)
{
    const auto secondsWord = readWord(stamp);
    const auto fraction = readWord(stamp.subspan<4>());
    if (secondsWord == 0 && fraction == 0)
        return 0; // an unspecified NTP timestamp
    // Unfold the 2036 rollover inside the legacy kernel's supported date range.
    std::int64_t seconds = secondsWord - kNtpEpoch;
    if (seconds < 0)
        seconds += 1LL << 32;
    return seconds * kSecond + ((fraction * kSecond) >> 32);
}

bool usableAddress(Ipv4 ip)
{
    const auto first = ip.octets[0];
    return first > 0 && first != 127 && first < 224;
}

Ipv4 parseAddress(const std::string& text)
{
    Ipv4 address;
    if (::inet_pton(AF_INET, text.c_str(), address.octets.data()) == 1 && usableAddress(address))
        return address;
    return {};
}

Ipv4 defaultGateway()
{
    std::ifstream routes("/proc/net/route");
    std::string line;
    std::getline(routes, line);
    while (std::getline(routes, line))
    {
        std::istringstream row(line);
        std::string device;
        std::uint32_t dest = 0, gateway = 0, flags = 0;
        if (row >> device >> std::hex >> dest >> gateway >> flags && dest == 0 && (flags & 3u) == 3u)
        {
            Ipv4 ip;
            std::memcpy(ip.octets.data(), &gateway, sizeof gateway); // /proc renders the native value
            return ip;
        }
    }
    return {};
}

struct DhcpTime
{
    std::vector<Ipv4> servers;
    Ipv4 router;
};

// The hook only reports options. The existing network service owns the interface and its addresses.
DhcpTime dhcpTime(const std::atomic<bool>& cancelled)
{
    const char* client = ::access("/sbin/udhcpc", X_OK) == 0 ? "/sbin/udhcpc" : "/usr/sbin/udhcpc";
    if (::access(client, X_OK) != 0)
        return {};
    char directory[] = "/tmp/driftos-time-XXXXXX";
    if (::mkdtemp(directory) == nullptr)
        return {};
    const std::string hook = std::string(directory) + "/options", log = std::string(directory) + "/lease";
    {
        std::ofstream script(hook);
        script << "#!/bin/sh\n"
                  "if [ \"$1\" = bound ]; then\n"
                  "  printf 'DRIFTOS_NTP %s\\nDRIFTOS_ROUTER %s\\n' \"$ntpsrv\" \"$router\"\n"
                  "fi\n";
    }
    DhcpTime result;
    if (::chmod(hook.c_str(), 0700) == 0)
    {
        auto job = Child::spawn(client,
                                {"-f", "-q", "-n", "-t", "2", "-T", "1", "-i", "eth0", "-O", "42", "-s", hook, "-p",
                                 std::string(directory) + "/pid"},
                                log);
        const auto deadline = monotonicNs() + 3 * kSecond;
        std::optional<int> status;
        while (job && ! status && ! cancelled.load(std::memory_order_relaxed) && monotonicNs() < deadline)
            status = job->wait(100'000'000);
        if (status == 0 && ! cancelled.load(std::memory_order_relaxed))
        {
            std::ifstream lease(log);
            std::string line;
            while (std::getline(lease, line))
            {
                std::istringstream fields(line);
                std::string key, value;
                fields >> key;
                if (key == "DRIFTOS_NTP")
                    while (result.servers.size() < 3 && fields >> value)
                    {
                        const auto ip = parseAddress(value);
                        if (ip != Ipv4::any() &&
                            std::find(result.servers.begin(), result.servers.end(), ip) == result.servers.end())
                            result.servers.push_back(ip);
                    }
                if (key == "DRIFTOS_ROUTER" && fields >> value)
                    result.router = parseAddress(value);
            }
        }
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    return result;
}

bool onSubnet(const NetInterface& nic, Ipv4 other)
{
    for (std::size_t i = 0; i < other.octets.size(); ++i)
        if (((other.octets[i] ^ nic.address.octets[i]) & nic.netmask.octets[i]) != 0)
            return false;
    return nic.netmask != Ipv4::any();
}

// On a stock-kernel network without a default route, borrow a route only for the queried host.
class HostRoute
{
public:
    HostRoute(Ipv4 server, Ipv4 gateway, const std::string& device)
        : fd_(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0))
    {
        if (fd_ < 0)
            return;
        setAddress(route_.rt_dst, server);
        setAddress(route_.rt_gateway, gateway);
        setAddress(route_.rt_genmask, {{255, 255, 255, 255}});
        route_.rt_flags = RTF_UP | RTF_GATEWAY | RTF_HOST;
        route_.rt_dev = const_cast<char*>(device.c_str());
        owned_ = ::ioctl(fd_, SIOCADDRT, &route_) == 0;
    }
    ~HostRoute()
    {
        if (owned_)
            ::ioctl(fd_, SIOCDELRT, &route_);
        if (fd_ >= 0)
            ::close(fd_);
    }
    HostRoute(const HostRoute&) = delete;
    HostRoute& operator=(const HostRoute&) = delete;

private:
    static void setAddress(sockaddr& out, Ipv4 ip)
    {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        std::memcpy(&address.sin_addr, ip.octets.data(), ip.octets.size());
        std::memcpy(&out, &address, sizeof address);
    }

    int fd_;
    rtentry route_{};
    bool owned_ = false;
};
} // namespace

std::optional<NetworkTime> queryNetworkTime(Ipv4 server, std::uint16_t port, Ipv4 source)
{
    std::uint64_t cookie = 0;
    auto socket = UdpSocket::bind(source, 0, false);
    if (! socket || ! randomCookie(cookie))
        return std::nullopt;
    Poller poll;
    if (! poll.add(socket->nativeHandle(), kReadable, 1))
        return std::nullopt;
    std::array<std::byte, 48> request{};
    request[0] = std::byte{0x23};                             // NTPv4 client
    std::memcpy(request.data() + 40, &cookie, sizeof cookie); // echoed in the server's originate field
    const auto sent = monotonicNs();
    if (! socket->sendTo(server, port, request))
        return std::nullopt;
    std::array<PollReady, 1> events{};
    for (int packets = 0; packets < 8; ++packets)
    {
        const auto remaining = sent + kSecond - monotonicNs();
        if (remaining <= 0 || poll.wait(events, remaining) <= 0)
            break;
        std::array<std::byte, 512> reply;
        Datagram packet;
        if (! socket->receive(reply, packet))
            break;
        const auto received = monotonicNs();
        if (packet.from != server || packet.fromPort != port || packet.size < request.size())
            continue;
        const auto header = std::to_integer<unsigned>(reply[0]);
        const auto stratum = std::to_integer<unsigned>(reply[1]);
        const auto version = (header >> 3) & 7u;
        if ((header >> 6) == 3 || (header & 7u) != 4 || version < 3 || version > 4 || stratum == 0 || stratum > 15 ||
            std::memcmp(reply.data() + 24, &cookie, sizeof cookie) != 0)
            continue;
        const auto t2 = unixNs(std::span(reply).subspan<32, 8>());
        const auto t3 = unixNs(std::span(reply).subspan<40, 8>());
        const auto travel = received - sent - (t3 - t2);
        if (! validWallTime(t2) || ! validWallTime(t3) || t3 < t2 || travel < -1'000'000 || travel > kSecond)
            continue;
        const auto estimate = t3 + std::max<std::int64_t>(0, travel) / 2;
        return NetworkTime{estimate, received, server};
    }
    return std::nullopt;
}

std::optional<NetworkTime> wiredNetworkTime(const std::atomic<bool>& cancelled)
{
    if (cancelled.load(std::memory_order_relaxed))
        return std::nullopt;
    auto interfaces = networkInterfaces();
    const bool wired = std::any_of(interfaces.begin(), interfaces.end(),
                                   [](const NetInterface& nic) { return nic.name == "eth0" && nic.up && nic.running; });
    const auto gateway = defaultGateway();
    if (! wired && gateway == Ipv4::any())
        return std::nullopt;
    auto lease = wired ? dhcpTime(cancelled) : DhcpTime{};
    if (cancelled.load(std::memory_order_relaxed))
        return std::nullopt;
    if (lease.router == Ipv4::any())
        lease.router = gateway;

    const auto localFor = [&](Ipv4 peer)
    {
        return std::find_if(interfaces.begin(), interfaces.end(),
                            [&](const NetInterface& nic)
                            {
                                return (nic.name == "eth0" || nic.name.starts_with("eth0:")) && nic.up && nic.running &&
                                       usableAddress(nic.address) && onSubnet(nic, peer);
                            });
    };
    // The stock launcher may only have a link-local address. Borrow the same temporary LAN address used by
    // network audio if the DHCP router or an isolated LAN's time server cannot be reached from existing addresses.
    WiredLease lan;
    auto peer = lease.router;
    if (peer == Ipv4::any() && ! lease.servers.empty())
        peer = lease.servers.front();
    if (wired && gateway == Ipv4::any() && peer != Ipv4::any())
    {
        const auto now = monotonicNs();
        auto local = localFor(peer);
        if (local != interfaces.end() && local->name == "eth0:driftnet")
            lan.poll(now, false);
        while (local == interfaces.end() && monotonicNs() - now < 8 * kSecond &&
               ! cancelled.load(std::memory_order_relaxed))
        {
            lan.poll(monotonicNs(), false);
            sleepForNs(250'000'000);
            interfaces = networkInterfaces();
            local = localFor(peer);
        }
    }

    if (lease.router != Ipv4::any() &&
        std::find(lease.servers.begin(), lease.servers.end(), lease.router) == lease.servers.end())
        lease.servers.push_back(lease.router);
    if (std::find(lease.servers.begin(), lease.servers.end(), kPublicServer) == lease.servers.end())
        lease.servers.push_back(kPublicServer);
    for (const auto server : lease.servers)
    {
        if (cancelled.load(std::memory_order_relaxed))
            break;
        if (gateway != Ipv4::any())
        {
            if (const auto stamp = queryNetworkTime(server))
                return stamp;
        }
        else if (const auto local = localFor(server); local != interfaces.end())
        {
            if (const auto stamp = queryNetworkTime(server, 123, local->address))
                return stamp;
        }
        else if (const auto via = localFor(lease.router); lease.router != Ipv4::any() && via != interfaces.end())
        {
            const std::string device = via->name.substr(0, via->name.find(':'));
            const HostRoute route(server, lease.router, device);
            if (const auto stamp = queryNetworkTime(server, 123, via->address))
                return stamp;
        }
    }
    return std::nullopt;
}
} // namespace base::os
