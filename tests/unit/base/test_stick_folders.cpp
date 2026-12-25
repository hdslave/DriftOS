// base::stick: a folder of the stick is known by the name the stick lists.
#include "base/StickFolders.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <string>

namespace fs = std::filesystem;
namespace stick = base::stick;

TEST_CASE("base.stick: the player's folders keep the names the stick has", "[base][stick]")
{
    const auto root = fs::temp_directory_path() / ("stick-folders-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    CHECK(stick::player(root, stick::kProjects) == root / "PIONEER DJ SAMPLER" / "Projects"); // no stick

    // Made on a computer. FAT and macOS open it by any case; its files are listed below this name.
    fs::create_directories(root / "Pioneer DJ Sampler" / "projects");
    CHECK(stick::player(root, stick::kProjects).string() == (root / "Pioneer DJ Sampler" / "projects").string());
    CHECK(stick::player(root, stick::kSamples).string() == (root / "Pioneer DJ Sampler" / "Samples").string());
    CHECK(stick::listed(root, "Projects").string() == (root / "Projects").string());
    CHECK_FALSE(fs::exists(root / "Pioneer DJ Sampler" / "Samples")); // looking makes nothing

    fs::create_directories(root / "TORAIZ");
    CHECK(stick::listed(root, stick::kPlayerOld).string() == (root / "TORAIZ").string());
    fs::remove_all(root);
}
