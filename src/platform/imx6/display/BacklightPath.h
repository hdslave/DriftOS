#pragma once

#include <filesystem>
#include <system_error>

namespace platform::imx6
{
// An empty result with no error means the candidate refers to the unsafe backlight entry.
inline std::filesystem::path resolveBacklightDir(const std::filesystem::path& configured,
                                                 const std::filesystem::path& blocked, std::error_code& error)
{
    namespace fs = std::filesystem;
    auto dir = fs::canonical(configured, error);
    if (error)
        return {};

    const auto normalized = configured.lexically_normal();
    const auto name = normalized.has_filename() ? normalized.filename() : normalized.parent_path().filename();
    if (name == blocked.filename() || dir.filename() == blocked.filename())
        return {};

    // A sysfs class entry can be a symlink to a device directory with a different basename.
    std::error_code blockedError;
    if (dir == fs::canonical(blocked, blockedError))
        return {};
    return dir;
}
} // namespace platform::imx6
