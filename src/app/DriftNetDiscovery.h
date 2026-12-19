// Small control datagrams only. The audio sockets never parse these.
#pragma once

#include "app/DriftNet.h"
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

// The first word of every control message. DriftNet releases before 0.5.1 and DriftOS builds before this one used the
// older word: a unit announces itself in both and answers each Mac in the word that Mac used.
constexpr std::string_view kVbanWord = "DRIFTNETVBAN1";
constexpr std::string_view kWord = "DRIFTNET1";
constexpr std::string_view kOlderWord = "SPANTE1";

// UTILITY's AUTO (0), OFF (1) and ON (2) for an optional flow. AUTO sends it
// only to a selected peer that asked for it. Manual routes need ON.
constexpr bool optionalFlow(int setting, bool requested) noexcept
{
    return setting == 2 || (setting == 0 && requested);
}

// STEREO TRACKS sends the engine's own samples. A peer that asks only for
// STEREO (DriftNet 0.4.0) and an external 48 kHz clock get the converted layout.
constexpr Layout trackLayout(int setting, bool stereo, bool native, bool externalClock) noexcept
{
    if (! optionalFlow(setting, stereo || native))
        return Layout::Mono;
    if (externalClock || (stereo && ! native))
        return Layout::Stereo;
    return Layout::Native;
}

// Only beside the native layout, and only for a peer that asked.
constexpr bool repairFlow(Layout layout, bool requested) noexcept
{
    return layout == Layout::Native && requested;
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
    std::array<std::string, 3> hellos() const
    {
        return {std::string(kWord) + " SP16 " + id_, std::string(kOlderWord) + " SP16 " + id_,
                std::string(kVbanWord) + " SP16 " + id_};
    }

    void expire(std::int64_t now)
    {
        if (now >= until_)
        {
            peer_.reset();
            live_ = false;
            buses_ = stereo_ = native_ = repair_ = false;
            key_.clear();
        }
    }
    std::string handle(Ipv4 from, std::string_view message, std::int64_t now)
    {
        expire(now);
        if (id_.empty())
            return {};
        std::string_view word;
        for (const auto w : {kWord, kOlderWord, kVbanWord})
            if (message.size() > w.size() && message.starts_with(w) && message[w.size()] == ' ')
            {
                word = w;
                message.remove_prefix(w.size() + 1);
                break;
            }
        if (word.empty())
            return {};
        const auto transport = word == kVbanWord ? Transport::Vban : Transport::DriftNet;
        if (message == "SELECT " + id_)
        {
            // Only a new lease can switch protocols, even from the same Mac.
            if (peer_ && (*peer_ != from || transport_ != transport))
                return std::string(word) + " BUSY " + id_;
            // A peer that holds the key does not ask again. This is a new
            // DriftNet on the same Mac, perhaps with other capabilities: the
            // old lease must not pass its own on. It repeats its request, so
            // a stray copy just behind a PLAY can be ignored.
            if (live_)
            {
                if (now < until_ - 3 * kSecond)
                    return {};
                expire(until_);
            }
            // Before PLAY too: a DriftNet that has already asked for something
            // and selects again is a new one. Its PLAY must not inherit those.
            else if (buses_ || stereo_ || native_ || repair_)
                expire(until_);
            if (! peer_)
            {
                key_ = cookie();
                if (key_.empty())
                    return {};
                peer_ = from;
                transport_ = transport;
                until_ = now + 2 * kSecond;
            }
            return std::string(word) + " OFFER " + id_ + " " + key_;
        }
        if (peer_ && *peer_ == from && transport_ == transport)
        {
            // Optional capabilities, sent before PLAY and on renewal. They
            // cannot start or renew a lease by themselves. Older peers ignore them.
            if (message == "BUSES " + key_)
                buses_ = true;
            else if (message == "STEREO " + key_)
                stereo_ = true;
            else if (message == "NATIVE " + key_)
                native_ = true;
            else if (message == "REPAIR " + key_)
                repair_ = true;
            else if (message == "PLAY " + key_)
            {
                live_ = true;
                until_ = now + 4 * kSecond;
            }
            else if (message == "STOP " + key_)
                expire(until_);
        }
        return {};
    }
    bool buses() const noexcept { return live_ && buses_; }
    bool stereo() const noexcept { return live_ && stereo_; }
    bool native() const noexcept { return live_ && native_; }
    bool repair() const noexcept { return live_ && repair_; }
    std::int64_t expiry() const noexcept { return until_; }
    std::optional<Ipv4> target() const { return live_ ? peer_ : std::nullopt; }
    Transport transport() const noexcept { return transport_; }

private:
    std::string id_, key_;
    Transport transport_ = Transport::DriftNet;
    std::optional<Ipv4> peer_;
    std::int64_t until_ = 0;
    bool live_ = false, buses_ = false, stereo_ = false, native_ = false, repair_ = false;
};
} // namespace app::driftnet
