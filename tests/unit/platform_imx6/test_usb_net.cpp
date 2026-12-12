// USB networking facts for Ableton Link (io/UsbNet): the drivers the kernel lists, the report line and which
// interfaces USB made, read from a fake /lib/modules, /sys/module and /sys/class/net.
#include "platform/imx6/io/UsbNet.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>

using namespace platform::imx6::io;
namespace fs = std::filesystem;

namespace
{
fs::path tempDir(const char* name)
{
    auto d = fs::path(APP_ARTIFACT_DIR) / "platform_imx6" / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}
} // namespace

TEST_CASE("imx6 usb net: drivers from modules.dep, modules.builtin and /sys/module", "[usbnet]")
{
    const auto root = tempDir("usbnet-drivers");
    const auto mods = root / "lib" / "3.0.35";
    const auto sys = root / "sys" / "module";
    fs::create_directories(mods);
    fs::create_directories(sys);

    // Nothing at all: the stock unit as far as anyone has seen.
    CHECK(usbNetDrivers(mods.string(), sys.string()).empty());
    CHECK(usbNetReport("3.0.35", {}) == "USB network drivers (3.0.35): host none; gadget none");
    CHECK(usbNetReport("", {}) == "USB network drivers (unknown kernel): host none; gadget none");

    std::ofstream(mods / "modules.dep") << "kernel/drivers/usb/gadget2/g_midi2.ko:\n"
                                           "kernel/drivers/net/usb/cdc-ether.ko: kernel/drivers/net/usb/usbnet.ko\n"
                                           "kernel/drivers/net/usb/usbnet.ko:\n"
                                           "kernel/drivers/net/usb/asix.ko.gz: kernel/drivers/net/usb/usbnet.ko\n"
                                           "kernel/drivers/usb/gadget2/g_ether2.ko:\n"
                                           "kernel/sound/usb/snd-usb-audio.ko:\n"
                                           "not a module line\n";
    std::ofstream(mods / "modules.builtin") << "kernel/drivers/net/usb/rndis_host.ko\n";
    fs::create_directories(sys / "usbnet"); // loaded: counts as present now

    const auto d = usbNetDrivers(mods.string(), sys.string());
    REQUIRE(d.size() == 5);
    CHECK((d[0].name == "asix" && ! d[0].gadget && ! d[0].builtIn));
    CHECK((d[1].name == "cdc_ether" && ! d[1].builtIn));
    CHECK((d[2].name == "g_ether2" && d[2].gadget && ! d[2].builtIn));
    CHECK((d[3].name == "rndis_host" && d[3].builtIn));
    CHECK((d[4].name == "usbnet" && d[4].builtIn));
    CHECK(usbNetReport("3.0.35", d) == "USB network drivers (3.0.35): host asix (loadable), cdc_ether (loadable), "
                                       "rndis_host, usbnet; gadget g_ether2 (loadable)");
}

TEST_CASE("imx6 usb net: interfaces under a USB bus or the gadget controller are USB", "[usbnet]")
{
    const auto root = tempDir("usbnet-class");
    const auto devices = root / "devices";
    const auto net = root / "class" / "net";
    fs::create_directories(net);
    const auto make = [&](const char* name, const fs::path& device)
    {
        fs::create_directories(devices / device);
        fs::create_directories(net / name);
        fs::create_symlink(devices / device, net / name / "device");
    };
    make("eth0", "platform/imx6q-fec.0");
    make("eth2", "platform/usbmisc-net"); // a name that only starts with "usb"
    make("eth1", "platform/fsl-ehci.1/usb2/2-1/2-1:1.0");
    make("usb0", "platform/s1r72v27_udc/gadget");
    fs::create_directories(net / "lo"); // no device link

    CHECK_FALSE(usbNetInterface("eth0", net.string()));
    CHECK_FALSE(usbNetInterface("eth2", net.string()));
    CHECK(usbNetInterface("eth1", net.string()));
    CHECK(usbNetInterface("usb0", net.string()));
    CHECK(usbNetInterface("usb0:link", net.string()));
    CHECK_FALSE(usbNetInterface("eth0:spante", net.string()));
    CHECK_FALSE(usbNetInterface("lo", net.string()));
    CHECK_FALSE(usbNetInterface("missing", net.string()));
    CHECK_FALSE(usbNetInterface("", net.string()));
    CHECK_FALSE(usbNetInterface("../net/eth1", net.string()));
}
