#include "platform/headless/HeadlessPlatform.h"

#include "base/os/Paths.h"
#include "platform/shared/Settings.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/system/VirtualClock.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

namespace platform::headless
{
namespace
{
constexpr hal::BoardProfile kBoard {
    "headless", "Headless",
    hal::bit(hal::OutputPort::Main) | hal::bit(hal::OutputPort::Out34) | hal::bit(hal::OutputPort::Out56) |
        hal::bit(hal::OutputPort::Out78) | hal::bit(hal::OutputPort::Phones),
    hal::bit(hal::InputPort::LineIn), false};
} // namespace

std::vector<hal::AudioDeviceInfo> HeadlessAudioSystem::list() { return shared::softwareDevices(); }

base::Result<std::unique_ptr<hal::AudioDevice>> HeadlessAudioSystem::open(const hal::AudioRequest& request)
{
    return shared::openSoftwareDevice(request, map_);
}

HeadlessPlatform::HeadlessPlatform(const hal::PlatformSettings& settings)
    : settings_(settings), map_(base::threads::desktopThreadMap()),
      clock_(shared::setting(settings, "clock") == "virtual"
                 ? std::unique_ptr<hal::Clock>(std::make_unique<shared::VirtualClock>())
                 : std::unique_ptr<hal::Clock>(std::make_unique<hal::SystemClock>())),
      audio_(map_),
      storage_(shared::rootedPaths(
          shared::setting(settings, "data_root", base::os::tempDirectory() + "/driftos-headless"))),
      tuning_(settings)
{
    if (shared::setting(settings, "display") == "offscreen")
        display_ = std::make_unique<shared::MemoryDisplay>();
    // "keys", for whole-program tests: controls (hal::nameOf) pressed and released before the first frame, in this order,
    // or turned by a number of steps ("sel:2").
    const std::string keys = shared::setting(settings, "keys");
    for (std::string_view rest = keys; ! rest.empty();)
    {
        const auto comma = std::min(rest.find(','), rest.size());
        const auto key = rest.substr(0, comma);
        const auto colon = std::min(key.find(':'), key.size());
        rest.remove_prefix(std::min(comma + 1, rest.size()));
        const auto control = hal::controlFromName(key.substr(0, colon));
        if (! control)
            continue;
        if (colon == key.size())
            panel_.tap(*control);
        else
            panel_.inject({hal::ControlEvent::Kind::Turn, *control,
                           static_cast<std::int16_t>(std::atoi(std::string(key.substr(colon + 1)).c_str())),
                           hal::kSourceScript, 0});
    }
}

std::string HeadlessPlatform::describe() const
{
    return std::string("headless (") + (display_ ? "offscreen display" : "no display") + ", data " +
           storage_.paths().data + ")";
}

hal::Capabilities HeadlessPlatform::caps() const noexcept
{
    hal::Capabilities c;
    c.multiDevice = true;
    c.standby = shared::setting(settings_, "standby") == "1"; // the POWER key asks for the standby, as on the unit
    return c;
}

const hal::BoardProfile& HeadlessPlatform::board() const noexcept { return kBoard; }
} // namespace platform::headless

namespace hal
{
base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings)
{
    return std::unique_ptr<Platform>(std::make_unique<platform::headless::HeadlessPlatform>(settings));
}
} // namespace hal
