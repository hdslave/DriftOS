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
    o.cacheFile = t.path + "/cache.txt";
    o.workDir = t.path;
    return o;
}
// For a case that waits for a plug-in that hangs.
ScanOptions shortOptions(const TempDir& t)
{
    ScanOptions o = options(t);
    o.timeoutNs = 1'500'000'000;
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
    CHECK(synth->offersInstrument());
    CHECK(synth->notes);
    CHECK(synth->outChannels == 2);
    CHECK(byId(r.value(), "test.synth.midi") != nullptr);
    const auto* dual = byId(r.value(), "test.live.clap");
    const auto* live = byId(r.value(), "test.live.midi");
    REQUIRE(dual != nullptr);
    REQUIRE(live != nullptr);
    CHECK(dual->info.instrument);
    CHECK(dual->offersInstrument());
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
    p.info.version = "0.4.4-sp16.29";
    ScannedPlugin back;
    REQUIRE(parsePluginLine(splitFields(pluginLine(p)), back));
    CHECK(back.info.name == p.info.name);
    CHECK(back.info.version == p.info.version);
    CHECK(back.info.features == p.info.features);
    CHECK(back.outChannels == 2);
}

TEST_CASE("probe: Spirals and re:encode are offered only as effects even from an older scan", "[plugin][scan]")
{
    ScannedPlugin fx;
    fx.info.instrument = fx.info.effect = fx.notes = true;
    fx.inChannels = fx.outChannels = 2;
    fx.info.features = {"audio-effect", "stereo"};
    for (const char* id : {"com.hdslave.spirals", "com.hdslave.re-encode"})
    {
        INFO(id);
        fx.info.id = id;
        if (fx.info.id == "com.hdslave.re-encode")
            fx.info.features.emplace_back("instrument");
        CHECK_FALSE(fx.offersInstrument());

        ScannedPlugin cached;
        REQUIRE(parsePluginLine(splitFields(pluginLine(fx)), cached));
        CHECK(cached.usable());
        CHECK(cached.notes);
        CHECK(cached.info.effect);
        CHECK_FALSE(cached.offersInstrument());
        cached.info.id += ".other";
        CHECK(cached.offersInstrument());
    }
}

// [serial]: on a busy machine, a crash or a good plug-in can take longer than the 1.5 s that a hang is told by.
TEST_CASE("scanner: probes in a child process, blocklists crashes and hangs, caches", "[plugin][scan][serial]")
{
    TempDir t;
    const std::string dir = fs::path(plugintest::exampleSynth()).parent_path().string();
    const auto found = Scanner::findBinaries({dir});
    REQUIRE(found.size() >= 5);

    Scanner s(shortOptions(t));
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
    CHECK(crash->failures == 1);
    CHECK(crash->blocked == "The plug-in crashes while loading");
    const auto* hang = s.find(fs::weakly_canonical(plugintest::fixture("clap_hang_fixture.clap")).string());
    REQUIRE(hang != nullptr);
    CHECK(hang->failures == 1);
    CHECK(hang->blocked == "The plug-in hangs while loading");
    REQUIRE(s.saveCache());

    // The next start repeats the two checks that did not finish, and nothing else.
    {
        Scanner again(shortOptions(t));
        REQUIRE(again.loadCache());
        again.scanAll({dir});
        CHECK(again.probesRun() == 2);
        REQUIRE(again.saveCache());
    }

    // From the cache: nothing is probed again, the blocklist included.
    Scanner c(shortOptions(t));
    REQUIRE(c.loadCache());
    c.scanAll({dir});
    CHECK(c.probesRun() == 0);
    REQUIRE(c.find(crash->path) != nullptr);
    CHECK(c.find(crash->path)->blocked == crash->blocked);
    CHECK(c.plugin("org.freesp16.example-synth") != nullptr);
    CHECK(c.find(synth->path)->plugins[0].outChannels == 2);

    // A cached desktop acceptance cannot stand in for a scan with the unit's stricter ABI.
    auto unitOptions = shortOptions(t);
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
    Scanner d(shortOptions(t));
    CHECK_FALSE(d.loadCache());
    const char previousCache[] = "sp16-clap-cache\t1\nend\n";
    REQUIRE(base::os::writeFileSynced(t.path + "/cache.txt",
                                      {reinterpret_cast<const std::byte*>(previousCache), sizeof previousCache - 1}));
    CHECK_FALSE(d.loadCache());
}

// The first start after an update checks every plug-in. Side by side they give what they give one by one, in the same
// order, and one that hangs holds none of the others up.
TEST_CASE("scanner: checks side by side", "[plugin][scan][serial]")
{
    TempDir t;
    const std::string dir = fs::path(plugintest::exampleSynth()).parent_path().string();
    const auto copies = fs::path(t.path) / "copies";
    fs::create_directories(copies);
    for (const char* name : {"a.clap", "b.clap"}) // duplicates: the first search root's file wins
        fs::copy_file(plugintest::exampleSynth(), copies / name);
    const std::vector<std::string> dirs {copies.string(), dir};

    Scanner one(shortOptions(t));
    one.scanAll(dirs);
    auto sideBySide = shortOptions(t);
    sideBySide.atOnce = 4;
    Scanner four(sideBySide);
    four.scanAll(dirs);
    CHECK(four.probesRun() == one.probesRun());
    REQUIRE(four.files().size() == one.files().size());
    int plugins = 0, blocked = 0, shadowed = 0;
    for (std::size_t i = 0; i < one.files().size(); ++i)
    {
        const auto &a = one.files()[i], &b = four.files()[i];
        INFO(a.path);
        CHECK(b.path == a.path);
        CHECK(b.size == a.size);
        CHECK(b.mtime == a.mtime);
        CHECK(b.blocked == a.blocked);
        CHECK(b.failures == a.failures);
        blocked += a.blocked.empty() ? 0 : 1;
        REQUIRE(b.plugins.size() == a.plugins.size());
        for (std::size_t k = 0; k < a.plugins.size(); ++k)
        {
            CHECK(pluginLine(b.plugins[k]) == pluginLine(a.plugins[k]));
            CHECK(b.plugins[k].info.path == a.plugins[k].info.path);
            CHECK(b.plugins[k].shadowedBy == a.plugins[k].shadowedBy);
            ++plugins;
            shadowed += a.plugins[k].shadowedBy.empty() ? 0 : 1;
        }
    }
    CHECK(plugins >= 3);
    CHECK(blocked >= 2); // the crash and the hang
    CHECK(shadowed >= 2);

    // The cache answers for all but the two that did not finish.
    REQUIRE(four.saveCache());
    Scanner again(sideBySide);
    REQUIRE(again.loadCache());
    again.scanAll(dirs);
    CHECK(again.probesRun() == 2);
}

// A slow stick or a moment without memory ends a check as a broken plug-in does. That one failure used to keep a good
// plug-in out of the list for as long as its file did not change.
TEST_CASE("scanner: a check that did not finish is repeated once at the next start", "[plugin][scan]")
{
    TempDir t;
    const std::string folder = t.path + "/Plugins", file = folder + "/synth.clap";
    fs::create_directories(folder);
    fs::copy_file(plugintest::exampleSynth(), file);
    bool trouble = false;
    const auto start = [&](std::size_t probes) { // an app start; true: the plug-in can be used
        auto o = options(t);
        if (trouble) // a probe that dies. (Under qemu the shell does not even start, which is as good)
        {
            o.probeExe = "/bin/sh";
            o.probeArgs = {"-c", "kill -SEGV $$", "probe"};
        }
        Scanner s(o);
        (void) s.loadCache(); // none before the first start
        s.scanAll({folder});
        CHECK(s.probesRun() == probes);
        REQUIRE(s.saveCache());
        return s.plugin("org.freesp16.example-synth") != nullptr;
    };
    const auto touch = [&] { fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(5)); };

    trouble = true;
    CHECK_FALSE(start(1));
    trouble = false;
    CHECK(start(1));
    CHECK(start(0));

    // Failed twice: not tried at every start, a plug-in that hangs would hold each one up. A new file is.
    touch();
    trouble = true;
    CHECK_FALSE(start(1));
    CHECK_FALSE(start(1));
    trouble = false;
    CHECK_FALSE(start(0));
    touch();
    CHECK(start(1));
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
