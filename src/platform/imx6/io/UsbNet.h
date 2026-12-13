// USB networking on the unit, for Ableton Link (app/LinkStatus). Ableton Link runs on every IPv4 interface the
// kernel offers, so a USB route needs a kernel network driver first:
//   USB-A (host)   a USB Ethernet adapter or a computer's gadget needs usbnet plus a class or chip driver
//                  (cdc_ether, rndis_host, asix, r8152 …).
//   USB-B (device) the port's controller (s1r72v27_udc) runs Pioneer's gadget2 tree; the firmware is known to ship
//                  its MIDI and mass storage gadgets (g_midi2, g_mass_storage2). A network gadget (g_ether2, g_cdc2,
//                  g_multi2 or a plain g_ether) has not been seen on a unit.
// Nothing here loads a module or changes an interface: these read known module names in indexes and sysfs. A missing
// entry does not rule out an unlisted or built-in driver.
#pragma once

#include <string>
#include <vector>

namespace platform::imx6::io
{
inline constexpr const char* kLibModules = "/lib/modules";
inline constexpr const char* kSysClassNet = "/sys/class/net";

struct UsbNetDriver
{
    std::string name;     // "cdc_ether" (dashes read as underscores)
    bool gadget = false;  // a USB-B (device side) network gadget, else a USB-A (host side) driver
    bool builtIn = false; // in modules.builtin or loaded (/sys/module) rather than only a loadable module
};

// The USB network drivers the running kernel offers: `moduleDir` = /lib/modules/<release> (its modules.dep and
// modules.builtin), `sysModule` = /sys/module (loaded and built-in modules with parameters). Sorted by name.
std::vector<UsbNetDriver> usbNetDrivers(const std::string& moduleDir, const std::string& sysModule = "/sys/module");

// One line for the log: "USB network drivers (3.0.35): host asix, cdc_ether (loadable), usbnet; gadget none".
std::string usbNetReport(const std::string& release, const std::vector<UsbNetDriver>& drivers);

// Whether network interface `name` belongs to a USB device or the USB-B gadget: its sysfs device lies under a USB
// bus or a gadget controller. Aliases ("usb0:1") read as their interface.
bool usbNetInterface(const std::string& name, const std::string& sysClassNet = kSysClassNet);

// The running kernel's release ("3.0.35-…"; "" = unknown).
std::string kernelRelease();
} // namespace platform::imx6::io
