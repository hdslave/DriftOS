// The unit's storage (see Imx6Storage.h).
#include "platform/imx6/system/Imx6Storage.h"

#include "base/Log.h"
#include "base/os/Process.h"
#include "platform/shared/Settings.h"
#include "platform/shared/system/OlderData.h"
#include "platform/shared/system/SharedFolder.h"

#include <sys/mount.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace platform::imx6
{
namespace sys = shared::linux_sys;

namespace
{
// The boot menu binds app storage over /root/data. An upgrade can keep the older folder and absolute project paths.
std::string storageId()
{
    const auto id = base::os::environment("BOOTMENU_APP_ID");
    if (! id || id->empty() || *id == "." || *id == ".." || id->find('/') != std::string::npos)
        return "driftos";
    if (*id == "driftos" && base::os::environment("BOOTMENU_STORAGE_ID") == "hdslaveos-sp16")
        return "hdslaveos-sp16";
    return *id;
}

std::string bootMountPoint()
{
    const auto stick = base::os::environment("BOOTMENU_STICK");
    if (! stick || stick->empty())
        return {};
    auto path = std::filesystem::path(*stick).lexically_normal();
    if (path.has_relative_path() && ! path.has_filename())
        path = path.parent_path();
    return path.string();
}

hal::StoragePaths unitPaths(const hal::PlatformSettings& settings)
{
    hal::StoragePaths p;
    p.data = shared::setting(settings, "data_dir", "/root/data/" + storageId());
    p.config = p.data + "/config";
    p.cache = p.data + "/cache";
    p.logs = p.data + "/logs";
    p.temp = "/tmp/driftos"; // tmpfs
    p.shared = shared::unitSharedFolder(base::os::environment("BOOTMENU_STICK"));
    if (settings.contains("data_dir"))
        return p;
    p.older = shared::olderDataFolders(bootMountPoint(), storageId(), p.data);
    if (const auto from = shared::takeOverData(p.data, p.older); ! from)
        APP_LOG_WARN("storage", "the settings of an earlier version stay behind: %s (%s)", from.error().message.c_str(),
                     from.error().detail.c_str());
    else if (! from.value().empty())
        APP_LOG_INFO("storage", "settings copied from %s", from.value().c_str());
    return p;
}

std::vector<sys::MountEntry> mounts()
{
    std::ifstream in("/proc/self/mountinfo");
    std::string text;
    if (! std::getline(in, text, '\0') || ! in.eof() || text.back() != '\n')
        return {};
    auto table = sys::parseMountInfo(text);
    if (table.size() != static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) ||
        std::none_of(table.begin(), table.end(), [](const auto& m) { return m.mountPoint == "/"; }))
        return {};
    return table;
}
} // namespace

std::vector<hal::Volume> unitVolumes(const std::vector<sys::MountEntry>& mounts, const std::string& internalDisk)
{
    std::vector<hal::Volume> out;
    const auto it = std::find_if(mounts.rbegin(), mounts.rend(),
                                 [&](const sys::MountEntry& m) { return m.mountPoint == internalDisk; });
    if (it != mounts.rend())
    {
        hal::Volume v;
        v.id = "internal";
        v.label = "INTERNAL";
        v.mountPoint = it->mountPoint;
        v.fileSystem = it->fileSystem;
        v.readOnly = it->readOnly;
        out.push_back(std::move(v));
    }
    for (auto& v : sys::removableVolumes(mounts, {"/media/"}))
        out.push_back(std::move(v));
    return out;
}

Imx6Storage::Imx6Storage(const hal::PlatformSettings& settings)
    : inner_(unitPaths(settings)), internal_(shared::setting(settings, "internal_disk", "/mnt/emmc")),
      boot_(bootMountPoint()), data_(std::filesystem::path(inner_.paths().data).lexically_normal().string())
{
}

std::vector<hal::Volume> Imx6Storage::volumes()
{
    std::vector<hal::Volume> out;
    out.push_back(inner_.dataVolume());
    auto current = mounts();
    verified_ = ! current.empty();
    if (verified_)
        observed_ = std::move(current);
    // Keep the last known state on a read error. Never turn a failed scan into a removal.
    for (auto& v : unitVolumes(observed_, internal_))
        out.push_back(std::move(v));
    if (verified_)
        usb_.refresh(observed_, out, boot_, data_);
    return out;
}

base::Result<void> Imx6Storage::eject(const std::string& volumeId)
{
    using R = base::Result<void>;
    if (! verified_)
        return R::failure("Cannot verify USB mounts");
    const auto vols = unitVolumes(observed_, internal_);
    const auto it = std::find_if(vols.begin(), vols.end(), [&](const hal::Volume& v) { return v.id == volumeId; });
    if (it == vols.end() || ! it->removable)
        return R::failure("Volume not found", volumeId);
    if (protectsVolume(*it))
        return R::failure("Boot stick in use. Keep it inserted", it->mountPoint);
    syncAll();
    const auto current = mounts();
    if (! sameEjectTarget(observed_, current, it->mountPoint) ||
        holdsAppStorage(current, it->mountPoint, boot_, data_))
        return R::failure("USB mount changed or in use. Keep it inserted", it->mountPoint);
    if (::umount2(it->mountPoint.c_str(), UMOUNT_NOFOLLOW) != 0)
    {
        const int e = errno;
        return R::failure(e == EBUSY ? "The volume is busy" : "The volume cannot be unmounted",
                          it->mountPoint + ": " + std::strerror(e));
    }
    APP_LOG_INFO("storage", "USB STOP: %s unmounted", it->mountPoint.c_str());
    return {};
}

bool Imx6Storage::protectsVolume(const hal::Volume& volume) const
{
    return holdsAppStorage(observed_, volume.mountPoint, boot_, data_);
}

base::Result<void> Imx6Storage::checkStandby()
{
    const auto mountPoint = bootMountPoint();
    if (mountPoint.empty())
        return {};
    const auto isBootMount = [mountPoint](const auto& m) { return m.mountPoint == mountPoint; };
    const auto current = mounts();
    const auto boot = std::find_if(current.begin(), current.end(), isBootMount);
    if (boot == current.end() || std::count_if(current.begin(), current.end(), isBootMount) != 1 || boot->major == 0)
        return base::Result<void>::failure("Could not verify the boot stick mount", mountPoint);
    for (const auto& m : current)
        if (m.major == boot->major && m.minor == boot->minor && m.mountPoint != mountPoint &&
            m.mountPoint != "/root/data" && m.mountPoint != "/root/gui") // the launcher owns these binds
            return base::Result<void>::failure("The boot stick is still mounted elsewhere", m.mountPoint);
    return {};
}
} // namespace platform::imx6
