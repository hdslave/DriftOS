// The files that plug-ins play (Foundry's WAVs, Palette's SoundFont or SFZ) in the open project, with plug-ins that name
// them in the same states (FilesFixture.h): SAVE and SAVE AS copy them, the plug-ins play the copies when the project
// opens, also where the library has none or another file of that name, a file that the player picks replaces the copy, and
// a project that is renamed or goes to another machine in a package takes them along.
#include "PackageRig.h"
#include "fixtures/clap/FilesFixture.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/StateFiles.h"
#include "unit/plugin/FileStates.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
using namespace packagerig;
using filestates::kFoundry;
using filestates::kPalette;
using gui::screens::SaveTarget;
constexpr const char* kFiles = "clap_files_fixture";
constexpr int kDrums = 0, kKeys = 1; // tracks

struct Rig
{
    explicit Rig(const std::string& name) : tmp(name), stick(tmp.dir() / "A"), machine(stick, {kFiles}) {}

    void write(const std::string& name, const std::string& content) const
    {
        fs::create_directories((stick / name).parent_path());
        std::ofstream(stick / name, std::ios::binary) << content;
    }
    static std::string read(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream text; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
        text << in.rdbuf();
        return text.str();
    }
    plugin::clap::Instance& instance(int track) const
    {
        auto* node = machine.host->tracks().node(0, track);
        REQUIRE(node != nullptr);
        return node->instance();
    }
    const FilesIntrospect& fixture(int track) const
    {
        return *static_cast<const FilesIntrospect*>(instance(track).extension(FILES_EXT_INTROSPECT));
    }
    std::string heard(int track, std::uint32_t target = 0) const
    {
        return fixture(track).heard(instance(track).plugin(), target);
    }
    void pick(int track, std::uint32_t target, const std::string& file) const
    {
        fixture(track).pick(instance(track).plugin(), target, (stick / file).c_str());
    }
    // The menu with the library's files, opened from the plug-in's page. Returns where it opens.
    std::string choose(int track, std::uint32_t target, const std::string& file) const
    {
        auto& menu = instance(track).sampleMenu();
        menu.offer(true);
        REQUIRE(fixture(track).ask(instance(track).plugin(), target));
        const auto request = menu.take();
        REQUIRE(request);
        std::string why;
        REQUIRE(menu.load((stick / file).string(), why));
        menu.close();
        return request->current;
    }
    // Until the plug-ins of the project are the ones that play.
    void settle()
    {
        for (int i = 0; i < 20; ++i)
        {
            machine.host->frame(now += 100, 0, -1);
            machine.engine.engine().processBlock();
        }
        REQUIRE(machine.host->tracks().live(0, kDrums));
    }
    void reopen(const fs::path bundle) // a copy: newProject() empties the document's own
    {
        machine.document->newProject();
        machine.host->frame(now += 100, 0, -1);
        REQUIRE(machine.document->open(bundle));
        settle();
    }
    fs::path copy(const std::string& name) const
    {
        return machine.document->bundle() / "plugin-files/shared" / name;
    }
    std::vector<std::string> namesIn(int track, const char* id) const // the state of this track in the project
    {
        const auto& state = machine.document->bus().project().scenes[0].tracks[static_cast<std::size_t>(track)].plugin.state;
        const auto bytes = machine.host->store().get(state);
        REQUIRE(bytes);
        return plugin::clap::namedFiles(id, bytes.value());
    }

    Scratch tmp;
    fs::path stick;
    Machine machine;
    std::uint32_t now = 100;
};
using Names = std::vector<std::string>;

// A saved project with two WAVs and an SFZ instrument.
struct Song : Rig
{
    explicit Song(const std::string& name) : Rig(name)
    {
        write("Samples/kick.wav", "kick");
        write("Samples/snare.wav", "snare");
        write("Samples/Piano/p.sfz", "<region> sample=a.wav");
        write("Samples/Piano/a.wav", "a");
        machine.makePlugin(kDrums, kFoundry);
        machine.makePlugin(kKeys, kPalette);
        settle();
        pick(kDrums, 0, "Samples/kick.wav");
        pick(kDrums, 1, "Samples/snare.wav");
        pick(kKeys, 0, "Samples/Piano/p.sfz");
        REQUIRE(machine.document->saveAs(bundle));
    }
    fs::path bundle = machine.document->projectsDir() / "Song.sixteen";
};
} // namespace

TEST_CASE("plug-in files: a project that was saved plays its own files, whatever the library has", "[plugin-files]")
{
    Song song("app-plugin-files");
    CHECK(song.machine.document->missingInLastSave().empty());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick");
    CHECK(song.read(song.copy("Samples/snare.wav")) == "snare");
    CHECK(song.read(song.copy("Samples/Piano/a.wav")) == "a");
    CHECK(song.namesIn(kDrums, kFoundry) == Names {"Samples/kick.wav", "Samples/snare.wav"});
    CHECK(song.namesIn(kKeys, kPalette) == Names {"Samples/Piano/p.sfz"});

    const bool gone = GENERATE(true, false);
    fs::remove_all(song.stick / "Samples");
    if (! gone)
        song.write("Samples/kick.wav", "another kick");
    song.reopen(song.bundle);
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.heard(kDrums, 1) == "snare");
    CHECK(song.heard(kKeys) == "<region> sample=a.wav");

    // An edit and a SAVE change nothing about that, and the state goes on naming the library's files.
    REQUIRE(song.instance(kDrums).setValue(1, 0.25));
    song.settle();
    REQUIRE(song.machine.document->save());
    CHECK(song.machine.document->missingInLastSave().empty());
    CHECK(song.namesIn(kDrums, kFoundry) == Names {"Samples/kick.wav", "Samples/snare.wav"});
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick");
    song.reopen(song.bundle);
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.instance(kDrums).value(1) == Catch::Approx(0.25));

    // SAVE AS: another project with all of them.
    REQUIRE(song.machine.document->saveAs(song.machine.document->projectsDir() / "Other.sixteen"));
    fs::remove_all(song.bundle);
    CHECK(song.machine.document->missingInLastSave().empty());
    song.reopen(song.machine.document->bundle());
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.heard(kKeys) == "<region> sample=a.wav");
}

TEST_CASE("plug-in files: the file that the player picks plays, and a save copies it", "[plugin-files]")
{
    Song song("app-plugin-files-pick");
    song.reopen(song.bundle);
    song.write("Samples/kick.wav", "a better kick by the same name");
    song.write("Samples/hat.wav", "hat");

    // The menu opens at the file that the drum has, which is the project's copy.
    CHECK(song.choose(kDrums, 0, "Samples/kick.wav") == song.copy("Samples/kick.wav"));
    CHECK_FALSE(song.machine.document->bus().dirty());
    REQUIRE(song.machine.host->save() >= 1);
    CHECK(song.machine.document->bus().dirty()); // the state is the same, and there is something to save
    (void) song.choose(kDrums, 1, "Samples/hat.wav");
    CHECK(song.heard(kDrums, 0) == "a better kick by the same name");
    REQUIRE(song.machine.host->save() >= 1);
    CHECK(song.namesIn(kDrums, kFoundry) == Names {"Samples/kick.wav", "Samples/hat.wav"});
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick"); // not saved yet

    // TRACK TYPE away and back mounts the plug-in again: it still has what was picked.
    auto& bus = song.machine.document->bus();
    const auto type = [&bus](model::TrackType t) {
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kDrums}),
            static_cast<double>(t)));
    };
    type(model::TrackType::Sample);
    for (int i = 0; i < 20; ++i)
    {
        song.machine.host->frame(song.now += 1000, 0, -1);
        song.machine.engine.engine().processBlock();
    }
    type(model::TrackType::Plugin);
    song.settle();
    CHECK(song.heard(kDrums, 0) == "a better kick by the same name");

    REQUIRE(song.machine.document->save());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "a better kick by the same name");
    CHECK(song.read(song.copy("Samples/hat.wav")) == "hat");
    fs::remove_all(song.stick / "Samples");
    song.reopen(song.bundle);
    CHECK(song.heard(kDrums, 0) == "a better kick by the same name");
    CHECK(song.heard(kDrums, 1) == "hat");
}

TEST_CASE("plug-in files: a picked file that a SAVE cannot copy stays one to save", "[plugin-files]")
{
    Song song("app-plugin-files-older");
    song.reopen(song.bundle);
    song.write("Samples/kick.wav", "a better kick by the same name");
    (void) song.choose(kDrums, 0, "Samples/kick.wav");
    REQUIRE(song.machine.host->save() >= 1);
    auto& document = *song.machine.document;

    // No PLUGIN track plays it at the moment.
    auto& bus = document.bus();
    const auto type = [&bus](model::TrackType t) {
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kDrums}),
            static_cast<double>(t)));
    };
    type(model::TrackType::Sample);
    REQUIRE(document.save());
    CHECK(document.olderInLastSave().empty());
    type(model::TrackType::Plugin);
    song.settle();
    CHECK(song.heard(kDrums, 0) == "a better kick by the same name");

    // Its stick is out.
    fs::rename(song.stick / "Samples", song.stick / "Away");
    REQUIRE(document.save());
    CHECK(document.missingInLastSave().empty());
    CHECK(document.olderInLastSave() == Names {"kick.wav"});
    CHECK(document.bus().dirty());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick");

    fs::rename(song.stick / "Away", song.stick / "Samples");
    REQUIRE(document.save());
    CHECK(document.olderInLastSave().empty());
    CHECK_FALSE(document.bus().dirty());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "a better kick by the same name");
}

TEST_CASE("plug-in files: a plug-in that was mounted while a save had the project's files away gets them after it",
          "[plugin-files]")
{
    Song song("app-plugin-files-away");
    fs::remove_all(song.stick / "Samples");
    song.write("Samples/kick.wav", "another kick");
    song.reopen(song.bundle);
    CHECK(song.heard(kDrums, 0) == "kick");

    const auto files = song.bundle / "plugin-files", away = song.bundle / "away";
    fs::rename(files, away); // as a save does on a FAT disk
    auto& bus = song.machine.document->bus();
    for (const auto type : {model::TrackType::Sample, model::TrackType::Plugin})
    {
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kDrums}),
            static_cast<double>(type)));
        song.machine.host->frame(song.now += 100, 0, -1);
    }
    song.settle();
    CHECK(song.heard(kDrums, 0) == "another kick");
    CHECK(song.heard(kDrums, 1).empty());
    fs::rename(away, files);
    REQUIRE(song.machine.document->save());
    song.settle();
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.heard(kDrums, 1) == "snare");
    CHECK(song.namesIn(kDrums, kFoundry) == Names {"Samples/kick.wav", "Samples/snare.wav"});
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick");
}

TEST_CASE("plug-in files: a plug-in that opens the project's files as a save takes them away opens them again after it",
          "[plugin-files]")
{
    Song song("app-plugin-files-window");
    song.reopen(song.bundle);
    auto away = song.machine.libraries.files().takeAway(); // the names are there still, but not for long
    auto& bus = song.machine.document->bus();
    for (const auto type : {model::TrackType::Sample, model::TrackType::Plugin})
    {
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kDrums}),
            static_cast<double>(type)));
        song.machine.host->frame(song.now += 100, 0, -1);
    }
    song.settle();
    CHECK(song.instance(kDrums).missedCopies());
    CHECK_FALSE(song.instance(kKeys).missedCopies()); // it had them before
    away.reset();
    song.settle();
    CHECK_FALSE(song.instance(kDrums).missedCopies());
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.namesIn(kDrums, kFoundry) == Names {"Samples/kick.wav", "Samples/snare.wav"});
}

TEST_CASE("plug-in files: what was picked in a project that was not saved is not another project's", "[plugin-files]")
{
    Song song("app-plugin-files-discard");
    song.reopen(song.bundle);
    song.write("Samples/kick.wav", "a better kick by the same name");
    (void) song.choose(kDrums, 0, "Samples/kick.wav");
    REQUIRE(song.machine.host->save() >= 1);
    song.reopen(song.bundle); // without a SAVE
    CHECK(song.heard(kDrums, 0) == "kick");
    REQUIRE(song.machine.document->save());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "kick");
}

TEST_CASE("plug-in files: without COPY SAMPLES INTO PROJECT only the project's own copies are kept up", "[plugin-files]")
{
    Song song("app-plugin-files-off");
    song.machine.document->setSamples({.sources = [](const model::Project&, const fs::path&) {
        domain::projectSamples::Sources off;
        off.copy = false;
        return off;
    }});
    song.reopen(song.bundle);
    song.write("Samples/kick.wav", "a better kick by the same name");
    song.write("Samples/hat.wav", "hat");
    (void) song.choose(kDrums, 0, "Samples/kick.wav");
    (void) song.choose(kDrums, 1, "Samples/hat.wav");
    REQUIRE(song.machine.document->save());
    CHECK(song.read(song.copy("Samples/kick.wav")) == "a better kick by the same name");
    CHECK_FALSE(fs::exists(song.copy("Samples/hat.wav")));
    song.reopen(song.bundle);
    CHECK(song.heard(kDrums, 0) == "a better kick by the same name");
    CHECK(song.heard(kDrums, 1) == "hat"); // from the library
}

TEST_CASE("plug-in files: a file that is nowhere is named by the save, which keeps the rest", "[plugin-files]")
{
    Rig rig("app-plugin-files-missing");
    rig.write("Samples/kick.wav", "kick");
    rig.machine.makePlugin(kDrums, kFoundry);
    rig.settle();
    rig.pick(kDrums, 0, "Samples/kick.wav");
    rig.pick(kDrums, 1, "Samples/gone.wav");
    REQUIRE(rig.machine.document->saveAs(rig.machine.document->projectsDir() / "Song.sixteen"));
    CHECK(rig.machine.document->missingInLastSave() == Names {"gone.wav"});
    CHECK(rig.read(rig.copy("Samples/kick.wav")) == "kick");
}

TEST_CASE("plug-in files: the open project is renamed, and its plug-ins read their files from there", "[plugin-files]")
{
    Song song("app-plugin-files-rename");
    song.reopen(song.bundle);
    REQUIRE(song.instance(kDrums).setValue(1, 0.75)); // not saved
    const auto renamed = song.machine.document->projectsDir() / "Renamed.sixteen";
    fs::rename(song.bundle, renamed);
    fs::remove_all(song.stick / "Samples");
    song.machine.document->moved(renamed);
    song.settle();
    song.fixture(kDrums).reload(song.instance(kDrums).plugin());
    song.fixture(kKeys).reload(song.instance(kKeys).plugin());
    CHECK(song.heard(kDrums, 0) == "kick");
    CHECK(song.heard(kKeys) == "<region> sample=a.wav");
    CHECK(song.instance(kDrums).value(1) == Catch::Approx(0.75));
    REQUIRE(song.machine.document->save());
    CHECK(song.machine.document->missingInLastSave().empty());
}

TEST_CASE("plug-in files: a DriftOS package takes them to another machine", "[plugin-files][drift-package]")
{
    Song song("app-plugin-files-package");
    song.write("Samples/hat.wav", "hat"); // of the library only
    song.pick(kDrums, 1, "Samples/hat.wav");
    const auto saved = song.machine.package({SaveTarget::SaveAs, "Set"});
    INFO(saved.message);
    REQUIRE(saved.saved);
    CHECK_FALSE(fs::exists(song.copy("Samples/hat.wav"))); // the open project stays what it was
    const auto package = song.tmp.dir() / "Set.driftos";
    fs::rename(song.machine.document->projectsDir() / "Set.driftos", package);
    fs::remove_all(song.stick / "Samples");
    fs::remove_all(song.bundle);

    Machine other(song.tmp.dir() / "B", {});
    fs::copy_file(package, other.document->projectsDir() / "Set.driftos");
    CHECK(other.open("Set").empty());
    bool installed = false;
    other.source->installPlugins([&](bool ok, const std::string&) { installed = ok; });
    REQUIRE(installed);
    for (std::uint32_t i = 1; i < 10; ++i)
    {
        other.host->frame(100 * i, 0, -1);
        other.engine.engine().processBlock();
    }
    REQUIRE(other.host->tracks().live(0, kDrums));
    const auto heard = [&other](int track, std::uint32_t target) {
        const auto& instance = other.host->tracks().node(0, track)->instance();
        return std::string(static_cast<const FilesIntrospect*>(instance.extension(FILES_EXT_INTROSPECT))
                               ->heard(instance.plugin(), target));
    };
    CHECK(heard(kDrums, 0) == "kick");
    CHECK(heard(kDrums, 1) == "hat");
    CHECK(heard(kKeys, 0) == "<region> sample=a.wav");
    CHECK(fs::exists(other.document->bundle() / "plugin-files/shared/Samples/Piano/a.wav"));
}
#endif
