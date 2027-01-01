// Stock packages (manual A p.74 SAVE AS PACKAGE; PROJECT › EXPORT SCENE / IMPORT SCENE): the zip container, the
// package layout (project tree stored first, uid.spid for a scene, samples deflate 1, sidecars deflate 5), the URL
// rewrite to the temporary area and back to Samples/[Imported]/<name>/, and the folder rule of a second import.
#include "InteropFixtures.h"

#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/StockZip.h"
#include "services/store/Cbor.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>

using namespace services::interop::sp16;
namespace fs = std::filesystem;

namespace
{
std::vector<std::byte> bytes(std::string_view s)
{
    const auto b = std::as_bytes(std::span(s.data(), s.size()));
    return {b.begin(), b.end()};
}

std::vector<std::byte> noise(std::size_t n, unsigned seed)
{
    std::vector<std::byte> out(n);
    for (auto& b : out)
    {
        seed = seed * 1103515245u + 12345u;
        b = static_cast<std::byte>(seed >> 24);
    }
    return out;
}

// A fresh stock tree (the exporter's 1.6x schema) whose scene `s`, track `t` plays `url`.
Node tree(const std::map<std::pair<int, int>, std::string>& urls)
{
    auto owned = std::make_unique<model::Project>(); // a Project is ~4 MB: keep it off the stack
    auto ex = exportTree(*owned, nullptr);
    REQUIRE(ex);
    Node root = std::move(ex.value().tree);
    for (const auto& [at, url] : urls)
    {
        int sPos = 0;
        for (auto& sc : root.children)
        {
            const auto [sb, ss] = splitSuffix(sc.type);
            if (sb != "SceneData")
                continue;
            if ((ss ? *ss : sPos++) != at.first)
                continue;
            int tPos = 0;
            for (auto& tr : sc.children)
            {
                const auto [tb, ts] = splitSuffix(tr.type);
                if (tb != "TrackData" || (ts ? *ts : tPos++) != at.second)
                    continue;
                for (auto& c : tr.children)
                    if (c.type == "PlaybackData")
                    {
                        bool set = false;
                        for (auto& [name, v] : c.props)
                            if (name == "audioSourceUrl")
                            {
                                v = Var::ofString(url);
                                set = true;
                            }
                        if (! set)
                            c.props.emplace_back("audioSourceUrl", Var::ofString(url));
                    }
            }
        }
    }
    return root;
}

std::vector<std::string> urlsIn(const Node& n)
{
    std::vector<std::string> out;
    if (const auto* v = n.prop("audioSourceUrl"); v != nullptr && ! v->s.empty())
        out.push_back(v->s);
    for (const auto& c : n.children)
        for (auto& u : urlsIn(c))
            out.push_back(std::move(u));
    return out;
}

} // namespace

TEST_CASE("A package can carry a headerless project and always exports a stock container")
{
    const auto tree = exportTree(*model::newProject(), nullptr);
    REQUIRE(tree);
    const std::vector<ZipEntry> entries {{"OLD.PRJ", encodeTree(tree->tree), 0}};
    const auto zip = writeZip(entries);
    REQUIRE(zip);
    const auto opened = readPackage(zip.value());
    REQUIRE(opened);
    CHECK(opened->project == tree->tree);
    const auto saved = writePackage(opened.value());
    REQUIRE(saved);
    const auto files = readZip(saved.value(), kMaxPackageBytes);
    REQUIRE(files);
    REQUIRE_FALSE(files->empty());
    CHECK(hasContainerMagic(files->front().data));
}

TEST_CASE("package zip: stored and deflated entries round trip, damage and unsafe names are refused")
{
    const std::vector<ZipEntry> in {{"a.prj", bytes("vltrgzip-ish"), 0},
                                    {"kick.wav", noise(70000, 1), 1},
                                    {"kick.wav.dat", bytes(std::string(300, 'x')), 5},
                                    {"empty.wav", {}, 1}};
    auto z = writeZip(in);
    REQUIRE(z);
    auto out = readZip(z.value(), 1 << 20);
    INFO((out.ok() ? std::string() : out.error().message + " / " + out.error().detail));
    REQUIRE(out);
    REQUIRE(out.value().size() == in.size());
    for (std::size_t k = 0; k < in.size(); ++k)
    {
        CHECK(out.value()[k].name == in[k].name);
        CHECK(out.value()[k].data == in[k].data);
        CHECK(out.value()[k].level == (in[k].level == 0 ? 0 : 8));
    }
    CHECK(z.value().size() < 70000 + 2000); // the noise does not compress; the 300 x's do

    auto damaged = z.value();
    damaged[200] ^= std::byte {0x55}; // inside kick.wav's deflate stream
    CHECK_FALSE(readZip(damaged, 1 << 20));
    CHECK_FALSE(readZip(std::span(z.value()).first(z.value().size() - 3), 1 << 20));
    CHECK_FALSE(readZip(z.value(), 1000)); // an entry above the limit

    for (const char* bad : {"../x.wav", "a/b.wav", "c:\\x", "..", ""})
    {
        CHECK_FALSE(isPlainEntryName(bad));
        CHECK_FALSE(writeZip(std::vector<ZipEntry> {{bad, {}, 0}}));
    }
    CHECK(crc32(bytes("123456789")) == 0xCBF43926u); // the CRC-32 check value
}

TEST_CASE("package: SAVE AS PACKAGE collects every sample once and points the tree at the temporary area")
{
    const Node project = tree({{{0, 0}, "$Int0/%Smp/Kicks/kick.wav"},
                               {{0, 1}, "$Int0/%Smp/Kicks/kick.wav"},  // the same sample again
                               {{1, 0}, "$Ext0/%Smp/Other/kick.wav"},  // another file with the same name
                               {{2, 3}, "$Int0/%Smp/gone.wav"}});       // missing
    std::map<std::string, PackSample> disk {
        {"$Int0/%Smp/Kicks/kick.wav", {noise(1000, 2), bytes("dat-1")}},
        {"$Ext0/%Smp/Other/kick.wav", {noise(1200, 3), std::nullopt}}};
    int located = 0;
    MigrationReport report;
    auto p = packTree(project, "My Song",
                      [&](const std::string& url) -> std::optional<PackSample> {
                          ++located;
                          auto it = disk.find(url);
                          return it == disk.end() ? std::nullopt : std::optional(it->second);
                      },
                      -1, &report);
    REQUIRE(p);
    CHECK(located == 3);
    CHECK(p.value().projectEntry == "My Song.prj");
    CHECK_FALSE(p.value().scenePack);
    REQUIRE(p.value().files.size() == 3);
    CHECK(p.value().files[0].name == "kick.wav");
    CHECK(p.value().files[0].level == kSampleLevel);
    CHECK(p.value().files[1].name == "kick.wav.dat");
    CHECK(p.value().files[1].level == kSidecarLevel);
    CHECK(p.value().files[2].name == "kick (1).wav");
    const auto urls = urlsIn(p.value().project);
    CHECK(urls == std::vector<std::string> {"$Int0/%Tmp/kick.wav", "$Int0/%Tmp/kick.wav", "$Int0/%Tmp/kick (1).wav"});
    REQUIRE(report.items().size() == 1);
    CHECK(report.items()[0].path == "Package › $Int0/%Smp/gone.wav");

    // The file: the tree first and stored, then the samples in order.
    auto file = writePackage(p.value());
    REQUIRE(file);
    auto zip = readZip(file.value(), 1 << 20);
    REQUIRE(zip);
    REQUIRE(zip.value().size() == 4);
    CHECK(zip.value()[0].name == "My Song.prj");
    CHECK(zip.value()[0].level == 0);
    CHECK(hasContainerMagic(zip.value()[0].data));
    CHECK(zip.value()[1].name == "kick.wav");
    CHECK(zip.value()[1].level == 8);
    auto back = readPackage(file.value());
    REQUIRE(back);
    CHECK(back.value().project == p.value().project);
    CHECK(back.value().files.size() == 3);
}

TEST_CASE("package: EXPORT SCENE keeps the scene alone and lists its tracks' sources in uid.spid")
{
    const Node project = tree({{{4, 2}, "$Int0/%Smp/snare.wav"}, {{0, 0}, "$Int0/%Smp/other.wav"}});
    auto p = packTree(project, "Scene 5",
                      [](const std::string& url) -> std::optional<PackSample> {
                          return PackSample {noise(url.size() * 10, 4), bytes("sidecar")};
                      },
                      4);
    REQUIRE(p);
    int scenes = 0;
    for (const auto& c : p.value().project.children)
        scenes += splitSuffix(c.type).first == "SceneData" ? 1 : 0;
    CHECK(scenes == 1);
    CHECK(urlsIn(p.value().project) == std::vector<std::string> {"$Int0/%Tmp/snare.wav"});
    REQUIRE(p.value().scenePack);
    const auto& id = *p.value().scenePack;
    CHECK(id.type == "ScenePackId");
    REQUIRE(id.children.size() == 16);
    CHECK(id.children[2].type == "SourceId2");
    CHECK(id.children[2].prop("url")->s == "$Int0/%Smp/snare.wav");
    CHECK(id.children[2].prop("size")->i == 200);
    CHECK(id.children[2].prop("adjunctSize")->i == 7);
    CHECK(id.children[0].prop("url")->s.empty());
    CHECK(id.children[0].prop("size")->i == 0);

    auto file = writePackage(p.value());
    REQUIRE(file);
    auto zip = readZip(file.value(), 1 << 20);
    REQUIRE(zip);
    CHECK(zip.value()[1].name == "uid.spid");
    CHECK(zip.value()[1].level == 0);
    CHECK_FALSE(packTree(project, "x", {}, 40)); // no such scene
}

TEST_CASE("package: opening a .tpkg puts its samples in Samples/[Imported]/<name>/ and imports the project")
{
    const fs::path disk = interop_test::runDir() / "pkg-open";
    fs::create_directories(disk / "Projects");
    const Node project = tree({{{0, 0}, "$Int0/%Smp/kick.wav"}, {{0, 1}, "$Int0/%Smp/hat.wav"}});
    auto p = packTree(project, "Song", [](const std::string& url) -> std::optional<PackSample> {
        return PackSample {noise(4000, static_cast<unsigned>(url.size())), std::nullopt};
    });
    REQUIRE(p);
    auto file = writePackage(p.value());
    REQUIRE(file);
    const auto tpkg = disk / "Projects" / "Song.tpkg";
    REQUIRE(base::os::writeFileSynced(tpkg.string(), file.value()));

    auto opened = openPackageFile(tpkg, disk, disk / "bundle");
    REQUIRE(opened);
    const auto folder = disk / "Samples" / "[Imported]" / "Song";
    CHECK(fs::is_regular_file(folder / "kick.wav"));
    CHECK(fs::is_regular_file(folder / "hat.wav"));
    const auto& prj = *opened.value().project;
    const auto* kick = prj.sample(prj.scenes[0].tracks[0].playback.sample);
    REQUIRE(kick != nullptr);
    CHECK(fs::equivalent(fs::path(kick->path), folder / "kick.wav"));
    CHECK(kick->id == "sp16:$Int0/%Smp/[Imported]/Song/kick.wav");
    CHECK(prj.origin.file == "Song.tpkg");

    // The same package again: the folder holds the same files, so it is reused.
    REQUIRE(openPackageFile(tpkg, disk, disk / "bundle2"));
    CHECK_FALSE(fs::exists(disk / "Samples" / "[Imported]" / "Song (1)"));
    // Another package of that name: a new folder.
    auto other = packTree(project, "Song", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(10, 9), std::nullopt};
    });
    REQUIRE(other);
    REQUIRE(base::os::writeFileSynced(tpkg.string(), writePackage(other.value()).value()));
    REQUIRE(openPackageFile(tpkg, disk, disk / "bundle3"));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Song (1)" / "kick.wav"));
}

TEST_CASE("package: a damaged .tpkg leaves no folder that takes the place of the whole one's", "[services][interop]")
{
    const fs::path disk = interop_test::runDir() / "pkg-damaged", imported = disk / "Samples" / "[Imported]";
    fs::create_directories(disk);
    const Node project = tree({{{0, 0}, "$Int0/%Smp/hat.wav"}, {{0, 1}, "$Int0/%Smp/kick.wav"}, {{0, 2}, "$Int0/%Smp/tom.wav"}});
    const auto sound = [](std::string_view url) { return noise(url.ends_with("tom.wav") ? 3'000'000 : 9000, url.ends_with("hat.wav") ? 1 : 2); };
    auto packed = packTree(project, "Song", [&](const std::string& url) -> std::optional<PackSample> {
        return PackSample {sound(url), bytes("its settings")};
    });
    REQUIRE(packed);
    const auto whole = writePackage(packed.value());
    REQUIRE(whole);
    const auto entry = packed->files[2].name;
    REQUIRE(entry == "kick.wav"); // the samples before it are unpacked when it turns out to be damaged
    auto damaged = whole.value();
    const auto name = std::ranges::search(damaged, std::as_bytes(std::span(entry)));
    REQUIRE(! name.empty());
    *(name.end() + 100) ^= std::byte {0x10};
    const auto file = disk / "Song.tpkg";
    REQUIRE(base::os::writeFileSynced(file.string(), damaged));
    fs::create_directories(imported / "Song"); // an empty one is no other package's
    REQUIRE_FALSE(openPackageFile(file, disk, disk / "first"));
    CHECK((! fs::exists(imported / "Song") || fs::is_empty(imported / "Song")));
    CHECK(std::distance(fs::directory_iterator(imported), fs::directory_iterator()) <= 1);

    REQUIRE(base::os::writeFileSynced(file.string(), whole.value()));
    const auto opened = openPackageFile(file, disk, disk / "second");
    REQUIRE(opened);
    CHECK(std::distance(fs::directory_iterator(imported), fs::directory_iterator()) == 1);
    CHECK(std::distance(fs::directory_iterator(imported / "Song"), fs::directory_iterator()) == 6);
    for (const auto& f : packed->files)
        CHECK(base::os::readFile((imported / "Song" / f.name).string(), 1 << 24).value() == f.data);
}

TEST_CASE("package: a folder for the longest of names leaves room for what its writer adds", "[services][interop]")
{
    const fs::path disk = interop_test::runDir() / "pkg-long", imported = disk / "Samples" / "[Imported]";
    fs::create_directories(disk);
    auto packed = packTree(tree({{{0, 0}, "$Int0/%Smp/kick.wav"}}), "Song", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(4000, 1), std::nullopt};
    });
    REQUIRE(packed);
    std::string name = "a";
    while (name.size() < 249)
        name += "\xc3\xa4";
    const auto file = disk / (name + ".tpkg");
    REQUIRE(base::os::writeFileSynced(file.string(), writePackage(packed.value()).value()));
    REQUIRE(openPackageFile(file, disk, disk / "bundle"));
    CHECK(fs::is_regular_file(imported / name.substr(0, 199) / "kick.wav")); // whole letters
    REQUIRE(openPackageFile(file, disk, disk / "bundle2"));
    CHECK(std::distance(fs::directory_iterator(imported), fs::directory_iterator()) == 1);
}

TEST_CASE("package: what a power cut left of an opening is cleared, and the user's files beside it are not",
          "[services][interop]")
{
    const fs::path disk = interop_test::runDir() / "pkg-cut", imported = disk / "Samples" / "[Imported]";
    fs::create_directories(imported);
    CHECK_FALSE(tidyImported(disk));
    CHECK_FALSE(tidyImported(disk / "none"));
    auto packed = packTree(tree({{{0, 0}, "$Int0/%Smp/kick.wav"}}), "Song", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(4000, 1), std::nullopt};
    });
    REQUIRE(packed);
    const auto file = disk / "Song.tpkg";
    REQUIRE(base::os::writeFileSynced(file.string(), writePackage(packed.value()).value()));

    const auto part = imported / "Song.tmp-12-0123abcd";
    fs::create_directories(part);
    REQUIRE(base::os::writeFileSynced((part / "kick.wav").string(), bytes("RI")));
    REQUIRE(base::os::writeFileSynced((imported / "Song.commit").string(), bytes("stage Song.tmp-12-0123abcd\n")));
    CHECK_FALSE(tidyImported(disk));
    CHECK(fs::is_empty(imported));

    const auto text = bytes("the user's");
    REQUIRE(base::os::writeFileSynced((imported / "Song.commit").string(), text));
    CHECK_FALSE(tidyImported(disk));
    REQUIRE(openPackageFile(file, disk, disk / "bundle"));
    CHECK(base::os::readFile((imported / "Song.commit").string(), 100).value() == text);
    CHECK(fs::is_regular_file(imported / "Song (1)" / "kick.wav"));
    CHECK(std::distance(fs::directory_iterator(imported), fs::directory_iterator()) == 2);
}

TEST_CASE("package: a project stock firmware saved from it finds the settings in the package",
          "[services][interop][project-io][stock-save]")
{
    const fs::path disk = interop_test::runDir() / "pkg-stock-save", projects = disk / "Projects";
    fs::create_directories(projects);
    auto project = std::make_unique<model::Project>();
    project->scenes[0].tracks[0].name = "KICK LAYER";
    auto exported = exportTree(*project, nullptr);
    REQUIRE(exported);
    auto package = packTree(exported->tree, "Song", {});
    REQUIRE(package);
    auto settings = makeProjectSidecar(*project, package->project);
    REQUIRE(settings);
    const auto write = [&](const char* name, bool foreign) {
        auto p = package.value();
        p.projectSidecar = foreign ? bytes("another app's settings") : settings.value();
        p.project.props.emplace_back(kInlineExtras, Var::ofBinary(settings.value()));
        auto file = writePackage(p);
        REQUIRE(file);
        REQUIRE(base::os::writeFileSynced((projects / name).string(), file.value()));
    };
    // Stock saves "<name>.prj" next to the package, without the settings.
    REQUIRE(base::os::writeFileSynced((projects / "Song.prj").string(), writeContainer(package->project)));
    const auto nameOf = [&](const char* bundle) {
        auto opened = importPrjFile(projects / "Song.prj", disk / bundle);
        REQUIRE(opened);
        return opened->project->scenes[0].tracks[0].name;
    };
    CHECK(nameOf("none").empty());
    write("Other.tpkg", false);
    CHECK(nameOf("other").empty());
    // Sticks ignore case. In a folder of its own: a shared folder that does too may still know the name after its removal.
    const fs::path upper = disk / "upper" / "Projects";
    fs::create_directories(upper);
    REQUIRE(base::os::writeFileSynced((upper / "Song.prj").string(), writeContainer(package->project)));
    write((upper / "SONG.TPKG").c_str(), false);
    const auto found = importPrjFile(upper / "Song.prj", disk / "found");
    REQUIRE(found);
    CHECK(found->project->scenes[0].tracks[0].name == "KICK LAYER");
    write("Song.tpkg", true);
    CHECK(nameOf("foreign") == "KICK LAYER");

    // Stock's SAVE puts the project on the unit's own disk, away from the stick with the package.
    const fs::path stick = disk / "stick" / "PIONEER DJ SAMPLER";
    fs::create_directories(stick / "Projects");
    fs::rename(projects / "Song.tpkg", stick / "Projects" / "Song.tpkg");
    CHECK(nameOf("apart").empty());
    PrjBundleOptions options;
    options.disk.volumes = {{"$Int0", disk}, {"$Ext0", stick}};
    auto opened = importPrjFile(projects / "Song.prj", disk / "both", options);
    REQUIRE(opened);
    CHECK(opened->project->scenes[0].tracks[0].name == "KICK LAYER");

    // An older package or sidecar with the same name does not hide the one that matches.
    auto older = std::make_unique<model::Project>();
    older->scenes[0].tracks[0].name = "OLD";
    older->scenes[0].tracks[0].volume = 3;
    auto olderTree = exportTree(*older, nullptr);
    REQUIRE(olderTree);
    auto olderPackage = packTree(olderTree->tree, "Song", {});
    REQUIRE(olderPackage);
    auto olderSettings = makeProjectSidecar(*older, olderPackage->project);
    REQUIRE(olderSettings);
    olderPackage->project.props.emplace_back(kInlineExtras, Var::ofBinary(olderSettings.value()));
    auto olderFile = writePackage(olderPackage.value());
    REQUIRE(olderFile);
    REQUIRE(base::os::writeFileSynced((projects / "Song.tpkg").string(), olderFile.value()));
    opened = importPrjFile(projects / "Song.prj", disk / "two", options);
    REQUIRE(opened);
    CHECK(opened->project->scenes[0].tracks[0].name == "KICK LAYER");
    fs::remove(projects / "Song.tpkg");
    const auto beside = projects / "Song.prj.sp16x";
    REQUIRE(base::os::writeFileSynced(beside.string(), olderSettings.value()));
    opened = importPrjFile(projects / "Song.prj", disk / "stale", options);
    REQUIRE(opened);
    CHECK(opened->project->scenes[0].tracks[0].name == "KICK LAYER");
    CHECK(nameOf("stale alone").empty());
    fs::remove(beside);

    // Damaged packages and packages of another project change nothing.
    REQUIRE(base::os::writeFileSynced((projects / "Song.tpkg").string(), noise(500, 3)));
    CHECK(nameOf("damaged").empty());
    write("Song.tpkg", false);
    auto edited = importTree(package->project);
    REQUIRE(edited);
    edited->project->scenes[0].tracks[0].volume = 3;
    auto changed = exportTree(*edited->project, nullptr);
    REQUIRE(changed);
    REQUIRE(base::os::writeFileSynced((projects / "Song.prj").string(), writeContainer(changed->tree)));
    auto merged = importPrjFile(projects / "Song.prj", disk / "edited");
    REQUIRE(merged);
    CHECK(merged->project->scenes[0].tracks[0].name.empty()); // too little in the package to tell whose it is
    CHECK(merged->project->scenes[0].tracks[0].volume == 3);  // stock's edit
}

namespace
{
// Projects, their packages, and what stock saves of them, on a disk of their own. Every SECTION starts with the packages
// Song and Other. An export takes seconds with the sanitizers, so these two are made once a process.
struct StockPackages
{
    using Project = std::unique_ptr<model::Project>;
    StockPackages()
    {
        fs::remove_all(disk); // a package of another section would be found too
        fs::create_directories(projects);
        static const auto songFile = packageOf(*song, "Song"), otherFile = packageOf(*other, "Other");
        write(songFile, "Song", projects);
        write(otherFile, "Other", projects);
        edited->scenes[0].tracks[2].volume = 99;
    }
    static ExportOptions url(const std::string& folder)
    {
        ExportOptions options;
        options.sampleUrl = [folder](const model::SampleRef& ref) -> std::optional<std::string> { return folder + ref.name; };
        return options;
    }
    static Project make(const std::string& name, const std::string& sample, int seed)
    {
        auto project = model::newProject();
        for (std::size_t t = 0; t < 16; ++t)
        {
            project->scenes[0].tracks[t].volume = 20 + static_cast<int>(t) * seed;
            project->scenes[0].tracks[t].name = name;
            project->scenes[0].patterns[0].cells[t][(t * static_cast<std::size_t>(seed)) % 64].trig = model::Trig::Full;
        }
        if (! sample.empty())
        {
            project->samples.push_back({"s", "$Lib/" + sample, sample});
            project->scenes[0].tracks[0].playback.sample = "s";
        }
        return project;
    }
    static std::vector<std::byte> packageOf(const model::Project& project, const std::string& name, bool firstRelease = false)
    {
        auto exported = exportTree(project, nullptr, url("$Int0/%Smp/"));
        REQUIRE(exported);
        auto package = packTree(exported->tree, name, [](const std::string&) { return PackSample {noise(100, 1), std::nullopt}; });
        REQUIRE(package);
        auto settings = makeProjectSidecar(project, package->project);
        REQUIRE(settings);
        if (firstRelease)
        {
            const auto all = services::store::cbor::decode(settings.value());
            REQUIRE(all);
            services::store::cbor::Value first(services::store::cbor::Map {});
            for (const auto& [key, value] : all->asMap())
                if (key.asText() != "stockSaved" && key.asText() != "own" && key.asText() != "from")
                    first.set(key.asText(), value);
            settings = services::store::cbor::encode(first);
        }
        package->project.props.emplace_back(kInlineExtras, Var::ofBinary(settings.value()));
        auto file = writePackage(package.value());
        REQUIRE(file);
        return std::move(file.value());
    }
    static void write(const std::vector<std::byte>& file, const std::string& name, const fs::path& folder)
    {
        REQUIRE(base::os::writeFileSynced((folder / (name + ".tpkg")).string(), file));
    }
    void pack(const model::Project& project, const std::string& name, bool firstRelease = false, const fs::path& folder = {}) const
    {
        write(packageOf(project, name, firstRelease), name, folder.empty() ? projects : folder);
    }
    // What stock saves as `name`: no settings, the samples in a folder with the new name.
    void save(const model::Project& project, const std::string& name, const std::string& folder) const
    {
        auto exported = exportTree(project, nullptr, url("$Int0/%Smp/" + folder));
        REQUIRE(exported);
        REQUIRE(base::os::writeFileSynced((projects / (name + ".prj")).string(), writeContainer(exported->tree)));
    }
    PrjBundleImport open(const std::string& name)
    {
        auto opened = importPrjFile(projects / (name + ".prj"), disk / ("bundle" + std::to_string(++bundles)), volumes);
        REQUIRE(opened);
        return std::move(opened.value());
    }
    static std::string nameIn(const PrjBundleImport& opened) { return opened.project->scenes[0].tracks[5].name; }

    const fs::path disk = interop_test::runDir() / "pkg-stock-edits", projects = disk / "Projects";
    int bundles = 0;
    PrjBundleOptions volumes;
    const Project song = make("SONG", "kick.wav", 3), other = make("OTHER", "kick.wav", 5), plain = make("PLAIN", "", 2);
    const Project edited = std::make_unique<model::Project>(*song);
};
} // namespace

TEST_CASE_METHOD(StockPackages, "package: a project edited in stock firmware finds its package",
                 "[services][interop][project-io][stock-save][stock-edits]")
{
    SECTION("under the package's name")
    {
        save(*edited, "Song", "[Imported]/Song/");
        const auto opened = open("Song");
        CHECK(nameIn(opened) == "SONG");
        CHECK(opened.project->scenes[0].tracks[2].volume == 99);
        const auto& items = opened.report.items();
        CHECK(std::ranges::any_of(items, [](const auto& i) {
            return i.rule == "from the package Song.tpkg, with the changes made in the stock software";
        }));
    }
    SECTION("in a package of the first releases")
    {
        pack(*song, "Song", true);
        for (const std::string name : {"Song", "New"})
        {
            save(*song, name, "[Imported]/" + name + "/");
            const auto opened = open(name);
            CHECK(nameIn(opened) == "SONG");
            CHECK(std::ranges::any_of(opened.report.items(), [](const auto& i) { return i.rule == "from the package Song.tpkg"; }));
        }
        save(*edited, "Song", "[Imported]/Song/");
        const auto opened = open("Song");
        CHECK(nameIn(opened) == "SONG");
        CHECK(opened.project->scenes[0].tracks[2].volume == 99);
    }
    SECTION("with a package of that name on both disks")
    {
        const fs::path stick = disk / "stick";
        fs::create_directories(stick / "Projects");
        volumes.disk.volumes = {{"$Int0", disk}, {"$Ext0", stick}};
        auto older = std::make_unique<model::Project>(*song);
        for (std::size_t t = 6; t < 11; ++t)
            older->scenes[0].tracks[t].volume = 1;
        for (auto& track : older->scenes[0].tracks)
            track.name = "OLDER";
        save(*edited, "Song", "[Imported]/Song/");
        pack(*older, "Song", false, stick / "Projects");
        CHECK(nameIn(open("Song")) == "SONG");
        pack(*song, "Song", false, stick / "Projects");
        pack(*older, "Song");
        CHECK(nameIn(open("Song")) == "SONG");
        fs::remove(stick / "Projects" / "Song.tpkg");
        CHECK(nameIn(open("Song")) == "OLDER");
    }
}

TEST_CASE_METHOD(StockPackages, "package: a project renamed in stock firmware finds its package",
                 "[services][interop][project-io][stock-save][stock-edits]")
{
    SECTION("under a new name")
    {
        save(*song, "New", "[Imported]/New/");
        auto opened = open("New");
        CHECK(nameIn(opened) == "SONG");
        CHECK(std::ranges::any_of(opened.report.items(), [](const auto& i) { return i.rule == "from the package Song.tpkg"; }));
        save(*edited, "New", "[Imported]/New/");
        opened = open("New");
        CHECK(nameIn(opened) == "SONG");
        CHECK(opened.project->scenes[0].tracks[2].volume == 99);
        save(*other, "New", "[Imported]/New/");
        CHECK(nameIn(open("New")) == "OTHER");
        save(*edited, "New", "[Imported]/Song/"); // renamed in a later save: the samples stay where they are
        CHECK(nameIn(open("New")) == "SONG");
        for (std::size_t t = 6; t < 15; ++t)
            edited->scenes[0].tracks[t].volume = 1;
        save(*edited, "New", "[Imported]/Song/"); // the name of the folder is proof enough for many edits
        CHECK(nameIn(open("New")) == "SONG");
        save(*edited, "New", "[Imported]/New/");
        CHECK(nameIn(open("New")).empty());
    }
    SECTION("without samples")
    {
        save(*plain, "New", "");
        CHECK(nameIn(open("New")).empty());
        pack(*plain, "Plain");
        CHECK(nameIn(open("New")) == "PLAIN");
        plain->scenes[0].tracks[2].volume = 99;
        save(*plain, "New", "");
        CHECK(nameIn(open("New")).empty()); // too few values are the same: sketches are often alike
        save(*plain, "Plain", "");
        CHECK(nameIn(open("Plain")) == "PLAIN");
        for (auto& cell : plain->scenes[0].patterns[3].cells[1])
            cell.trig = model::Trig::Half;
        for (auto& track : plain->scenes[0].tracks)
            track.name = "LONG";
        pack(*plain, "Plain");
        plain->scenes[0].tracks[2].volume = 98;
        save(*plain, "New", "");
        CHECK(nameIn(open("New")) == "LONG");
    }
}

TEST_CASE_METHOD(StockPackages, "package: how much of a stock project tells its package",
                 "[services][interop][project-io][stock-save][stock-edits]")
{
    SECTION("a small or blank project beside a package")
    {
        for (const std::string name : {"New", "Song"})
        {
            save(*model::newProject(), name, "");
            CHECK(nameIn(open(name)).empty());
            auto few = model::newProject();
            for (std::size_t t = 0; t < 5; ++t)
                few->scenes[0].tracks[t].volume = song->scenes[0].tracks[t].volume;
            save(*few, name, "");
            CHECK(nameIn(open(name)).empty());
        }
        auto small = model::newProject(); // ten values: not enough to tell a project by, even with the package's name
        for (std::size_t t = 0; t < 10; ++t)
            small->scenes[0].tracks[t].volume = 60 + static_cast<int>(t);
        for (auto& track : small->scenes[0].tracks)
            track.name = "SMALL";
        pack(*small, "Small");
        save(*small, "Small", "");
        CHECK(nameIn(open("Small")) == "SMALL"); // unedited
        small->scenes[0].tracks[0].volume = 1;
        save(*small, "Small", "");
        CHECK(nameIn(open("Small")).empty());
    }
    SECTION("most of it edited")
    {
        auto big = std::make_unique<model::Project>(*song);
        for (std::size_t t = 0; t < 16; ++t)
        {
            big->scenes[0].tracks[t].pan = 5;
            big->scenes[0].patterns[1].cells[t][t].trig = model::Trig::Full;
        }
        pack(*big, "Song");
        const auto rework = [&](std::size_t pans) {
            auto reworked = std::make_unique<model::Project>(*big);
            for (std::size_t t = 0; t < 16; ++t)
            {
                reworked->scenes[0].tracks[t].volume = 3;
                reworked->scenes[0].tracks[t].pan = t < pans ? -5 : 5;
                reworked->scenes[0].patterns[1].cells[t][t].trig = model::Trig::Half;
            }
            save(*reworked, "Song", "[Imported]/Song/");
            return nameIn(open("Song"));
        };
        CHECK(rework(8).empty()); // 24 of 64 values are left
        for (auto& cell : big->scenes[0].patterns[0].cells)
            cell[40].trig = model::Trig::Full;
        pack(*big, "Song");
        CHECK(rework(8) == "SONG"); // 40 of 80
        CHECK(rework(9).empty());
    }
    SECTION("more alike packages than are tried")
    {
        fs::remove(projects / "Song.tpkg");
        fs::remove(projects / "Other.tpkg");
        for (const int changed : {3, 4, 1, 4, 2})
        {
            auto version = std::make_unique<model::Project>(*song);
            for (std::size_t t = 0; t < 16; ++t)
            {
                version->scenes[0].tracks[t].name = "V" + std::to_string(changed);
                if (static_cast<int>(t) < changed)
                    version->scenes[0].tracks[t].volume = 90 + changed;
            }
            pack(*version, "V" + std::to_string(changed));
        }
        save(*edited, "New", "[Imported]/New/");
        CHECK(nameIn(open("New")) == "V1");
    }
}

TEST_CASE_METHOD(StockPackages, "package: stock projects that get no settings of a package",
                 "[services][interop][project-io][stock-save][stock-edits]")
{
    SECTION("with settings of its own")
    {
        pack(*edited, "Mine");
        auto file = base::os::readFile((projects / "Mine.tpkg").string(), kMaxPrjBytes);
        REQUIRE(file);
        for (auto& track : edited->scenes[0].tracks)
            track.name = "LATER";
        pack(*edited, "Song");
        const auto mine = readPackage(file.value());
        REQUIRE(mine);
        REQUIRE(base::os::writeFileSynced((projects / "Song.prj").string(), writeContainer(mine->project)));
        CHECK(nameIn(open("Song")) == "SONG");
    }
    SECTION("projects that never were in a package, or in another one")
    {
        save(*edited, "New", ""); // the sample is in the user's own folder
        CHECK(nameIn(open("New")).empty());
        save(*edited, "Song", "");
        CHECK(nameIn(open("Song")).empty());
        save(*make("", "kick.wav", 1), "Song", "[Imported]/Song/"); // most is different
        const auto opened = open("Song");
        CHECK(nameIn(opened).empty());
        CHECK(std::ranges::none_of(opened.report.items(), [](const auto& i) { return i.path == "DriftOS settings"; }));
        save(*make("", "snare.wav", 3), "New", "[Imported]/New/"); // no package has this sample
        CHECK(nameIn(open("New")).empty());
    }
    SECTION("another project under the package's name gets none of its notes' values")
    {
        const auto chord = [](model::Project& project, bool own) {
            project.scenes[0].tracks[7].type = model::TrackType::Midi;
            auto& pattern = project.scenes[0].patterns[1];
            pattern.cells[7][0].trig = model::Trig::Full;
            if (own)
                pattern.setLock({0, 7, model::LockSlot::NoteVel1, 0.5});
        };
        const auto velocityIn = [](const PrjBundleImport& opened) {
            return opened.project->scenes[0].patterns[1].lock(0, 7, model::LockSlot::NoteVel1);
        };
        auto live = make("LIVE", "", 3);
        chord(*live, true);
        pack(*live, "Live");
        save(*live, "Live", "");
        CHECK(velocityIn(open("Live")) != nullptr);
        auto unrelated = make("", "", 1); // the step is the same: it plays the track's own NOTE
        chord(*unrelated, false);
        save(*unrelated, "Live", "");
        const auto opened = open("Live");
        CHECK(velocityIn(opened) == nullptr);
        CHECK(opened.report.toText().find("their notes are unchanged") == std::string::npos);
    }
    SECTION("the stock project that DriftOS imported stays as it is")
    {
        save(*edited, "Song", "[Imported]/Song/");
        fs::remove(projects / "Song.tpkg");
        fs::remove(projects / "Other.tpkg");
        auto opened = open("Song");
        for (auto& track : opened.project->scenes[0].tracks)
            track.name = "LATER";
        pack(*opened.project, "Song");
        CHECK(nameIn(open("Song")).empty());
        opened.project->scenes[0].tracks[2].volume = 98;
        pack(*opened.project, "Song");
        CHECK(nameIn(open("Song")).empty());
        fs::rename(projects / "Song.tpkg", projects / "Later.tpkg");
        CHECK(nameIn(open("Song")).empty());
        save(*opened.project, "Song", "[Imported]/Song/"); // saved over the original in stock
        CHECK(nameIn(open("Song")) == "LATER");
    }
}

TEST_CASE("package: sample names match case-insensitively and missing tracks keep their references", "[interop]")
{
    const auto disk = interop_test::runDir() / "pkg-filenames";
    fs::create_directories(disk / "Samples");
    REQUIRE(base::os::writeFileSynced((disk / "Samples" / "missing.wav").string(), bytes("another sample")));
    StockPackage package;
    package.projectEntry = "Names.prj";
    package.project = tree({{{0, 0}, "$Int0/%Tmp/KICK.WAV"}, {{0, 1}, "$Int0/%Smp/missing.wav"}});
    package.files.push_back({"kick.wav", noise(4000, 4), kSampleLevel});
    package.files.push_back({"KICK.WAV.DAT", bytes("tempo"), kSidecarLevel});
    auto zip = writePackage(package);
    REQUIRE(zip);
    const auto file = disk / "Names.tpkg";
    REQUIRE(base::os::writeFileSynced(file.string(), zip.value()));
    auto imported = openPackageFile(file, disk, disk / "bundle");
    REQUIRE(imported);
    const auto& project = *imported->project;
    const auto& tracks = project.scenes[0].tracks;
    const auto* kick = project.sample(tracks[0].playback.sample);
    const auto* missing = project.sample(tracks[1].playback.sample);
    REQUIRE(kick);
    REQUIRE(missing);
    CHECK(fs::equivalent(kick->path, disk / "Samples" / "[Imported]" / "Names" / "kick.wav"));
    CHECK(fs::is_regular_file(kick->path + ".dat"));
    CHECK(missing->name == "missing.wav");
    CHECK(missing->path == "$Int0/%Smp/[Imported]/Names/missing.wav");
    CHECK(imported->report.counts.samplesMissing == 1);
    REQUIRE(base::os::writeFileSynced((disk / "Samples" / "[Imported]" / "Names" / "missing.wav").string(),
                                      bytes("stale audio")));
    auto again = openPackageFile(file, disk, disk / "second");
    REQUIRE(again);
    CHECK(again->report.counts.samplesMissing == 1);
}

TEST_CASE("package: IMPORT SCENE names the scene after its folder and reuses a folder with the same uid.spid")
{
    const fs::path disk = interop_test::runDir() / "pkg-scene";
    fs::create_directories(disk / "Scenes");
    const Node project = tree({{{3, 5}, "$Int0/%Smp/loop.wav"}});
    auto p = packTree(project, "Breaks", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(3000, 5), bytes("adjunct")};
    }, 3);
    REQUIRE(p);
    const auto scn = disk / "Scenes" / "Breaks.scn";
    REQUIRE(base::os::writeFileSynced(scn.string(), writePackage(p.value()).value()));

    auto im = importScenePackageFile(scn, disk);
    REQUIRE(im);
    CHECK(im.value().folder == "Breaks");
    const auto& prj = *im.value().project;
    CHECK(prj.scenes[0].name == "Breaks");
    const auto* loop = prj.sample(prj.scenes[0].tracks[5].playback.sample);
    REQUIRE(loop != nullptr);
    CHECK(fs::is_regular_file(fs::path(loop->path)));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Breaks" / "uid.spid"));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Breaks" / "loop.wav.dat"));

    REQUIRE(importScenePackageFile(scn, disk)); // the same pack: the folder is reused
    CHECK_FALSE(fs::exists(disk / "Samples" / "[Imported]" / "Breaks (1)"));
    auto other = packTree(project, "Breaks", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(10, 6), std::nullopt};
    }, 3);
    REQUIRE(other);
    REQUIRE(base::os::writeFileSynced(scn.string(), writePackage(other.value()).value()));
    auto second = importScenePackageFile(scn, disk);
    REQUIRE(second);
    CHECK(second.value().folder == "Breaks (1)");
    CHECK(second.value().project->scenes[0].name == "Breaks (1)");
}

namespace
{
// A scene file that names its samples in uid.spid only: EMBER16 writes every one like this, stock firmware those with
// its factory samples.
StockPackage sceneWithoutSamples(const std::map<int, std::string>& urls)
{
    std::map<std::pair<int, int>, std::string> none;
    for (const auto& [track, url] : urls)
        none[{0, track}] = "";
    StockPackage p;
    p.projectEntry = "Set.prj";
    p.project = tree(none);
    std::erase_if(p.project.children, [](const Node& c) { return c.type.starts_with("SceneData") && c.type != "SceneData0"; });
    Node id {"ScenePackId", {}, {}};
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto it = urls.find(t);
        id.children.push_back({"SourceId" + std::to_string(t),
                               {{"size", Var::ofInt(0)}, {"adjunctSize", Var::ofInt(0)},
                                {"url", Var::ofString(it == urls.end() ? "" : it->second)}},
                               {}});
    }
    p.scenePack = std::move(id);
    return p;
}
} // namespace

TEST_CASE("package: a scene file without samples uses the ones uid.spid names", "[package][ember16]")
{
    const fs::path disk = interop_test::runDir() / "pkg-scene-links";
    const auto internal = disk / "internal", stick = disk / "stick" / "PIONEER DJ SAMPLER", boot = disk / "boot";
    for (const auto& folder : {internal / "Samples" / "Factory", stick / "Samples", stick / "Scenes", boot / "Samples"})
        fs::create_directories(folder);
    REQUIRE(base::os::writeFileSynced((internal / "Samples" / "Factory" / "kick.wav").string(), noise(300, 1)));
    REQUIRE(base::os::writeFileSynced((stick / "Samples" / "snare.wav").string(), noise(300, 2)));
    REQUIRE(base::os::writeFileSynced((boot / "Samples" / "gone.wav").string(), noise(300, 3)));
    const auto scn = stick / "Scenes" / "Linked.scn";
    REQUIRE(base::os::writeFileSynced(
        scn.string(), writePackage(sceneWithoutSamples({{0, "$Int0/%Smp/Factory/kick.wav"}, {3, "$Ext0/%Smp/snare.wav"},
                                                        {5, "$Int0/%Smp/gone.wav"}})).value()));
    const auto im = importScenePackageFile(scn, boot, {{"$Int0", internal}, {"$Ext0", stick}});
    REQUIRE(im);
    const auto& project = *im->project;
    const auto sample = [&](std::size_t track) { return project.sample(project.scenes[0].tracks[track].playback.sample); };
    REQUIRE(sample(0) != nullptr);
    CHECK(fs::equivalent(sample(0)->path, internal / "Samples" / "Factory" / "kick.wav"));
    REQUIRE(sample(3) != nullptr);
    CHECK(fs::equivalent(sample(3)->path, stick / "Samples" / "snare.wav"));
    // Not there: named as missing and counted. A file of the same name on another disk is not taken for it.
    REQUIRE(sample(5) != nullptr);
    CHECK(sample(5)->path == "$Int0/%Smp/gone.wav");
    CHECK(im->report.counts.samplesMissing == 1);
    CHECK(sample(1) == nullptr); // a track that has no sample has none missing

    // Without a list of disks, all paths are read on the one the scenes are unpacked to.
    const auto alone = importScenePackageFile(scn, internal);
    REQUIRE(alone);
    CHECK(alone->report.counts.samplesMissing == 2);
}

TEST_CASE("package: a scene's own copy of a sample is used before the path in uid.spid", "[package][ember16]")
{
    const fs::path disk = interop_test::runDir() / "pkg-scene-mixed";
    fs::create_directories(disk / "Samples");
    fs::create_directories(disk / "Scenes");
    REQUIRE(base::os::writeFileSynced((disk / "Samples" / "kick.wav").string(), noise(300, 1)));
    auto package = sceneWithoutSamples({{0, "$Int0/%Smp/kick.wav"}});
    package.files.push_back({"KICK.wav", noise(200, 9), 1});
    const auto scn = disk / "Scenes" / "Mixed.scn";
    REQUIRE(base::os::writeFileSynced(scn.string(), writePackage(package).value()));
    const auto im = importScenePackageFile(scn, disk);
    REQUIRE(im);
    const auto* kick = im->project->sample(im->project->scenes[0].tracks[0].playback.sample);
    REQUIRE(kick != nullptr);
    CHECK(fs::equivalent(kick->path, disk / "Samples" / "[Imported]" / "Mixed" / "KICK.wav"));
    CHECK(im->report.counts.samplesMissing == 0);
}

TEST_CASE("package: a zip without a project is refused, a damaged tree too")
{
    auto z = writeZip(std::vector<ZipEntry> {{"kick.wav", noise(100, 1), 1}});
    REQUIRE(z);
    CHECK_FALSE(readPackage(z.value()));
    auto bad = writeZip(std::vector<ZipEntry> {{"x.prj", bytes("not a tree"), 0}});
    REQUIRE(bad);
    CHECK_FALSE(readPackage(bad.value()));
}

TEST_CASE("package zip: another zip tool reads our packages, and we read its zips (streamed ones too)")
{
    if (! interop_test::havePython())
        SKIP("python3 not available");
    const fs::path dir = interop_test::runDir() / "zip-tools";
    fs::create_directories(dir);
    const std::vector<ZipEntry> in {{"Song.prj", bytes("tree"), 0}, {"kick.wav", noise(5000, 7), 1},
                                    {"kick.wav.dat", bytes(std::string(500, 'd')), 5}};
    auto z = writeZip(in);
    REQUIRE(z);
    REQUIRE(base::os::writeFileSynced((dir / "ours.zip").string(), z.value()));
    // Python's zipfile checks every CRC and lists the names; then it writes a zip of its own and a streamed one
    // (to a pipe-like file without seek: sizes in data descriptors after the data).
    const char* script = R"PY(
import io, sys, zipfile
d = sys.argv[1]
with zipfile.ZipFile(d + "/ours.zip") as z:
    assert z.testzip() is None
    assert [i.filename for i in z.infolist()] == ["Song.prj", "kick.wav", "kick.wav.dat"]
    assert [i.compress_type for i in z.infolist()] == [0, 8, 8]
    assert z.read("kick.wav.dat") == b"d" * 500
with zipfile.ZipFile(d + "/theirs.zip", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("a.prj", b"x" * 1000)
    z.writestr(zipfile.ZipInfo("b.wav"), b"y" * 3, compress_type=zipfile.ZIP_STORED)
class Pipe(io.RawIOBase):
    def __init__(self, f): self.f = f
    def writable(self): return True
    def write(self, b): return self.f.write(b)
with open(d + "/streamed.zip", "wb") as f:
    with zipfile.ZipFile(Pipe(f), "w", zipfile.ZIP_DEFLATED) as z:
        with z.open("c.wav", "w") as e:
            e.write(b"z" * 2000)
)PY";
    std::string out;
    const bool ok = interop_test::runTool(interop_test::python(), {"-c", script, dir.string()}, &out);
    INFO(out);
    REQUIRE(ok);
    auto theirs = readZip(base::os::readFile((dir / "theirs.zip").string()).value(), 1 << 20);
    REQUIRE(theirs);
    REQUIRE(theirs.value().size() == 2);
    CHECK(theirs.value()[0].data == bytes(std::string(1000, 'x')));
    CHECK(theirs.value()[1].data == bytes("yyy"));
    auto streamed = readZip(base::os::readFile((dir / "streamed.zip").string()).value(), 1 << 20);
    INFO((streamed.ok() ? std::string() : streamed.error().message + " / " + streamed.error().detail));
    REQUIRE(streamed);
    REQUIRE(streamed.value().size() == 1);
    CHECK(streamed.value()[0].data == bytes(std::string(2000, 'z')));
}

TEST_CASE("package: do not overwrite a foreign sidecar even when the entry uses capitals", "[shared]")
{
    const auto folder = interop_test::runDir() / "check-sidecar";
    fs::create_directories(folder);
    const auto file = folder / "My.tpkg";
    const auto foreign = bytes("an unknown sidecar");
    const auto stock = writeContainer({"ProjectData", {{"versionNo", Var::ofInt(3)}}, {}});
    std::vector<ZipEntry> entries {{"My.prj", stock, 0}, {"MY.PRJ.SP16X", foreign, 5}};
    const auto package = writeZip(entries);
    REQUIRE(package);
    const auto read = readPackage(package.value());
    REQUIRE(read);
    CHECK(read->projectSidecar == foreign);
    CHECK(read->files.empty());
    REQUIRE(base::os::writeFileSynced(file.string(), package.value()));
    CHECK_FALSE(checkPackageReplacement(file, {}));
    CHECK_FALSE(checkPackageReplacement(file, bytes("different")));
    CHECK(checkPackageReplacement(file, foreign));
    entries.push_back({"My.prj.sp16x", foreign, 0});
    const auto duplicate = writeZip(entries);
    REQUIRE(duplicate);
    CHECK_FALSE(readPackage(duplicate.value()));
    REQUIRE(base::os::writeFileSynced(file.string(), duplicate.value()));
    CHECK_FALSE(checkPackageReplacement(file, foreign));
}

TEST_CASE("package: conflicting sample names are refused before any extraction", "[services][interop][project-io]")
{
    StockPackage pack;
    pack.projectEntry = "Song.prj";
    pack.project.type = "ProjectData";
    pack.files = {{"Intro.wav", bytes("intro"), 0}, {"Kick.wav", bytes("first"), 0}, {"kick.WAV", bytes("last"), 0}};
    auto archive = writePackage(pack);
    REQUIRE(archive);
    CHECK_FALSE(readPackage(archive.value()));
    const auto folder = fs::path(APP_ARTIFACT_DIR) / "services" / "ambiguous-pack";
    fs::remove_all(folder);
    CHECK_FALSE(unpackSamples(pack, folder));
    CHECK_FALSE(fs::exists(folder));
    pack.scenePack = Node {"ScenePackId", {}, {}};
    pack.files.back().name = "UID.SPID";
    CHECK_FALSE(unpackSamples(pack, folder));
    CHECK_FALSE(fs::exists(folder));
    pack.files.back().name = "Kick (1).wav";
    REQUIRE(unpackSamples(pack, folder));
    CHECK(fs::file_size(folder / "Kick.wav") == 5);
    CHECK(fs::file_size(folder / "Kick (1).wav") == 4);
}

TEST_CASE("package: a matching scene id must not replace a different sample or sidecar",
          "[services][interop][project-io]")
{
    const auto disk = interop_test::runDir() / "scene-reuse";
    fs::create_directories(disk);
    const auto file = disk / "Beat.scn";
    const auto folder = disk / "Samples" / "[Imported]" / "Beat";
    const Node playback {"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/kick.wav")}}, {}};
    const Node root {"ProjectData", {{"versionNo", Var::ofInt(3)}},
                     {{"SceneData0", {}, {{"TrackData0", {}, {playback}}}}}};
    const auto audio = noise(131073, 9);
    auto pack = packTree(root, "Beat", [&](const std::string&) -> std::optional<PackSample> {
        return PackSample {audio, bytes("first")};
    }, 0);
    REQUIRE(pack);
    REQUIRE(pack->files.size() == 2);
    const auto load = [&] {
        const auto zip = writePackage(pack.value());
        REQUIRE(zip);
        REQUIRE(base::os::writeFileSynced(file.string(), zip.value()));
        const auto imported = importScenePackageFile(file, disk);
        REQUIRE(imported);
        return imported->folder;
    };
    REQUIRE(load() == "Beat");
    const auto kick = folder / "kick.wav";
    // Reopening an identical package should not rewrite the original sample.
    fs::last_write_time(kick, fs::last_write_time(kick) - std::chrono::hours(1));
    const auto stamp = fs::last_write_time(kick);
    CHECK(load() == "Beat");
    CHECK(fs::last_write_time(kick) == stamp);

    // The scene id records names and sizes only. Even a change in the last byte matters.
    pack->files[0].data.back() ^= std::byte {1};
    CHECK(load() == "Beat (1)");
    const auto kept = base::os::readFile(kick.string());
    REQUIRE(kept);
    CHECK(std::ranges::equal(kept.value(), audio));
    pack->files[0].data = audio;
    pack->files[1].data = bytes("other");
    CHECK(load() == "Beat (2)");
    const auto sidecar = base::os::readFile((folder / "kick.wav.dat").string());
    REQUIRE(sidecar);
    CHECK(sidecar.value() == bytes("first"));
    CHECK_FALSE(unpackSamples(pack.value(), folder));
    CHECK(unpackSamples(pack.value(), folder.parent_path() / "Beat (2)"));

    // A plain project package without the sidecar must not pick up old settings from this folder.
    pack->scenePack.reset();
    pack->files.pop_back();
    CHECK(importFolder(pack.value(), disk / "Samples", "Beat").filename() == "Beat (3)");
}
