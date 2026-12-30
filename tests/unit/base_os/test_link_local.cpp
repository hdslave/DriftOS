// base/os/LinkLocal: the claim of a 169.254.0.0/16 address (RFC 3927), fed with frames instead of a wire.
#include "base/os/LinkLocal.h"

#include <catch_amalgamated.hpp>

#include <cstring>
#include <vector>

using base::os::Ipv4;
using base::os::LinkLocalClaim;

namespace
{
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr LinkLocalClaim::Mac kUnit {0xc8, 0x3d, 0xfc, 1, 2, 3}, kOther {0xc8, 0x3d, 0xfc, 9, 9, 9};

LinkLocalClaim::Arp arp(const LinkLocalClaim::Mac& mac, Ipv4 sender, Ipv4 target, unsigned operation = 1)
{
    LinkLocalClaim::Arp a {};
    const unsigned char start[] {0, 1, 8, 0, 6, 4, 0, static_cast<unsigned char>(operation)};
    std::memcpy(a.data(), start, sizeof start);
    std::memcpy(a.data() + 8, mac.data(), 6);
    std::memcpy(a.data() + 14, sender.octets.data(), 4);
    std::memcpy(a.data() + 24, target.octets.data(), 4);
    return a;
}

// Polls as the worker does until `until`; returns the frames sent.
std::vector<LinkLocalClaim::Arp> run(LinkLocalClaim& c, std::int64_t& now, std::int64_t until)
{
    std::vector<LinkLocalClaim::Arp> sent;
    for (; now < until; now += kSecond / 4)
        if (const auto frame = c.tick(now))
            sent.push_back(*frame);
    return sent;
}
} // namespace

TEST_CASE("A self-assigned address is asked for three times, then taken and announced")
{
    LinkLocalClaim c;
    std::int64_t now = 100 * kSecond;
    c.start(kUnit, now);
    const auto address = c.address();
    CHECK(base::os::isLinkLocal(address));
    CHECK(address.octets[2] >= 1);
    CHECK(address.octets[2] <= 254);
    std::vector<LinkLocalClaim::Arp> sent;
    std::vector<std::int64_t> at;
    for (; ! c.held() && now < 110 * kSecond; now += kSecond / 4)
        if (const auto frame = c.tick(now))
        {
            sent.push_back(*frame);
            at.push_back(now);
        }
    REQUIRE(c.held());
    REQUIRE(sent.size() == 4);
    CHECK(at[1] - at[0] >= kSecond);
    CHECK(at[2] - at[1] >= kSecond);
    CHECK(at[3] - at[2] >= 2 * kSecond); // time to answer the last question
    for (int i = 0; i < 3; ++i)
        CHECK(sent[static_cast<std::size_t>(i)] == arp(kUnit, Ipv4::any(), address));
    CHECK(sent[3] == arp(kUnit, address, address));
    CHECK(run(c, now, now + 60 * kSecond) == std::vector {arp(kUnit, address, address)});
    CHECK(c.address() == address);

    LinkLocalClaim again, other;
    again.start(kUnit, 0);
    other.start(kOther, 0);
    CHECK(again.address() == address); // the same unit asks for the same address
    CHECK_FALSE(other.address() == address);
}

TEST_CASE("A self-assigned address in use, or asked for by another device, is left alone")
{
    const int how = GENERATE(0, 1, 2);
    LinkLocalClaim c;
    std::int64_t now = 0;
    c.start(kUnit, now);
    const auto address = c.address();
    run(c, now, 2 * kSecond);
    REQUIRE_FALSE(c.held());
    c.receive(arp(kUnit, Ipv4::any(), address), now); // our own question
    c.receive(arp(kOther, {{169, 254, 7, 7}}, address), now); // somebody looking for its owner
    const auto cut = arp(kOther, address, address, 2);
    c.receive(std::span(cut).first(20), now);
    REQUIRE(c.address() == address);
    c.receive(how == 0   ? arp(kOther, address, Ipv4::any(), 2) // the answer
              : how == 1 ? arp(kOther, address, address)        // an announcement
                         : arp(kOther, Ipv4::any(), address),   // the same question
              now);
    CHECK_FALSE(c.address() == address);
    const auto moved = c.address();
    run(c, now, now + 10 * kSecond);
    CHECK(c.held());
    CHECK(c.address() == moved);
}

TEST_CASE("A self-assigned address is defended once and given up on the second conflict")
{
    LinkLocalClaim c;
    std::int64_t now = 0;
    c.start(kUnit, now);
    run(c, now, 20 * kSecond);
    REQUIRE(c.held());
    const auto address = c.address();
    c.receive(arp(kOther, Ipv4::any(), address), now); // a question: the system answers it
    CHECK(run(c, now, now + kSecond).empty());
    c.receive(arp(kOther, address, address), now);
    CHECK(c.held());
    CHECK(run(c, now, now + 11 * kSecond) == std::vector {arp(kUnit, address, address)});
    c.receive(arp(kOther, address, address), now); // long after the first
    CHECK(c.held());
    c.receive(arp(kOther, address, address), now + kSecond);
    CHECK_FALSE(c.held());
    CHECK_FALSE(c.address() == address);
}

TEST_CASE("A wire full of conflicts slows the search down")
{
    LinkLocalClaim c;
    std::int64_t now = 0;
    c.start(kUnit, now);
    for (int i = 0; i < 10; ++i)
        c.receive(arp(kOther, c.address(), c.address()), now);
    CHECK(run(c, now, 59 * kSecond).empty());
    run(c, now, 70 * kSecond);
    CHECK(c.held());
}
