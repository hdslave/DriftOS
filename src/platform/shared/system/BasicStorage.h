// Storage rooted in a few directories (desktop: XDG; headless: one temp tree). No removable volumes.
#pragma once

#include "hal/System.h"

namespace platform::shared
{
class BasicStorage final : public hal::Storage
{
public:
    explicit BasicStorage(hal::StoragePaths paths);
    hal::StoragePaths paths() const override { return paths_; }
    std::vector<hal::Volume> volumes() override;

private:
    hal::StoragePaths paths_;
};

// XDG directories with a "driftos" subdirectory. Data and config can still use an existing "hdslaveos-sp16"
// subdirectory when the new one does not exist; `dataOverride` replaces the data root when present.
hal::StoragePaths xdgPaths(const std::string& dataOverride = {});
// Everything under one root (headless): root/data, root/config, …
hal::StoragePaths rootedPaths(const std::string& root);
} // namespace platform::shared
