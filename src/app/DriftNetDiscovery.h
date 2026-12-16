// Small control datagrams only. The audio sockets never parse these.
#pragma once

#include "base/os/Socket.h"
#include "base/os/WiredLease.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace app::driftnet
{
using base::os::Ipv4;
constexpr std::uint16_t kDiscoveryPort = 52167;
constexpr std::int64_t kSecond = 1'000'000'000;

inline std::string cookie()
{
    std::uint64_t n = 0;
    if (! base::os::randomCookie(n))
        return {};
    std::string id(16, '0');
    for (char& ch : id)
    {
        ch = "0123456789abcdef"[n & 15u];
        n >>= 4;
    }
    return id;
}

inline bool sameLan(const base::os::NetInterface& nic, Ipv4 from) noexcept
{
    if (from == nic.address || from == nic.broadcastAddress || nic.netmask == Ipv4::any() ||
        from.octets[0] == 0 || from.octets[0] >= 224 || from.octets[0] == 127)
        return false;
    bool host = false, broadcast = true;
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto mask = nic.netmask.octets[i];
        const auto octet = from.octets[i];
        if ((octet & mask) != (nic.address.octets[i] & mask))
            return false;
        host |= (octet & ~mask) != 0;
        broadcast &= (octet | mask) == 255;
    }
    return host && ! broadcast;
}

// SELECT is only a request for a one-time challenge. The receiver must
// prove return reachability at its own IP before we send it any media.
// One active peer, no redirection, expiry on lost keepalives.
class Subscription
{
public:
    explicit Subscription(std::string id) : id_(std::move(id)) {}
    std::string hello() const { return "SPANTE1 SP16 " + id_; }

    void expire(std::int64_t now)
    {
        if (now >= until_)
        {
            peer_.reset();
            live_ = false;
            key_.clear();
        }
    }
    std::string handle(Ipv4 from, std::string_view message, std::int64_t now)
    {
        expire(now);
        if (id_.empty())
            return {};
        if (message == "SPANTE1 SELECT " + id_)
        {
            if (peer_ && *peer_ != from)
                return "SPANTE1 BUSY " + id_;
            if (! peer_)
            {
                key_ = cookie();
                if (key_.empty())
                    return {};
                peer_ = from;
                until_ = now + 2 * kSecond;
            }
            return "SPANTE1 OFFER " + id_ + " " + key_;
        }
        if (peer_ && *peer_ == from)
        {
            if (message == "SPANTE1 PLAY " + key_)
            {
                live_ = true;
                until_ = now + 4 * kSecond;
            }
            else if (message == "SPANTE1 STOP " + key_)
                expire(until_);
        }
        return {};
    }
    std::int64_t expiry() const noexcept { return until_; }
    std::optional<Ipv4> target() const { return live_ ? peer_ : std::nullopt; }

private:
    std::string id_, key_;
    std::optional<Ipv4> peer_;
    std::int64_t until_ = 0;
    bool live_ = false;
};
} // namespace app::driftnet
