// A new data folder on a stick that an earlier version was used with: which older folders are read, and what the first
// start copies out of them, also when the stick was pulled out in the middle of it.
#include "platform/shared/system/OlderData.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;
using platform::shared::olderDataFolders;
using platform::shared::takeOverData;

namespace
{
struct Stick
{
    fs::path root = fs::temp_directory_path() / ("driftos-older-data-" + std::to_string(::getpid()));
    Stick() { fs::remove_all(root), fs::create_directories(root); }
    ~Stick() { fs::remove_all(root); }

    void put(const fs::path& file, const std::string& text = "x") const
    {
        fs::create_directories((root / file).parent_path());
        std::ofstream(root / file, std::ios::binary) << text;
    }
    // The files in `folder` with their text.
    std::map<std::string, std::string> files(const fs::path& folder) const
    {
        std::map<std::string, std::string> out;
        if (fs::exists(root / folder))
            for (const auto& e : fs::recursive_directory_iterator(root / folder))
                if (e.is_regular_file())
                {
                    std::ifstream in(e.path(), std::ios::binary);
                    std::ostringstream text; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
                    text << in.rdbuf();
                    out[e.path().lexically_relative(root / folder).generic_string()] = text.str();
                }
        return out;
    }
    // What an earlier version leaves in its folder.
    void use(const fs::path& data) const
    {
        for (const char* file :
             {"System/settings.txt", "System/resume.cbor", "System/resume.sixteen/manifest.cbor",
              "System/autosave/Song.sixteen/scene-01.cbor", "System/plugin-session/ab/state.bin", "config/touch.txt",
              "Chords/User.tsv", "MIDI/presets.tsv", "System/plugin-scan.cache", "System/resumed", "System/._settings.txt",
              "System/trash/old.wav", "System/crashed/resume.cbor", "Projects/Song.sixteen/manifest.cbor",
              "Samples/kick.wav", "cache/peaks", "logs/driftos.log"})
            put(data / file, std::string("old ") + file);
    }
};

const std::vector<std::string> kTaken {"Chords/User.tsv", "MIDI/presets.tsv",
                                       "System/autosave/Song.sixteen/scene-01.cbor", "System/plugin-session/ab/state.bin",
                                       "System/resume.cbor", "System/resume.sixteen/manifest.cbor", "System/settings.txt",
                                       "config/touch.txt"};

std::vector<std::string> names(const std::map<std::string, std::string>& files)
{
    std::vector<std::string> out;
    for (const auto& [name, text] : files)
        out.push_back(name);
    return out;
}
} // namespace

TEST_CASE("older data: the folders of earlier versions, without the one in use", "[platform_shared][storage][older-data]")
{
    const Stick stick;
    const auto path = [&](const char* folder) { return (stick.root / folder).string(); };
    CHECK(olderDataFolders(stick.root.string(), "driftos", path("data/driftos")).empty());
    for (const char* folder : {"data/driftos", "driftos-data/driftos", "data/hdslaveos-sp16",
                               "hdslaveos-sp16-data/hdslaveos-sp16", "data/other", "other-data/other"})
        fs::create_directories(stick.root / folder);
    const std::vector<std::string> older {path("driftos-data/driftos"), path("data/hdslaveos-sp16"),
                                          path("hdslaveos-sp16-data/hdslaveos-sp16")};
    CHECK(olderDataFolders(stick.root.string(), "driftos", path("data/driftos")) == older);
    // On the SP-16 the folder in use has another path: data/ is bound over it.
    fs::create_directory_symlink(stick.root / "data", stick.root / "bound");
    CHECK(olderDataFolders(stick.root.string(), "driftos", path("bound/driftos")) == older);
    // An older start menu binds driftos-data: what a newer one saved is read as well.
    CHECK(olderDataFolders(stick.root.string(), "driftos", path("driftos-data/driftos")).front() == path("data/driftos"));
    CHECK(olderDataFolders(stick.root.string(), "hdslaveos-sp16", path("data/hdslaveos-sp16")).size() == 3);
    CHECK(olderDataFolders(stick.root.string(), "other", path("data/other")) ==
          std::vector<std::string> {path("other-data/other")}); // another program's data stays its own
    CHECK(olderDataFolders({}, "driftos", path("data/driftos")).empty());
}

TEST_CASE("older data: the first start in a new folder copies the settings, lists and recovery copies, once",
          "[platform_shared][storage][older-data]")
{
    const Stick stick;
    const fs::path before = "driftos-data/driftos", now = "data/driftos";
    const auto data = (stick.root / now).string();
    const std::vector<std::string> older {(stick.root / "hdslaveos-sp16-data/hdslaveos-sp16").string(),
                                          (stick.root / before).string()};
    fs::create_directories(stick.root / now / "System"); // as a launcher or a start that saved nothing leaves it
    CHECK(takeOverData(data, older).value().empty());
    stick.use(before);
    const auto old = stick.files(before);

    SECTION("a folder that is there or not")
    {
        if (GENERATE(false, true))
            fs::remove_all(stick.root / "data" / "driftos");
    }
    SECTION("the stick was pulled out while they were copied")
    {
        stick.put("data/.driftos.new/System/settings.txt", "ol");
        stick.put("data/.driftos.new/System/autosave/Other.sixteen/scene-01.cbor");
    }
    SECTION("the stick was pulled out before the last rename")
    {
        fs::remove_all(stick.root / now);
        stick.use("data/.driftos.new");
    }
    SECTION("DriftOS's own files, and tables that a ZIP brought, are no settings; they are kept beside it")
    {
        stick.put(now / "logs/driftos.log", "log");
        stick.put(now / "MIDI/presets.tsv", "table");
    }
    const auto own = stick.files(now);
    const auto taken = takeOverData(data, older);
    REQUIRE(taken);
    CHECK(taken.value() == older.back());
    const auto files = stick.files(now);
    CHECK(names(files) == kTaken);
    for (const auto& [name, text] : files)
        CHECK(text == "old " + name);
    CHECK(stick.files(before) == old); // only read
    CHECK_FALSE(fs::exists(stick.root / "data/.driftos.new"));
    CHECK(stick.files("data/driftos-before-1") == own);

    // Once: from then on the two are apart.
    stick.put(now / "System/settings.txt", "new");
    fs::remove(stick.root / now / "Chords/User.tsv");
    const auto kept = stick.files(now);
    CHECK(takeOverData(data, older).value().empty());
    CHECK(stick.files(now) == kept);
}

TEST_CASE("older data: a folder that something was saved in is never changed", "[platform_shared][storage][older-data]")
{
    const Stick stick;
    stick.use("driftos-data/driftos");
    const fs::path saved = GENERATE("System/settings.txt", "Projects/Song.sixteen/manifest.cbor", "Chords/User.tsv");
    stick.put(fs::path("data/driftos") / saved, "mine");
    stick.put("data/.driftos.new/System/settings.txt", "mine too"); // FAT32 can leave both names of a torn rename
    CHECK(takeOverData((stick.root / "data/driftos").string(), {(stick.root / "driftos-data/driftos").string()})
              .value().empty());
    CHECK(stick.files("data") == std::map<std::string, std::string> {{"driftos/" + saved.string(), "mine"},
                                                                     {".driftos.new/System/settings.txt", "mine too"}});
}

TEST_CASE("older data: recovery copies that cannot be read do not hold back the settings",
          "[platform_shared][storage][older-data]")
{
    const Stick stick;
    stick.use("driftos-data/driftos");
    fs::remove_all(stick.root / "driftos-data/driftos/System/autosave");
    stick.put("driftos-data/driftos/System/autosave"); // a damaged stick: a file where the folder was
    const auto older = (stick.root / "driftos-data/driftos").string();
    CHECK(takeOverData((stick.root / "data/driftos").string(), {older}).value() == older);
    CHECK(names(stick.files("data/driftos")) ==
          std::vector<std::string> {"Chords/User.tsv", "MIDI/presets.tsv", "System/autosave", "System/settings.txt",
                                    "config/touch.txt"});
}
