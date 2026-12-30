// A self-assigned address in 169.254.0.0/16 for the unit's wired port (RFC 3927), as players and computers give
// themselves on a plain switch or a direct cable, where nothing hands addresses out.
//
//   LinkLocalClaim   the decisions, without a socket (tests feed it frames): ask three times whether anybody uses the
//                    address, take it when nobody answers, announce it, defend it once, and otherwise pick another.
//   WiredLinkLocal   the claim on eth0. The address goes on a label of its own and is given back by stop().
#pragma once

#include "base/os/Socket.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace base::os
{
inline bool isLinkLocal(Ipv4 ip) noexcept { return ip.octets[0] == 169 && ip.octets[1] == 254; }

class LinkLocalClaim
{
public:
    using Mac = std::array<std::uint8_t, 6>;
    using Arp = std::array<std::byte, 28>; // Ethernet and IPv4, without the link header

    // The first address follows from `mac`, so a unit usually gets the same one again.
    void start(const Mac& mac, std::int64_t now) noexcept;
    std::optional<Arp> tick(std::int64_t now) noexcept; // the frame to broadcast now; may turn held()
    void receive(std::span<const std::byte> frame, std::int64_t now) noexcept; // may end held()
    Ipv4 address() const noexcept { return address_; }
    bool held() const noexcept { return held_; }

private:
    std::uint32_t random() noexcept;
    void pick(std::int64_t now) noexcept;

    Mac mac_ {};
    Ipv4 address_;
    std::uint32_t seed_ = 1;
    int sent_ = 0, conflicts_ = 0;
    std::int64_t next_ = 0, defended_ = 0; // a conflict before `defended_` gives the address up
    bool held_ = false;
};

class WiredLinkLocal
{
public:
    WiredLinkLocal() = default;
    WiredLinkLocal(const WiredLinkLocal&) = delete;
    WiredLinkLocal& operator= (const WiredLinkLocal&) = delete;
    ~WiredLinkLocal() { stop(); }
    void poll(std::int64_t now) noexcept; // call it at least every 250 ms until held()
    void stop() noexcept;
    bool held() const noexcept { return set_; }

private:
    int fd_ = -1, port_ = 0;
    LinkLocalClaim claim_;
    bool set_ = false;
};
} // namespace base::os
