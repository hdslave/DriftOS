// app/StickPlugins: the sticks' Plugins folders when DriftOS runs from the internal storage.
#include "app/StickPlugins.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <utility>
#include <vector>

namespace
{
class Drives final : public hal::Storage
{
public:
    std::vector<hal::Volume> mounted;
    std::string startedFrom;
    hal::StoragePaths paths() const override { return {}; }
    std::vector<hal::Volume> volumes() override { return mounted; }
    bool protectsVolume(const hal::Volume& v) const override { return v.mountPoint == startedFrom; }
};
using Folders = std::vector<std::string>;
} // namespace

TEST_CASE("the sticks' plug-ins are searched when DriftOS runs from the internal storage", "[app][plugin][storage]")
{
    Drives drives;
    drives.startedFrom = "/mnt/emmc";
    drives.mounted = {{"data", "DATA", "/root/data/driftos", "vfat", false, false},
                      {"internal", "INTERNAL", "/mnt/emmc", "vfat", false, false}};
    CHECK(app::stickPluginFolders(drives).empty()); // no stick

    drives.mounted.push_back({"media:/media/usb1/sda1", "sda1", "/media/usb1/sda1", "vfat", true, false});
    CHECK(app::stickPluginFolders(drives) == Folders {"/media/usb1/sda1/Plugins"});
    drives.mounted.push_back({"media:/media/usb2/sdb1", "sdb1", "/media/usb2/sdb1", "vfat", true, true});
    CHECK(app::stickPluginFolders(drives) == Folders {"/media/usb1/sda1/Plugins", "/media/usb2/sdb1/Plugins"});

    drives.startedFrom = "/media/usb2/sdb1"; // its Plugins is the shared folder: as before, no other stick's
    CHECK(app::stickPluginFolders(drives).empty());
    drives.startedFrom = "/media/usb1/sda1";
    CHECK(app::stickPluginFolders(drives).empty());
}
