#include "base/os/Socket.h"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#if defined(__linux__)
 #include <netpacket/packet.h>
 #include <sys/syscall.h>
#endif

namespace base::os
{
namespace
{
Ipv4 fromSockaddr(const sockaddr* sa) noexcept
{
    Ipv4 ip;
    if (sa != nullptr && sa->sa_family == AF_INET)
    {
        sockaddr_in in {}; // copied: sockaddr is less aligned than sockaddr_in on ARM
        std::memcpy(&in, sa, sizeof in);
        std::memcpy(ip.octets.data(), &in.sin_addr.s_addr, 4);
    }
    return ip;
}

sockaddr_in toSockaddr(Ipv4 ip, std::uint16_t port) noexcept
{
    sockaddr_in in {};
    in.sin_family = AF_INET;
    in.sin_port = htons(port);
    std::memcpy(&in.sin_addr.s_addr, ip.octets.data(), 4);
    return in;
}
} // namespace

std::string Ipv4::text() const
{
    return std::to_string(octets[0]) + "." + std::to_string(octets[1]) + "." + std::to_string(octets[2]) + "."
         + std::to_string(octets[3]);
}

std::vector<NetInterface> networkInterfaces()
{
    std::vector<NetInterface> out;
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0)
        return out;
    auto find = [&](const char* name) -> NetInterface& {
        for (auto& i : out)
            if (i.name == name)
                return i;
        out.push_back({});
        out.back().name = name;
        return out.back();
    };
    for (ifaddrs* a = list; a != nullptr; a = a->ifa_next)
    {
        if (a->ifa_addr == nullptr)
            continue;
        NetInterface& ni = find(a->ifa_name);
        ni.up = (a->ifa_flags & IFF_UP) != 0;
        ni.running = (a->ifa_flags & IFF_RUNNING) != 0;
        ni.loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        if (a->ifa_addr->sa_family == AF_INET)
        {
            ni.address = fromSockaddr(a->ifa_addr);
            ni.netmask = fromSockaddr(a->ifa_netmask);
            if ((a->ifa_flags & IFF_BROADCAST) != 0)
                ni.broadcastAddress = fromSockaddr(a->ifa_broadaddr);
        }
#if defined(__linux__)
        else if (a->ifa_addr->sa_family == AF_PACKET)
        {
            sockaddr_ll ll {};
            std::memcpy(&ll, a->ifa_addr, sizeof ll);
            if (ll.sll_halen == 6)
                std::memcpy(ni.mac.data(), ll.sll_addr, 6);
        }
#endif
    }
    ::freeifaddrs(list);
    shareHardwareAddresses(out);
    return out;
}

void shareHardwareAddresses(std::vector<NetInterface>& interfaces)
{
    for (auto& label : interfaces)
        if (const auto colon = label.name.find(':'); colon != std::string::npos && label.mac == decltype(label.mac) {})
            for (const auto& port : interfaces)
                if (label.name.compare(0, colon, port.name) == 0)
                    label.mac = port.mac;
}

Result<UdpSocket> UdpSocket::bind(Ipv4 address, std::uint16_t port, bool reuse)
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return Result<UdpSocket>::failure("Could not open the network", std::strerror(errno));
    const int one = 1;
    if (reuse)
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    const sockaddr_in in = toSockaddr(address, port);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&in), sizeof in) != 0)
    {
        const int e = errno;
        ::close(fd);
        return Result<UdpSocket>::failure("Could not open the network port",
                                          address.text() + ":" + std::to_string(port) + ": " + std::strerror(e));
    }
    UdpSocket s;
    s.handle_ = fd;
    return s;
}

UdpSocket::~UdpSocket()
{
    if (handle_ >= 0)
        ::close(handle_);
}

UdpSocket::UdpSocket(UdpSocket&& o) noexcept : handle_(o.handle_) { o.handle_ = -1; }

UdpSocket& UdpSocket::operator= (UdpSocket&& o) noexcept
{
    if (this != &o)
    {
        if (handle_ >= 0)
            ::close(handle_);
        handle_ = o.handle_;
        o.handle_ = -1;
    }
    return *this;
}

std::uint16_t UdpSocket::localPort() const noexcept
{
    sockaddr_in in {};
    socklen_t len = sizeof in;
    if (handle_ < 0 || ::getsockname(handle_, reinterpret_cast<sockaddr*>(&in), &len) != 0)
        return 0;
    return ntohs(in.sin_port);
}

bool UdpSocket::configureAudio(Ipv4 destination, Ipv4 interfaceAddress) noexcept
{
    // bind() also serves discovery, but a mistyped unicast destination
    // must never broadcast all sixteen tracks to the entire subnet.
    const int off = 0;
    const int tos = 46 << 2; // DSCP EF
    if (::setsockopt(handle_, SOL_SOCKET, SO_BROADCAST, &off, sizeof off) != 0 ||
        ::setsockopt(handle_, IPPROTO_IP, IP_TOS, &tos, sizeof tos) != 0)
        return false;
#if defined(SO_PRIORITY)
    // Linux derives the socket priority from IP_TOS, and EF lands in the
    // same pfifo_fast band as ordinary traffic. Set it after IP_TOS, which
    // overwrites it. Best effort: the DSCP above still marks every packet.
    const int priority = kAudioPriority;
    ::setsockopt(handle_, SOL_SOCKET, SO_PRIORITY, &priority, sizeof priority);
#endif
    // Several milliseconds of every flow. Linux reports double the request
    // and caps it at its own maximum. Never shrink a larger default.
    int sndbuf = 0;
    socklen_t length = sizeof sndbuf;
    if (::getsockopt(handle_, SOL_SOCKET, SO_SNDBUF, &sndbuf, &length) == 0 && sndbuf < kAudioSendBuffer)
    {
        const int request = kAudioSendBuffer / 2;
        ::setsockopt(handle_, SOL_SOCKET, SO_SNDBUF, &request, sizeof request);
    }
    // Unicast already uses the bound source address. Leave the kernel's
    // default multicast route alone unless an interface was requested.
    if (destination.octets[0] < 224 || destination.octets[0] > 239)
        return true;
    const unsigned char ttl = 1;
    if (::setsockopt(handle_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl) != 0)
        return false;
    const auto addr = toSockaddr(interfaceAddress, 0).sin_addr;
    return interfaceAddress == Ipv4::any() ||
           ::setsockopt(handle_, IPPROTO_IP, IP_MULTICAST_IF, &addr, sizeof addr) == 0;
}

bool UdpSocket::sendTo(Ipv4 to, std::uint16_t port, std::span<const std::byte> payload) noexcept
{
    const sockaddr_in in = toSockaddr(to, port);
    return ::sendto(handle_, payload.data(), payload.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&in),
                    sizeof in)
        == static_cast<ssize_t>(payload.size());
}

std::size_t UdpSocket::sendBatch(Ipv4 to, std::span<const Outgoing> batch, std::span<bool> ok, bool oneByOne) noexcept
{
    const std::size_t n = std::min({batch.size(), ok.size(), kMaxBatch});
    std::size_t i = 0, sent = 0;
#if defined(__linux__) && defined(__NR_sendmmsg)
    // The unit's C library predates the sendmmsg wrapper, so call the
    // kernel directly. A kernel without it falls back to single sends.
    static std::atomic<bool> unsupported {false};
    if (! oneByOne && n > 1 && ! unsupported.load(std::memory_order_relaxed))
    {
        sockaddr_in names[kMaxBatch];
        iovec data[kMaxBatch];
        mmsghdr messages[kMaxBatch] {};
        for (std::size_t k = 0; k < n; ++k)
        {
            names[k] = toSockaddr(to, batch[k].port);
            data[k].iov_base = const_cast<std::byte*>(batch[k].payload.data());
            data[k].iov_len = batch[k].payload.size();
            messages[k].msg_hdr.msg_name = &names[k];
            messages[k].msg_hdr.msg_namelen = sizeof names[k];
            messages[k].msg_hdr.msg_iov = &data[k];
            messages[k].msg_hdr.msg_iovlen = 1;
        }
        while (i < n)
        {
            const long r = ::syscall(__NR_sendmmsg, handle_, messages + i, static_cast<unsigned>(n - i), MSG_NOSIGNAL);
            if (r < 0 && errno == ENOSYS)
            {
                unsupported.store(true, std::memory_order_relaxed);
                break;
            }
            // The kernel reports how many left before the first failure
            // and drops that failure's error. Skip it, as single sends would.
            const auto done = r > 0 ? static_cast<std::size_t>(r) : 0;
            for (std::size_t k = i; k < i + done; ++k)
            {
                ok[k] = messages[k].msg_len == batch[k].payload.size();
                sent += ok[k] ? 1 : 0;
            }
            i += done;
            if (i < n)
                ok[i++] = false;
        }
    }
#endif
    for (; i < n; ++i)
    {
        ok[i] = sendTo(to, batch[i].port, batch[i].payload);
        sent += ok[i] ? 1 : 0;
    }
    return sent;
}

bool UdpSocket::receive(std::span<std::byte> buffer, Datagram& info) noexcept
{
    sockaddr_in in {};
    socklen_t len = sizeof in;
    const ssize_t n = ::recvfrom(handle_, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&in), &len);
    if (n < 0)
        return false;
    info.from = fromSockaddr(reinterpret_cast<const sockaddr*>(&in));
    info.fromPort = ntohs(in.sin_port);
    info.size = static_cast<std::size_t>(n);
    return true;
}
} // namespace base::os
