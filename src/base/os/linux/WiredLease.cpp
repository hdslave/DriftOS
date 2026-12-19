#include "base/os/WiredLease.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <net/if.h>
#include <spawn.h>
#include <csignal>
#include <cstdio>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace base::os
{
bool randomCookie(std::uint64_t& value) noexcept
{
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const auto n = ::read(fd, &value, sizeof(value));
    ::close(fd);
    return n == static_cast<ssize_t>(sizeof(value)) && value != 0;
}

namespace
{
constexpr char alias[] = "eth0:driftnet";

// The network clock and automatic audio discovery can borrow the same lease.
std::mutex leaseMutex;
int clients = 0, child = -1;
std::int64_t retry = 0;

struct Config
{
    int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    ~Config() { if (fd >= 0) ::close(fd); }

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
        ifreq req {};
        std::memcpy(req.ifr_name, alias, sizeof(alias));
        if (::ioctl(fd, op, &req) != 0)
            return false;
        sockaddr_in current {};
        std::memcpy(&current, &req.ifr_addr, sizeof(current));
        return current.sin_family == AF_INET && current.sin_addr.s_addr == addr.s_addr;
    }

    bool set(unsigned long op, in_addr addr) const
    {
        ifreq req {};
        std::memcpy(req.ifr_name, alias, sizeof(alias));
        sockaddr_in sin {};
        sin.sin_family = AF_INET;
        sin.sin_addr = addr;
        std::memcpy(&req.ifr_addr, &sin, sizeof(sin));
        return ::ioctl(fd, op, &req) == 0;
    }

    void clear() const
    {
        ifreq req {};
        std::memcpy(req.ifr_name, alias, sizeof(alias));
        if (::ioctl(fd, SIOCGIFADDR, &req) == 0)
            set(SIOCSIFADDR, in_addr {});
    }
};
} // namespace

bool isLeaseEvent(const char* path, const char* event) noexcept
{
    // A DHCP hook must never fall through to normal sampler startup.
    return path && event && std::strncmp(path, "/proc/", 6) == 0 && std::strstr(path, "/exe") != nullptr;
}

int leaseEvent(const char* event) noexcept
{
    const auto* nic = std::getenv("interface");
    if (! nic || std::strcmp(nic, "eth0") || ! event)
        return 1;
    Config cfg;
    if (! std::strcmp(event, "deconfig") || ! std::strcmp(event, "nak"))
    {
        cfg.clear();
        return 0;
    }
    if (std::strcmp(event, "bound") && std::strcmp(event, "renew"))
        return 0;
    const auto* ip = std::getenv("ip");
    const auto* subnet = std::getenv("subnet");
    in_addr addr {}, mask {};
    if (! ip || ! subnet || ::inet_pton(AF_INET, ip, &addr) != 1 || ::inet_pton(AF_INET, subnet, &mask) != 1)
        return 1;
    const auto value = ntohl(addr.s_addr);
    const auto host = ~ntohl(mask.s_addr);
    if ((value >> 24) == 0 || (value >> 24) == 127 || (value >> 24) >= 224 ||
        host < 3 || host > 0x00ffffffU || (host & (host + 1U)) || (value & host) == 0 || (value & host) == host)
        return 1;
    const in_addr broadcast {htonl(value | host)};
    // Renewing an unchanged lease must not reinstall the route mid-take.
    if (cfg.matches(SIOCGIFADDR, addr) && cfg.matches(SIOCGIFNETMASK, mask) && cfg.matches(SIOCGIFBRDADDR, broadcast))
        return 0;
    if (! cfg.set(SIOCSIFADDR, addr) || ! cfg.set(SIOCSIFNETMASK, mask) || ! cfg.set(SIOCSIFBRDADDR, broadcast))
    {
        cfg.clear();
        return 1;
    }
    return 0;
}

WiredLease::~WiredLease() { stop(); }

void WiredLease::stop()
{
    const std::lock_guard lock(leaseMutex);
    if (! requesting_)
        return;
    requesting_ = false;
    if (--clients != 0)
        return;
    if (child > 0)
    {
        ::kill(child, SIGKILL);
        while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR)
        {}
        child = -1;
        Config {}.clear();
    }
    retry = 0;
}

void WiredLease::poll(std::int64_t now, bool configured)
{
    if (configured)
    {
        stop();
        return;
    }
    const std::lock_guard lock(leaseMutex);
    if (! requesting_)
    {
        requesting_ = true;
        ++clients;
    }
    if (child > 0)
    {
        const auto result = ::waitpid(child, nullptr, WNOHANG);
        if (result == 0 || (result < 0 && errno != ECHILD))
            return;
        child = -1;
        Config {}.clear();
        retry = now + 15'000'000'000LL;
    }
    if (retry == 0)
        retry = now + 5'000'000'000LL; // give the system network service first chance
    if (now < retry || ! Config {}.up())
        return;
    retry = now + 15'000'000'000LL;
    const char* exe = ::access("/sbin/udhcpc", X_OK) == 0 ? "/sbin/udhcpc" : "/usr/sbin/udhcpc";
    if (::access(exe, X_OK) != 0)
        return;
    // Stay in the foreground and renew until the mode changes. The hook
    // ignores DNS and router options. It only configures our labelled IPv4.
    // Forking the sampler would write-protect its live audio pages. Use
    // the small spawn path even on the unit's older glibc.
    char hook[48];
    std::snprintf(hook, sizeof(hook), "/proc/%d/exe", static_cast<int>(::getpid()));
    char name[] = "udhcpc", foreground[] = "-f", interface[] = "-i", device[] = "eth0", script[] = "-s";
    char* args[] = {name, foreground, interface, device, script, hook, nullptr};
    char* env[] = {nullptr};
    posix_spawnattr_t attr;
    if (::posix_spawnattr_init(&attr) != 0)
        return;
    pid_t pid;
    if (::posix_spawnattr_setflags(&attr, POSIX_SPAWN_USEVFORK) == 0 &&
        ::posix_spawn(&pid, exe, nullptr, &attr, args, env) == 0)
        child = pid;
    ::posix_spawnattr_destroy(&attr);
}
} // namespace base::os
