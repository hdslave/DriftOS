// UDP networking for PRO DJ LINK, track output and network interface facts.
#pragma once

#include "base/Result.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace base::os
{
struct Ipv4
{
    std::array<std::uint8_t, 4> octets {};
    std::string text() const;
    static Ipv4 any() noexcept { return {}; }
    static Ipv4 loopback() noexcept { return {{127, 0, 0, 1}}; }
    static Ipv4 broadcast() noexcept { return {{255, 255, 255, 255}}; }
    bool operator== (const Ipv4&) const noexcept = default;
};

struct NetInterface
{
    std::string name;                     // "eth0"
    Ipv4 address;
    Ipv4 netmask;
    Ipv4 broadcastAddress;
    std::array<std::uint8_t, 6> mac {};
    bool up = false;
    bool loopback = false;
    bool running = false; // IFF_RUNNING can clear on carrier loss while IFF_UP and the address remain.
};

std::vector<NetInterface> networkInterfaces();
// The system reports a labelled address ("eth0:driftnet") without its port's hardware address. Copies it over.
void shareHardwareAddresses(std::vector<NetInterface>& interfaces);

// One datagram of a batch for a single destination address.
struct Outgoing
{
    std::uint16_t port = 0;
    std::span<const std::byte> payload;
};

struct Datagram
{
    Ipv4 from;
    std::uint16_t fromPort = 0;
    std::size_t size = 0;
};

class UdpSocket
{
public:
    UdpSocket() noexcept = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator= (const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& o) noexcept;
    UdpSocket& operator= (UdpSocket&& o) noexcept;

    // Binds to `port` on `address` (any = every interface), port 0 = any free port. Broadcast send/receive enabled.
    static Result<UdpSocket> bind(Ipv4 address, std::uint16_t port, bool reuse = true);

    bool valid() const noexcept { return handle_ >= 0; }
    std::uint16_t localPort() const noexcept;
    // Outgoing RTP. Disable broadcast, set expedited forwarding and limit multicast to one hop. Where the system has
    // them, also put the socket in the first queueing band and keep at least kAudioSendBuffer of send buffer.
    bool configureAudio(Ipv4 destination, Ipv4 interfaceAddress) noexcept;
    static constexpr int kAudioPriority = 6;            // the highest priority an unprivileged socket can set
    static constexpr int kAudioSendBuffer = 128 * 1024; // bytes the system reports; never lowered
    bool sendTo(Ipv4 to, std::uint16_t port, std::span<const std::byte> payload) noexcept;
    // Sends up to kMaxBatch datagrams to `to`, in order, and returns how many left. ok[i] says what sendTo would
    // have said for datagram i: a failed datagram does not stop the ones after it. Where the system can, the batch
    // takes one call (one more after each failure); otherwise, or with `oneByOne`, it is sent one datagram at a time.
    static constexpr std::size_t kMaxBatch = 8;
    std::size_t sendBatch(Ipv4 to, std::span<const Outgoing> batch, std::span<bool> ok, bool oneByOne = false) noexcept;
    // Non-blocking receive: false when nothing is waiting. Use a Poller to wait.
    bool receive(std::span<std::byte> buffer, Datagram& info) noexcept;
    int nativeHandle() const noexcept { return handle_; }

private:
    int handle_ = -1;
};
} // namespace base::os
