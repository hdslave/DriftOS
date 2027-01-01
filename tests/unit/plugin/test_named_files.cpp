// plugin/clap/NamedFiles.h: the file names in the states of Foundry and Palette are found and replaced, and nothing else in
// them changes. A plug-in gets the name of the project's copy, and the state that is kept names the original. A file that
// the player picks comes before the copy, until a save has copied it.
#include "FileStates.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "plugin/clap/NamedFiles.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace clap = plugin::clap;
using namespace filestates;
using Names = std::vector<std::string>;

namespace
{
Names namesIn(const char* id, const std::string& state) { return clap::namedFiles(id, bytes(state)); }

struct Rig
{
    Rig() { fs::remove_all(dir), fs::create_directories(dir); }
    ~Rig()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void write(const fs::path& file, const std::string& content) const
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << content;
    }
    // A copy that a save made of `from`.
    void copy(const std::string& name, const fs::path& from) const
    {
        const auto to = project / clap::projectCopyOf(name);
        fs::create_directories(to.parent_path());
        fs::copy_file(from, to, fs::copy_options::overwrite_existing);
        fs::last_write_time(to, fs::last_write_time(from));
    }
    std::string give(const std::string& state) { return text(files.toPlugin(plugin, bytes(state), has)); }
    std::string take(const std::string& state) { return text(files.fromPlugin(plugin, bytes(state), has)); }

    fs::path dir = fs::path(base::os::tempDirectory()) / ("named-files-" + std::to_string(base::os::processId()));
    fs::path stick = dir / "stick", project = stick / "Projects" / "Song.sixteen";
    fs::path library = stick / "Samples" / "kick.wav";
    clap::ProjectFiles files;
    clap::ProjectFiles::Plugin plugin {kFoundry, stick};
    clap::ProjectFiles::Files has;
};
} // namespace

TEST_CASE("named files: the names are found in both kinds of state, and in no other", "[plugin][named-files]")
{
    CHECK(clap::namesFiles(kFoundry));
    CHECK(clap::namesFiles(kPalette));
    CHECK_FALSE(clap::namesFiles("test.synth"));
    const auto drums = foundry({{0, "Samples/kick.wav"}, {5, "/media/usb2/snare 2.WAV"}});
    CHECK(namesIn(kFoundry, drums) == Names {"Samples/kick.wav", "/media/usb2/snare 2.WAV"});
    CHECK(namesIn(kFoundry, foundry({})).empty());
    CHECK(namesIn(kPalette, palette("Samples/Keys/Grand.sf2")) == Names {"Samples/Keys/Grand.sf2"});
    CHECK(namesIn(kPalette, palette("Samples/Keys/Grand.sfz", "MP")) == Names {"Samples/Keys/Grand.sfz"});
    CHECK(namesIn(kPalette, palette("")).empty()); // its built-in sounds
    CHECK(namesIn("test.synth", drums).empty());
    CHECK(namesIn(kPalette, drums).empty());
    CHECK(namesIn(kFoundry, "").empty());
}

TEST_CASE("named files: a state that is cut off or longer than it says names none", "[plugin][named-files]")
{
    const auto drums = foundry({{0, "Samples/kick.wav"}, {1, "Samples/snare.wav"}});
    const auto settings = foundry({}).size();
    for (std::size_t n = 0; n < drums.size(); ++n)
    {
        INFO(n);
        CHECK(namesIn(kFoundry, drums.substr(0, n)).empty());
        CHECK(text(clap::withNamedFiles(kFoundry, bytes(drums.substr(0, n)), [](const auto&) { return "x"; })) ==
              drums.substr(0, n));
    }
    const auto keys = palette("Samples/Grand.sf2");
    for (std::size_t n = 0; n < keys.size(); ++n)
        CHECK(namesIn(kPalette, keys.substr(0, n)).empty());
    CHECK(namesIn(kPalette, keys + "x").empty());
    auto huge = drums;
    huge[8] = huge[9] = huge[10] = huge[11] = '\xFF'; // four thousand million values
    CHECK(namesIn(kFoundry, huge).empty());
    std::vector<std::pair<int, std::string>> many(256, {0, "a.wav"}); // Foundry has far fewer drums
    CHECK(namesIn(kFoundry, foundry(many)).size() == 256);
    many.emplace_back(0, "a.wav");
    CHECK(namesIn(kFoundry, foundry(many)).empty());
    auto newer = drums;
    newer[settings + 4] = 2; // the list of WAVs has another version
    CHECK(namesIn(kFoundry, newer).empty());
}

TEST_CASE("named files: other names go in, and the rest of the state stays as it is", "[plugin][named-files]")
{
    const auto longer = [](const std::string& name) { return "/a much longer folder than before/" + name; };
    const auto drums = foundry({{0, "a.wav"}, {3, "b.wav"}});
    CHECK(text(clap::withNamedFiles(kFoundry, bytes(drums), longer)) ==
          foundry({{0, longer("a.wav")}, {3, longer("b.wav")}}));
    CHECK(text(clap::withNamedFiles(kPalette, bytes(palette("k.sf2", "MP")), longer)) == palette(longer("k.sf2"), "MP"));
    CHECK(text(clap::withNamedFiles("test.synth", bytes(drums), longer)) == drums);

    // One that the plug-in would refuse, with all its settings, does not go in.
    const std::string most(1023, 'x');
    CHECK(text(clap::withNamedFiles(kPalette, bytes(palette("k.sf2")), [&](const auto&) { return most; })) == palette(most));
    for (const std::string bad : {"", "a//b.sf2", "../k.sf2", "a/./k.sf2", "a\\k.sf2", "a\nk.sf2", "folder/"})
    {
        INFO(bad);
        CHECK(text(clap::withNamedFiles(kPalette, bytes(palette("k.sf2")), [&](const auto&) { return bad; })) ==
              palette("k.sf2"));
    }
    CHECK(text(clap::withNamedFiles(kPalette, bytes(palette("k.sf2")), [&](const auto&) { return most + "x"; })) ==
          palette("k.sf2"));
}

TEST_CASE("named files: each name has its place in a project, and the place gives the name again", "[plugin][named-files]")
{
    CHECK(clap::projectCopyOf("Samples/Keys/Grand.sf2") == "plugin-files/shared/Samples/Keys/Grand.sf2");
    CHECK(clap::projectCopyOf("/media/usb2/snare.wav") == "plugin-files/other/media/usb2/snare.wav");
    for (const auto* bad : {"", "/", "..", "../a.wav", "a/../../b.wav", "/a/../b.wav", "a//b.wav", "a/", "./a.wav"})
    {
        INFO(bad);
        CHECK(clap::projectCopyOf(bad).empty());
    }
    for (const std::string name : {"Samples/Keys/Grand.sf2", "/media/usb2/snare.wav",
                                   "/media/usb/Projects/Other.sixteen/samples/a.wav",
                                   "/media/usb/Projects/Other.sixteen/plugin-files/shared/Samples/a.wav",
                                   "Projects/Other.sixteen/plugin-files/other/a.wav"})
        for (const std::string project : {"/media/usb/Projects/Song.sixteen/", "Projects/Song.sixteen/"})
            CHECK(clap::originalOf(project + clap::projectCopyOf(name).string()) == name);
    for (const std::string name : {"Samples/plugin-files/shared/a.wav", "/x/Song.sixteen/samples/a.wav", "a.wav", ""})
        CHECK(clap::originalOf(name) == name);
}

TEST_CASE("named files: the folder that a plug-in shares is the one its Plugins folder is in", "[plugin][named-files]")
{
    CHECK(clap::sharedFolderOf("/media/usb/Plugins/Foundry.clap") == "/media/usb");
    CHECK(clap::sharedFolderOf("/media/usb/plugins/Foundry/Foundry.clap") == "/media/usb");
    CHECK(clap::sharedFolderOf("/a/Plugins/b/Plugins/Palette.clap") == "/a/Plugins/b");
    CHECK(clap::sharedFolderOf("/Plugins/Palette.clap") == "/");
}

TEST_CASE("named files: the plug-in gets the project's copy, and the state that is kept names the original",
          "[plugin][named-files]")
{
    Rig rig;
    rig.write(rig.library, "of this machine");
    rig.write(rig.project / "plugin-files/shared/Samples/kick.wav", "of the project");
    rig.write(rig.project / "plugin-files/other/gone/snare.wav", "of the project");
    const auto kept = foundry({{0, "Samples/kick.wav"}, {1, "/gone/snare.wav"}, {2, "Samples/hat.wav"}});
    CHECK(rig.give(kept) == kept); // no project is open

    rig.files.setBundle(rig.project, false);
    const auto copies = rig.project.string() + "/plugin-files/";
    const auto given = rig.give(kept);
    CHECK(namesIn(kFoundry, given) ==
          Names {copies + "shared/Samples/kick.wav", copies + "other/gone/snare.wav", "Samples/hat.wav"});
    CHECK(rig.take(given) == kept);

    // The plug-in may write them from its shared folder on.
    const std::string below = "Projects/Song.sixteen/plugin-files/";
    CHECK(rig.take(foundry({{0, below + "shared/Samples/kick.wav"}, {1, below + "other/gone/snare.wav"}})) ==
          foundry({{0, "Samples/kick.wav"}, {1, "/gone/snare.wav"}}));
    CHECK(rig.files.picked().empty());
    CHECK(namesIn(kFoundry, rig.give(kept)).front() == copies + "shared/Samples/kick.wav");
}

TEST_CASE("named files: a file that the player picks comes before the project's copy until that is made of it",
          "[plugin][named-files]")
{
    Rig rig;
    const auto kept = foundry({{0, "Samples/kick.wav"}});
    const auto copy = rig.project / "plugin-files/shared/Samples/kick.wav";
    rig.write(rig.library, "another kick by this name");
    rig.write(copy, "of the project");
    rig.files.setBundle(rig.project, false);
    (void) rig.give(kept);

    CHECK(rig.take(kept) == kept); // the plug-in names the library's file: the player has picked it
    REQUIRE(rig.files.picked().contains("Samples/kick.wav"));
    CHECK(rig.files.picked().at("Samples/kick.wav").file == rig.library);
    CHECK(rig.give(kept) == kept);
    CHECK(rig.files.pickedOne()); // a change to save, though the state is the same
    CHECK_FALSE(rig.files.pickedOne());
    const auto taken = rig.files.picked();
    rig.files.saved(taken, {}); // a save that did not copy it: no room, or no track plays it at the moment
    CHECK(rig.give(kept) == kept);

    SECTION("a save copies it")
    {
        rig.copy("Samples/kick.wav", rig.library);
        rig.files.saved(taken, {"Samples/kick.wav"});
        CHECK(rig.files.picked().empty());
        CHECK(namesIn(kFoundry, rig.give(kept)) == Names {copy.string()});
    }
    SECTION("the player picks it again while a save copies it")
    {
        rig.has.clear();
        (void) rig.take(kept);
        rig.files.saved(taken, {"Samples/kick.wav"});
        CHECK(rig.files.picked().size() == 1);
    }
    SECTION("the player goes back to the project's copy")
    {
        CHECK(rig.take(foundry({{0, copy.string()}})) == kept);
        CHECK(rig.files.picked().empty());
        CHECK(namesIn(kFoundry, rig.give(kept)) == Names {copy.string()});
    }
    SECTION("it is gone, or another one by now")
    {
        const bool gone = GENERATE(true, false);
        fs::remove(rig.library);
        if (! gone)
            rig.write(rig.library, "a third one");
        CHECK(namesIn(kFoundry, rig.give(kept)) == Names {copy.string()});
    }
    SECTION("another project opens")
    {
        rig.has.clear();
        (void) rig.take(kept);
        rig.files.setBundle(rig.project, false);
        CHECK(rig.files.picked().empty());
        CHECK_FALSE(rig.files.pickedOne());
    }
    SECTION("the project goes elsewhere")
    {
        rig.files.setBundle(rig.stick / "Projects" / "Other.sixteen", true);
        CHECK(rig.files.picked().size() == 1);
    }
}

TEST_CASE("named files: a file that the plug-in had already is not picked, whatever happens to it", "[plugin][named-files]")
{
    Rig rig;
    const auto kept = foundry({{0, "Samples/kick.wav"}});
    rig.write(rig.library, "kick");
    rig.files.setBundle(rig.project, false);
    CHECK(rig.give(kept) == kept);
    rig.copy("Samples/kick.wav", rig.library); // the first save
    rig.files.saved({}, {"Samples/kick.wav"});
    rig.write(rig.library, "edited for another project");
    CHECK(rig.take(kept) == kept);
    CHECK(rig.files.picked().empty());

    rig.has.clear(); // the player picks it
    (void) rig.take(kept);
    CHECK(rig.files.picked().size() == 1);
    rig.copy("Samples/kick.wav", rig.library);
    rig.files.saved(rig.files.picked(), {"Samples/kick.wav"});
    rig.write(rig.library, "edited again");
    (void) rig.take(kept);
    CHECK(rig.files.picked().empty());
}

TEST_CASE("named files: a name means one file in a project, also for a plug-in on another disk", "[plugin][named-files]")
{
    Rig rig;
    rig.write(rig.library, "on the stick");
    rig.write(rig.dir / "inside/Samples/kick.wav", "on the internal storage");
    rig.files.setBundle(rig.project, false);
    const auto kept = foundry({{0, "Samples/kick.wav"}});
    (void) rig.take(kept);
    clap::ProjectFiles::Files has;
    const clap::ProjectFiles::Plugin inside {kFoundry, rig.dir / "inside"};
    const auto given = rig.files.toPlugin(inside, bytes(kept), has);
    CHECK(clap::namedFiles(kFoundry, given) == Names {rig.library.string()});
    CHECK(text(rig.files.fromPlugin(inside, given, has)) == kept);
}

TEST_CASE("named files: a copy that another project has is a file like any other", "[plugin][named-files]")
{
    Rig rig;
    const std::string name = "Projects/Other.sixteen/plugin-files/shared/Samples/kick.wav";
    rig.write(rig.stick / name, "of the other project");
    rig.files.setBundle(rig.project, false);
    const auto kept = foundry({{0, name}});
    CHECK(rig.take(kept) == kept);
    REQUIRE(rig.files.picked().contains(name));
    CHECK(rig.give(kept) == kept);
    CHECK(rig.files.pickedOne());
    rig.copy(name, rig.stick / name);
    rig.files.saved(rig.files.picked(), {name});
    const auto given = rig.give(kept);
    CHECK(namesIn(kFoundry, given) == Names {(rig.project / clap::projectCopyOf(name)).string()});
    CHECK(rig.take(given) == kept);

    // The project of before, under another name: its files are still those of this one.
    rig.files.setBundle(rig.stick / "Projects" / "Renamed.sixteen", true);
    CHECK(rig.take(given) == kept);
    CHECK(rig.files.picked().empty());
}

TEST_CASE("named files: a copy whose name is too long for a state leaves the original", "[plugin][named-files]")
{
    Rig rig;
    std::string name = "/";
    while (name.size() < 960)
        name += std::string(100, 'd') + "/";
    name += "a.wav";
    std::error_code ec;
    fs::create_directories((rig.project / clap::projectCopyOf(name)).parent_path(), ec);
    if (ec)
        SKIP("the system has no longer paths");
    std::ofstream(rig.project / clap::projectCopyOf(name)) << "of the project";
    rig.files.setBundle(rig.project, false);
    REQUIRE((rig.project / clap::projectCopyOf(name)).string().size() > 1023);
    CHECK(rig.give(foundry({{0, name}})) == foundry({{0, name}}));
}

TEST_CASE("named files: a folder whose name is not UTF-8 does not get into a state", "[plugin][named-files]")
{
    // Foundry would refuse the state, and its settings with it.
    const auto kept = foundry({{0, "Samples/kick.wav"}});
    const auto to = [&kept](const std::string& name) {
        return text(clap::withNamedFiles(kFoundry, bytes(kept), [&name](const std::string&) { return name; }));
    };
    CHECK(to("/media/M\xFCnchen.sixteen/kick.wav") == kept);
    CHECK(to("/media/M\xC3\xBCnchen.sixteen/kick.wav") == foundry({{0, "/media/M\xC3\xBCnchen.sixteen/kick.wav"}}));
}

TEST_CASE("named files: a plug-in that got the original while a save had the copies away is told of", "[plugin][named-files]")
{
    Rig rig;
    rig.write(rig.library, "the library's");
    const std::string name = "Samples/kick.wav";
    const auto kept = foundry({{0, name}});
    const auto folder = rig.project / clap::kPluginFilesFolder, away = rig.project / "away";
    const auto missed = [&rig] { return rig.files.missedCopyOf(rig.has, false); };
    SECTION("the project had none: nothing was away, also when the first save has made one")
    {
        rig.files.setBundle(rig.project, false);
        CHECK(rig.give(kept) == kept);
        rig.write(rig.project / clap::projectCopyOf(name), "of another size");
        rig.files.setBundle(rig.project, true);
        rig.files.saved({}, {name});
        CHECK_FALSE(missed());
    }
    SECTION("it had one")
    {
        const bool other = GENERATE(true, false);
        if (other)
            rig.write(rig.project / clap::projectCopyOf(name), "of the project");
        else
            rig.copy(name, rig.library);
        rig.files.setBundle(rig.project, false);
        fs::rename(folder, away);
        CHECK(rig.give(kept) == kept);
        CHECK_FALSE(missed()); // it is away still
        fs::rename(away, folder);
        CHECK(missed() == other); // else it plays the same
        fs::remove(rig.library);
        CHECK(missed());
        if (other)
        {
            // What the player picked comes first.
            rig.write(rig.library, "picked");
            rig.has.clear();
            (void) rig.take(kept);
            CHECK_FALSE(missed());
        }
        rig.files.setBundle(rig.project, false); // opened again
        CHECK_FALSE(missed());
    }
    SECTION("it has the project's copy")
    {
        rig.copy(name, rig.library);
        rig.files.setBundle(rig.project, false);
        (void) rig.give(kept);
        const auto first = rig.has;
        fs::rename(folder, away);
        (void) rig.give(kept); // another plug-in, meanwhile
        fs::rename(away, folder);
        rig.write(rig.project / clap::projectCopyOf(name), "saved again");
        CHECK_FALSE(rig.files.missedCopyOf(first, false));
        CHECK(rig.files.missedCopyOf(first, true)); // it had the name, but the file was away by the time it opened it
        CHECK(missed());
    }
}

TEST_CASE("named files: a save waits for plug-ins that open their files, and one that comes meanwhile knows it",
          "[plugin][named-files]")
{
    using Opening = clap::ProjectFiles::Opening;
    clap::ProjectFiles files;
    std::atomic<bool> away = false, done = false;
    std::optional<Opening> opening(std::in_place, &files);
    CHECK_FALSE(opening->missed());
    std::thread save([&] {
        const auto held = files.takeAway();
        away = true;
        while (! done)
            std::this_thread::yield();
        away = false;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(away);
    {
        const Opening another(&files); // also while the save waits
        CHECK_FALSE(another.missed());
    }
    CHECK_FALSE(away);
    opening.reset();
    while (! away)
        std::this_thread::yield();
    {
        const Opening late(&files), none(nullptr);
        CHECK(late.missed());
        CHECK_FALSE(none.missed());
    }
    CHECK_FALSE(files.cameBack());
    done = true;
    const Opening patient(&files, true);
    CHECK_FALSE(patient.missed());
    CHECK_FALSE(away);
    save.join();
    CHECK(files.cameBack());
    CHECK_FALSE(files.cameBack());
}
