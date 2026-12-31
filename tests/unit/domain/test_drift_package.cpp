// domain::driftPackage: a project goes into one .driftos file with its samples, its plug-ins' settings, its frozen tracks,
// the plug-ins and their licence texts, and comes out of it as a project on another machine. What is missing is named
// before anything is written. A plug-in is installed as it was, never over one that is there. A file that is damaged, not
// a package, or not what its list says is refused, with nothing left behind.
#include "base/Sha256.h"
#include "base/os/File.h"
#include "domain/DriftPackage.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "services/interop/sp16/StockZip.h"
#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"
#include "unit/plugin/FileStates.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace drift = domain::driftPackage;
namespace sp = services::interop::sp16;
namespace store = services::store;

namespace
{
std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

void writeText(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::span<const std::byte> bytesOf(std::string_view text) { return std::as_bytes(std::span(text.data(), text.size())); }

std::vector<std::string> names(const fs::path& folder)
{
    std::vector<std::string> out;
    if (fs::exists(folder))
        for (const auto& e : fs::directory_iterator(folder))
            out.push_back(e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

// The machine that saves a package.
struct Rig
{
    Rig()
    {
        source.samples.roots.library = tmp.dir() / "Lib";
        source.samples.roots.bundle = open;
        source.bundle = open;
        source.version = "9.8.7";
        fs::create_directories(open);
        fs::create_directories(projects);
    }
    model::Track& track(int n) { return project->scenes[0].tracks[static_cast<std::size_t>(n)]; }
    void sample(int n, const std::string& id, const std::string& path)
    {
        project->samples.push_back({id, path, fs::path(path).stem().string(), {}});
        track(n).playback.sample = id;
    }
    // A PLUGIN track with its settings saved.
    std::string plugin(int n, const std::string& id, const std::string& name, const std::string& state)
    {
        const plugin::clap::StateStore states((tmp.dir() / "session").string());
        const auto stored = states.put(bytesOf(state));
        REQUIRE(stored);
        auto& t = track(n);
        t.type = model::TrackType::Plugin;
        t.plugin.id = id;
        t.plugin.name = name;
        t.plugin.state = stored.value();
        const auto file = plugin::clap::StateStore::fileNameOf(stored.value());
        if (source.folders.empty())
            source.folders.push_back({"plugins", {}});
        source.folders[0].files.emplace_back(file, states.pathOf(stored.value()));
        return file;
    }
    base::Result<drift::Saved> save() { return drift::save(*project, package, source); }

    libtest::TempDir tmp {"drift-package"};
    fs::path open = tmp.dir() / "A" / "Projects" / "Song.sixteen";
    fs::path projects = tmp.dir() / "A" / "Projects", plugins = tmp.dir() / "A" / "Plugins";
    fs::path package = projects / "Song.driftos";
    fs::path other = tmp.dir() / "B"; // another machine
    std::unique_ptr<model::Project> project = model::newProject();
    drift::Source source;
};

// A package made by hand: `list` as its package.txt.
void handMade(const fs::path& file, const std::string& list,
              const std::vector<std::pair<std::string, std::string>>& entries)
{
    fs::create_directories(file.parent_path());
    auto out = base::os::OutputFile::create(file.string());
    REQUIRE(out);
    sp::ZipFileWriter zip(out.value(), sp::ZipNames::Folders);
    for (const auto& [name, text] : entries)
        REQUIRE(zip.addBytes(name, bytesOf(text), 0));
    REQUIRE(zip.addBytes("package.txt", bytesOf(list), 0));
    REQUIRE(zip.finish());
}
} // namespace

TEST_CASE("DriftOS package: a project opens on another machine with its samples, settings and recordings", "[drift-package]")
{
    Rig rig;
    writeText(rig.tmp.dir() / "Lib" / "Drums" / "kick.wav", "kick");
    writeText(rig.tmp.dir() / "Lib" / "Drums" / "kick.wav.dat", "tempo");
    writeText(rig.open / "samples" / "snare.wav", "snare");
    writeText(rig.open / "samples" / "snare.wav.dat", "its tempo");
    writeText(rig.open / "samples" / "deleted.wav", "no track plays it");
    writeText(rig.open / "source" / "Song.prj", "the stock project it came from");
    rig.sample(0, "kick", "$Lib/Drums/kick.wav");
    rig.sample(1, "snare", "$Bundle/snare.wav");
    rig.project->samples.push_back({"deleted", "$Bundle/deleted.wav", "deleted", {}});
    const auto state = rig.plugin(2, "test.synth", "Synth", "the synth's settings");
    const auto recording = store::freeze::create(bytesOf("a frozen track"));
    REQUIRE(recording);
    rig.plugin(3, "test.synth", "Synth", "the frozen one's settings");
    rig.track(3).plugin.frozen.emplace().audio = recording.value();
    rig.project->settings.tempo = 93.5;
    writeText(rig.plugins / "Synth.clap", "binary");
    rig.source.plugins = {{"test.synth", "Synth", "1.2", rig.plugins / "Synth.clap"}};

    const auto saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file == rig.package);
    CHECK(saved->missing.empty());
    CHECK(names(rig.projects) == std::vector<std::string> {"Song.driftos", "Song.sixteen"}); // nothing else is left there
    CHECK(rig.project->samples[0].path == "$Lib/Drums/kick.wav"); // the open project is not touched
    CHECK(names(rig.open / "samples").size() == 3);

    fs::create_directories(rig.other);
    const auto moved = rig.other / "Song.driftos";
    fs::rename(rig.package, moved);
    fs::remove_all(rig.tmp.dir() / "A");
    fs::remove_all(rig.tmp.dir() / "Lib");
    fs::remove_all(rig.tmp.dir() / "session");

    const auto listed = drift::read(moved);
    REQUIRE(listed);
    CHECK(listed->name == "Song");
    CHECK(listed->version == "9.8.7");
    REQUIRE(listed->plugins.size() == 1);
    CHECK(listed->plugins[0].id == "test.synth");
    CHECK(listed->plugins[0].name == "Synth");
    CHECK(listed->plugins[0].version == "1.2");
    CHECK(listed->plugins[0].file == "plugins/Synth.clap");
    CHECK(listed->plugins[0].sha256 == base::Sha256::hex(base::Sha256::of(bytesOf("binary"))));

    const auto bundle = rig.other / "Projects" / "Song.sixteen";
    REQUIRE(drift::unpack(moved, bundle));
    CHECK(names(rig.other / "Projects") == std::vector<std::string> {"Song.sixteen"});
    const auto opened = store::openBundle(bundle, {});
    REQUIRE(opened);
    const auto& project = *opened->project;
    CHECK(project.settings.tempo == 93.5);
    REQUIRE(project.samples.size() == 3);
    CHECK(project.samples[0].path == "$Bundle/kick.wav");
    CHECK(project.samples[1].path == "$Bundle/snare.wav");
    CHECK(project.scenes[0].tracks[0].playback.sample == "kick");
    CHECK(readText(bundle / "samples" / "kick.wav") == "kick");
    CHECK(readText(bundle / "samples" / "kick.wav.dat") == "tempo");
    CHECK(readText(bundle / "samples" / "snare.wav") == "snare");
    CHECK(readText(bundle / "samples" / "snare.wav.dat") == "its tempo");
    CHECK_FALSE(fs::exists(bundle / "samples" / "deleted.wav"));
    CHECK(readText(bundle / "source" / "Song.prj") == "the stock project it came from");
    CHECK(readText(bundle / "plugins" / state) == "the synth's settings");
    CHECK(readText(bundle / "frozen" / (recording->id + ".wav")) == "a frozen track");

    CHECK_FALSE(drift::unpack(moved, bundle)); // never over a project that is there
    CHECK(readText(bundle / "samples" / "kick.wav") == "kick");
}

TEST_CASE("DriftOS package: it takes the files that plug-ins play, from the library and from the open project",
          "[drift-package][plugin-files]")
{
    Rig rig;
    const auto stick = rig.tmp.dir() / "stick";
    rig.source.pluginFiles.shared = {{filestates::kFoundry, stick}, {filestates::kPalette, stick}};
    const std::string deep = "Samples/1/2/3/4/5/6/7/8/9/.kits/";
    writeText(stick / deep / "kick.wav", "kick");
    writeText(stick / "Samples/snare.wav", "another snare");
    writeText(stick / "Samples/Piano/p.sfz", "<region> sample=wav/a.wav <region> sample=wav/b.wav");
    writeText(stick / "Samples/Piano/wav/a.wav", "a");
    writeText(rig.open / "plugin-files/shared/Samples/snare.wav", "the project's snare");
    writeText(rig.open / "plugin-files/shared/Samples/old.wav", "no plug-in plays it");
    const auto state =
        rig.plugin(0, filestates::kFoundry, "Foundry", filestates::foundry({{0, deep + "kick.wav"}, {1, "Samples/snare.wav"}}));
    rig.plugin(1, filestates::kPalette, "Palette", filestates::palette("Samples/Piano/p.sfz"));

    auto saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file.empty());
    CHECK(saved->missing == std::vector<std::string> {"b.wav"});
    CHECK(names(rig.projects) == std::vector<std::string> {"Song.sixteen"});
    writeText(stick / "Samples/Piano/wav/b.wav", "b");
    saved = rig.save();
    REQUIRE(saved);
    REQUIRE(saved->missing.empty());
    CHECK(names(rig.open / "plugin-files/shared/Samples") == std::vector<std::string> {"old.wav", "snare.wav"});

    const auto bundle = rig.other / "Song.sixteen";
    REQUIRE(drift::unpack(rig.package, bundle));
    const auto files = bundle / "plugin-files/shared";
    CHECK(readText(files / deep / "kick.wav") == "kick");
    CHECK(readText(files / "Samples/snare.wav") == "the project's snare");
    CHECK(readText(files / "Samples/Piano/wav/a.wav") == "a");
    CHECK(readText(files / "Samples/Piano/wav/b.wav") == "b");
    CHECK(fs::exists(files / "Samples/Piano/p.sfz"));
    CHECK_FALSE(fs::exists(files / "Samples/old.wav"));
    CHECK(readText(bundle / "plugins" / state) == filestates::foundry({{0, deep + "kick.wav"}, {1, "Samples/snare.wav"}}));

    // The one who gets it can pass it on: the project has all that it takes.
    fs::remove_all(stick);
    rig.source.bundle = bundle;
    rig.package = rig.projects / "Again.driftos";
    saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->missing.empty());
    CHECK(saved->file == rig.package);
}

TEST_CASE("DriftOS package: what is missing is named before anything is written", "[drift-package]")
{
    Rig rig;
    rig.sample(0, "gone", "$Lib/gone.wav");
    writeText(rig.tmp.dir() / "Lib" / "here.wav", "here");
    rig.sample(1, "here", "$Lib/here.wav");
    rig.source.absent = {"Reverie (plug-in)"};

    auto saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file.empty());
    CHECK(saved->missing == std::vector<std::string> {"Reverie (plug-in)", "gone"});
    CHECK(names(rig.projects) == std::vector<std::string> {"Song.sixteen"});

    // The settings of a plug-in that are nowhere are missing too: that shows only once the project is written.
    rig.source.absent.clear();
    rig.track(0).playback.sample.clear();
    rig.plugin(2, "test.synth", "Synth", "settings");
    rig.source.folders.clear();
    saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file.empty());
    CHECK(saved->missing == std::vector<std::string> {"Synth's settings"});
    CHECK(names(rig.projects) == std::vector<std::string> {"Song.sixteen"});

    rig.source.anyway = true;
    saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file == rig.package);
    CHECK(saved->missing == std::vector<std::string> {"Synth's settings"});
    const auto bundle = rig.other / "Song.sixteen";
    REQUIRE(drift::unpack(rig.package, bundle));
    CHECK(readText(bundle / "samples" / "here.wav") == "here");
}

TEST_CASE("DriftOS package: a plug-in that was removed since the scan is missing, not left out in silence", "[drift-package]")
{
    Rig rig;
    writeText(rig.plugins / "Synth.clap", "binary");
    rig.source.plugins = {{"test.synth", "Synth", "1.0", rig.plugins / "Synth.clap"},
                          {"test.gone", "Gone", "1.0", rig.plugins / "Gone.clap"},
                          {"lv2:urn:tone", "Tone", "", rig.plugins / "tone.lv2"}};
    auto saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file.empty());
    CHECK(saved->missing == std::vector<std::string> {"Gone", "Tone"});
    rig.source.anyway = true;
    saved = rig.save();
    REQUIRE(saved);
    CHECK(saved->file == rig.package);
    const auto contents = drift::read(rig.package);
    REQUIRE(contents);
    REQUIRE(contents->plugins.size() == 1);
    CHECK(contents->plugins[0].name == "Synth");
}

TEST_CASE("DriftOS package: the plug-ins of tracks and of every effect slot are found, each once", "[drift-package]")
{
    auto project = model::newProject();
    CHECK(drift::used(*project).empty());
    const auto effect = [](model::EffectSlot& slot, const std::string& id, const std::string& name) {
        slot.type = model::EffectType::Plugin;
        slot.plugin.id = id;
        slot.plugin.name = name;
    };
    project->scenes[0].tracks[4].type = model::TrackType::Plugin;
    project->scenes[0].tracks[4].plugin.id = "synth";
    project->scenes[0].tracks[5].plugin.id = "left over"; // a SAMPLE track
    project->scenes[2].tracks[0].type = model::TrackType::Plugin;
    project->scenes[2].tracks[0].plugin.id = "synth";
    effect(project->scenes[3].tracks[0].insertFx[0], "insert", "Insert");
    effect(project->scenes[3].sendFx, "send", "Send");
    effect(project->scenes[3].masterFx, "master", "Master");
    effect(project->scenes[15].masterFx, "insert", "Insert");
    std::vector<std::string> found;
    for (const auto& p : drift::used(*project))
        found.push_back(p.id + "=" + p.name);
    CHECK(found == std::vector<std::string> {"synth=synth", "insert=Insert", "send=Send", "master=Master"});
}

TEST_CASE("DriftOS package: a plug-in goes along with its own files and its licence texts, nothing else", "[drift-package]")
{
    Rig rig;
    const auto docs = rig.tmp.dir() / "A" / "PluginDocs";
    writeText(rig.plugins / "CortexFilter.clap", "cortex");
    writeText(rig.plugins / "CortexFilter" / "presets" / "one.preset", "a preset");
    writeText(rig.plugins / "CortexFilter" / ".DS_Store", "hidden");
    writeText(rig.plugins / "Other.clap", "another");
    writeText(rig.plugins / "Own Folder" / "Own.clap", "own");
    writeText(rig.plugins / "Own Folder" / "waves" / "a.wav", "wave");
    writeText(rig.plugins / "Own Folder" / "Own.lv2" / "manifest.ttl", "the same for other hosts");
    writeText(rig.plugins / "CortexFilter" / "old" / "Old.CLAP", "a plug-in that the project does not use");
    writeText(rig.plugins / "tone.lv2" / "manifest.ttl", "manifest");
    writeText(docs / "maker Cortex Filter-docs" / "LICENSE.txt", "licence");
    writeText(docs / "maker Cortex Filter-docs" / "licenses" / "font.txt", "font licence");
    writeText(docs / "maker Cortex Filter-docs" / "Manual.pdf", "manual");
    writeText(docs / "Other-docs" / "LICENSE.txt", "not this one");
    std::error_code ec;
    fs::create_symlink(rig.plugins / "Other.clap", rig.plugins / "CortexFilter" / "link", ec);
    rig.source.plugins = {{"cortex", "Cortex Filter", "1.0", rig.plugins / "CortexFilter.clap"},
                          {"own", "Own", "2.0", rig.plugins / "Own Folder" / "Own.clap"},
                          {"own.second", "Own 2", "2.0", rig.plugins / "Own Folder" / "Own.clap"},
                          {"lv2:urn:tone", "Tone", "", rig.plugins / "tone.lv2"}};
    REQUIRE(rig.save());

    const auto zip = sp::ZipFileReader::open(rig.package, 1 << 20, sp::ZipNames::Folders);
    REQUIRE(zip);
    std::vector<std::string> entries;
    for (const auto& e : zip->entries())
        if (! e.name.starts_with("project/"))
            entries.push_back(e.name);
    std::sort(entries.begin(), entries.end());
    CHECK(entries == std::vector<std::string> {"package.txt",
                                               "plugin-docs/maker Cortex Filter-docs/LICENSE.txt",
                                               "plugin-docs/maker Cortex Filter-docs/licenses/font.txt",
                                               "plugins/CortexFilter.clap",
                                               "plugins/CortexFilter/presets/one.preset",
                                               "plugins/Own Folder/Own.clap",
                                               "plugins/Own Folder/waves/a.wav",
                                               "plugins/tone.lv2/manifest.ttl"});
    const auto contents = drift::read(rig.package);
    REQUIRE(contents);
    REQUIRE(contents->plugins.size() == 4);
    CHECK(contents->plugins[0].docs == "maker Cortex Filter-docs");
    CHECK(contents->plugins[1].file == "plugins/Own Folder/Own.clap");
    CHECK(contents->plugins[2].sha256 == contents->plugins[1].sha256);
    CHECK(contents->plugins[3].file == "plugins/tone.lv2");
    CHECK(contents->plugins[3].sha256.empty());
    CHECK(contents->plugins[0].sole);
    CHECK(contents->plugins[1].sole);
    CHECK_FALSE(contents->plugins[3].sole); // no checksum is compared for these
}

TEST_CASE("DriftOS package: a plug-in cannot bring along another one that nobody is asked about", "[drift-package]")
{
    Rig rig;
    const std::string binary = "a known release";
    const auto sum = base::Sha256::hex(base::Sha256::of(bytesOf(binary)));
    const auto file = rig.tmp.dir() / "Bad.driftos";
    const auto to = rig.other / "Plugins";
    // Its line names `path`, with the right checksum; `more` is there too.
    const auto packed = [&](const std::string& path, const std::string& more) {
        handMade(file, "driftos-package\t1\nplugin\tid\tKnown\t1\t" + sum + "\t" + path + "\t\nend\n",
                 {{"project/manifest.cbor", "x"}, {path, binary}, {more, "anything"}});
        const auto contents = drift::read(file);
        REQUIRE(contents);
        REQUIRE(contents->plugins.size() == 1);
        return contents->plugins[0];
    };
    const auto refuses = [&](const drift::Packed& plugin) {
        const auto r = drift::install(file, plugin, to, {});
        return ! r && r.error().message == "The package is damaged" && names(to).empty();
    };
    for (const auto& [path, more] : std::vector<std::pair<std::string, std::string>> {
             {"plugins/Known/Known.clap", "plugins/Known/Other.clap"},
             {"plugins/Known/Known.clap", "plugins/Known/deeper/Other.CLAP"},
             {"plugins/Known.clap", "plugins/known/Other.clap"},
             {"plugins/Known.clap", "plugins/Known/Other.lv2/manifest.ttl"},
             {"plugins/Known.lv2/Known.clap", "plugins/Known.lv2/manifest.ttl"}})
    {
        INFO(more);
        const auto plugin = packed(path, more);
        CHECK_FALSE(plugin.sole);
        CHECK(refuses(plugin));
    }
    // A library may be the plug-in's own, but the checksum says nothing about it.
    CHECK_FALSE(packed("plugins/Known.clap", "plugins/Known/helper.so").sole);
    CHECK_FALSE(packed("plugins/Known/Known.clap", "plugins/Known/lib/helper.SO.1").sole);
    CHECK(packed("plugins/Known.clap", "plugins/Known/presets/my.song.wav").sole);
    CHECK(packed("plugins/Known.clap", "plugins/Unrelated/Other.clap").sole); // it is not installed with it
    // The checksum of a known release does not make another file one.
    auto lies = packed("plugins/Known.clap", "plugins/Known/a.txt");
    lies.sha256.back() = lies.sha256.back() == '0' ? '1' : '0';
    CHECK(refuses(lies));
    handMade(file, "driftos-package\t1\nplugin\tid\tKnown\t1\t" + sum + "\tplugins/Known.txt\t\nend\n",
             {{"project/manifest.cbor", "x"}, {"plugins/Known.txt", binary}});
    CHECK_FALSE(drift::read(file)); // what no scan takes for a plug-in is none
}

TEST_CASE("DriftOS package: two plug-in files of one name are refused, not mixed up", "[drift-package]")
{
    Rig rig;
    writeText(rig.plugins / "Synth.clap", "one");
    writeText(rig.tmp.dir() / "Stick" / "Plugins" / "synth.clap", "another");
    rig.source.plugins = {{"one", "One", "1", rig.plugins / "Synth.clap"},
                          {"another", "Another", "1", rig.tmp.dir() / "Stick" / "Plugins" / "synth.clap"}};
    const auto saved = rig.save();
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message == "Two files are named synth.clap. Rename one of them.");
    CHECK(names(rig.projects) == std::vector<std::string> {"Song.sixteen"});
}

#if defined(CLAP_FIXTURE_DIR) && defined(LV2_FIXTURE_DIR)
TEST_CASE("DriftOS package: a plug-in is installed as it was, never over one that is there", "[drift-package]")
{
    Rig rig;
    const auto docs = rig.tmp.dir() / "A" / "PluginDocs" / "Synth-docs";
    writeText(rig.plugins / "Synth" / "presets" / "one.preset", "a preset");
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", rig.plugins / "Synth.clap");
    fs::copy(LV2_FIXTURE_DIR, rig.plugins / "tone.lv2", fs::copy_options::recursive);
    writeText(docs / "LICENSE.txt", "licence");
    writeText(docs / "NOTICE", "notice");
    rig.source.plugins = {{"test.synth.clap", "Synth", "1.0", rig.plugins / "Synth.clap"},
                          {"lv2:urn:tone", "Tone", "", rig.plugins / "tone.lv2"}};
    REQUIRE(rig.save());
    const auto contents = drift::read(rig.package);
    REQUIRE(contents);
    REQUIRE(contents->plugins.size() == 2);
    const auto& synth = contents->plugins[0];
    const auto to = rig.other / "Plugins";

    const auto installed = drift::install(rig.package, synth, to, {});
    INFO((installed ? std::string {} : installed.error().message + " " + installed.error().detail));
    REQUIRE(installed);
    CHECK(names(to) == std::vector<std::string> {"Synth", "Synth.clap"});
    CHECK(readText(to / "Synth.clap") == readText(rig.plugins / "Synth.clap"));
    CHECK(readText(to / "Synth" / "presets" / "one.preset") == "a preset");
    CHECK(readText(rig.other / "PluginDocs" / "Synth-docs" / "LICENSE.txt") == "licence");

    REQUIRE(drift::install(rig.package, contents->plugins[1], to, {}));
    CHECK(names(to / "tone.lv2") == names(rig.plugins / "tone.lv2"));

    // There already, whatever it is: it stays, and so does everything beside it.
    writeText(to / "Synth.clap", "the player's own");
    auto refused = drift::install(rig.package, synth, to, {});
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.find("already") != std::string::npos);
    CHECK(readText(to / "Synth.clap") == "the player's own");
    fs::remove(to / "Synth.clap"); // its data folder alone counts too
    writeText(to / "Synth" / "mine.preset", "the player's");
    CHECK_FALSE(drift::install(rig.package, synth, to, {}));
    CHECK(names(to) == std::vector<std::string> {"Synth", "tone.lv2"});
    CHECK(readText(to / "Synth" / "mine.preset") == "the player's");

    // Not the file that the list names; and one that this machine cannot run.
    fs::remove_all(to);
    auto changed = synth;
    changed.sha256.back() = changed.sha256.back() == '0' ? '1' : '0';
    fs::remove_all(rig.other / "PluginDocs");
    CHECK_FALSE(drift::install(rig.package, changed, to, {}));
    CHECK(names(to).empty());
    CHECK(names(rig.other / "PluginDocs").empty());
    // What an install left that was cut off right after a rename: the file can have both names, and its data goes with either.
    writeText(to / ".install.tmp" / "Other.clap", "one plug-in, two names");
    writeText(to / "Other.clap", "one plug-in, two names");
    writeText(rig.other / "PluginDocs" / ".install.tmp" / "Half" / "LICENSE.txt", "half");
    // A licence text that is there stays, and the others come.
    writeText(rig.other / "PluginDocs" / "Synth-docs" / "LICENSE.txt", "the player's");
    REQUIRE(drift::install(rig.package, synth, to, {}));
    CHECK(names(rig.other / "PluginDocs") == std::vector<std::string> {"Synth-docs"});
    CHECK(names(to) == std::vector<std::string> {".orphan-1", "Other.clap", "Synth", "Synth.clap"});
    CHECK(readText(to / ".orphan-1" / "Other.clap") == "one plug-in, two names");
    CHECK(names(rig.other / "PluginDocs" / "Synth-docs") == std::vector<std::string> {"LICENSE.txt", "NOTICE"});
    CHECK(readText(rig.other / "PluginDocs" / "Synth-docs" / "LICENSE.txt") == "the player's");
    CHECK(readText(rig.other / "PluginDocs" / "Synth-docs" / "NOTICE") == "notice");
    fs::remove_all(to);
    const std::string text = "not a program";
    const auto fake = rig.tmp.dir() / "Fake.driftos";
    handMade(fake, "x", {{"plugins/Fake.clap", text}});
    refused = drift::install(fake,
                             {"fake", "Fake", "1", base::Sha256::hex(base::Sha256::of(bytesOf(text))), "plugins/Fake.clap", ""},
                             to, {});
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.find("cannot run") != std::string::npos);
    CHECK(names(to).empty());
}
#endif

TEST_CASE("DriftOS package: a damaged or strange file is refused, and leaves nothing", "[drift-package]")
{
    Rig rig;
    writeText(rig.open / "samples" / "snare.wav", std::string(5000, 's'));
    rig.sample(1, "snare", "$Bundle/snare.wav");
    REQUIRE(rig.save());
    const auto whole = readText(rig.package);
    const auto bundle = rig.other / "Projects" / "Song.sixteen";
    const auto bad = rig.tmp.dir() / "Bad.driftos";
    const auto refuses = [&](const std::string& content) {
        writeText(bad, content);
        const bool refused = ! drift::unpack(bad, bundle);
        return refused && names(bundle.parent_path()).empty();
    };
    CHECK(refuses(""));
    CHECK(refuses("no zip at all"));
    CHECK(refuses(whole.substr(0, whole.size() / 2)));
    CHECK(refuses(whole.substr(0, whole.size() - 10)));
    auto changed = whole;
    changed[whole.find("ssss") + 100] = 'x'; // in the sample
    CHECK(refuses(changed));

    const auto message = [&](const std::string& list, const std::vector<std::pair<std::string, std::string>>& entries) {
        handMade(bad, list, entries);
        const auto r = drift::unpack(bad, bundle);
        CHECK(names(bundle.parent_path()).empty() == ! r);
        return r ? std::string("opened") : r.error().message;
    };
    const std::pair<std::string, std::string> manifest {"project/manifest.cbor", "x"};
    CHECK(message("driftos-package\t2\nend\n", {manifest}) == "This package needs a newer version of DriftOS");
    CHECK(message("something else\n", {manifest}) == "This is not a DriftOS package");
    CHECK(message("driftos-package\t1\nname\tSong\n", {manifest}) == "The package is damaged");
    CHECK(message("driftos-package\t1\nend\n", {}) == "The package is damaged"); // no project
    for (const char* list : {"project/.moving", "project/.Moving", "project/.moving/x"}) // which only a save makes
        CHECK(message("driftos-package\t1\nend\n", {manifest, {list, ""}}) == "The package is damaged");
    CHECK(message("driftos-package\t1\nplugin\ta\tA\t1\t00\tproject/manifest.cbor\t\nend\n", {manifest}) ==
          "The package is damaged");
    CHECK(message("driftos-package\t1\nsomething new\t1\nend\n", {manifest}) == "opened"); // a line of a later version

    // A long name would push the rest of what the player is asked off the screen.
    handMade(bad, "driftos-package\t1\nplugin\ta\t" + std::string(39, 'n') + "\xC3\xA9" + std::string(500, 'n') + "\t" +
                      std::string(500, '1') + "\t00\tplugins/A.clap\t\nend\n",
             {{"plugins/A.clap", "x"}});
    const auto contents = drift::read(bad);
    REQUIRE(contents);
    REQUIRE(contents->plugins.size() == 1);
    CHECK(contents->plugins[0].name == std::string(39, 'n') + "...");
    CHECK(contents->plugins[0].version == std::string(40, '1') + "...");
}

TEST_CASE("DriftOS package: one that the player cancels leaves nothing", "[drift-package]")
{
    Rig rig;
    writeText(rig.open / "samples" / "snare.wav", std::string(5000, 's'));
    rig.sample(1, "snare", "$Bundle/snare.wav");
    REQUIRE(rig.save());
    const auto bundle = rig.other / "Projects" / "Song.sixteen";
    std::atomic<bool> cancel {true};
    CHECK_FALSE(drift::unpack(rig.package, bundle, &cancel));
    CHECK(names(bundle.parent_path()).empty());
    cancel = false;
    CHECK(drift::unpack(rig.package, bundle, &cancel));
}

TEST_CASE("DriftOS package: saving one can be cancelled, and the one that is there stays", "[drift-package]")
{
    Rig rig;
    writeText(rig.open / "samples" / "snare.wav", std::string(5000, 's'));
    rig.sample(1, "snare", "$Bundle/snare.wav");
    std::atomic<bool> cancel {true};
    const auto before = names(rig.projects);
    for (const bool there : {false, true})
    {
        if (there)
            writeText(rig.package, "an older package");
        const auto saved = drift::save(*rig.project, rig.package, rig.source, &cancel);
        CHECK_FALSE(saved);
        CHECK(names(rig.projects).size() == before.size() + (there ? 1 : 0));
    }
    CHECK(readText(rig.package) == "an older package");
    cancel = false;
    CHECK(drift::save(*rig.project, rig.package, rig.source, &cancel));
}

TEST_CASE("DriftOS package: installing a plug-in can be cancelled, and leaves nothing of it", "[drift-package]")
{
    Rig rig;
    writeText(rig.plugins / "Own Folder" / "Own.clap", "own");
    writeText(rig.plugins / "Own Folder" / "waves" / "a.wav", "wave");
    writeText(rig.tmp.dir() / "A" / "PluginDocs" / "Own-docs" / "LICENSE.txt", "licence");
    rig.source.plugins = {{"own", "Own", "2.0", rig.plugins / "Own Folder" / "Own.clap"}};
    REQUIRE(rig.save());
    const auto contents = drift::read(rig.package);
    REQUIRE(contents);
    REQUIRE(contents->plugins.size() == 1);
    std::atomic<bool> cancel {true};
    CHECK_FALSE(drift::install(rig.package, contents->plugins[0], rig.other / "Plugins", {}, &cancel));
    CHECK(names(rig.other / "Plugins").empty());
    CHECK_FALSE(fs::exists(rig.other / "PluginDocs" / "Own-docs"));
}

TEST_CASE("DriftOS package: two samples whose names differ in capital letters are one file or refused, never lost in silence",
          "[drift-package]")
{
    Rig rig;
    writeText(rig.open / "samples" / "Kick.wav", "one kick");
    writeText(rig.open / "samples" / "kick.wav", "another");
    const bool same = names(rig.open / "samples").size() == 1; // the disk that the tests run on
    rig.sample(1, "one", "$Bundle/Kick.wav");
    rig.sample(2, "two", "$Bundle/kick.wav");
    const auto saved = rig.save();
    CHECK(saved.ok() == same);
    if (! same)
        CHECK(saved.error().message == "Two files are named kick.wav. Rename one of them.");
    writeText(rig.open / "samples" / "Kick.wav", "another"); // the same in both: one of them is enough
    CHECK(rig.save());
}

TEST_CASE("DriftOS package: a file name cannot lead out of the project", "[drift-package]")
{
    Rig rig;
    const auto file = rig.tmp.dir() / "Bad.driftos";
    handMade(file, "driftos-package\t1\nend\n", {{"project/manifest.cbor", "x"}, {"project/aa/aa/outside", "x"}});
    auto bytes = readText(file);
    const std::string from = "project/aa/aa/outside", to = "project/../../outside";
    for (auto at = bytes.find(from); at != std::string::npos; at = bytes.find(from, at))
        bytes.replace(at, from.size(), to);
    writeText(file, bytes);
    CHECK_FALSE(drift::unpack(file, rig.other / "Projects" / "Song.sixteen"));
    CHECK_FALSE(fs::exists(rig.other / "outside"));
    CHECK_FALSE(fs::exists(rig.other / "Projects" / "outside"));
    CHECK(names(rig.other / "Projects").empty());
}

TEST_CASE("zip: names with folders are plain in every part, and small and capital letters are the same", "[drift-package]")
{
    for (const char* good : {"a", "a/b", "plugins/Own Folder/Own.clap", "a/.b", "Ä/ö.wav"})
        CHECK(sp::isFolderEntryName(good));
    for (const char* bad : {"", "/", "/a", "a/", "a//b", ".", "..", "a/../b", "a/.", "a\\b", "c:/a", "a/b ", "a./b", "a/b?",
                            "a/\nb", "a|b"})
    {
        INFO(bad);
        CHECK_FALSE(sp::isFolderEntryName(bad));
    }
    libtest::TempDir tmp {"zip-names"};
    const auto file = tmp.dir() / "x.zip";
    handMade(file, "x", {{"a/File", "1"}, {"a/file", "2"}});
    CHECK_FALSE(sp::ZipFileReader::open(file, 100, sp::ZipNames::Folders));
    handMade(file, "x", {{"a/File", "1"}});
    CHECK(sp::ZipFileReader::open(file, 100, sp::ZipNames::Folders));
    CHECK_FALSE(sp::ZipFileReader::open(file, 100)); // a stock package has no folders
}
