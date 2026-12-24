// The plug-ins that a stick ZIP brings: moved to Plugins at start, and never over a file that is the user's.
#include "app/BundledPlugins.h"
#include "base/Sha256.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <unistd.h>

namespace fs = std::filesystem;
using Names = std::vector<std::string>;

namespace
{
std::string text(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void write(const fs::path& path, const std::string& content)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

std::string hash(const std::string& content)
{
    return base::Sha256::contentId(std::as_bytes(std::span(content))).substr(7);
}

struct Stick
{
    libtest::TempDir temp {"bundled-plugins"};
    fs::path root = temp / "stick";
    fs::path package = root / "apps/driftos";
    fs::path waiting = package / "plug-ins-to-install";
    fs::path plugins = root / "Plugins";
    fs::path replaced = root / "driftos-data/driftos/System/replaced-plugins";

    // What a ZIP's copy leaves: Synth 3 and Drum 3 after versions 1 and 2, with Synth's file named Old.clap up to 2.
    void copyZip()
    {
        write(waiting / "Synth.clap", "synth 3");
        write(waiting / "Drum.clap", "drum 3");
        write(waiting / "list.tsv", "# comment\nplug-in\tSynth.clap\t" + hash("synth 3") + "\nname\tOld.clap\nshipped\t" +
                                        hash("synth 1") + "\nshipped\t" + hash("synth 2") + "\nplug-in\tDrum.clap\t" +
                                        hash("drum 3") + "\nshipped\t" + hash("drum 1") + "\nshipped\t" + hash("drum 2") +
                                        "\nend\n");
    }
    app::PluginInstall start() const { return app::installBundledPlugins(package, root, replaced); }
    // Every file on the stick with its content.
    std::map<std::string, std::string> files() const
    {
        std::map<std::string, std::string> out;
        for (const auto& entry : fs::recursive_directory_iterator(root))
            if (entry.is_regular_file())
                out[fs::relative(entry.path(), root).string()] = text(entry.path());
        return out;
    }
};
using Files = std::map<std::string, std::string>;
} // namespace

TEST_CASE("bundled plug-ins: a new stick has them in Plugins after the first start", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    write(stick.root / "apps/driftos/docs/INSTALL.txt", "steps");
    for (const auto* name : {"._Synth.clap", "._Drum.clap", "._list.tsv", ".DS_Store"}) // from a Mac
        write(stick.waiting / name, "mac");
    auto result = stick.start();
    CHECK(result.installed == Names {"Synth.clap", "Drum.clap"});
    CHECK(app::pluginInstallNotice(result).empty());
    const Files expected {{"Plugins/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"},
                          {"apps/driftos/docs/INSTALL.txt", "steps"}};
    CHECK(stick.files() == expected);
    CHECK_FALSE(fs::exists(stick.waiting));

    // One that the user deletes stays away, until a ZIP is copied again.
    fs::remove(stick.plugins / "Drum.clap");
    CHECK(stick.start().installed.empty());
    CHECK_FALSE(fs::exists(stick.plugins / "Drum.clap"));
    stick.copyZip();
    CHECK(stick.start().installed == Names {"Drum.clap"});
    CHECK(stick.files() == expected);
}

TEST_CASE("bundled plug-ins: an update replaces only copies that an earlier ZIP brought", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    SECTION("in place, with the replaced files kept once")
    {
        write(stick.plugins / "synth.CLAP", "synth 1");
        write(stick.plugins / "Drum.clap", "drum 2");
        write(stick.replaced / "Drum.clap", "drum 1");
        write(stick.plugins / "Mine.clap", "mine");
        CHECK(stick.start().updated == Names {"Synth.clap", "Drum.clap"});
        CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"},
                                      {"Plugins/Mine.clap", "mine"},
                                      {"driftos-data/driftos/System/replaced-plugins/synth.CLAP", "synth 1"},
                                      {"driftos-data/driftos/System/replaced-plugins/Drum.clap", "drum 2"}});
    }
    SECTION("under its earlier file name, and where the user moved it")
    {
        write(stick.plugins / "Synths/Old.clap", "synth 2");
        write(stick.plugins / "Drum.clap", "drum 3");
        const auto result = stick.start();
        CHECK(result.updated == Names {"Synth.clap"});
        CHECK(result.installed.empty());
        CHECK(stick.files() == Files {{"Plugins/Synths/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"},
                                      {"driftos-data/driftos/System/replaced-plugins/Old.clap", "synth 2"}});
    }
    SECTION("an old copy beside the current one goes, because the scan could choose it")
    {
        write(stick.plugins / "A/Old.clap", "synth 1");
        write(stick.plugins / "Synth.clap", "synth 3");
        CHECK(stick.start().updated.empty());
        CHECK_FALSE(fs::exists(stick.plugins / "A/Old.clap"));
        CHECK(text(stick.plugins / "Synth.clap") == "synth 3");
        CHECK(text(stick.replaced / "Old.clap") == "synth 1");
    }
    SECTION("two earlier versions with one name are both kept")
    {
        write(stick.plugins / "A/Old.clap", "synth 1");
        write(stick.plugins / "B/OLD.clap", "synth 2");
        CHECK(stick.start().updated == Names {"Synth.clap"});
        CHECK(text(stick.plugins / "A/Synth.clap") == "synth 3");
        CHECK(text(stick.replaced / "Old.clap") == "synth 1");
        CHECK(text(stick.replaced / "OLD 2.clap") == "synth 2");
    }
    SECTION("a cut-off copy of the new version, and never a kept version for it")
    {
        const auto part = GENERATE("", "syn");
        write(stick.plugins / "A/synth.clap", part);
        write(stick.replaced / "Synth.clap", "synth 2");
        CHECK(stick.start().updated == Names {"Synth.clap"});
        CHECK(stick.files() == Files {{"Plugins/A/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"},
                                      {"driftos-data/driftos/System/replaced-plugins/Synth.clap", "synth 2"}});
    }
    CHECK_FALSE(fs::exists(stick.waiting));
}

TEST_CASE("bundled plug-ins: a file of the user's stays, whatever its name", "[app][package]")
{
    Stick stick;
    const auto [path, content] = GENERATE(table<const char*, const char*>({{"Synth.clap", "synth 4, from its own site"},
                                                                           {"SYNTH.CLAP", "changed"},
                                                                           {"Old.clap", "changed"},
                                                                           {"My synths/a/b/Synth.clap", "changed"}}));
    write(stick.plugins / path, content);
    write(stick.plugins / "Zzz.clap", "synth 1"); // another name: not looked at
    const auto before = stick.files();
    for (int update = 0; update < 2; ++update)
    {
        stick.copyZip();
        const auto result = stick.start();
        CHECK(result.kept == Names {"Synth.clap"});
        CHECK(app::pluginInstallNotice(result).empty());
        auto after = stick.files();
        CHECK(after.erase("Plugins/Drum.clap") == 1);
        CHECK(after == before);
    }
}

TEST_CASE("bundled plug-ins: a folder with a plug-in's name is the user's", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    write(stick.plugins / "Synth.clap/readme.txt", "mine");
    CHECK(stick.start().kept == Names {"Synth.clap"});
    CHECK(stick.files() == Files {{"Plugins/Synth.clap/readme.txt", "mine"}, {"Plugins/Drum.clap", "drum 3"}});
    CHECK_FALSE(fs::exists(stick.waiting));
}

TEST_CASE("bundled plug-ins: a cut-off plug-in stays, and the user learns which file to delete", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    std::string elf(100, '\0'); // a 32-bit header that puts 2 sections of 40 bytes at 60
    elf.replace(0, 6, std::string("\x7f" "ELF\1\1"));
    elf[32] = 60, elf[46] = 40, elf[48] = 1;
    write(stick.plugins / "Synth.clap", elf);
    SECTION("a whole one is the user's")
    {
        CHECK(stick.start().kept == Names {"Synth.clap"});
        CHECK_FALSE(fs::exists(stick.waiting));
        return;
    }
    elf.resize(GENERATE(99, 30));
    write(stick.plugins / "Synth.clap", elf);
    for (int start = 0; start < 2; ++start)
    {
        const auto result = stick.start();
        CHECK(result.cut == Names {"Synth.clap"});
        CHECK(result.damaged.empty());
        CHECK(app::pluginInstallNotice(result).size() == 2);
        CHECK(text(stick.plugins / "Synth.clap") == elf);
    }
    fs::remove(stick.plugins / "Synth.clap");
    fs::remove(stick.plugins / "Drum.clap"); // no longer on the list, so this is no copy that was cut off
    const auto result = stick.start();
    CHECK(result.installed == Names {"Synth.clap"});
    CHECK(app::pluginInstallNotice(result).empty());
    CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 3"}});
    CHECK_FALSE(fs::exists(stick.waiting));
}

TEST_CASE("bundled plug-ins: a file that someone put beside them stays there and changes nothing", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    write(stick.waiting / "Mine.clap", "mine");
    CHECK(stick.start().installed == Names {"Synth.clap", "Drum.clap"});
    fs::remove(stick.plugins / "Drum.clap");
    for (int start = 0; start < 2; ++start)
    {
        const auto result = stick.start();
        CHECK(app::pluginInstallNotice(result).empty());
        CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 3"},
                                      {"apps/driftos/plug-ins-to-install/Mine.clap", "mine"},
                                      {"apps/driftos/plug-ins-to-install/list.tsv", "end\n"}});
    }
    stick.copyZip(); // the next ZIP
    CHECK(stick.start().installed == Names {"Drum.clap"});
}

TEST_CASE("bundled plug-ins: replaced files can go to another file system", "[app][package]")
{
    // On the unit the boot menu mounts the data folder a second time, and a rename doesn't cross mounts.
    const fs::path other = fs::path("/dev/shm") / ("bundled-plugins-" + std::to_string(::getpid()));
    Stick stick;
    std::error_code ec;
    if (! fs::create_directories(other, ec))
        SKIP("no second file system");
    write(stick.root / "probe", "");
    fs::rename(stick.root / "probe", other / "probe", ec);
    fs::remove(stick.root / "probe");
    if (ec != std::errc::cross_device_link)
    {
        fs::remove_all(other);
        SKIP("no second file system");
    }
    stick.replaced = other / "replaced-plugins";
    write(stick.plugins / "Synth.clap", "synth 2");
    stick.copyZip();
    CHECK(stick.start().updated == Names {"Synth.clap"});
    CHECK(text(stick.replaced / "Synth.clap") == "synth 2");
    CHECK_FALSE(fs::exists(stick.replaced / "Synth.clap.part"));
    CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"}});
    fs::remove_all(other);
}

TEST_CASE("bundled plug-ins: a copy that was cut off installs what arrived and says so once", "[app][package]")
{
    Stick stick;
    write(stick.plugins / "Synth.clap", "synth 2");
    stick.copyZip();
    SECTION("inside a plug-in") { write(stick.waiting / "Synth.clap", "syn"); }
    SECTION("before a plug-in") { fs::remove(stick.waiting / "Synth.clap"); }
    const auto result = stick.start();
    CHECK(result.damaged == Names {"Synth.clap"});
    CHECK(result.installed == Names {"Drum.clap"});
    CHECK(app::pluginInstallNotice(result).size() == 2);
    CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 2"}, {"Plugins/Drum.clap", "drum 3"}});
    CHECK(app::pluginInstallNotice(stick.start()).empty());
    stick.copyZip();
    CHECK(stick.start().updated == Names {"Synth.clap"});
}

TEST_CASE("bundled plug-ins: nothing moves without the whole list", "[app][package]")
{
    Stick stick;
    write(stick.plugins / "Synth.clap", "synth 2");
    stick.copyZip();
    const auto list = text(stick.waiting / "list.tsv");
    for (std::size_t size = 0; size < list.size(); ++size)
    {
        write(stick.waiting / "list.tsv", list.substr(0, size));
        const auto before = stick.files();
        const auto result = stick.start();
        CHECK(result.incomplete);
        CHECK(app::pluginInstallNotice(result).size() == 2);
        CHECK(stick.files() == before);
    }
    for (const auto* line : {"plug-in\t../../Synth.clap\t0\nend\n", "plug-in\tSynth.txt\t0\nend\n", "plug-in\tSynth.clap\nend\n",
                             "name\tOld.clap\nend\n", "other\tx\nend\n", "end\nmore\n"})
    {
        write(stick.waiting / "list.tsv", line);
        CHECK(stick.start().incomplete);
    }
    fs::remove(stick.waiting / "list.tsv");
    CHECK(stick.start().incomplete);
}

TEST_CASE("bundled plug-ins: a start cut off between two moves is finished by the next", "[app][package]")
{
    Stick stick;
    stick.copyZip();
    // The replaced file has moved, the new one still waits; the other one is done.
    write(stick.replaced / "Synth.clap", "synth 2");
    fs::remove(stick.waiting / "Drum.clap");
    write(stick.plugins / "Drum.clap", "drum 3");
    const auto result = stick.start();
    CHECK(result.installed == Names {"Synth.clap"});
    CHECK(result.damaged.empty());
    CHECK(stick.files() == Files {{"Plugins/Synth.clap", "synth 3"}, {"Plugins/Drum.clap", "drum 3"},
                                  {"driftos-data/driftos/System/replaced-plugins/Synth.clap", "synth 2"}});
}

TEST_CASE("bundled plug-ins: a stick that cannot be written keeps every file and tries again", "[app][package]")
{
    if (::geteuid() == 0)
        SKIP("root writes to read-only folders");
    Stick stick;
    write(stick.plugins / "Synth.clap", "synth 2");
    fs::create_directories(stick.replaced);
    stick.copyZip();
    const auto before = stick.files();
    const auto locked = GENERATE(0, 1, 2);
    const auto folder = locked == 0 ? stick.plugins : locked == 1 ? stick.waiting : stick.replaced;
    fs::permissions(folder, fs::perms::owner_read | fs::perms::owner_exec);
    const auto result = stick.start();
    fs::permissions(folder, fs::perms::owner_all);
    CHECK(std::ranges::find(result.waiting, "Synth.clap") != result.waiting.end());
    CHECK(app::pluginInstallNotice(result).size() == 2);
    CHECK(text(stick.plugins / "Synth.clap") == "synth 2");
    CHECK(text(stick.waiting / "Synth.clap") == "synth 3");
    if (locked != 2)
        CHECK(stick.files() == before);
    CHECK(stick.start().updated == Names {"Synth.clap"});
}

TEST_CASE("bundled plug-ins: a library without a stick ZIP is left alone", "[app][package]")
{
    Stick stick;
    write(stick.plugins / "Synth.clap", "synth 1");
    const auto before = stick.files();
    CHECK(stick.start().updated.empty());
    CHECK(stick.files() == before);
    CHECK_FALSE(fs::exists(stick.replaced));
    CHECK(app::installBundledPlugins({}, stick.root, stick.replaced).installed.empty());
    CHECK(app::installBundledPlugins(stick.package, {}, stick.replaced).installed.empty());
    CHECK(app::installBundledPlugins(stick.package, stick.root, {}).installed.empty());
}
