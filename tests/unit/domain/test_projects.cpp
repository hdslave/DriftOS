// domain::projects: PRJ-004 names on UTF-8, the projects folder listing (newest first, scenes with content from the
// saved slots), rename / duplicate / delete into the trash, and the modification time texts.
#include "domain/Projects.h"

#include "model/Project.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

#include "base/Sha256.h"
#include "base/os/File.h"
#include "base/os/Process.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <thread>

namespace fs = std::filesystem;
using namespace domain::projects;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / ("projects-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("projects: names (PRJ-004)")
{
    CHECK_FALSE(validateName("Groove_Sketch_03"));
    CHECK_FALSE(validateName("Caf\xC3\xA9 Night"));
    CHECK(validateName(""));
    CHECK(validateName(".hidden"));
    CHECK(validateName("a/b"));
    CHECK(validateName("what?"));
    CHECK(validateName("trailing "));
    CHECK(validateName("trailing."));
    CHECK(validateName("tab\there"));
    CHECK(validateName("bad \xC3"));         // cut short
    CHECK(validateName("over \xC0\xAF"));    // an overlong '/'
    CHECK_FALSE(validateName(std::string(64, 'x')));
    CHECK(validateName(std::string(65, 'x')));
    std::string accents;
    for (int i = 0; i < 64; ++i)
        accents += "\xC3\xA9"; // 64 code points, 128 bytes
    CHECK_FALSE(validateName(accents));
}

TEST_CASE("projects: list, rename, duplicate, delete")
{
    const auto dir = scratch("folder");
    const auto projects = dir / "Projects";
    fs::create_directories(projects);
    auto empty = model::newProject();
    REQUIRE(services::store::saveBundle(*empty, bundleFor(projects, "Empty")));
    auto full = model::newProject();
    full->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    full->scenes[3].name = "B";
    REQUIRE(services::store::saveBundle(*full, bundleFor(projects, "Full")));
    fs::create_directories(projects / "not a bundle");

    auto all = list(projects);
    REQUIRE(all.size() == 2);
    const auto f = find(projects, "Full");
    REQUIRE(f);
    CHECK(f->scenesWithContent == 2);
    CHECK(find(projects, "Empty")->scenesWithContent == 0);

    CHECK_FALSE(domain::projects::rename(f->path, "Empty")); // exists
    CHECK_FALSE(domain::projects::rename(f->path, "bad/name"));
    const auto renamed = domain::projects::rename(f->path, "Song");
    REQUIRE(renamed);
    CHECK(fs::is_directory(renamed.value()));
    CHECK_FALSE(fs::exists(f->path));

    const auto copy = duplicate(renamed.value());
    REQUIRE(copy);
    CHECK(copy.value().filename() == "Song COPY.sixteen");
    const auto copy2 = duplicate(renamed.value());
    REQUIRE(copy2);
    CHECK(copy2.value().filename() == "Song COPY 2.sixteen");
    CHECK(find(projects, "Song COPY")->scenesWithContent == 2);
    CHECK(services::store::openBundle(copy.value()).ok());

    REQUIRE(domain::projects::remove(copy2.value(), dir / "trash"));
    CHECK_FALSE(fs::exists(copy2.value()));
    CHECK_FALSE(fs::is_empty(dir / "trash"));
    CHECK(list(projects).size() == 3);
}

TEST_CASE("projects: a project whose save was cut off is whole before it is renamed or deleted", "[file-workflows]")
{
    const auto dir = scratch("cut off");
    const auto song = bundleFor(dir, "Song");
    REQUIRE(services::store::saveBundle(*model::newProject(), song));
    // As a save on a stick leaves it: the new bundle is there, and its samples are still in the one it replaced.
    const auto rest = dir / "Song.sixteen.rest";
    fs::create_directories(rest / "samples");
    std::ofstream(rest / "samples" / "kick.wav") << "kick";
    std::ofstream(song / ".moving") << "samples\n";
    SECTION("renamed")
    {
        const auto renamed = domain::projects::rename(song, "Other");
        REQUIRE(renamed);
        CHECK(fs::file_size(renamed.value() / "samples" / "kick.wav") == 4);
        CHECK_FALSE(fs::exists(renamed.value() / ".moving"));
    }
    SECTION("deleted")
    {
        REQUIRE(domain::projects::remove(song, dir / "trash"));
        int samples = 0;
        for (const auto& e : fs::recursive_directory_iterator(dir / "trash"))
            samples += e.path().filename() == "kick.wav" ? 1 : 0;
        CHECK(samples == 1); // it comes back with it
    }
    SECTION("neither, if that does not work")
    {
        std::ofstream(song / "samples") << "no folder can be made here";
        std::ofstream(song / ".moving", std::ios::trunc) << "samples/kick.wav\n";
        CHECK_FALSE(domain::projects::rename(song, "Other"));
        CHECK_FALSE(domain::projects::remove(song, dir / "trash"));
        CHECK(fs::exists(song / ".moving"));
        CHECK(fs::exists(rest / "samples" / "kick.wav"));
        return;
    }
    CHECK_FALSE(fs::exists(song));
    CHECK_FALSE(fs::exists(rest));
}

TEST_CASE("projects: count the content of saved scenes independently of chunk size", "[file-workflows]")
{
    const auto dir = scratch("content");
    const auto bundle = bundleFor(dir, "Song");
    auto project = model::newProject();
    project->scenes[0].bpm = 128.0; // settings alone are not a populated slot
    project->scenes[1].tracks[7].name = "unused track";
    project->scenes[2].tracks[4].type = model::TrackType::Plugin;
    project->scenes[3].tracks[9].playback.sample = "kick";
    project->scenes[3].name = "one scene";
    project->scenes[4] = {};
    project->scenes[4].name = "A"; // shorter than a default chunk with palette colours
    project->scenes[15].patterns[15].cells[15].back().trig = model::Trig::Half;
    REQUIRE(services::store::saveBundle(*project, bundle));
    CHECK(scenesWithContent(bundle) == 4);
    project->scenes[2].tracks[4].type = model::TrackType::Sample;
    services::store::SaveOptions options;
    options.dirty = services::store::Dirty::none();
    options.dirty.scenes.set(2);
    REQUIRE(services::store::saveBundle(*project, bundle, options));
    CHECK(scenesWithContent(bundle) == 3);
    fs::remove(bundle / services::store::sceneChunkName(4));
    CHECK_FALSE(scenesWithContent(bundle).has_value());
}

TEST_CASE("projects: OPEN reads the manifest's save timestamp", "[wall-clock]")
{
    using namespace std::chrono;
    const auto dir = scratch("save-date");
    const auto bundle = bundleFor(dir, "Song");
    const auto before = floor<seconds>(system_clock::now()).time_since_epoch().count();
    REQUIRE(services::store::saveBundle(*model::newProject(), bundle));
    const auto saved = find(dir, "Song");
    REQUIRE(saved);
    CHECK(saved->modifiedSeconds >= before);
    CHECK(saved->modifiedSeconds <= floor<seconds>(system_clock::now()).time_since_epoch().count());
    REQUIRE(services::store::openBundle(bundle));
    REQUIRE(find(dir, "Song"));
    CHECK(find(dir, "Song")->modifiedSeconds == saved->modifiedSeconds);
}


TEST_CASE("projects: the stock files of a USB stick are its .prj and its .tpkg packages")
{
    const auto root = std::filesystem::temp_directory_path() / ("freesp16-stockfiles-" + std::to_string(base::os::processId()));
    std::filesystem::remove_all(root);
    const auto disk = root / "PIONEER DJ SAMPLER";
    std::filesystem::create_directories(disk / "Projects" / "Old");
    std::filesystem::create_directories(disk / "System");
    std::filesystem::create_directories(disk / "Samples");
    const std::vector<std::byte> none;
    for (const auto& p : {disk / "Projects" / "A.prj", disk / "Projects" / "Old" / "B.prj", disk / "Projects" / ".C.prj",
                          disk / "System" / "data.rsm", disk / "Projects" / "Set.tpkg", disk / "Projects" / "._Set.tpkg",
                          disk / "Projects" / "notes.txt", disk / "Samples" / "stray.prj"})
        REQUIRE(base::os::writeFileSynced(p.string(), none));
    const auto backup = root / "TORAIZ" / "Projects" / "Sets";
    std::filesystem::create_directories(backup);
    REQUIRE(base::os::writeFileSynced((backup / "Solo.TPKG").string(), none));
    const auto files = domain::projects::stockFiles(root);
    std::vector<std::string> names;
    for (const auto& f : files)
        names.push_back(f.name + (f.package ? " (package)" : ""));
    CHECK(names == std::vector<std::string> {"A", "B", "Set (package)", "Solo (package)"});
    std::filesystem::remove_all(root);
}

namespace
{
void writeText(const fs::path& p, std::string_view text)
{
    fs::create_directories(p.parent_path());
    REQUIRE(base::os::writeFileSynced(p.string(), std::as_bytes(std::span(text.data(), text.size()))));
}
} // namespace

TEST_CASE("projects: stock extensions match whatever their case (FAT sticks: BASIC.PRJ)")
{
    CHECK(extensionIs("BASIC.PRJ", ".prj"));
    CHECK(extensionIs("x/Live.TPKG", ".tpkg"));
    CHECK(extensionIs("a.prj", ".prj"));
    CHECK_FALSE(extensionIs("a.prj.bak", ".prj"));
    CHECK_FALSE(extensionIs("prj", ".prj"));
}

TEST_CASE("projects: a freesp16 v1 bundle is listed as v1, with its stock source from project.json's origin")
{
    const auto dir = scratch("v1");
    // v1's project.json (JUCE JSON): "origin" after the settings, a nested object before it, an escaped name.
    writeText(dir / "Basic.sixteen" / "meta.json", R"({ "format": { "name": "sixteen-project", "version": 5 } })");
    writeText(dir / "Basic.sixteen" / "project.json",
              R"({ "format": { "name": "sixteen-project", "version": 5 }, "settings": { "file": "not this" },)"
              "\n  \"origin\": { \"format\": \"sp16-prj\", \"file\": \"rnd \\\"6\\\" caf\\u00e9.PRJ\", "
              R"("contentId": "sha256:00ff", "importer": 2 }, "scenes": [] })");
    writeText(dir / "Made In V1.sixteen" / "project.json", R"({ "settings": {}, "scenes": [] })");
    REQUIRE(services::store::saveBundle(*model::newProject(), dir / "Native.sixteen"));

    const auto rows = list(dir);
    REQUIRE(rows.size() == 3);
    for (const auto& r : rows)
    {
        INFO(r.name);
        if (r.name == "Native")
            CHECK_FALSE(r.v1);
        else
            REQUIRE(r.v1);
    }
    const auto basic = v1Bundle(dir / "Basic.sixteen");
    REQUIRE(basic);
    CHECK(basic->file == "rnd \"6\" caf\xC3\xA9.PRJ");
    CHECK(basic->contentId == "sha256:00ff");
    const auto own = v1Bundle(dir / "Made In V1.sixteen");
    REQUIRE(own);
    CHECK(own->file.empty()); // not an import: nothing to import again
    CHECK_FALSE(v1Bundle(dir / "Native.sixteen"));
}

TEST_CASE("projects: a v1 bundle's stock source is found by name, the same content first")
{
    const auto dir = scratch("v1-source");
    writeText(dir / "a" / "BASIC.PRJ", "older");
    writeText(dir / "b" / "Basic.prj", "same");
    writeText(dir / "c" / "Other.prj", "same");
    const std::string same = "same";
    const auto id = base::Sha256::contentId(std::as_bytes(std::span(same.data(), same.size())));
    const std::vector<StockFile> files {{"BASIC", dir / "a" / "BASIC.PRJ", 0, false},
                                        {"Basic", dir / "b" / "Basic.prj", 0, false},
                                        {"Other", dir / "c" / "Other.prj", 0, false}};
    CHECK(stockSourceOf({"Basic.prj", id}, files) == dir / "b" / "Basic.prj");
    CHECK(stockSourceOf({"Basic.prj", "sha256:00"}, files) == dir / "a" / "BASIC.PRJ"); // re-saved since: by name
    CHECK(stockSourceOf({"Basic.prj", ""}, files) == dir / "a" / "BASIC.PRJ");
    CHECK_FALSE(stockSourceOf({"Missing.prj", id}, files));
    CHECK_FALSE(stockSourceOf({"", id}, files));
}
