// The plug-in scanner (plan §10.2): the ELF check before anything is loaded (architecture, float ABI, clap_entry,
// and the unit's glibc / C++ runtime / export rules), the probe that loads a binary in a child process, the
// blocklist for binaries that crash or hang there, and the cache keyed by path, size and modification time.
#include "PluginTestUtil.h"
#include "plugin/host/PluginRef.h"
#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/Scanner.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace plugin::scan;
namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    std::string path;
    TempDir()
    {
        path = base::os::tempDirectory() + "/clap-scan-test-" + std::to_string(base::os::processId());
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

ScanOptions options(const TempDir& t)
{
    ScanOptions o;
    o.probeExe = CLAP_PROBE_TOOL;
    o.timeoutNs = 1'500'000'000;
    o.cacheFile = t.path + "/cache.txt";
    o.workDir = t.path;
    return o;
}

const ScannedPlugin* byId(const std::vector<ScannedPlugin>& v, const std::string& id)
{
    for (const auto& p : v)
        if (p.info.id == id)
            return &p;
    return nullptr;
}
} // namespace

TEST_CASE("elf check: LV2 uses the SP-16 processor and calling convention limits", "[plugin][scan][lv2]")
{
    ElfInfo arm;
    arm.machine = 0x28; // ARM
    arm.bits = 32;
    arm.flags = 0x05000200; // EABI5, soft-float procedure calls
    arm.sharedObject = true;
    arm.exports = {"lv2_descriptor", "extension"};
    arm.needed = {"libc.so.6", "libz.so.1"};
    arm.glibcMajor = 2;
    arm.glibcMinor = 13;
    const auto unitHost = arm;
    const AbiPolicy unit {.unit = true};
    REQUIRE(checkCompatible(arm, unitHost, unit, BinaryFormat::Lv2));

    SECTION("newer ARM instructions")
    {
        arm.armRequiresNewerCpu = true;
    }
    SECTION("VFP register arguments without the hard-float flag")
    {
        arm.armVfpRegisters = true;
    }
    SECTION("older ARM EABI")
    {
        arm.flags = 0x04000200;
    }
    CHECK_FALSE(checkCompatible(arm, unitHost, unit, BinaryFormat::Lv2));
}

TEST_CASE("elf check: architecture, clap_entry and the unit's ABI rules", "[plugin][scan]")
{
    const ElfInfo* host = hostElf();
    REQUIRE(host != nullptr);
    auto synth = readElf(plugintest::exampleSynth());
    REQUIRE(synth);
    CHECK(synth.value().sharedObject);
    CHECK(synth.value().exports == std::vector<std::string> {"clap_entry"}); // the SDK's version script
    CHECK(synth.value().machine == host->machine);
    CHECK(checkCompatible(synth.value(), *host, {}));

    AbiPolicy unit;
    unit.unit = true;
    auto r = checkCompatible(synth.value(), *host, unit);
#if defined(__arm__)
    // The unit's build (toolchain/cross.cmake: glibc 2.13 sysroot, static C++ runtime) meets the unit's rules.
    CHECK(r);
#else
    // The unit's rules: this desktop build needs a newer glibc and the dynamic C++ runtime.
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Needs a newer system library");
    unit.maxGlibcMajor = 99;
    r = checkCompatible(synth.value(), *host, unit);
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Links the C++ runtime dynamically");
#endif

    // Enforce the unit boundary even for another ARM binary that would load on a newer desktop.
    ElfInfo arm = synth.value();
    arm.machine = 0x28;
    arm.bits = 32;
    arm.flags = 0x05000200;
    arm.needed = {"libc.so.6", "libm.so.6"};
    arm.glibcMajor = 2;
    arm.glibcMinor = 13;
    const auto unitHost = arm;
    REQUIRE(checkCompatible(arm, unitHost, unit));
    arm.needed.push_back("libz.so.1");
    CHECK_FALSE(checkCompatible(arm, unitHost, unit));
    arm = unitHost;
    arm.flags = 0x04000200;
    CHECK_FALSE(checkCompatible(arm, unitHost, unit));
    arm = unitHost;
    arm.armVfpRegisters = true;
    CHECK_FALSE(checkCompatible(arm, unitHost, unit));
    arm = unitHost;
    arm.armRequiresNewerCpu = true;
    CHECK_FALSE(checkCompatible(arm, unitHost, unit));

    // A fixture built without the version script exports more than clap_entry (still fine on a desktop).
    auto fx = readElf(plugintest::effectFixture());
    REQUIRE(fx);
    CHECK(fx.value().exports.size() > 1);
    CHECK(fx.value().exportsSymbol("clap_entry"));
    CHECK(checkCompatible(fx.value(), *host, {}));

    // Another processor, and not an ELF at all.
    TempDir t;
    auto bytes = base::os::readFile(plugintest::exampleSynth());
    REQUIRE(bytes);
    auto& b = bytes.value();
    // e_machine = ARM (0x28), or x86-64 (0x3E) when the host is ARM itself
    b[0x12] = std::byte {static_cast<unsigned char>(host->machine == 0x28 ? 0x3E : 0x28)};
    b[0x13] = std::byte {0};
    const std::string wrongMachine = t.path + "/wrong-machine.clap";
    REQUIRE(base::os::writeFileSynced(wrongMachine, b));
    auto armElf = readElf(wrongMachine);
    REQUIRE(armElf);
    r = checkCompatible(armElf.value(), *host, {});
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Built for another processor");
    const std::string text = t.path + "/text.clap";
    const char junk[] = "not a binary at all";
    REQUIRE(base::os::writeFileSynced(text, {reinterpret_cast<const std::byte*>(junk), sizeof junk}));
    CHECK_FALSE(readElf(text));
}

TEST_CASE("probe: every plug-in of a binary with its ports and roles", "[plugin][scan]")
{
    auto r = probeBinary(plugintest::behaviourFixture());
    REQUIRE(r);
    const auto* synth = byId(r.value(), "test.synth.clap");
    REQUIRE(synth != nullptr);
    CHECK(synth->usable());
    CHECK(synth->info.instrument);
    CHECK(synth->notes);
    CHECK(synth->outChannels == 2);
    CHECK(byId(r.value(), "test.synth.midi") != nullptr);
    const auto* dual = byId(r.value(), "test.live.clap");
    const auto* live = byId(r.value(), "test.live.midi");
    REQUIRE(dual != nullptr);
    REQUIRE(live != nullptr);
    CHECK(dual->info.instrument);
    CHECK(dual->info.effect);
    CHECK(live->info.instrument);
    CHECK_FALSE(live->info.effect);
    const auto* disconnected = byId(r.value(), "test.live.nonotes");
    REQUIRE(disconnected != nullptr);
    CHECK_FALSE(disconnected->usable());

    auto e = probeBinary(plugintest::effectFixture());
    REQUIRE(e);
    int effects = 0;
    for (const auto& p : e.value())
        effects += p.info.effect ? 1 : 0;
    CHECK(effects > 0);
    CHECK_FALSE(probeBinary(plugintest::fixture("no-such.clap")));

    // The line format round-trips, escapes included.
    ScannedPlugin p = *synth;
    p.info.name = "tab\there\nnew \\ line";
    ScannedPlugin back;
    REQUIRE(parsePluginLine(splitFields(pluginLine(p)), back));
    CHECK(back.info.name == p.info.name);
    CHECK(back.info.features == p.info.features);
    CHECK(back.outChannels == 2);
}

TEST_CASE("scanner: probes in a child process, blocklists crashes and hangs, caches", "[plugin][scan]")
{
    TempDir t;
    const std::string dir = fs::path(plugintest::exampleSynth()).parent_path().string();
    const auto found = Scanner::findBinaries({dir});
    REQUIRE(found.size() >= 5);

    Scanner s(options(t));
    s.scanAll({dir});
    CHECK(s.probesRun() == found.size());
    const auto* synth = s.find(fs::weakly_canonical(plugintest::exampleSynth()).string());
    REQUIRE(synth != nullptr);
    CHECK(synth->blocked.empty());
    REQUIRE(synth->plugins.size() == 1);
    CHECK(synth->plugins[0].info.name == "Example Synth");
    CHECK(synth->plugins[0].info.instrument);
    std::string where;
    REQUIRE(s.plugin("org.freesp16.example-synth", &where) != nullptr);
    CHECK(where == synth->path);

    const auto* crash = s.find(fs::weakly_canonical(plugintest::fixture("clap_crash_fixture.clap")).string());
    REQUIRE(crash != nullptr);
    CHECK(crash->crashed);
    CHECK(crash->blocked == "The plug-in crashes while loading");
    const auto* hang = s.find(fs::weakly_canonical(plugintest::fixture("clap_hang_fixture.clap")).string());
    REQUIRE(hang != nullptr);
    CHECK(hang->crashed);
    CHECK(hang->blocked == "The plug-in hangs while loading");
    REQUIRE(s.saveCache());

    // From the cache: nothing is probed again, the blocklist included.
    Scanner c(options(t));
    REQUIRE(c.loadCache());
    c.scanAll({dir});
    CHECK(c.probesRun() == 0);
    REQUIRE(c.find(crash->path) != nullptr);
    CHECK(c.find(crash->path)->blocked == crash->blocked);
    CHECK(c.plugin("org.freesp16.example-synth") != nullptr);
    CHECK(c.find(synth->path)->plugins[0].outChannels == 2);

    // A cached desktop acceptance cannot stand in for a scan with the unit's stricter ABI.
    auto unitOptions = options(t);
    unitOptions.abi.unit = true;
    Scanner strict(unitOptions);
    CHECK_FALSE(strict.loadCache());

    // A changed binary is probed again; so is an unblocked one.
    const std::string copy = t.path + "/copy.clap";
    fs::copy_file(plugintest::exampleSynth(), copy);
    c.scan(copy);
    CHECK(c.probesRun() == 1);
    c.scan(copy);
    CHECK(c.probesRun() == 1);
    fs::last_write_time(copy, fs::last_write_time(copy) + std::chrono::seconds(5));
    c.scan(copy);
    CHECK(c.probesRun() == 2);
    c.unblock(crash->path);
    c.scan(crash->path);
    CHECK(c.probesRun() == 3);

    // A damaged cache is refused.
    const char junk[] = "garbage\n";
    REQUIRE(base::os::writeFileSynced(t.path + "/cache.txt", {reinterpret_cast<const std::byte*>(junk), sizeof junk - 1}));
    Scanner d(options(t));
    CHECK_FALSE(d.loadCache());
    const char previousCache[] = "sp16-clap-cache\t1\nend\n";
    REQUIRE(base::os::writeFileSynced(t.path + "/cache.txt",
                                      {reinterpret_cast<const std::byte*>(previousCache), sizeof previousCache - 1}));
    CHECK_FALSE(d.loadCache());
}

TEST_CASE("scanner: the search path", "[plugin][scan]")
{
    const auto saved = base::os::environment("CLAP_PATH");
    ::setenv("CLAP_PATH", "/a/b:/c", 1);
    const auto dirs = Scanner::defaultSearchPaths();
    if (saved)
        ::setenv("CLAP_PATH", saved->c_str(), 1);
    else
        ::unsetenv("CLAP_PATH");
    REQUIRE(dirs.size() == 5);
    CHECK(dirs[0] == "/a/b");
    CHECK(dirs[1] == "/c");
    CHECK(dirs[2] == base::os::homeDirectory() + "/.clap");
    CHECK(dirs[3] == "/usr/lib/clap");
}

TEST_CASE("scanner: first search root wins even with duplicates in an old cache", "[plugin][scan]")
{
    TempDir t;
    const auto shared = fs::path(t.path) / "z-stick" / "Plugins";
    const auto other = fs::path(t.path) / "a-other";
    const auto nested = shared / "a/b/c/d";
    fs::create_directories(nested);
    fs::create_directories(shared / "desktop.clap");
    fs::create_directories(other);
    const auto winner = nested / "Synth.CLAP";
    const auto sameRoot = shared / "z.clap";
    const auto fallback = other / "a.clap";
    for (const auto& path : {winner, sameRoot, fallback, shared / "desktop.clap/inside.clap"})
        fs::copy_file(plugintest::exampleSynth(), path);
    const auto canonical = [](const fs::path& p) { return fs::weakly_canonical(p).string(); };
    Scanner old(options(t));
    old.scanAll({other.string(), shared.string()});
    REQUIRE(old.saveCache());

    Scanner current(options(t));
    REQUIRE(current.loadCache());
    current.scanAll({shared.string(), other.string()});
    REQUIRE(current.files().size() == 3);
    CHECK(current.probesRun() == 0);
    CHECK(current.files()[0].path == canonical(winner));
    CHECK(current.files()[1].plugins.at(0).shadowedBy == canonical(winner));
    CHECK(current.files()[2].plugins.at(0).shadowedBy == canonical(winner));
    plugin::host::PluginRef ref {"org.freesp16.example-synth", canonical(fallback), {}, {}, false};
    CHECK(plugin::host::resolveBinary(ref, current).value() == canonical(winner));
    fs::remove(winner);
    fs::remove(sameRoot);
    current.scanAll({shared.string(), other.string()});
    REQUIRE(current.files().size() == 1);
    CHECK(current.find(winner.string()) == nullptr);
    CHECK(plugin::host::resolveBinary(ref, current).value() == canonical(fallback));
}

TEST_CASE("scanner: a renamed release wins over its old file in the same search root", "[plugin][scan]")
{
    TempDir t;
    const auto shared = fs::path(t.path) / "z-stick" / "Plugins";
    const auto other = fs::path(t.path) / "a-other";
    fs::create_directories(shared / "nested");
    fs::create_directories(other);
    const auto canonical = [](const fs::path& p) { return fs::weakly_canonical(p).string(); };
    const std::string id = "org.freesp16.example-synth";
    // Each old file name. A FAT32 stick can hold it in another case.
    const auto [oldName, newName] = GENERATE(table<std::string, std::string>({{"Syllable.clap", "Zilla.clap"},
                                                                              {"SYLLABLE.CLAP", "Zilla.clap"},
                                                                              {"minitonic.clap", "Fonic.clap"},
                                                                              {"Riptide.clap", "Mist.clap"},
                                                                              {"TB-MPC-3-P-0.clap", "Slink.clap"},
                                                                              {"TB-MPC-3-P-0.clap", "nested/z.clap"}}));
    CAPTURE(oldName, newName);
    const auto old = shared / oldName;
    fs::copy_file(plugintest::exampleSynth(), old);
    Scanner s(options(t));
    const plugin::host::PluginRef ref {id, canonical(old), {}, {}, false};

    // Alone, or before a copy in a later search root, the old file still loads.
    const auto later = other / "a.clap";
    fs::copy_file(plugintest::exampleSynth(), later);
    s.scanAll({shared.string(), other.string()});
    REQUIRE(s.files().size() == 2);
    CHECK(s.files()[0].path == canonical(old));
    CHECK(s.files()[0].plugins.at(0).usable());
    CHECK(s.files()[1].plugins.at(0).shadowedBy == canonical(old));
    CHECK(plugin::host::resolveBinary(ref, s).value() == canonical(old));

    // Beside the renamed release it is the duplicate, and a project that names the old file gets the release.
    const auto release = shared / newName;
    fs::copy_file(plugintest::exampleSynth(), release);
    s.scanAll({shared.string(), other.string()});
    REQUIRE(s.files().size() == 3);
    CHECK(s.files()[0].path == canonical(release));
    CHECK(s.files()[0].plugins.at(0).usable());
    CHECK(s.files()[1].path == canonical(old));
    CHECK(s.files()[1].plugins.at(0).shadowedBy == canonical(release));
    CHECK(s.files()[2].plugins.at(0).shadowedBy == canonical(release));
    CHECK(plugin::host::resolveBinary(ref, s).value() == canonical(release));
}

TEST_CASE("scanner: of two copies of a plug-in the newer one is used", "[plugin][scan]")
{
    TempDir t;
    const auto bundled = fs::path(t.path) / "driftos-system" / "Plugins";
    const auto own = fs::path(t.path) / "Plugins";
    fs::create_directories(bundled);
    fs::create_directories(own);
    const auto folders = sharedPluginFolders(t.path);
    REQUIRE(folders == std::vector {own.string(), bundled.string()});
    const auto canonical = [](const fs::path& p) { return fs::weakly_canonical(p).string(); };
    const std::string id = "org.freesp16.example-synth";
    // Cached probe results stand in for the binaries, so that each copy can have its own version.
    const auto copy = [&](const fs::path& path, std::string_view version) {
        fs::copy_file(plugintest::exampleSynth(), path, fs::copy_options::overwrite_existing);
        return std::pair {canonical(path), std::string(version)};
    };
    const auto used = [&](const std::vector<std::pair<std::string, std::string>>& versions) {
        auto o = options(t);
        Scanner first(o);
        first.scanAll(folders);
        REQUIRE(first.files().size() == versions.size());
        REQUIRE(first.saveCache());
        const auto version = first.files()[0].plugins.at(0).info.version;
        auto text = [&] {
            std::ifstream in(o.cacheFile, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }();
        for (const auto& [path, wanted] : versions)
        {
            const auto field = "\t" + version + "\t";
            const auto file = text.find(path);
            REQUIRE(file != std::string::npos);
            const auto at = text.find(field, file);
            REQUIRE(at != std::string::npos);
            text.replace(at, field.size(), "\t" + wanted + "\t");
        }
        std::ofstream(o.cacheFile, std::ios::binary) << text;
        Scanner scanner(o);
        REQUIRE(scanner.loadCache());
        scanner.scanAll(folders);
        CHECK(scanner.probesRun() == 0);
        // Exactly one copy is offered, the others name it, and a project that names any of them gets it.
        std::string winner;
        for (const auto& file : scanner.files())
            if (file.plugins.at(0).shadowedBy.empty())
            {
                CHECK(winner.empty());
                winner = file.path;
            }
        for (const auto& file : scanner.files())
        {
            CHECK((file.path == winner || file.plugins.at(0).shadowedBy == winner));
            CHECK(plugin::host::resolveBinary({id, file.path, {}, {}, false}, scanner).value() == winner);
        }
        return fs::path(winner);
    };

    const auto shipped = bundled / "Synth.clap", old = own / "Synth.clap", another = own / "z.clap";
    struct Case
    {
        const char* bundled;
        const char* own;
        bool ownWins;
    };
    for (const auto& [ours, theirs, ownWins] : {Case {"0.6.8", "0.6.6", false}, {"0.6.8", "0.6.8", true},
                                                {"0.6.8", "0.6.10", true}, {"0.10.0", "0.9.31", false},
                                                {"0.4.4-sp16.29", "0.4.4-sp16.3", false}, {"0.4.4", "0.4.4-sp16.29", true},
                                                {"1.0", "01.0", true}, {"0.4.5-cf8a547", "0.4.5", false}})
    {
        CAPTURE(ours, theirs);
        const auto a = copy(shipped, ours), b = copy(old, theirs);
        CHECK(used({a, b}) == fs::path(canonical(ownWins ? old : shipped)));
    }
    // The same for more copies, and for two that the user added: an update is used under any file name.
    CHECK(used({copy(shipped, "1.0"), copy(old, "1.1"), copy(another, "1.2")}) == fs::path(canonical(another)));
    CHECK(used({copy(shipped, "1.0"), copy(old, "1.2"), copy(another, "1.1")}) == fs::path(canonical(old)));
    CHECK(used({copy(shipped, "1.0"), copy(old, "1.2"), copy(another, "1.2")}) == fs::path(canonical(old)));
    CHECK(used({copy(shipped, "1.0"), copy(old, "0.9"), copy(another, "1.2")}) == fs::path(canonical(another)));
    // Leftovers of an earlier release in the merged folder: the same plug-in under two bundled names.
    const auto renamed = bundled / "Renamed.clap";
    fs::remove(old);
    fs::remove(another);
    CHECK(used({copy(shipped, "0.9"), copy(renamed, "1.0")}) == fs::path(canonical(renamed)));
    CHECK(used({copy(shipped, "1.0"), copy(renamed, "0.9")}) == fs::path(canonical(shipped)));
}

TEST_CASE("scanner: a half-copied bundled plug-in leaves the earlier copy in use", "[plugin][scan]")
{
    TempDir t;
    const auto bundled = fs::path(t.path) / "driftos-system" / "Plugins";
    const auto own = fs::path(t.path) / "Plugins";
    fs::create_directories(bundled);
    fs::create_directories(own);
    const auto folders = sharedPluginFolders(t.path);
    REQUIRE(folders == std::vector {own.string(), bundled.string()});
    fs::copy_file(plugintest::exampleSynth(), own / "Synth.clap");
    fs::copy_file(plugintest::exampleSynth(), bundled / "Synth.clap");
    fs::resize_file(bundled / "Synth.clap", fs::file_size(bundled / "Synth.clap") / 2);
    auto o = options(t);
    Scanner s(o);
    s.scanAll(folders);
    REQUIRE(s.files().size() == 2);
    CHECK_FALSE(s.files()[1].blocked.empty());
    CHECK(s.files()[0].plugins.at(0).shadowedBy.empty());
    const plugin::host::PluginRef ref {"org.freesp16.example-synth", s.files()[1].path, {}, {}, false};
    CHECK(plugin::host::resolveBinary(ref, s).value() == s.files()[0].path);
}

TEST_CASE("scanner: finds the plug-ins of every program on a stick", "[plugin][scan]")
{
    TempDir t;
    const fs::path stick = t.path;
    CHECK(sharedPluginFolders(stick) == std::vector {(stick / "Plugins").string()});
    CHECK(sharedPluginFolders(stick / "absent") == std::vector {(stick / "absent/Plugins").string()});
    // A plug-in of its own in each place, and folders that are not a program's.
    for (const auto* folder : {"Plugins", "sp16app-system/Plugins", "driftos-system/Plugins", "Other-SYSTEM/Plugins",
                               "driftos-data/Plugins", "-system/Plugins", ".hidden-system/Plugins",
                               "apps/sp16app/Plugins", "Backup/driftos-system/Plugins"})
    {
        fs::create_directories(stick / folder);
        fs::copy_file(plugintest::exampleSynth(), stick / folder / "Synth.clap");
    }
    fs::create_directories(stick / "empty-system");
    std::ofstream(stick / "file-system") << "not a folder";
    const auto folders = sharedPluginFolders(stick);
    CHECK(folders == std::vector {(stick / "Plugins").string(), (stick / "Other-SYSTEM/Plugins").string(),
                                  (stick / "driftos-system/Plugins").string(), (stick / "sp16app-system/Plugins").string()});
    CHECK(Scanner::findBinaries(folders).size() == 4);
}

TEST_CASE("scanner: leaves out the hidden files macOS writes on a stick", "[plugin][scan]")
{
    TempDir t;
    const auto shared = fs::path(t.path) / "Plugins";
    fs::create_directories(shared / "Synth");
    fs::create_directories(shared / ".Trashes");
    fs::copy_file(plugintest::exampleSynth(), shared / "Synth/Synth.clap");
    fs::copy_file(plugintest::exampleSynth(), shared / ".Trashes/Old.clap");
    std::ofstream(shared / "Synth/._Synth.clap") << "AppleDouble";
    Scanner s(options(t));
    s.scanAll({shared.string()});
    REQUIRE(s.files().size() == 1);
    CHECK(s.files()[0].plugins.at(0).usable());
}
