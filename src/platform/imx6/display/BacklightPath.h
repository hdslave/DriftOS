#pragma once

#include <filesystem>
#include <system_error>

namespace platform::imx6
{
// The panel's light has another name on each kernel: pwm-backlight.1 on the stock one, pwm-backlight on Linux 6.12.
// The stock name comes first, so nothing else is looked at there.
inline std::filesystem::path defaultBacklightDir(const std::filesystem::path& classDir)
{
    std::error_code error;
    const auto stock = classDir / "pwm-backlight.1", newer = classDir / "pwm-backlight";
    return ! std::filesystem::exists(stock, error) && std::filesystem::exists(newer, error) ? newer : stock;
}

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
