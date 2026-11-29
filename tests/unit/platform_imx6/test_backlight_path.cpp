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
