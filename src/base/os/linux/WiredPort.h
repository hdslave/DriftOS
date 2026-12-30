// One labelled IPv4 address on the unit's wired port, beside whatever addresses the system gave it.
#pragma once

#include "base/os/WiredLease.h"

#include <cstring>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace base::os
{
struct WiredPort
{
    const char* label; // kLeaseLabel or kLinkLocalLabel
    int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

    explicit WiredPort(const char* name) : label(name) {}
    ~WiredPort() { if (fd >= 0) ::close(fd); }
    WiredPort(const WiredPort&) = delete;
    WiredPort& operator= (const WiredPort&) = delete;

    // Brings the port up; true while a cable is connected.
    bool up() const
    {
        ifreq req {};
        std::memcpy(req.ifr_name, "eth0", 5);
        if (::ioctl(fd, SIOCGIFFLAGS, &req) != 0)
            return false;
        if ((req.ifr_flags & IFF_UP) == 0)
        {
            req.ifr_flags = static_cast<short>(req.ifr_flags | IFF_UP);
            if (::ioctl(fd, SIOCSIFFLAGS, &req) != 0)
                return false;
        }
        return (req.ifr_flags & IFF_RUNNING) != 0;
    }

    bool matches(unsigned long op, in_addr addr) const
    {
        auto req = named();
        if (::ioctl(fd, op, &req) != 0)
            return false;
        sockaddr_in current {};
        std::memcpy(&current, &req.ifr_addr, sizeof(current));
        return current.sin_family == AF_INET && current.sin_addr.s_addr == addr.s_addr;
    }

    bool set(in_addr addr, in_addr mask, in_addr broadcast) const
    {
        if (put(SIOCSIFADDR, addr) && put(SIOCSIFNETMASK, mask) && put(SIOCSIFBRDADDR, broadcast))
            return true;
        clear();
        return false;
    }

    void clear() const
    {
        auto req = named();
        if (::ioctl(fd, SIOCGIFADDR, &req) == 0)
            put(SIOCSIFADDR, in_addr {});
    }

private:
    ifreq named() const
    {
        ifreq req {};
        std::memcpy(req.ifr_name, label, std::strlen(label) + 1);
        return req;
    }

    bool put(unsigned long op, in_addr addr) const
    {
        auto req = named();
        sockaddr_in sin {};
        sin.sin_family = AF_INET;
        sin.sin_addr = addr;
        std::memcpy(&req.ifr_addr, &sin, sizeof(sin));
        return ::ioctl(fd, op, &req) == 0;
    }
};
} // namespace base::os
