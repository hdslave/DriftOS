#include "base/os/LinkLocal.h"

#include "base/os/linux/WiredPort.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cstring>
#include <net/ethernet.h>
#include <netpacket/packet.h>

namespace base::os
{
namespace
{
// RFC 3927, section 9.
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr int kProbes = 3, kAnnouncements = 2, kMaxConflicts = 10;
constexpr std::int64_t kAnnounceWait = 2 * kSecond, kAnnounceEvery = 2 * kSecond, kDefend = 10 * kSecond;
constexpr std::int64_t kRateLimit = 60 * kSecond;

// The fields after the fixed start (Ethernet, IPv4, 6 and 4 byte addresses).
constexpr std::array<std::byte, 6> kArpStart {std::byte {0}, std::byte {1}, std::byte {8}, std::byte {0}, std::byte {6},
                                              std::byte {4}};
constexpr std::size_t kOperation = 7, kSenderMac = 8, kSenderIp = 14, kTargetIp = 24;

LinkLocalClaim::Arp request(const LinkLocalClaim::Mac& mac, Ipv4 sender, Ipv4 target) noexcept
{
    LinkLocalClaim::Arp a {};
    std::copy(kArpStart.begin(), kArpStart.end(), a.begin());
    a[kOperation] = std::byte {1};
    std::memcpy(a.data() + kSenderMac, mac.data(), mac.size());
    std::memcpy(a.data() + kSenderIp, sender.octets.data(), sender.octets.size());
    std::memcpy(a.data() + kTargetIp, target.octets.data(), target.octets.size());
    return a;
}

in_addr raw(Ipv4 ip) noexcept
{
    in_addr a {};
    std::memcpy(&a.s_addr, ip.octets.data(), ip.octets.size());
    return a;
}
} // namespace

std::uint32_t LinkLocalClaim::random() noexcept
{
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return seed_;
}

void LinkLocalClaim::pick(std::int64_t now) noexcept
{
    const auto host = 0x100u + random() % 0xfe00u; // 169.254.1.0 to 169.254.254.255
    address_ = {{169, 254, static_cast<std::uint8_t>(host >> 8), static_cast<std::uint8_t>(host & 255u)}};
    held_ = false;
    sent_ = 0;
    defended_ = 0;
    next_ = now + (conflicts_ >= kMaxConflicts ? kRateLimit : random() % kSecond);
}

void LinkLocalClaim::start(const Mac& mac, std::int64_t now) noexcept
{
    mac_ = mac;
    seed_ = 2166136261u;
    for (const auto b : mac)
        seed_ = (seed_ ^ b) * 16777619u;
    seed_ |= 1u; // never 0, where the generator would stay
    conflicts_ = 0;
    pick(now);
}

std::optional<LinkLocalClaim::Arp> LinkLocalClaim::tick(std::int64_t now) noexcept
{
    if (now < next_)
        return std::nullopt;
    if (! held_ && sent_ < kProbes)
    {
        ++sent_;
        next_ = now + (sent_ == kProbes ? kAnnounceWait : kSecond + random() % kSecond);
        return request(mac_, Ipv4::any(), address_);
    }
    if (! held_)
    {
        held_ = true;
        sent_ = 0;
    }
    if (sent_ == kAnnouncements)
        return std::nullopt;
    ++sent_;
    next_ = now + kAnnounceEvery;
    return request(mac_, address_, address_);
}

void LinkLocalClaim::receive(std::span<const std::byte> frame, std::int64_t now) noexcept
{
    const auto is = [&](std::size_t at, const auto& bytes)
    { return std::memcmp(frame.data() + at, bytes.data(), bytes.size()) == 0; };
    if (frame.size() < std::tuple_size_v<Arp> || ! is(0, kArpStart) || is(kSenderMac, mac_))
        return;
    const bool uses = is(kSenderIp, address_.octets);
    const bool asks = is(kSenderIp, Ipv4::any().octets) && is(kTargetIp, address_.octets); // it probes for it too
    if (held_ && uses && now >= defended_)
    {
        defended_ = now + kDefend; // ours: say so once. The other device should give way.
        sent_ = kAnnouncements - 1;
        next_ = now;
    }
    else if (uses || (! held_ && asks))
    {
        ++conflicts_;
        pick(now);
    }
}

void WiredLinkLocal::stop() noexcept
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
    if (set_)
        WiredPort(kLinkLocalLabel).clear();
    set_ = false;
}

void WiredLinkLocal::poll(std::int64_t now) noexcept
{
    const WiredPort port(kLinkLocalLabel);
    if (! port.up())
    {
        stop(); // the next cable may lead to another network: ask there again
        return;
    }
    if (fd_ < 0)
    {
        ifreq req {};
        std::memcpy(req.ifr_name, "eth0", 5);
        if (::ioctl(port.fd, SIOCGIFINDEX, &req) != 0)
            return;
        port_ = req.ifr_ifindex;
        if (::ioctl(port.fd, SIOCGIFHWADDR, &req) != 0)
            return;
        LinkLocalClaim::Mac mac;
        std::memcpy(mac.data(), req.ifr_hwaddr.sa_data, mac.size());
        fd_ = ::socket(AF_PACKET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETHERTYPE_ARP));
        sockaddr_ll at {};
        at.sll_family = AF_PACKET;
        at.sll_protocol = htons(ETHERTYPE_ARP);
        at.sll_ifindex = port_;
        if (fd_ < 0 || ::bind(fd_, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0)
        {
            stop();
            return;
        }
        port.clear(); // left by a run that ended without giving it back
        claim_.start(mac, now);
    }
    std::array<std::byte, 64> frame;
    for (int i = 0; i < 256; ++i)
    {
        const auto n = ::recv(fd_, frame.data(), frame.size(), 0);
        if (n < 0)
            break;
        claim_.receive(std::span(frame).first(static_cast<std::size_t>(n)), now);
    }
    if (set_ && ! claim_.held())
    {
        port.clear();
        set_ = false;
    }
    const auto out = claim_.tick(now);
    if (claim_.held() && ! set_)
        set_ = port.set(raw(claim_.address()), raw({{255, 255, 0, 0}}), raw({{169, 254, 255, 255}}));
    sockaddr_ll all {};
    all.sll_family = AF_PACKET;
    all.sll_protocol = htons(ETHERTYPE_ARP);
    all.sll_ifindex = port_;
    all.sll_halen = 6;
    std::memset(all.sll_addr, 0xff, 6);
    // An address nobody could be asked about must not be used.
    if (set_ != claim_.held() ||
        (out && ::sendto(fd_, out->data(), out->size(), 0, reinterpret_cast<const sockaddr*>(&all), sizeof all) < 0))
        stop();
}
} // namespace base::os
