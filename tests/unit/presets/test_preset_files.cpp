// presets/PresetFiles: the generic user preset library (one folder per family, SPEC 8.3's file format with the family's
// id member): save, list A to Z with the case ignored, replace only when asked, read back, refuse another family's or
// a damaged file, delete, rename (also a change of case alone), and the plain folder of an effect family.
#include "presets/PresetFiles.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const char* name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "preset-files" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("preset files: save, list, read, replace, delete and rename in one family's folder", "[presets]")
{
    const auto root = scratch("library");
    const presets::PresetFiles lib(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    CHECK(lib.folderOf("delay") == (root / "delay").string());
    CHECK(lib.names("delay").empty());

    REQUIRE(lib.save("delay", "Zed", "fx-v1;effect=delay;time=375", false).value());
    REQUIRE(lib.save("delay", "alpha", "fx-v1;effect=delay;time=100", false).value());
    CHECK(lib.names("delay") == std::vector<std::string>{"alpha", "Zed"});
    CHECK(fs::is_regular_file(root / "delay" / "p-Zed.preset"));

    // The file: SPEC 8.3's layout with "effect" as the id member.
    std::ifstream in(root / "delay" / "p-Zed.preset", std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    CHECK(text.str() ==
          "{\r\n  \"version\": 1,\r\n  \"effect\": \"delay\",\r\n  \"state\": \"fx-v1;effect=delay;time=375\"\r\n}");

    CHECK_FALSE(lib.save("delay", "ZED", "x", false).value()); // the same name, case ignored: asks first
    REQUIRE(lib.save("delay", "ZED", "fx-v1;effect=delay;time=500", true).value());
    CHECK(lib.read("delay", "zed").value() == "fx-v1;effect=delay;time=500");
    CHECK(lib.names("delay") == std::vector<std::string>{"alpha", "Zed"}); // the file kept its name

    CHECK_FALSE(lib.rename("delay", "alpha", "zed").value()); // another preset has it
    REQUIRE(lib.rename("delay", "alpha", "Bravo").value());
    REQUIRE(lib.rename("delay", "Bravo", "BRAVO").value()); // a change of case alone
    CHECK(lib.names("delay") == std::vector<std::string>{"BRAVO", "Zed"});

    REQUIRE(lib.remove("delay", "bravo").ok());
    CHECK(lib.names("delay") == std::vector<std::string>{"Zed"});
    CHECK_FALSE(lib.remove("delay", "bravo").ok());

    CHECK_FALSE(lib.nameError("a/b").empty());
    CHECK_FALSE(lib.save("delay", "", "x", false).ok());
    CHECK_FALSE(lib.save("delay", "Empty", "", false).ok());
}

TEST_CASE("preset files: presets in an earlier version's folder are listed once and stay where they are", "[presets]")
{
    const auto dir = scratch("older");
    const auto path = dir / "new", older = dir / "old";
    const presets::PresetFiles before(older.string(), "effect", presets::PresetFiles::Folder::Plain);
    REQUIRE(before.save("delay", "Both", "old both", false).value());
    REQUIRE(before.save("delay", "Kept", "old kept", false).value());
    const presets::PresetFiles lib({path.string(), older.string()}, "effect", presets::PresetFiles::Folder::Plain);
    CHECK(lib.names("delay") == std::vector<std::string>{"Both", "Kept"});
    CHECK_FALSE(fs::exists(path)); // reading makes no folder
    CHECK(lib.read("delay", "Kept").value() == "old kept");

    // Replaced, renamed and deleted in place: no second file of the same name can come up later.
    CHECK_FALSE(lib.save("delay", "kept", "x", false).value());
    REQUIRE(lib.save("delay", "Kept", "changed", true).value());
    CHECK(before.read("delay", "Kept").value() == "changed");
    REQUIRE(lib.rename("delay", "Kept", "Renamed").value());
    CHECK(before.exists("delay", "Renamed"));
    REQUIRE(lib.remove("delay", "Renamed").ok());
    CHECK(before.names("delay") == std::vector<std::string>{"Both"});
    CHECK_FALSE(fs::exists(path));

    REQUIRE(lib.save("delay", "New", "new", false).value());
    CHECK(fs::is_regular_file(path / "delay" / "p-New.preset"));
    CHECK_FALSE(lib.rename("delay", "New", "both").value()); // an older one has it
    // The same name in both places: the new one counts, and it is listed once.
    const presets::PresetFiles only(path.string(), "effect", presets::PresetFiles::Folder::Plain);
    REQUIRE(only.save("delay", "BOTH", "new both", false).value());
    CHECK(lib.names("delay") == std::vector<std::string>{"BOTH", "New"});
    CHECK(lib.read("delay", "Both").value() == "new both");
}

TEST_CASE("preset files: another family's, damaged and unknown files are refused; hashed folders", "[presets]")
{
    const auto root = scratch("refuse");
    const presets::PresetFiles lib(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    CHECK(lib.decode(lib.encode("reverb", "x"), "delay").error().message == "The preset is for another effect");
    CHECK_FALSE(lib.decode("{\"version\": 2, \"effect\": \"delay\", \"state\": \"x\"}", "delay").ok());
    CHECK_FALSE(lib.decode("{\"version\": 1, \"effect\": \"delay\", \"state\": \"\"}", "delay").ok());
    CHECK_FALSE(lib.decode("not json", "delay").ok());
    CHECK(lib.decode(" {\"state\":\"s\",\"other\":[1,{}],\"effect\":\"delay\",\"version\":1} ", "delay").value() ==
          "s");
    // A plain family that could leave the root is kept in one folder of its own.
    CHECK(lib.folderOf("../x") == (root / "_").string());

    const presets::PresetFiles plugins(root.string(), "pluginId"); // SPEC 8.3: the SHA-256 of the id
    CHECK(plugins.folderOf("org.example").size() == root.string().size() + 1 + 64);
    CHECK(plugins.decode(plugins.encode("a", "x"), "b").error().message == "The preset is for another plug-in");
}

TEST_CASE("preset files: base64 round trip", "[presets]")
{
    const std::vector<std::byte> bytes{std::byte{0}, std::byte{1}, std::byte{0xfe}, std::byte{0x7f}};
    const auto text = presets::toBase64(bytes);
    CHECK(text == "AAH+fw==");
    CHECK(presets::fromBase64(text).value() == bytes);
    CHECK_FALSE(presets::fromBase64("AAH").has_value());
}
