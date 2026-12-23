#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "platform/imx6/display/BacklightPath.h"

#include <catch_amalgamated.hpp>

namespace
{
namespace fs = std::filesystem;

struct TempDir
{
    fs::path path = fs::path(base::os::tempDirectory()) / ("backlight-path-" + std::to_string(base::os::processId()));

    TempDir() { fs::create_directory(path); }
    ~TempDir()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }
};
} // namespace

TEST_CASE("Backlight path rejects aliases of the unsafe sysfs device")
{
    const TempDir temp;
    const auto blocked = temp.path / "backlight";
    const auto unsafeDevice = temp.path / "panel.0";
    const auto safeDevice = temp.path / "pwm-backlight.1";
    const auto alias = temp.path / "alias";
    fs::create_directory(unsafeDevice);
    fs::create_directory(safeDevice);
    fs::create_directory_symlink(unsafeDevice, blocked);
    fs::create_directory_symlink(blocked, alias);

    std::error_code error;
    const auto resolve = [&](const fs::path& path)
    { return platform::imx6::resolveBacklightDir(path, blocked, error); };
    CHECK(resolve(blocked / "").empty());
    CHECK_FALSE(error);
    CHECK(resolve(blocked / ".").empty());
    CHECK_FALSE(error);
    CHECK(resolve(alias).empty());
    CHECK_FALSE(error);
    CHECK(resolve(unsafeDevice).empty());
    CHECK_FALSE(error);

    const auto safeAlias = temp.path / "pwm";
    fs::create_directory_symlink(safeDevice, safeAlias);
    CHECK(resolve(safeAlias) == fs::canonical(safeDevice));
    CHECK_FALSE(error);
    CHECK(resolve(safeDevice / ".." / safeAlias.filename()) == fs::canonical(safeDevice));
    CHECK_FALSE(error);
    CHECK(resolve(temp.path / "missing").empty());
    CHECK(error == std::errc::no_such_file_or_directory);
}

TEST_CASE("Backlight default finds the light on the stock kernel and on Linux 6.12")
{
    const TempDir temp;
    const auto stock = temp.path / "pwm-backlight.1";
    const auto newer = temp.path / "pwm-backlight";
    const auto unsafe = temp.path / "backlight";
    const auto found = [&]
    {
        std::error_code error;
        return platform::imx6::resolveBacklightDir(platform::imx6::defaultBacklightDir(temp.path), unsafe, error);
    };
    fs::create_directory(unsafe);
    CHECK(platform::imx6::defaultBacklightDir(temp.path) == stock); // neither: no light, and never the unsafe entry
    CHECK(found().empty());

    // As on 6.12: a link to a device folder below one that has the unsafe entry's name
    const auto device = temp.path / "devices" / "pwm-backlight" / "backlight" / "pwm-backlight";
    fs::create_directories(device);
    fs::create_directory_symlink(device, newer);
    CHECK(platform::imx6::defaultBacklightDir(temp.path) == newer);
    CHECK(found() == fs::canonical(device));

    fs::create_directory(stock);
    CHECK(platform::imx6::defaultBacklightDir(temp.path) == stock);
    CHECK(found() == fs::canonical(stock));
}
