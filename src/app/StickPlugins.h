// The Plugins folders of the USB sticks that are in, for a DriftOS that was not started from a stick. A start menu on
// the internal storage copies the programs there and leaves the plug-ins on the stick, so the shared folder has none.
// Started from a stick this is empty: that stick's Plugins is the shared folder already.
#pragma once

#include "hal/System.h"

#include <filesystem>
#include <string>
#include <vector>

namespace app
{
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
} // namespace app
