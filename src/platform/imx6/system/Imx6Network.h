// The unit's network facts: the system's interfaces (hal::Network), which of them USB made, and the USB network
// drivers the running kernel offers (io/UsbNet.h), for Ableton Link's status.
#pragma once

#include "hal/System.h"
#include "platform/imx6/io/UsbNet.h"

#include <string>

namespace platform::imx6
{
class Imx6Network final : public hal::Network
{
public:
    bool usbInterface(const std::string& name) override { return io::usbNetInterface(name); }
    std::string usbNetworkReport() override
    {
        const auto release = io::kernelRelease();
        return io::usbNetReport(release, io::usbNetDrivers(std::string(io::kLibModules) + "/" + release));
    }
};
} // namespace platform::imx6
