// app/SampleVolumes: the platform's volumes as BROWSE's INTERNAL / USB sample locations (as the stock firmware).
#include "app/SampleVolumes.h"
#include "base/StickFolders.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    fs::path path;
    TempDir() : path(fs::temp_directory_path() / ("sp16-volumes-" + std::to_string(::getpid())))
    {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { fs::remove_all(path); }
};

hal::Volume volume(std::string id, std::string label, const fs::path& mount, bool removable)
{
    hal::Volume v;
    v.id = std::move(id);
    v.label = std::move(label);
    v.mountPoint = mount.string();
    v.removable = removable;
    return v;
}
} // namespace

TEST_CASE("sample volumes: the internal disk's and sticks' stock Samples folders", "[app][library]")
{
    TempDir t;
    const auto emmc = t.path / "emmc", stick = t.path / "sda1", old = t.path / "sdb1", bare = t.path / "sdc1";
    fs::create_directories(emmc / "PIONEER DJ SAMPLER" / "Samples");
    fs::create_directories(stick / "PIONEER DJ SAMPLER" / "Samples");
    fs::create_directories(old / "TORAIZ" / "Samples");
    fs::create_directories(bare / "loops");
    const auto data = t.path / "data";
    fs::create_directories(data);

    std::vector<hal::Volume> vols {volume("data", "DATA", data, false), volume("internal", "INTERNAL", emmc, false),
                                   volume("media:sda1", "sda1", stick, true)};
    auto l = app::sampleLocations(vols, data);
    REQUIRE(l.size() == 2); // the data volume is $Lib
    CHECK(l[0].alias == "$Ext:INTERNAL");
    CHECK(l[0].root == emmc / "PIONEER DJ SAMPLER" / "Samples");
    CHECK(l[0].name == "Samples");
    CHECK(l[0].readOnly);
    CHECK(l[1].alias == "$Ext:sda1");
    CHECK(l[1].root == stick / "PIONEER DJ SAMPLER" / "Samples");
    CHECK(l[1].name == "Samples");
    CHECK(l[1].readOnly);

    // Two sticks with sampler folders are told apart; one without is shown whole, by its label.
    vols.push_back(volume("media:sdb1", "sdb1", old, true));
    vols.push_back(volume("media:sdc1", "MYSTICK", bare, true));
    l = app::sampleLocations(vols, data);
    REQUIRE(l.size() == 4);
    CHECK(l[1].name == "Samples (USB)");
    CHECK(l[2].root == old / "TORAIZ" / "Samples");
    CHECK(l[2].name == "Samples (USB 2)");
    fs::create_directories(old / "PIONEER DJ SAMPLER" / "Projects"); // a package was saved to it: its samples stay found
    CHECK(app::sampleLocations(vols, data)[2].root == old / "TORAIZ" / "Samples");
    CHECK(l[3].alias == "$Ext:MYSTICK");
    CHECK(l[3].root == bare);
    CHECK(l[3].name == "MYSTICK");
    // SAVE AS PACKAGE makes this folder on such a stick. Its samples stay where projects look for them.
    fs::create_directories(old / "PIONEER DJ SAMPLER" / "Projects");
    CHECK(app::sampleLocations(vols, data).at(2).root == old / "TORAIZ" / "Samples");
    vols.back().label = "sda2";
    CHECK(app::volumeDisplayLabel(vols.back()) == "USB 1.2");
    vols.back().label = "sda1 music";
    CHECK(app::volumeDisplayLabel(vols.back()) == "sda1 music");
}

TEST_CASE("sample volumes: no stock folder, the data folder on a stick, one label twice", "[app][library]")
{
    TempDir t;
    const auto emmc = t.path / "emmc", a = t.path / "a", b = t.path / "b";
    fs::create_directories(emmc);
    fs::create_directories(a / "freesp16-data");
    fs::create_directories(b);
    std::vector<hal::Volume> vols {volume("internal", "INTERNAL", emmc, false), volume("media:a", "USB", a, true),
                                   volume("media:b", "USB", b, true), volume("other", "X", t.path, false)};
    // The internal disk without the stock folder: the disk itself. Stick a holds the data folder: it is $Lib.
    auto l = app::sampleLocations(vols, a / "freesp16-data");
    REQUIRE(l.size() == 2);
    CHECK(l[0].root == emmc);
    CHECK(l[1].alias == "$Ext:USB");
    CHECK(l[1].root == b);
    // Both sticks: the second "USB" gets an alias of its own.
    l = app::sampleLocations(vols, t.path / "elsewhere");
    REQUIRE(l.size() == 3);
    CHECK(l[1].alias == "$Ext:USB");
    CHECK(l[2].alias != "$Ext:USB");
    CHECK(l[2].alias.starts_with("$Ext:"));
}

TEST_CASE("sample volumes: the stick DriftOS runs from is shown whole; a volume's earlier roots stay known",
          "[app][library][usb-folders]")
{
    TempDir t;
    const auto boot = t.path / "sda1", other = t.path / "sdb1";
    for (const auto& stick : {boot, other})
        fs::create_directories(stick / "PIONEER DJ SAMPLER" / "Samples");
    const std::vector<hal::Volume> vols {volume("media:sda1", "sda1", boot, true),
                                         volume("media:sdb1", "sdb1", other, true)};
    // A stick without programs, in a DriftOS started from the internal storage: every folder is the user's.
    CHECK(app::sampleLocations(vols, "/root/data/driftos", boot)[0].notSearched.empty());
    fs::create_directories(boot / "apps");
    const auto l = app::sampleLocations(vols, "/root/data/driftos", boot);
    REQUIRE(l.size() == 2);
    CHECK(l[0].alias == "$Ext:sda1");
    CHECK(l[0].root == boot);
    CHECK(l[0].name == "USB");
    CHECK(l[0].olderRoots == std::vector<fs::path> {boot / "PIONEER DJ SAMPLER" / "Samples"});
    for (const auto* programs : {"apps", "data", "driftos-data"}) // a search of the stick leaves the programs out
        CHECK(std::ranges::count(l[0].notSearched, programs) == 1);
    CHECK(l[1].notSearched.empty());
    CHECK(l[1].root == other / "PIONEER DJ SAMPLER" / "Samples");
    CHECK(l[1].name == "Samples");
    CHECK(l[1].olderRoots == std::vector<fs::path> {other}); // before it had that folder
}

TEST_CASE("FILES keeps internal browsing inside the sampler folder and opens a whole USB stick", "[files-ui]")
{
    TempDir t;
    const auto mount = t.path / "internal";
    fs::create_directory(mount);
    const auto internal = volume("internal", "INTERNAL", mount, false);
    CHECK(app::filesDriveRoot(internal).empty());
    fs::create_directory(mount / base::stick::kPlayerOld);
    CHECK(app::filesDriveRoot(internal) == mount / base::stick::kPlayerOld);
    fs::create_directory(mount / base::stick::kPlayer);
    CHECK(app::filesDriveRoot(internal) == mount / base::stick::kPlayer);
    CHECK(app::filesDriveRoot(volume("usb", "USB", t.path, true)) == t.path);
    CHECK(app::filesDriveRoot(volume("usb", "USB", "/", true)).empty());
}
