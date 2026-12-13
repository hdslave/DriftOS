#include "app/LinkStatus.h"

#include <cstdint>
#include <cstdio>

namespace app
{
namespace
{
std::uint32_t value(base::os::Ipv4 ip)
{
    return (std::uint32_t{ip.octets[0]} << 24) | (std::uint32_t{ip.octets[1]} << 16) |
           (std::uint32_t{ip.octets[2]} << 8) | std::uint32_t{ip.octets[3]};
}

std::string device(const std::string& name)
{
    return name.substr(0, name.find(':'));
}
} // namespace

std::vector<LinkRoute> linkRoutes(const std::vector<base::os::NetInterface>& interfaces,
                                  const std::function<bool(const std::string&)>& usb)
{
    std::vector<LinkRoute> out;
    for (const auto& nic : interfaces)
        if (nic.up && nic.running && ! nic.loopback && nic.address != base::os::Ipv4::any())
            out.push_back({nic.name, nic.address, nic.netmask, usb && usb(nic.name)});
    return out;
}

std::string linkRouteWarning(const std::vector<LinkRoute>& routes)
{
    for (std::size_t i = 0; i < routes.size(); ++i)
        for (std::size_t j = i + 1; j < routes.size(); ++j)
        {
            const auto& a = routes[i];
            const auto& b = routes[j];
            if (device(a.name) == device(b.name))
                continue;
            // The wider of the two masks decides whether either subnet contains the other.
            const auto mask = value(a.netmask) & value(b.netmask);
            if (mask == 0 || (value(a.address) & mask) != (value(b.address) & mask))
                continue;
            return device(a.name) + " and " + device(b.name) +
                   " share a subnet: replies may use the wrong cable. Use one cable at a time, or give one "
                   "of them another subnet";
        }
    return {};
}

std::string describeLink(std::size_t peers, double bpm, const std::vector<LinkRoute>& routes)
{
    char head[96];
    std::snprintf(head, sizeof head, "ABLETON LINK: %zu %s, %.1f BPM", peers, peers == 1 ? "peer" : "peers", bpm);
    std::string out = head;
    if (routes.empty())
        out += "; no network interface";
    for (std::size_t i = 0; i < routes.size(); ++i)
    {
        out += i == 0 ? "; " : ", ";
        const auto& r = routes[i];
        out += r.name + " " + r.address.text() + (r.usb ? " (USB)" : r.name.rfind("eth", 0) == 0 ? " (Ethernet)" : "");
    }
    if (const auto warning = linkRouteWarning(routes); ! warning.empty())
        out += "; " + warning;
    return out;
}
} // namespace app
