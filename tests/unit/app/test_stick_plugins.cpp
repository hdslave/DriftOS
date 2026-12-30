// app/StickPlugins: the other storage's Plugins folders, for a DriftOS on the internal storage and for one on a stick.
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

TEST_CASE("plug-ins are installed on the stick that is in, when the scan looks there", "[app][plugin][storage]")
{
    Drives drives;
    drives.startedFrom = "/mnt/emmc";
    const std::string shared = "/mnt/emmc/sp16boot/Plugins", stick = "/media/usb1/sda1/Plugins";
    const hal::Volume usb {"media:/media/usb1/sda1", "sda1", "/media/usb1/sda1", "vfat", true, false};
    drives.mounted = {{"internal", "INTERNAL", "/mnt/emmc", "vfat", false, false}, usb};
    CHECK(app::pluginInstallFolder(drives, shared, {shared, stick}) == stick);
    drives.mounted.pop_back(); // it is out: its mount point is a folder in memory now
    CHECK(app::pluginInstallFolder(drives, shared, {shared, stick}) == shared);
    drives.mounted.push_back(usb);
    CHECK(app::pluginInstallFolder(drives, shared, {shared, stick}) == stick);
    CHECK(app::pluginInstallFolder(drives, shared, {shared}) == shared); // put in after the start: no scan looks there
    drives.startedFrom = "/media/usb1/sda1";
    CHECK(app::pluginInstallFolder(drives, stick, {stick, shared}) == stick);
}

TEST_CASE("plug-ins installed on the internal storage are searched when DriftOS runs from a stick", "[app][plugin][storage]")
{
    Drives drives;
    drives.startedFrom = "/media/usb1/sda1";
    drives.mounted = {{"data", "DATA", "/root/data/driftos", "vfat", false, false},
                      {"media:/media/usb1/sda1", "sda1", "/media/usb1/sda1", "vfat", true, false}};
    CHECK(app::internalPluginFolder(drives).empty()); // the internal storage is not mounted

    drives.mounted.push_back({"internal", "INTERNAL", "/mnt/emmc", "vfat", false, false});
    CHECK(app::internalPluginFolder(drives) == "/mnt/emmc/sp16boot/Plugins");
    CHECK(app::stickPluginFolders(drives).empty()); // the shared folder is this stick's

    drives.startedFrom = "/mnt/emmc"; // the shared folder is this one already
    CHECK(app::internalPluginFolder(drives).empty());
}
