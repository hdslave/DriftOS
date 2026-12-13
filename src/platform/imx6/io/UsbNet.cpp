// USB networking facts for Ableton Link (see UsbNet.h).
#include "platform/imx6/io/UsbNet.h"

#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <string_view>

namespace platform::imx6::io
{
namespace
{
struct Known
{
    std::string_view name;
    bool gadget;
};

// usbnet itself is listed so a kernel with only the core (and a driver missing from this table) still shows up.
constexpr std::array kKnown{
    Known{"asix", false},    Known{"ax88179_178a", false}, Known{"cdc_eem", false},  Known{"cdc_ether", false},
    Known{"cdc_ncm", false}, Known{"cdc_subset", false},   Known{"dm9601", false},   Known{"mcs7830", false},
    Known{"r8152", false},   Known{"rndis_host", false},   Known{"smsc75xx", false}, Known{"smsc95xx", false},
    Known{"usbnet", false},  Known{"g_cdc", true},         Known{"g_cdc2", true},    Known{"g_ether", true},
    Known{"g_ether2", true}, Known{"g_multi", true},       Known{"g_multi2", true},  Known{"g_ncm", true},
    Known{"g_ncm2", true},
};

// "kernel/drivers/net/usb/cdc-ether.ko: kernel/…" → "cdc_ether"; "" when the line names no module.
std::string moduleName(std::string_view line)
{
    line = line.substr(0, line.find(':'));
    const auto slash = line.rfind('/');
    if (slash != std::string_view::npos)
        line.remove_prefix(slash + 1);
    for (std::string_view ext : {".ko.gz", ".ko.xz", ".ko.zst", ".ko"})
        if (line.size() > ext.size() && line.substr(line.size() - ext.size()) == ext)
        {
            line.remove_suffix(ext.size());
            std::string name(line);
            std::replace(name.begin(), name.end(), '-', '_');
            return name;
        }
    return {};
}

const Known* known(std::string_view name)
{
    for (const auto& k : kKnown)
        if (k.name == name)
            return &k;
    return nullptr;
}

void add(std::vector<UsbNetDriver>& out, const std::string& name, bool builtIn)
{
    const auto* k = known(name);
    if (k == nullptr)
        return;
    for (auto& d : out)
        if (d.name == name)
        {
            d.builtIn = d.builtIn || builtIn;
            return;
        }
    out.push_back({name, k->gadget, builtIn});
}

void readList(std::vector<UsbNetDriver>& out, const std::string& path, bool builtIn)
{
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
        if (auto name = moduleName(line); ! name.empty())
            add(out, name, builtIn);
}
} // namespace

std::vector<UsbNetDriver> usbNetDrivers(const std::string& moduleDir, const std::string& sysModule)
{
    std::vector<UsbNetDriver> out;
    readList(out, moduleDir + "/modules.dep", false);
    readList(out, moduleDir + "/modules.builtin", true);
    for (const auto& k : kKnown)
        if (::access((sysModule + "/" + std::string(k.name)).c_str(), F_OK) == 0)
            add(out, std::string(k.name), true);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return out;
}

std::string usbNetReport(const std::string& release, const std::vector<UsbNetDriver>& drivers)
{
    std::string host, gadget;
    for (const auto& d : drivers)
    {
        auto& list = d.gadget ? gadget : host;
        if (! list.empty())
            list += ", ";
        list += d.name;
        if (! d.builtIn)
            list += " (loadable)";
    }
    return "USB network drivers (" + (release.empty() ? std::string("unknown kernel") : release) + "): host " +
           (host.empty() ? "none" : host) + "; gadget " + (gadget.empty() ? "none" : gadget);
}

bool usbNetInterface(const std::string& name, const std::string& sysClassNet)
{
    const auto base = name.substr(0, name.find(':'));
    if (base.empty() || base.find('/') != std::string::npos || base == "." || base == "..")
        return false;
    char resolved[PATH_MAX];
    if (::realpath((sysClassNet + "/" + base + "/device").c_str(), resolved) == nullptr)
        return false;
    // A USB device's interface sits under a bus root (…/usb1/1-1/1-1:1.0); the gadget's under its controller
    // (…/s1r72v27_udc/gadget). Match whole path components so a folder merely named "usb…" does not count.
    std::string_view path(resolved);
    while (! path.empty())
    {
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        const bool busRoot = part.size() > 3 && part.substr(0, 3) == "usb" &&
                             part.find_first_not_of("0123456789", 3) == std::string_view::npos;
        const bool controller = part.size() > 4 && part.substr(part.size() - 4) == "_udc";
        if (busRoot || controller || part == "gadget")
            return true;
    }
    return false;
}

std::string kernelRelease()
{
    utsname u{};
    return ::uname(&u) == 0 ? std::string(u.release) : std::string{};
}
} // namespace platform::imx6::io
