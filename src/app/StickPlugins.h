// The Plugins folders beside the shared one (the storage DriftOS was started from): plug-ins run from the stick, and a
// start menu can install them on the internal storage too.
#pragma once

#include "hal/System.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace app
{
// The USB sticks' that are in, for a DriftOS that was not started from a stick. Started from a stick this is empty:
// that stick's Plugins is the shared folder already.
inline std::vector<std::string> stickPluginFolders(hal::Storage& storage)
{
    std::vector<std::string> folders;
    for (const auto& v : storage.volumes())
    {
        if (! v.removable || v.mountPoint.empty())
            continue;
        if (storage.protectsVolume(v)) // DriftOS runs from this one
            return {};
        folders.push_back((std::filesystem::path(v.mountPoint) / "Plugins").string());
    }
    return folders;
}

// Where plug-ins are installed, and what the pickers name: a stick's folder, which a computer can fill too, when the scan
// looks there, else the shared one.
inline std::string pluginInstallFolder(hal::Storage& storage, const std::string& shared,
                                       const std::vector<std::string>& scanned)
{
    for (auto& folder : stickPluginFolders(storage))
        if (std::find(scanned.begin(), scanned.end(), folder) != scanned.end())
            return std::move(folder);
    return shared;
}

// The one in a start menu's folder on the internal storage, for a DriftOS that was started from a stick. Else empty.
inline std::string internalPluginFolder(hal::Storage& storage)
{
    for (const auto& v : storage.volumes())
        if (v.id == "internal" && ! v.mountPoint.empty() && ! storage.protectsVolume(v))
            return (std::filesystem::path(v.mountPoint) / "sp16boot" / "Plugins").string();
    return {};
}
} // namespace app
