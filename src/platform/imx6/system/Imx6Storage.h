// The unit's storage (plan §13.1): the data volume /root/data (our directory there), the internal disk /mnt/emmc
// ("INTERNAL", the stock application's library; not removable) and the USB sticks the system mounts under /media
// (/media/usb1 …). The mount table and its change handle are the shared LinuxStorage's; USB STOP is a sync and an
// unmount here (no udisks on the unit).
//
// Settings: data_dir=<dir> (default /root/data/<id>), internal_disk=<dir> (default /mnt/emmc). <id> is the boot menu's
// id for the program file (BOOTMENU_APP_ID, its name on the stick without .bin/.elf/.app/.enc), else driftos. The
// menu creates this folder in <stick>/data/ (an older menu: <stick>/<id>-data/), which it binds over /root/data. For
// a stick that has only hdslaveOS SP16's data the menu sets BOOTMENU_STORAGE_ID=hdslaveos-sp16, so the existing
// project paths stay valid.
#pragma once

#include "hal/Platform.h"
#include "platform/shared/linux/system/LinuxStorage.h"

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace platform::imx6
{
// Pure (tested): the volumes of the unit from its mount table.
std::vector<hal::Volume> unitVolumes(const std::vector<shared::linux_sys::MountEntry>& mounts,
                                     const std::string& internalDisk);

// The launcher may give us a directory on a stick. A similarly named partition is a different volume.
inline bool holdsBootStick(std::string_view mount, std::string_view boot) noexcept
{
    return ! mount.empty() && boot.starts_with(mount) && (boot.size() == mount.size() || boot[mount.size()] == '/');
}

using MountTable = std::span<const shared::linux_sys::MountEntry>;

// A bind mount can expose the boot filesystem under a different name, even without BOOTMENU_STICK.
inline bool holdsAppStorage(MountTable mounts, std::string_view path, std::string_view boot, std::string_view data)
{
    if (holdsBootStick(path, boot) || holdsBootStick(path, data))
        return true;
    for (const auto& m : mounts)
        if (m.mountPoint == path)
            for (const auto& other : mounts)
                if (m.major == other.major && m.minor == other.minor &&
                    (other.mountPoint == "/root/data" || other.mountPoint == "/root/gui" ||
                     holdsBootStick(other.mountPoint, boot) || holdsBootStick(other.mountPoint, data)))
                    return true;
    return false;
}

// Recheck after sync. Refuse a missing, replaced or stacked mount, or a filesystem still mounted elsewhere.
inline bool sameEjectTarget(MountTable before, MountTable after, std::string_view path)
{
    const auto atPath = [&](const auto& m) { return m.mountPoint == path; };
    const auto it = std::find_if(before.begin(), before.end(), atPath);
    if (it == before.end() || it->mountId <= 0 || std::count_if(before.begin(), before.end(), atPath) != 1)
        return false;
    const auto now = std::find_if(after.begin(), after.end(), atPath);
    if (now == after.end() || it->mountId != now->mountId || it->major != now->major ||
        it->minor != now->minor || it->source != now->source)
        return false;
    return std::count_if(after.begin(), after.end(), [&](const auto& m) {
        return atPath(m) || (m.major == now->major && m.minor == now->minor);
    }) == 1;
}

struct UsbMounts
{
    std::vector<std::string> roots;
    bool bootMounted = false;

    void refresh(MountTable mounts, std::span<const hal::Volume> volumes, const std::string& boot,
                 std::string_view data = {})
    {
        roots.clear();
        bootMounted = false;
        for (const auto& v : volumes)
            if (v.removable && ! v.mountPoint.empty())
            {
                roots.push_back(v.mountPoint);
                if (holdsAppStorage(mounts, v.mountPoint, boot, data))
                    bootMounted = true;
            }
        // A launcher mount outside /media is missing from BROWSE. Check that it is still mounted.
        if (! boot.empty())
            for (const auto& m : mounts)
                if (m.mountPoint == boot || (m.major != 0 && holdsBootStick(m.mountPoint, boot)))
                {
                    if (std::find(roots.begin(), roots.end(), m.mountPoint) == roots.end())
                        roots.push_back(m.mountPoint);
                    bootMounted = true;
                }
        if (bootMounted)
            roots.emplace_back("/root/data"); // the launcher's bind also serves project and sample loads
    }
};

class Imx6Storage final : public hal::Storage
{
public:
    explicit Imx6Storage(const hal::PlatformSettings& settings);
    hal::StoragePaths paths() const override { return inner_.paths(); }
    std::vector<hal::Volume> volumes() override;
    hal::UsbMedia usbMedia() const noexcept override { return {usb_.roots, usb_.bootMounted, verified_}; }
    bool protectsVolume(const hal::Volume& volume) const override;
    int changeHandle() const noexcept override { return inner_.changeHandle(); }
    base::Result<void> eject(const std::string& volumeId) override;
    void syncAll() noexcept override { inner_.syncAll(); }
    base::Result<void> checkStandby() override;

private:
    shared::linux_sys::LinuxStorage inner_;
    std::string internal_, boot_, data_;
    std::vector<shared::linux_sys::MountEntry> observed_;
    UsbMounts usb_;
    bool verified_ = false;
};
} // namespace platform::imx6
