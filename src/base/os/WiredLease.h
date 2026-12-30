// Transient DHCP fallback for the unit's wired interface. The sampler
// never replaces an existing interface address, default route or resolver.
#pragma once

#include <cstdint>

namespace base::os
{
// The labels of our own addresses on eth0. An interface label has at most 15 characters.
inline constexpr char kLeaseLabel[] = "eth0:driftnet", kLinkLocalLabel[] = "eth0:link";

bool randomCookie(std::uint64_t& value) noexcept;

class WiredLease
{
public:
    WiredLease() = default;
    WiredLease(const WiredLease&) = delete;
    WiredLease& operator= (const WiredLease&) = delete;
    ~WiredLease();
    void poll(std::int64_t now, bool configured);
    void stop();

private:
    bool requesting_ = false;
};

// udhcpc invokes the existing executable with its event and lease environment.
bool isLeaseEvent(const char* path, const char* event) noexcept;
int leaseEvent(const char* event) noexcept;
} // namespace base::os
