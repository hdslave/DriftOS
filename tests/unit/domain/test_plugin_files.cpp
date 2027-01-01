// COPY SAMPLES INTO PROJECT for what plug-ins play (domain/PluginFiles.h): the WAVs of Foundry's drums and Palette's
// SoundFont or SFZ instrument go into the project's plugin-files/ folder; the project's own copies stay, unless the player
// picked another file; an instrument is there as a whole or not at all; and what is missing is named.
#include "domain/PluginFiles.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "services/library/SfzFiles.h"
#include "services/store/Pace.h"
#include "unit/plugin/FileStates.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using domain::pluginFiles::Collected;
using domain::pluginFiles::Sources;
using plugin::clap::NamedFileStamp;
using namespace filestates;
using Names = std::vector<std::string>;

namespace
{
struct Rig
{
    Rig()
    {
        sources.shared = {{kFoundry, stick}, {kPalette, stick}};
        fs::create_directories(staging);
    }
    static void write(const fs::path& file, const std::string& content)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << content;
    }
    // A PLUGIN track with this state.
    void plugin(int n, const char* id, const std::string& state)
    {
        const plugin::clap::StateStore store((tmp.dir() / "session").string());
        const auto stored = store.put(bytes(state));
        REQUIRE(stored);
        auto& track = project->scenes[static_cast<std::size_t>(n / 16)].tracks[static_cast<std::size_t>(n % 16)];
        track.type = model::TrackType::Plugin;
        track.plugin.id = id;
        track.plugin.state = stored.value();
        states.files.emplace_back(plugin::clap::StateStore::fileNameOf(stored.value()), store.pathOf(stored.value()));
    }
    void picks(const std::string& name, const fs::path& file)
    {
        const auto stamp = NamedFileStamp::of(file);
        REQUIRE(stamp);
        sources.picked[name] = {file, *stamp};
    }
    Collected run(const std::atomic<bool>* stop = nullptr, std::chrono::seconds grace = std::chrono::seconds(120)) const
    {
        return domain::pluginFiles::collect(*project, states, sources, staging, kept, stop, grace);
    }
    std::map<fs::path, fs::path> played() const
    {
        return domain::pluginFiles::played(*project, states, sources, staging).files;
    }
    // What a bundle's plugin-files/ has.
    std::map<std::string, std::string> copies() const
    {
        std::map<std::string, std::string> out;
        const auto folder = staging / "plugin-files";
        if (fs::exists(folder))
            for (const auto& e : fs::recursive_directory_iterator(folder))
                if (e.is_regular_file())
                {
                    std::stringstream s;
                    s << std::ifstream(e.path(), std::ios::binary).rdbuf();
                    out[e.path().lexically_relative(folder).generic_string()] = s.str();
                }
        return out;
    }

    libtest::TempDir tmp {"plugin-files"};
    fs::path stick = tmp.dir() / "stick", staging = tmp.dir() / "Song.sixteen.tmp", kept {};
    services::store::Folder states {"plugins", {}};
    Sources sources;
    std::unique_ptr<model::Project> project = model::newProject();
};
using Copies = std::map<std::string, std::string>;
} // namespace

TEST_CASE("plug-in files: the WAVs of Foundry and Palette's SoundFont are copied, each once", "[plugin-files]")
{
    Rig rig;
    const auto other = rig.tmp.dir() / "usb2" / "snare.wav";
    rig.write(rig.stick / "Samples/Drums/kick.wav", "kick");
    rig.write(rig.stick / "Samples/Drums/not used.wav", "no drum plays it");
    rig.write(rig.stick / "Samples/Keys/Grand.sf2", "grand");
    rig.write(other, "snare");
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(1000);
    fs::last_write_time(other, old);
    rig.plugin(0, kFoundry, foundry({{0, "Samples/Drums/kick.wav"}, {1, other.string()}}));
    rig.plugin(17, kFoundry, foundry({{4, "Samples/Drums/kick.wav"}}));
    rig.plugin(2, kPalette, palette("Samples/Keys/Grand.sf2"));
    rig.plugin(3, kPalette, palette(""));
    rig.plugin(4, "test.synth", palette("Samples/Drums/not used.wav"));
    const auto played = rig.played();
    CHECK(played.size() == 3);
    CHECK(played.at("plugin-files/shared/Samples/Drums/kick.wav") == rig.stick / "Samples/Drums/kick.wav");
    CHECK(played.at("plugin-files/other" + other.string()) == other);
    CHECK(rig.copies().empty());
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(out.noRoom == 0);
    CHECK(rig.copies() == Copies {{"shared/Samples/Drums/kick.wav", "kick"},
                                  {"shared/Samples/Keys/Grand.sf2", "grand"},
                                  {"other" + other.string(), "snare"}});
    CHECK(rig.played().at("plugin-files/shared/Samples/Drums/kick.wav") ==
          rig.staging / "plugin-files/shared/Samples/Drums/kick.wav");
    const auto copy = NamedFileStamp::of(rig.staging / ("plugin-files/other" + other.string()));
    REQUIRE(copy);
    CHECK(copy->same({5, old}));
}

TEST_CASE("plug-in files: those of a track that is no PLUGIN track any more, and of an unused effect, stay out",
          "[plugin-files]")
{
    Rig rig;
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    auto& track = rig.project->scenes[0].tracks[0];
    track.type = model::TrackType::Sample;
    (void) rig.run();
    CHECK(rig.copies().empty());
    auto& slot = rig.project->scenes[3].masterFx;
    slot.plugin.id = kFoundry;
    slot.plugin.state = track.plugin.state;
    (void) rig.run();
    CHECK(rig.copies().empty());
    slot.type = model::EffectType::Plugin;
    (void) rig.run();
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "kick"}});
}

TEST_CASE("plug-in files: an SFZ instrument goes with its samples and parts", "[plugin-files]")
{
    Rig rig;
    const auto folder = rig.stick / "Samples/Piano";
    rig.write(folder / "Piano.sfz", "<control> default_path=wav/ <group> #include \"parts/low.sfz\"\n<region> sample=high.wav");
    rig.write(folder / "parts/low.sfz", "<region> sample=../../Shared/low.wav\n");
    rig.write(folder / "wav/high.wav", "high");
    rig.write(rig.stick / "Samples/Piano/wav/../../Shared/low.wav", "low, not where the instrument says");
    rig.write(rig.stick / "Samples/Shared/low.wav", "low");
    rig.plugin(0, kPalette, palette("Samples/Piano/Piano.sfz"));
    const auto out = rig.run();
    CHECK(out.missing.empty());
    const auto copies = rig.copies();
    CHECK(copies.size() == 4);
    CHECK(copies.at("shared/Samples/Shared/low.wav") == "low");
    CHECK(copies.at("shared/Samples/Piano/wav/high.wav") == "high");
    CHECK(copies.contains("shared/Samples/Piano/Piano.sfz"));
    CHECK(copies.contains("shared/Samples/Piano/parts/low.sfz"));
}

TEST_CASE("plug-in files: an instrument with a file that is nowhere is named with it, and copied with the rest",
          "[plugin-files]")
{
    Rig rig;
    const auto folder = rig.stick / "Samples/Piano";
    rig.write(folder / "Piano.sfz", "<region> sample=a.wav <region> sample=gone.wav");
    rig.write(folder / "a.wav", "a");
    rig.plugin(0, kPalette, palette("Samples/Piano/Piano.sfz"));
    rig.plugin(1, kFoundry, foundry({{0, "Samples/none.wav"}, {1, "/nowhere/none.wav"}}));
    CHECK(domain::pluginFiles::played(*rig.project, rig.states, rig.sources, {}).missing == Names {"gone.wav", "none.wav"});
    CHECK(rig.copies().empty());
    CHECK(rig.run().missing == Names {"gone.wav", "none.wav"});
    CHECK(rig.copies().contains("shared/Samples/Piano/a.wav"));
}

TEST_CASE("plug-in files: the project's copies stay as they are, also when the library has others or none",
          "[plugin-files]")
{
    Rig rig;
    const bool gone = GENERATE(true, false);
    rig.write(rig.staging / "plugin-files/shared/Samples/kick.wav", "of the project");
    rig.write(rig.staging / "plugin-files/shared/Samples/Kit/k.sfz", "<region> sample=a.wav");
    rig.write(rig.staging / "plugin-files/shared/Samples/Kit/a.wav", "of the project");
    if (! gone)
    {
        rig.write(rig.stick / "Samples/kick.wav", "another kick");
        rig.write(rig.stick / "Samples/Kit/k.sfz", "<region> sample=b.wav");
        rig.write(rig.stick / "Samples/Kit/b.wav", "b");
    }
    const auto before = rig.copies();
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.plugin(1, kPalette, palette("Samples/Kit/k.sfz"));
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(rig.played().size() == 3);
    CHECK(rig.copies() == before);

    // A sample that the project does not have yet, of an instrument that it has.
    fs::remove(rig.staging / "plugin-files/shared/Samples/Kit/a.wav");
    CHECK(rig.run().missing == Names {"a.wav"});
    rig.write(rig.stick / "Samples/Kit/a.wav", "of the library");
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies().at("shared/Samples/Kit/a.wav") == "of the library");
}

TEST_CASE("plug-in files: a file that the player picked replaces the project's copy", "[plugin-files]")
{
    Rig rig;
    rig.sources.all = GENERATE(true, false); // COPY SAMPLES INTO PROJECT
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(1000);
    for (const auto* name : {"kick.wav", "snare.wav", "Kit/k.sfz", "Kit/a.wav", "Kit/same.wav", "Kit/left.wav"})
    {
        const auto copy = rig.staging / "plugin-files/shared/Samples" / name;
        rig.write(copy, name == std::string("Kit/k.sfz") ? "<region> sample=a.wav" : "of the project");
        fs::last_write_time(copy, old);
        rig.write(rig.stick / "Samples" / name, "of the library now");
    }
    rig.write(rig.stick / "Samples/Kit/k.sfz",
              "<region> sample=a.wav <region> sample=same.wav <region> sample=new.wav <region> sample=left.wav");
    fs::remove(rig.stick / "Samples/Kit/left.wav"); // only the project still has it
    rig.write(rig.stick / "Samples/Kit/new.wav", "new");
    rig.write(rig.stick / "Samples/Kit/same.wav", "OF THE PROJECT"); // the same size and time: the same file
    fs::last_write_time(rig.stick / "Samples/Kit/same.wav", old);
    rig.write(rig.stick / "Samples/hat.wav", "hat");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}, {1, "Samples/snare.wav"}, {2, "Samples/hat.wav"}}));
    rig.plugin(1, kPalette, palette("Samples/Kit/k.sfz"));
    rig.picks("Samples/kick.wav", rig.stick / "Samples/kick.wav");
    rig.picks("Samples/hat.wav", rig.stick / "Samples/hat.wav");
    rig.picks("Samples/Kit/k.sfz", rig.stick / "Samples/Kit/k.sfz");
    CHECK(rig.run().missing.empty());
    const auto copies = rig.copies();
    CHECK(copies.at("shared/Samples/kick.wav") == "of the library now");
    CHECK(copies.at("shared/Samples/snare.wav") == "of the project");
    CHECK(copies.at("shared/Samples/Kit/a.wav") == "of the library now");
    CHECK(copies.at("shared/Samples/Kit/new.wav") == "new");
    CHECK(copies.at("shared/Samples/Kit/same.wav") == "of the project");
    CHECK(copies.at("shared/Samples/Kit/left.wav") == "of the project");
    CHECK(copies.at("shared/Samples/Kit/k.sfz").size() > 30);
    CHECK(copies.contains("shared/Samples/hat.wav") == rig.sources.all); // the project had none of it
}

TEST_CASE("plug-in files: a picked file that has gone or changed since is not taken for it", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.staging / "plugin-files/shared/Samples/kick.wav", "of the project");
    rig.write(rig.stick / "Samples/kick.wav", "picked");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.picks("Samples/kick.wav", rig.stick / "Samples/kick.wav");
    rig.write(rig.stick / "Samples/kick.wav", "of another stick");
    const bool gone = GENERATE(true, false);
    if (gone)
        fs::remove(rig.stick / "Samples/kick.wav");
    rig.sources.all = GENERATE(true, false); // COPY SAMPLES INTO PROJECT
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(out.older == Names {"kick.wav"}); // what plays is not what the project has
    CHECK(out.done.empty());
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "of the project"}});
    rig.sources.all = true; // as for a package
    CHECK(rig.played().at("plugin-files/shared/Samples/kick.wav") == rig.staging / "plugin-files/shared/Samples/kick.wav");
    CHECK(domain::pluginFiles::played(*rig.project, rig.states, rig.sources, rig.staging).older == Names {"kick.wav"});
}

TEST_CASE("plug-in files: what the project's older instrument lacks is copied, but that is not the picked one",
          "[plugin-files]")
{
    Rig rig;
    const std::string name = "Samples/Kit/k.sfz";
    const auto kept = rig.staging / "plugin-files/shared";
    rig.write(kept / name, "<region> sample=a.wav <region> sample=b.wav");
    rig.write(kept / "Samples/Kit/a.wav", "a");
    rig.write(rig.stick / name, "<region> sample=b.wav");
    rig.write(rig.stick / "Samples/Kit/b.wav", "b");
    rig.plugin(0, kPalette, palette(name));
    rig.picks(name, rig.stick / name);
    rig.write(rig.stick / name, "<region> sample=b.wav key=60"); // edited since
    const auto out = rig.run();
    CHECK(rig.copies().at("shared/Samples/Kit/b.wav") == "b");
    CHECK(out.older == Names {"k.sfz"});
    CHECK(out.done.empty());
}

TEST_CASE("plug-in files: a picked file that was edited before the first save is copied as it is", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.stick / "Samples/kick.wav", "picked");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.picks("Samples/kick.wav", rig.stick / "Samples/kick.wav");
    rig.write(rig.stick / "Samples/kick.wav", "edited since");
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(out.older.empty());
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "edited since"}});
    rig.picks("Samples/kick.wav", rig.stick / "Samples/kick.wav");
    CHECK(rig.run().done == std::set<std::string> {"Samples/kick.wav"}); // the project has it already
}

TEST_CASE("plug-in files: without room for all of them none is copied", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    rig.write(rig.stick / "Samples/large.sf2", "");
    std::error_code ec;
    fs::resize_file(rig.stick / "Samples/large.sf2", std::uintmax_t {8} << 40, ec); // takes no room itself
    if (ec || fs::space(rig.staging).available >= std::uintmax_t {8} << 40)
        SKIP("this disk has no such files, or room for them");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.plugin(1, kPalette, palette("Samples/large.sf2"));
    auto out = rig.run();
    CHECK(out.noRoom == 2);
    CHECK(out.missing.empty());
    CHECK(out.older.empty());
    CHECK(out.done.empty());
    CHECK(rig.copies().empty());

    rig.write(rig.staging / "plugin-files/shared/Samples/large.sf2", "of the project");
    rig.picks("Samples/large.sf2", rig.stick / "Samples/large.sf2");
    out = rig.run();
    CHECK(out.noRoom == 1);
    CHECK(out.older == Names {"large.sf2"});
    CHECK(out.done.empty());
    CHECK(rig.copies() == Copies {{"shared/Samples/large.sf2", "of the project"}});
}

TEST_CASE("plug-in files: what was picked on another disk than the plug-in's is copied from there", "[plugin-files]")
{
    Rig rig;
    const auto inside = rig.tmp.dir() / "inside/Samples/kick.wav";
    rig.write(inside, "on the internal storage");
    rig.write(rig.stick / "Samples/kick.wav", "on the stick");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.picks("Samples/kick.wav", inside);
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "on the internal storage"}});
}

TEST_CASE("plug-in files: an instrument that another project has is copied with that one's samples", "[plugin-files]")
{
    Rig rig;
    const std::string name = "Projects/B.sixteen/plugin-files/shared/Samples/Kit/k.sfz";
    const auto from = rig.stick / name;
    rig.write(from, "<region> sample=a.wav");
    rig.write(from.parent_path() / "a.wav", "of project B");
    rig.write(rig.stick / "Samples/Kit/a.wav", "of the library");
    rig.plugin(0, kPalette, palette(name));
    rig.picks(name, from);
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies().at("shared/Projects/B.sixteen/plugin-files/shared/Samples/Kit/a.wav") == "of project B");
}

TEST_CASE("plug-in files: a file that cannot be read keeps its whole instrument out, and no other", "[plugin-files]")
{
    Rig rig;
    const auto folder = rig.stick / "Samples/Kit";
    rig.write(folder / "k.sfz", "<region> sample=a.wav <region> sample=locked.wav");
    rig.write(folder / "a.wav", "a");
    rig.write(folder / "locked.wav", "locked");
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    fs::permissions(folder / "locked.wav", fs::perms::none);
    if (std::ifstream(folder / "locked.wav").good())
        SKIP("this user reads every file");
    rig.plugin(0, kPalette, palette("Samples/Kit/k.sfz"));
    rig.plugin(1, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    CHECK(rig.run().missing == Names {"k.sfz"});
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "kick"}});
    CHECK_FALSE(fs::exists(rig.staging / "plugin-files/shared/Samples/Kit"));
}

TEST_CASE("plug-in files: the project keeps what it had when a new copy cannot be made", "[plugin-files]")
{
    // As for SAVE AS, whose folder has the project's copies already.
    Rig rig;
    const auto folder = rig.stick / "Samples/Kit";
    const std::string old = "<region> sample=a.wav <region> sample=b.wav";
    for (const auto* name : {"a.wav", "b.wav", "KICK~1.WAV"})
    {
        rig.write(rig.staging / "plugin-files/shared/Samples/Kit" / name, "old");
        rig.write(folder / name, "new and longer");
    }
    rig.write(rig.staging / "plugin-files/shared/Samples/Kit/k.sfz", old);
    rig.write(folder / "k.sfz", old + " <region> sample=c.wav <region> sample=KICK~1.WAV");
    rig.write(folder / "c.wav", "c");
    rig.write(rig.stick / "Samples/hat.wav", "hat");
    rig.write(rig.staging / "plugin-files/shared/Samples/Kit/soft.sfz", old); // plays the same samples, and was not picked
    rig.plugin(2, kPalette, palette("Samples/Kit/soft.sfz"));
    rig.plugin(0, kPalette, palette("Samples/Kit/k.sfz"));
    rig.plugin(1, kFoundry, foundry({{0, "Samples/hat.wav"}}));
    rig.picks("Samples/Kit/k.sfz", folder / "k.sfz");
    auto before = rig.copies();
    const auto locked = folder / GENERATE("a.wav", "b.wav", "c.wav");
    fs::permissions(locked, fs::perms::none);
    if (! std::ifstream(locked).good())
    {
        const auto out = rig.run();
        CHECK(out.missing.empty());
        CHECK(out.older == Names {"k.sfz"});
        CHECK(out.done == std::set<std::string> {"Samples/hat.wav", "Samples/Kit/soft.sfz"});
        before["shared/Samples/hat.wav"] = "hat"; // the other one is there
        CHECK(rig.copies() == before);
        CHECK_FALSE(fs::exists(rig.staging / "plugin-files/old"));
    }
    fs::permissions(locked, fs::perms::owner_all);
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(out.older.empty());
    CHECK(out.done.size() == 3);
    const auto copies = rig.copies();
    CHECK(copies.size() == 7);
    CHECK(copies.at("shared/Samples/Kit/a.wav") == "new and longer");
    CHECK(copies.at("shared/Samples/Kit/KICK~1.WAV") == "new and longer");
    CHECK(copies.at("shared/Samples/Kit/c.wav") == "c");
    CHECK_FALSE(fs::exists(rig.staging / "plugin-files/old"));
}

TEST_CASE("plug-in files: a picked file that the project has no copy of is missing, not older, when it cannot be copied",
          "[plugin-files]")
{
    Rig rig;
    const auto file = rig.stick / "Samples/kick.wav";
    rig.write(file, "kick");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.picks("Samples/kick.wav", file);
    fs::permissions(file, fs::perms::none);
    if (std::ifstream(file).good())
        SKIP("this user can read every file");
    const auto out = rig.run();
    CHECK(out.missing == Names {"kick.wav"});
    CHECK(out.older.empty());
    CHECK(out.done.empty());
}

TEST_CASE("plug-in files: a new version of an instrument also counts for one that shares its samples", "[plugin-files]")
{
    const bool first = GENERATE(true, false); // the picked one
    Rig rig;
    const std::string folder = "Samples/Kit/", one = "<region> sample=a.wav";
    for (const auto& at : {rig.staging / "plugin-files/shared", rig.stick})
    {
        rig.write(at / folder / "k.sfz", one);
        rig.write(at / folder / "soft.sfz", one);
        rig.write(at / folder / "a.wav", at == rig.stick ? "new and longer" : "old");
    }
    rig.plugin(first ? 0 : 1, kPalette, palette(folder + "k.sfz"));
    rig.plugin(first ? 1 : 0, kPalette, palette(folder + "soft.sfz"));
    rig.picks(folder + "k.sfz", rig.stick / folder / "k.sfz");
    CHECK(rig.played().at("plugin-files/shared/Samples/Kit/a.wav") == rig.stick / folder / "a.wav"); // for a package
    CHECK(rig.run().older.empty());
    CHECK(rig.copies().at("shared/Samples/Kit/a.wav") == "new and longer");
}

TEST_CASE("plug-in files: samples that two instruments share need room once", "[plugin-files]")
{
    Rig rig;
    const auto folder = rig.stick / "Samples/Kit";
    rig.write(folder / "a.sfz", "<region> sample=long.wav");
    rig.write(folder / "b.sfz", "<region> sample=long.wav");
    rig.write(folder / "long.wav", "");
    std::error_code ec;
    fs::resize_file(folder / "long.wav", fs::space(rig.staging).available / 5 * 3, ec); // takes no room itself
    if (ec)
        SKIP("this disk has no such files");
    rig.plugin(0, kPalette, palette("Samples/Kit/a.sfz"));
    rig.plugin(1, kPalette, palette("Samples/Kit/b.sfz"));
    std::atomic<bool> stop = false;
    services::store::Pace pace({}, [&] {
        stop = stop || fs::exists(rig.staging / "plugin-files/shared/Samples/Kit/long.wav"); // enough of it
        return false;
    });
    const services::store::Pace::Scope scope(pace);
    CHECK(rig.run(&stop).noRoom == 0);
    CHECK(stop);
}

TEST_CASE("plug-in files: a file with a short name that the project has is replaced too", "[plugin-files]")
{
    // SAVE: the project's own copies are not in the new folder yet.
    Rig rig;
    rig.kept = rig.tmp.dir() / "Song.sixteen";
    rig.write(rig.kept / "plugin-files/shared/Samples/KICK~1.WAV", "old");
    rig.write(rig.kept / "plugin-files/shared/Samples/HAT~1.WAV", "of the project");
    rig.write(rig.stick / "Samples/KICK~1.WAV", "new and longer");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/KICK~1.WAV"}}));
    rig.picks("Samples/KICK~1.WAV", rig.stick / "Samples/KICK~1.WAV");
    CHECK(rig.run().done == std::set<std::string> {"Samples/KICK~1.WAV"});
    CHECK(rig.copies() ==
          Copies {{"shared/Samples/KICK~1.WAV", "new and longer"}, {"shared/Samples/HAT~1.WAV", "of the project"}});
}

TEST_CASE("plug-in files: samples that are not where an instrument says go with it to where Palette finds them",
          "[plugin-files]")
{
    // Kits get moved, and some name their samples by a folder on the computer they were made on.
    Rig rig;
    const std::string text = "<region> sample=C:\\Kits\\wav\\a.wav <region> sample=/home/me/Drums/b.wav <region> sample=D:/c.wav";
    rig.write(rig.stick / "Samples/Kit/k.sfz", text);
    rig.write(rig.stick / "Samples/Kit/wav/a.wav", "a");
    rig.write(rig.stick / "Samples/Drums/b.wav", "b");
    rig.plugin(0, kPalette, palette("Samples/Kit/k.sfz"));
    if (GENERATE(false, true)) // a project that was saved without them
        rig.write(rig.staging / "plugin-files/shared/Samples/Kit/k.sfz", text);
    CHECK(rig.run().missing == Names {"c.wav"});
    const Copies all {{"shared/Samples/Kit/k.sfz", text}, {"shared/Samples/Kit/wav/a.wav", "a"}, {"shared/Samples/Drums/b.wav", "b"}};
    CHECK(rig.copies() == all);

    // The project is complete without the library, and stays as it is when that has others.
    fs::remove_all(rig.stick / "Samples");
    CHECK(rig.run().missing == Names {"c.wav"});
    rig.write(rig.stick / "Samples/Kit/k.sfz", text);
    rig.write(rig.stick / "Samples/Kit/Kits/wav/a.wav", "another one, where Palette looks first");
    CHECK(rig.run().missing == Names {"c.wav"});
    CHECK(rig.copies() == all);
    CHECK(rig.played().size() == 3);
}

TEST_CASE("plug-in files: a sample that only the project still has stays, also at another place than the new instrument says",
          "[plugin-files]")
{
    Rig rig;
    const auto kept = rig.staging / "plugin-files/shared/Samples/Kit";
    rig.write(kept / "k.sfz", "<region> sample=wav/a.wav");
    rig.write(kept / "wav/a.wav", "of the project");
    rig.write(rig.stick / "Samples/Kit/k.sfz", "<region> sample=C:/Kit/wav/a.wav");
    rig.plugin(0, kPalette, palette("Samples/Kit/k.sfz"));
    rig.picks("Samples/Kit/k.sfz", rig.stick / "Samples/Kit/k.sfz");
    const auto out = rig.run();
    CHECK(out.missing.empty());
    CHECK(out.done.size() == 1);
    CHECK(rig.copies().at("shared/Samples/Kit/wav/a.wav") == "of the project");
}

TEST_CASE("plug-in files: a folder that an instrument only goes through need not be in the project", "[plugin-files]")
{
    // The system finds no "wav/../c.wav" when there is no folder wav. The project's copy still plays c.wav, and not the one
    // in the wav folder beside the instrument's, which is there for another region.
    Rig rig;
    const auto folder = rig.stick / "Samples/Kit";
    const std::string text = "<control> default_path=wav/ <region> sample=../../Shared/a.wav <region> sample=../../b.wav "
                             "<region> sample=../c.wav <region> sample=../../wav/c.wav";
    rig.write(folder / "k.sfz", text);
    rig.write(rig.stick / "Samples/Shared/a.wav", "a");
    rig.write(rig.stick / "Samples/b.wav", "b");
    rig.write(folder / "c.wav", "c");
    rig.write(rig.stick / "Samples/wav/c.wav", "another c");
    rig.plugin(0, kPalette, palette("Samples/Kit/k.sfz"));
    fs::create_directories(folder / "wav");
    CHECK(rig.run().missing.empty());
    const Copies all {{"shared/Samples/Kit/c.wav", "c"},
                      {"shared/Samples/Kit/k.sfz", text},
                      {"shared/Samples/Shared/a.wav", "a"},
                      {"shared/Samples/b.wav", "b"},
                      {"shared/Samples/wav/c.wav", "another c"}};
    CHECK(rig.copies() == all);
    fs::remove_all(rig.stick / "Samples");
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies() == all);
    const auto copies = rig.staging / "plugin-files/shared/Samples";
    CHECK(services::library::sfzFiles(copies / "Kit/k.sfz") == Names {"../Shared/a.wav", "../b.wav", "c.wav", "../wav/c.wav"});
    CHECK(rig.played().size() == all.size()); // a package takes these
}

TEST_CASE("plug-in files: an instrument whose samples would be outside the project's folder is named, not copied",
          "[plugin-files]")
{
    Rig rig;
    const auto real = rig.stick / "Samples/Big/Kits/k.sfz";
    rig.write(real, "<region> sample=a.wav <region> sample=../../far.wav");
    rig.write(real.parent_path() / "a.wav", "a");
    rig.write(rig.stick / "Samples/far.wav", "far");
    fs::create_symlink(real, rig.stick / "k.sfz");
    rig.plugin(0, kPalette, palette("k.sfz"));
    CHECK(rig.run().missing == Names {"k.sfz"});
    CHECK(rig.copies().empty());
    CHECK(rig.played().empty());
}

TEST_CASE("plug-in files: a save that is cut short copies no more, and nothing is missing for it", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    const std::atomic<bool> stop = true;
    const auto out = rig.run(&stop);
    CHECK(out.missing.empty());
    CHECK(out.done.empty());
    CHECK(rig.copies().empty());
}

TEST_CASE("plug-in files: a save that is cut short still replaces what the player picked another file for", "[plugin-files]")
{
    // Nothing else remembers it when DriftOS ends, and the project's older copy would play the next time.
    Rig rig;
    rig.write(rig.stick / "Samples/hat.wav", "hat");
    rig.write(rig.stick / "Samples/kick.wav", "picked");
    rig.write(rig.stick / "Samples/Kit/k.sfz", "<region> sample=a.wav");
    rig.write(rig.stick / "Samples/Kit/a.wav", "new and longer");
    rig.write(rig.staging / "plugin-files/shared/Samples/kick.wav", "of the project");
    rig.write(rig.staging / "plugin-files/shared/Samples/Kit/k.sfz", "<region> sample=b.wav key=3");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/hat.wav"}, {1, "Samples/kick.wav"}, {2, "Samples/gone.wav"}}));
    rig.plugin(1, kPalette, palette("Samples/Kit/k.sfz"));
    for (const std::string name : {"Samples/hat.wav", "Samples/kick.wav", "Samples/Kit/k.sfz"})
        rig.picks(name, rig.stick / name);
    std::atomic<bool> stop = GENERATE(true, false); // before the first copy, or as that one is made
    services::store::Pace pace({}, [&] {
        stop = stop || fs::exists(rig.staging / "plugin-files/old");
        return false;
    });
    const services::store::Pace::Scope scope(pace);
    const auto out = rig.run(&stop);
    CHECK(stop);
    CHECK(out.older.empty());
    CHECK(out.done == std::set<std::string> {"Samples/kick.wav", "Samples/Kit/k.sfz"});
    CHECK(rig.copies() == Copies {{"shared/Samples/kick.wav", "picked"},
                                  {"shared/Samples/Kit/k.sfz", "<region> sample=a.wav"},
                                  {"shared/Samples/Kit/a.wav", "new and longer"}});
}

TEST_CASE("plug-in files: a save that is out of time in the middle of a file leaves the project's copy", "[plugin-files]")
{
    Rig rig;
    const std::string name = "Samples/large.sf2", copy = "shared/" + name;
    rig.write(rig.staging / "plugin-files" / copy, "of the project");
    rig.write(rig.stick / name, std::string(1 << 20, 'x'));
    rig.plugin(0, kPalette, palette(name));
    rig.picks(name, rig.stick / name);
    std::atomic<bool> stop = false;
    int rests = 0;
    services::store::Pace pace({}, [&] {
        ++rests;
        stop = stop || fs::file_size(rig.staging / "plugin-files" / copy) > 300'000;
        return false;
    });
    const services::store::Pace::Scope scope(pace);
    const auto out = rig.run(&stop, std::chrono::seconds(0));
    CHECK(stop);
    CHECK(rests < 10); // of 16 pieces
    CHECK(out.missing.empty());
    CHECK(out.older == Names {"large.sf2"});
    CHECK(out.done.empty());
    CHECK(rig.copies() == Copies {{copy, "of the project"}});
}

TEST_CASE("plug-in files: a file that is nowhere is not one that the project has", "[plugin-files]")
{
    Rig rig;
    rig.plugin(0, kFoundry, foundry({{0, "Samples/gone.wav"}}));
    const auto out = rig.run();
    CHECK(out.missing == Names {"gone.wav"});
    CHECK(out.done.empty());
}

TEST_CASE("plug-in files: a state that is not there or names a strange file copies nothing", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.tmp.dir() / "secret.wav", "secret");
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    rig.plugin(0, kFoundry, foundry({{0, "../secret.wav"}, {1, "Samples/../../secret.wav"}}));
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies().empty());
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    rig.states.files.clear();
    CHECK(rig.run().missing.empty());
    CHECK(rig.copies().empty());
}

TEST_CASE("plug-in files: a link is not followed out of the project's copies", "[plugin-files]")
{
    Rig rig;
    rig.write(rig.tmp.dir() / "secret.wav", "secret");
    rig.write(rig.stick / "Samples/kick.wav", "kick");
    fs::create_directories(rig.staging / "plugin-files/shared/Samples");
    fs::create_symlink(rig.tmp.dir() / "secret.wav", rig.staging / "plugin-files/shared/Samples/kick.wav");
    rig.plugin(0, kFoundry, foundry({{0, "Samples/kick.wav"}}));
    CHECK(rig.played().at("plugin-files/shared/Samples/kick.wav") == rig.stick / "Samples/kick.wav");
    (void) rig.run();
    std::stringstream secret;
    secret << std::ifstream(rig.tmp.dir() / "secret.wav").rdbuf();
    CHECK(secret.str() == "secret");
}
