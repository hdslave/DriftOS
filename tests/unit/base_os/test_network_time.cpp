#include "base/os/NetworkTime.h"
#include "base/os/Poller.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <thread>

TEST_CASE("network time checks a UDP reply and resolves the 2036 era rollover", "[wall-clock]")
{
    using namespace base::os;
    constexpr std::int64_t kSecond = 1'000'000'000;
    constexpr std::int64_t kUnixSeconds = 2'130'105'600; // 2037-07-02
    auto server = UdpSocket::bind(Ipv4::loopback(), 0);
    REQUIRE(server);
    const auto port = server->localPort();
    REQUIRE(port != 0);
    std::jthread fake(
        [&]
        {
            Poller poll;
            if (! poll.add(server->nativeHandle(), kReadable, 1))
                return;
            std::array<PollReady, 1> events{};
            if (poll.wait(events, 2 * kSecond) <= 0)
                return;
            std::array<std::byte, 48> request{};
            Datagram client;
            if (! server->receive(request, client) || client.size != request.size() || request[0] != std::byte{0x23})
                return;

            std::array<std::byte, 48> reply{};
            reply[0] = std::byte{0x24};
            reply[1] = std::byte{1};
            const auto stamp = static_cast<std::uint32_t>(kUnixSeconds + 2'208'988'800);
            for (int i = 0; i < 4; ++i)
            {
                const auto byte = static_cast<std::byte>((stamp >> (24 - 8 * i)) & 0xffu);
                reply[static_cast<std::size_t>(32 + i)] = byte;
                reply[static_cast<std::size_t>(40 + i)] = byte;
            }
            server->sendTo(client.from, client.fromPort, reply); // unrelated response
            std::copy_n(request.begin() + 40, 8, reply.begin() + 24);
            server->sendTo(client.from, client.fromPort, std::span(reply).first(1));
            auto unspecified = reply;
            std::fill(unspecified.begin() + 32, unspecified.end(), std::byte{0});
            server->sendTo(client.from, client.fromPort, unspecified);
            server->sendTo(client.from, client.fromPort, reply);
        });
    const auto stamp = queryNetworkTime(Ipv4::loopback(), port);
    fake.join();
    REQUIRE(stamp);
    CHECK(stamp->server == Ipv4::loopback());
    CHECK(stamp->unixNs / kSecond == kUnixSeconds);
}
