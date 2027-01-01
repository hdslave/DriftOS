#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/LibraryFiles.h"
#include "domain/Projects.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>

namespace files = domain::libraryFiles;
namespace fs = std::filesystem;

TEST_CASE("Files refuses stale moves and ambiguous metadata without claiming a successful rename",
          "[library-files][file-workflows]")
{
    const auto path = fs::temp_directory_path() / ("file-review-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Samples");
    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    const files::Change move {path / "Samples/old.wav", path / "Samples/new.wav"};
    const auto metadata = move.source.string() + ".DAT";
    constexpr std::string_view contents = "original";
    const auto bytes = std::as_bytes(std::span(contents));
    REQUIRE(base::os::writeFileSynced(move.source.string(), bytes));
    REQUIRE(base::os::writeFileSynced(metadata, bytes));
    const auto refs = files::references(catalog, {&move, 1});
    REQUIRE(refs);
    SECTION("source replaced") { REQUIRE(base::os::writeFileSynced(move.source.string(), bytes.first(3))); }
    SECTION("metadata replaced") { REQUIRE(base::os::writeFileSynced(metadata, bytes.first(4))); }
    SECTION("source is gone and an unrelated destination exists")
    {
        REQUIRE(fs::remove(move.source));
        REQUIRE(base::os::writeFileSynced(move.target.string(), bytes));
    }
    SECTION("a sidecar directory cannot be copied or removed")
    {
        REQUIRE(fs::remove(metadata));
        REQUIRE(fs::create_directory(metadata));
        CHECK_FALSE(files::copy(move));
    }
    SECTION("two spellings must never lose one of the sidecars")
    {
        const auto lower = move.source.string() + ".dat";
        if (! fs::exists(lower))
        {
            REQUIRE(base::os::writeFileSynced(lower, bytes));
            CHECK_FALSE(files::copy(move));
        }
        else
            REQUIRE(base::os::writeFileSynced(metadata, bytes.first(2)));
    }
    files::RelinkedProject progress;
    progress.removed = 1;
    CHECK_FALSE(files::relocate(catalog, {&move, 1}, refs.value(), &progress));
    CHECK(progress.removed == 0);
    CHECK(fs::exists(metadata));
    if (fs::exists(move.source))
        CHECK_FALSE(fs::exists(move.target));
    else
        CHECK(fs::file_size(move.target) == bytes.size());
    fs::remove_all(path);
}

TEST_CASE("Files moves linked samples with sidecars and can restore an unused file", "[library-files]")
{
    const auto path = fs::temp_directory_path() / ("hdslave-files-test-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Projects");
    fs::create_directories(path / "Samples");
    fs::create_directories(path / "Imported");
    const auto source = path / "Samples" / "old.wav";
    const auto target = path / "Imported" / "new.wav";
    const auto free = path / "Samples" / "free.wav";
    constexpr std::string_view contents = "generated file";
    const auto bytes = std::as_bytes(std::span(contents));
    REQUIRE(base::os::writeFileSynced(source.string(), bytes));
    REQUIRE(base::os::writeFileSynced(source.string() + ".DAT", bytes));
    REQUIRE(base::os::writeFileSynced(free.string(), bytes));

    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    const auto bundle = domain::projects::bundleFor(catalog.projects, "Demo");
    auto p = model::newProject();
    p->samples.push_back({"sha256:synthetic", "$Lib/Samples/old.wav", "old.wav", {}});
    p->scenes[1].tracks[0].playback.sample = p->samples[0].id;
    REQUIRE(services::store::saveBundle(*p, bundle));
    const auto removableProjects = path / "Removable" / "Projects";
    fs::create_directories(removableProjects);
    const auto removableBundle = domain::projects::bundleFor(removableProjects, "Other");
    REQUIRE(services::store::saveBundle(*p, removableBundle));
    catalog.nativeRoots.push_back(removableProjects);
    const auto openBundle = domain::projects::bundleFor(path / "Imported", "Opened Elsewhere");
    REQUIRE(services::store::saveBundle(*p, openBundle));
    catalog.roots.bundle = openBundle;

    auto unused = files::unused(catalog, path / "Samples", {});
    REQUIRE(unused);
    CHECK(unused.value() == std::vector<fs::path>{free});

    const files::Change change {source, target};
    auto refs = files::references(catalog, {&change, 1});
    REQUIRE(refs);
    CHECK(refs.value().native == std::vector<fs::path>{openBundle, bundle, removableBundle});
    const auto autosaves = path / "System" / "autosave";
    fs::create_directories(autosaves);
    const auto recovery = autosaves / "Demo.sixteen";
    namespace store = services::store;
    store::cbor::Value header(store::cbor::Map {});
    header.set(1, "freesp16-autosave");
    header.set(2, "Demo");
    header.set(3, bundle.string());
    header.set(4, static_cast<std::int64_t>(store::Autosave::stampOf(bundle)));
    store::SaveOptions backup;
    backup.extraFiles.emplace_back(store::Autosave::kHeaderFile, store::cbor::encode(header));
    REQUIRE(store::saveBundle(*p, recovery, backup));
    auto protectedRefs = files::references(catalog, {&change, 1});
    REQUIRE(protectedRefs);
    CHECK(protectedRefs.value().recovery == std::vector<fs::path>{recovery});
    CHECK_FALSE(files::relocate(catalog, {&change, 1}, protectedRefs.value()));
    CHECK(fs::exists(source));
    fs::remove_all(recovery);
    REQUIRE(base::os::writeFileSynced(target.string() + ".DaT", bytes));
    CHECK_FALSE(files::relocate(catalog, {&change, 1}, refs.value()));
    CHECK(fs::exists(source.string() + ".DAT"));
    CHECK_FALSE(fs::exists(target));
    fs::remove(target.string() + ".DaT");
    files::RelinkedProject result;
    REQUIRE(files::relocate(catalog, {&change, 1}, refs.value(), &result));
    CHECK(result.removed == 1);
    CHECK_FALSE(fs::exists(source.string() + ".DAT"));
    CHECK_FALSE(fs::exists(source));
    CHECK_FALSE(fs::exists(source.string() + ".dat"));
    CHECK(fs::exists(target));
    CHECK(fs::exists(target.string() + ".dat"));
    auto updated = services::store::openBundle(bundle);
    REQUIRE(updated);
    CHECK(updated.value().project->samples[0].path == "$Lib/Imported/new.wav");
    CHECK(updated.value().project->scenes[1].tracks[0].playback.sample == p->samples[0].id);
    for (const auto& saved : {openBundle, removableBundle})
    {
        auto reopened = services::store::openBundle(saved);
        REQUIRE(reopened);
        CHECK(reopened.value().project->samples[0].path == "$Lib/Imported/new.wav");
    }

    const auto confirmed = files::inspectTrashSource(path, free);
    REQUIRE(confirmed);
    REQUIRE(base::os::writeFileSynced(free.string(), bytes.first(3)));
    CHECK_FALSE(files::trash(confirmed.value()));
    REQUIRE(fs::exists(free));
    const auto beforeTrash = files::trashed(path);
    REQUIRE(beforeTrash);
    CHECK(beforeTrash.value().empty());

    REQUIRE(files::trash(path, free));
    CHECK_FALSE(fs::exists(free));
    auto trash = files::trashed(path);
    REQUIRE(trash);
    REQUIRE(trash.value().size() == 1);
    REQUIRE(base::os::writeFileSynced(free.string(), bytes));
    CHECK_FALSE(files::restore(path, trash.value().front()));
    REQUIRE(fs::remove(free));
    REQUIRE(files::restore(path, trash.value().front()));
    CHECK(fs::exists(free));
    CHECK_FALSE(files::restore(path, trash.value().front()));
    fs::remove_all(path);
}

TEST_CASE("Files moves a sample out of a project's own folder, and into it", "[library-files]")
{
    const bool out = GENERATE(true, false), isOpen = GENERATE(true, false);
    CAPTURE(out, isOpen);
    const auto path = fs::temp_directory_path() / ("hdslave-files-own-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Projects");
    fs::create_directories(path / "Samples");
    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    const auto bundle = domain::projects::bundleFor(catalog.projects, "Demo");
    const std::string inside = "$Bundle/kick.wav", outside = "$Lib/Samples/kick.wav";
    auto p = model::newProject();
    p->samples.push_back({"sha256:synthetic", out ? inside : outside, "kick", {}});
    p->scenes[1].tracks[0].playback.sample = p->samples[0].id;
    REQUIRE(services::store::saveBundle(*p, bundle));
    if (isOpen)
        catalog.roots.bundle = bundle;
    fs::create_directories(bundle / "samples");
    files::Change change {bundle / "samples" / "kick.wav", path / "Samples" / "kick.wav"};
    if (! out)
        std::swap(change.source, change.target);
    constexpr std::string_view contents = "generated file";
    const auto bytes = std::as_bytes(std::span(contents));
    REQUIRE(base::os::writeFileSynced(change.source.string(), bytes));
    REQUIRE(base::os::writeFileSynced(change.source.string() + ".dat", bytes));

    const auto refs = files::references(catalog, {&change, 1});
    REQUIRE(refs);
    CHECK(refs.value().native == std::vector<fs::path> {bundle});
    const auto moved = files::relocate(catalog, {&change, 1}, refs.value());
    INFO((moved ? std::string {} : moved.error().message));
    CHECK(moved);
    CHECK_FALSE(fs::exists(change.source));
    CHECK_FALSE(fs::exists(change.source.string() + ".dat"));
    CHECK(fs::exists(change.target));
    CHECK(fs::exists(change.target.string() + ".dat"));
    const auto updated = services::store::openBundle(bundle);
    REQUIRE(updated);
    CHECK(updated.value().project->samples[0].path == (out ? outside : inside));
    fs::remove_all(path);
}

TEST_CASE("Files moves a sample a project with frozen tracks uses, without opening their recordings", "[library-files]")
{
    const auto path = fs::temp_directory_path() / ("hdslave-files-frozen-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Projects");
    fs::create_directories(path / "Samples");
    fs::create_directories(path / "Imported");
    const auto source = path / "Samples" / "old.wav";
    const auto target = path / "Imported" / "new.wav";
    constexpr std::string_view contents = "generated file";
    REQUIRE(base::os::writeFileSynced(source.string(), std::as_bytes(std::span(contents))));
    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    const auto bundle = domain::projects::bundleFor(catalog.projects, "Demo");
    auto p = model::newProject();
    p->samples.push_back({"sha256:synthetic", "$Lib/Samples/old.wav", "old.wav", {}});
    p->scenes[1].tracks[0].playback.sample = p->samples[0].id;
    // Scene 1: a frozen track whose recording the bundle holds. Scene 2: one whose recording is lost.
    const std::vector<std::byte> wav(4096, std::byte {7});
    auto audio = services::store::freeze::create(wav);
    REQUIRE(audio);
    const auto kept = audio.value().id;
    for (int s : {0, 1})
    {
        auto& t = p->scenes[static_cast<std::size_t>(s)].tracks[2];
        t.type = model::TrackType::Plugin;
        t.plugin.id = "test.synth.clap";
        t.plugin.frozen = model::FrozenLoop {};
        if (s == 0)
            t.plugin.frozen->audio = audio.value();
        else
            t.plugin.frozen->audio.id = std::string(64, 'a');
    }
    REQUIRE(services::store::saveBundle(*p, bundle));
    const auto recording = bundle / "frozen" / (kept + ".wav");
    REQUIRE(fs::is_regular_file(recording));
    // No room for working copies: opening a recording would fail too.
    struct Root
    {
        ~Root() { services::store::freeze::setWorkingRoot({}); }
    } root;
    const auto blocked = path / "blocked";
    REQUIRE(base::os::writeFileSynced(blocked.string(), std::as_bytes(std::span(contents))));
    services::store::freeze::setWorkingRoot(blocked);

    const files::Change change {source, target};
    auto refs = files::references(catalog, {&change, 1});
    REQUIRE(refs);
    CHECK(refs.value().native == std::vector<fs::path> {bundle});
    REQUIRE(files::relocate(catalog, {&change, 1}, refs.value()));
    CHECK(fs::exists(target));
    services::store::freeze::setWorkingRoot({});
    // The rewrite keeps the recording the bundle holds, and both references.
    CHECK(fs::is_regular_file(recording));
    auto updated = services::store::openBundle(bundle, {.recordings = false});
    REQUIRE(updated);
    CHECK(updated.value().project->samples[0].path == "$Lib/Imported/new.wav");
    CHECK(updated.value().project->scenes[0].tracks[2].plugin.frozen->audio.id == kept);
    CHECK(updated.value().project->scenes[1].tracks[2].plugin.frozen->audio.id == std::string(64, 'a'));
    fs::remove_all(path);
}

TEST_CASE("Files moves a sample of a project holding a newer build's values, and counts those the move replaces",
          "[library-files][enum-values]")
{
    const auto path = fs::temp_directory_path() / ("hdslave-files-newer-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Projects");
    fs::create_directories(path / "Samples");
    fs::create_directories(path / "Imported");
    constexpr std::string_view contents = "generated file";
    const auto bytes = std::as_bytes(std::span(contents));
    const auto used = path / "Samples" / "used.wav", plain = path / "Samples" / "plain.wav",
               free = path / "Samples" / "free.wav";
    for (const auto& f : {used, plain, free})
        REQUIRE(base::os::writeFileSynced(f.string(), bytes));

    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    // Saved by a newer build: an effect type (scene-01.cbor) and a PATTERN QUANTIZE (project.cbor) this one does not
    // name, written as the numbers they are.
    auto newer = model::newProject();
    newer->samples.push_back({"sha256:used", "$Lib/Samples/used.wav", "used.wav", {}});
    newer->scenes[0].tracks[0].insertFx[0].type = static_cast<model::EffectType>(99);
    newer->settings.patternQuantize = static_cast<model::QuantizeUnit>(77);
    const auto newerBundle = domain::projects::bundleFor(catalog.projects, "Newer");
    REQUIRE(services::store::saveBundle(*newer, newerBundle));
    auto mine = model::newProject();
    mine->samples.push_back({"sha256:plain", "$Lib/Samples/plain.wav", "plain.wav", {}});
    const auto mineBundle = domain::projects::bundleFor(catalog.projects, "Mine");
    REQUIRE(services::store::saveBundle(*mine, mineBundle));

    // Its samples count as used (the scan does not fail over it).
    auto unused = files::unused(catalog, path / "Samples", {});
    REQUIRE(unused);
    CHECK(unused.value() == std::vector<fs::path> {free});

    // A sample it does not use moves.
    const files::Change other {plain, path / "Imported" / "plain.wav"};
    auto refs = files::references(catalog, {&other, 1});
    REQUIRE(refs);
    CHECK(refs.value().native == std::vector<fs::path> {mineBundle});
    CHECK(refs.value().replaced == 0);
    REQUIRE(files::relocate(catalog, {&other, 1}, refs.value()));
    CHECK(fs::exists(path / "Imported" / "plain.wav"));

    // One it uses moves too: the review counts the value in project.cbor, which the move rewrites with the default.
    const files::Change its {used, path / "Imported" / "used.wav"};
    const auto theirs = files::references(catalog, {&its, 1});
    REQUIRE(theirs);
    CHECK(theirs.value().native == std::vector<fs::path> {newerBundle});
    CHECK(theirs.value().replaced == 1);
    REQUIRE(files::relocate(catalog, {&its, 1}, theirs.value()));
    CHECK_FALSE(fs::exists(used));
    const auto reopened = services::store::openBundle(newerBundle);
    REQUIRE(reopened);
    CHECK_FALSE(reopened.value().readOnly);
    CHECK(reopened.value().project->samples[0].path == "$Lib/Imported/used.wav");
    CHECK(reopened.value().unknownValues[0] == 0); // replaced
    CHECK(reopened.value().unknownValues[1] == 1); // scene-01.cbor carried over with its value
    fs::remove_all(path);
}

TEST_CASE("Files does not check or rewrite a damaged project", "[library-files][enum-values]")
{
    const auto path = fs::temp_directory_path() / ("hdslave-files-damaged-" + std::to_string(base::os::processId()));
    fs::remove_all(path);
    fs::create_directories(path / "Projects");
    fs::create_directories(path / "Samples");
    constexpr std::string_view contents = "generated file";
    const auto used = path / "Samples" / "used.wav";
    REQUIRE(base::os::writeFileSynced(used.string(), std::as_bytes(std::span(contents))));
    files::Catalog catalog;
    catalog.projects = path / "Projects";
    catalog.roots.library = path;
    auto project = model::newProject();
    project->samples.push_back({"sha256:used", "$Lib/Samples/used.wav", "used.wav", {}});
    const auto bundle = domain::projects::bundleFor(catalog.projects, "Damaged");
    REQUIRE(services::store::saveBundle(*project, bundle));
    // One byte of scene 1 changed, its size kept: its checksum no longer matches.
    const auto chunk = bundle / services::store::sceneChunkName(0);
    auto data = base::os::readFile(chunk.string(), 1u << 20);
    REQUIRE(data);
    REQUIRE_FALSE(data.value().empty());
    data.value().back() ^= std::byte {0x5a};
    REQUIRE(base::os::writeFileSynced(chunk.string(), data.value()));

    const auto opened = services::store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened.value().report.damaged > 0);
    CHECK_FALSE(files::unused(catalog, path / "Samples", {}));
    const files::Change move {used, path / "Samples" / "moved.wav"};
    CHECK_FALSE(files::references(catalog, {&move, 1}));
    CHECK(fs::exists(used));
    fs::remove_all(path);
}

TEST_CASE("Files protects stock samples referenced only in sidecar metadata", "[library-files]")
{
    namespace sp = services::interop::sp16;
    const auto root = fs::temp_directory_path() / ("hdslave-files-stock-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    fs::create_directories(root / "Projects");
    fs::create_directories(root / "Samples");
    const auto used = root / "Samples" / "held.wav";
    const auto free = root / "Samples" / "free.wav";
    const auto stock = root / "Projects" / "stock.prj";
    const auto target = root / "Samples" / "copy.wav";
    constexpr std::string_view data = "generated";
    REQUIRE(base::os::writeFileSynced(used.string(), std::as_bytes(std::span(data))));
    REQUIRE(base::os::writeFileSynced(free.string(), std::as_bytes(std::span(data))));
    REQUIRE(base::os::writeFileSynced(stock.string(), sp::writeContainer({"ProjectData", {}, {}})));
    const sp::Node pb {"PlaybackData", {{"audioSourceUrl", sp::Var::ofString("$Int0/%Smp/held.wav")}}, {}};
    const sp::Node extension {"Extension", {}, {pb}};
    const sp::Node entry {"N", {}, {extension}};
    const sp::Node sidecar {"Sp16xSidecar", {{"v", sp::Var::ofInt(1)}}, {{"Ex", {}, {entry}}}};
    REQUIRE(base::os::writeFileSynced(stock.string() + ".sp16x", sp::writeContainer(sidecar)));

    files::Catalog catalog;
    catalog.projects = root / "MissingNativeProjects";
    catalog.roots.library = root;
    catalog.stockRoots.push_back(root);
    const files::Change move {used, target};
    const auto usedBy = files::references(catalog, {&move, 1});
    REQUIRE(usedBy);
    CHECK(usedBy.value().stock == std::vector<fs::path>{stock});
    CHECK_FALSE(files::relocate(catalog, {&move, 1}, usedBy.value()));
    CHECK(fs::exists(used));
    CHECK_FALSE(fs::exists(target));
    const auto unused = files::unused(catalog, root / "Samples", {});
    REQUIRE(unused);
    CHECK(unused.value() == std::vector<fs::path>{free});

    REQUIRE(base::os::writeFileSynced(target.string() + ".dat", std::as_bytes(std::span(data))));
    CHECK_FALSE(files::copy({free, target}));
    CHECK(fs::exists(free));
    CHECK_FALSE(fs::exists(target));
    CHECK(fs::exists(target.string() + ".dat"));
    fs::remove_all(root);
}

TEST_CASE("FILES distinguishes writable folder contents from protected trees and USB boot files", "[library-files]")
{
    using enum files::WriteLock;
    const auto root = fs::temp_directory_path() / ("hdslave-drive-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    const auto stick = root / "stick";
    const auto library = stick / "PIONEER DJ SAMPLER";
    fs::create_directories(library / "Samples");
    fs::create_directories(stick / "Music");
    const auto usb = [&](const fs::path& name, const fs::path& source = {}) {
        return files::driveProtection(stick, files::DriveKind::BootUsb, stick / name, source).lock;
    };
    const auto plain = [&](const fs::path& name) {
        return files::driveProtection(stick, files::DriveKind::Usb, stick / name).lock;
    };
    const auto internal = [&](const fs::path& name) {
        return files::driveProtection(library, files::DriveKind::Library, library / name).lock;
    };
    for (const auto* name : {"PIONEER DJ SAMPLER/Projects/Song.sixteen.orphan-1", "Music/kick.wav.orphan-12",
                             "PIONEER DJ SAMPLER/Projects/Song.sixteen.orphan-1/samples/kick.wav"}) // data of a project
    {
        CHECK(usb(name) == files::WriteLock::Tree);
        CHECK(plain(name) == files::WriteLock::Tree);
    }
    CHECK(internal("Projects/Song.sixteen.orphan-1") == files::WriteLock::Tree);
    CHECK(internal("Samples/my.orphan-song.wav") == files::WriteLock::None);
    for (const auto* name : {"apps/sampler/main", "AUTOEXEC.bin", "BootMenu.ini", "sampler.CONF",
                             "other-DATA/prefs", "skin-gui", "driftos-app", "DriftOS-App/plug-ins-to-install/new.wav",
                             "sp16app-system/Plugins", "Data/driftos/System", "updates/driftos.zip", "kernel",
                             "System Volume Information", ".hdslave-trash", "PIONEER DJ SAMPLER/sYstem/resume"})
        CHECK(usb(name) == Tree);
    for (const auto* name : {"data/Kit 1/kick.wav", "updates", "kernel/loop.wav", "apps", "drums-app", "live-system",
                             "tour-data", "Plugins", "notes.conf"}) // without a start menu these are the user's own
        CHECK(plain(name) == None);
    for (const auto* name : {"System Volume Information", ".hdslave-trash", "PIONEER DJ SAMPLER/sYstem/resume"})
        CHECK(plain(name) == Tree);
    CHECK(usb("Plugins") == Item); // the user's own plug-ins go in and out
    CHECK(usb("Plugins/Reverb.clap") == None);
    CHECK(usb("Music/private.conf") == None);
    CHECK(usb("Music/data") == None);
    CHECK(usb("Music/skin-gui") == None);
    CHECK(usb("Music/kit-system") == None);
    CHECK(usb("Music/kit-app") == None);
    CHECK(usb("PIONEER DJ SAMPLER") == Item);
    CHECK(usb("TORAIZ/SP-16 Projects") == Item);
    for (const auto* name : {"Samples", "Projects", "Midi", "SCENES", "RenderedAudio"})
        CHECK(internal(name) == Item);
    CHECK(internal("System/settings") == Tree);
    CHECK(internal("Samples/kit/kick.wav") == None);
    const auto program = stick / "other-sampler";
    constexpr std::string_view executable = "\x7f" "ELF more bytes";
    REQUIRE(base::os::writeFileSynced(program.string(), std::as_bytes(std::span(executable))));
    CHECK(usb("other-sampler") == Tree);
    CHECK(usb("renamed", program) == Tree);
    CHECK(usb("Music/other-sampler", program) == None);
    CHECK(files::reachableDrivePath(stick, stick));
    CHECK(files::reachableDrivePath(stick, library / "Samples/new.wav"));
    CHECK_FALSE(files::reachableDrivePath(stick, stick / "../outside"));
    fs::create_directory_symlink(library, stick / "link");
    CHECK_FALSE(files::reachableDrivePath(stick, stick / "link/Samples/new.wav"));
    CHECK_FALSE(files::reachableDrivePath(root / "absent", root / "absent/new.wav"));
    fs::remove_all(root);
}

TEST_CASE("TRASH AUTO-EMPTY removes only entries trashed more than the setting's days ago", "[library-files]")
{
    using namespace std::chrono;
    const auto root = fs::temp_directory_path() / ("hdslave-trash-age-" + std::to_string(base::os::processId()));
    const auto outside = fs::temp_directory_path() / ("hdslave-trash-outside-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    fs::remove_all(outside);
    fs::create_directories(root / "Samples");
    constexpr std::string_view contents = "generated file";
    const auto bytes = std::as_bytes(std::span(contents));
    // 2026-06-15T00:00:00Z; each file's age when the pass runs (the time its Trash entry was made)
    const system_clock::time_point now {seconds {1781481600}};
    const std::pair<const char*, system_clock::time_point> files[] = {
        {"old.wav", now - hours {24 * 10}},          // past 7 days: goes
        {"recent.wav", now - hours {24 * 3}},        // kept
        {"edge.wav", now - hours {24 * 7}},          // exactly 7 days: kept (more than the setting goes)
        {"future.wav", now + hours {24 * 2}},        // a clock ahead when it was trashed: kept
        {"unset.wav", system_clock::time_point {seconds {1748736000}}}, // 2025-06-01: an unset clock: kept
    };
    for (const auto& [name, when] : files)
    {
        const auto file = root / "Samples" / name;
        REQUIRE(base::os::writeFileSynced(file.string(), bytes));
        REQUIRE(files::trash(root, file));
    }
    auto listed = files::trashed(root);
    REQUIRE(listed);
    REQUIRE(listed.value().size() == std::size(files));
    for (const auto& item : listed.value())
        for (const auto& [name, when] : files)
            if (item.original.filename() == name)
                fs::last_write_time(item.entry / "original-path", file_clock::from_sys(when));
    // a link in the Trash folder to an old-looking entry elsewhere is never followed
    fs::create_directories(outside / "file");
    REQUIRE(base::os::writeFileSynced((outside / "file" / "x.wav").string(), bytes));
    const std::string_view origin = "Samples/x.wav";
    REQUIRE(base::os::writeFileSynced((outside / "original-path").string(), std::as_bytes(std::span(origin))));
    fs::last_write_time(outside / "original-path", file_clock::from_sys(now - hours {24 * 100}));
    fs::create_directory_symlink(outside, root / ".hdslave-trash" / "Item 99");

    // OFF, or a clock that reads before 2026 (never set): nothing goes
    CHECK(files::emptyTrashOlderThan(root, 0, now).value().removed.empty());
    CHECK(files::emptyTrashOlderThan(root, 7, system_clock::time_point {seconds {946684800}}).value().removed.empty());
    CHECK(files::trashed(root).value().size() == std::size(files));

    const auto emptied = files::emptyTrashOlderThan(root, 7, now);
    REQUIRE(emptied);
    CHECK(emptied.value().removed == std::vector<fs::path> {root / "Samples" / "old.wav"});
    CHECK(emptied.value().failed == 0);
    const auto left = files::trashed(root);
    REQUIRE(left);
    std::vector<std::string> kept;
    for (const auto& item : left.value())
        kept.push_back(item.original.filename().string());
    std::sort(kept.begin(), kept.end());
    CHECK(kept == std::vector<std::string> {"edge.wav", "future.wav", "recent.wav", "unset.wav"});
    CHECK(fs::exists(outside / "file" / "x.wav"));
    CHECK(fs::exists(outside / "original-path"));

    // 30 DAYS a year later: all but the 2025 stamp go (the one stamped ahead is in the past by then)
    const auto later = files::emptyTrashOlderThan(root, 30, now + hours {24 * 365});
    REQUIRE(later);
    CHECK(later.value().removed.size() == 3);
    REQUIRE(files::trashed(root).value().size() == 1);
    CHECK(files::trashed(root).value().front().original.filename() == "unset.wav");
    // a relative or top-level root is refused without touching anything
    CHECK(files::emptyTrashOlderThan("relative", 7, now).value().removed.empty());
    CHECK(files::emptyTrashOlderThan(root.root_path(), 7, now).value().removed.empty());
    fs::remove_all(root);
    fs::remove_all(outside);
}

TEST_CASE("OPEN lists a sample as missing only when a SAMPLE track plays it and its file is gone", "[library-files]")
{
    const auto root = fs::temp_directory_path() / ("hdslave-missing-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    fs::create_directories(root / "Samples");
    constexpr std::string_view data = "generated";
    for (const auto* name : {"kick.wav", "snare.wav"})
        REQUIRE(base::os::writeFileSynced((root / "Samples" / name).string(), std::as_bytes(std::span(data))));
    services::library::SampleRoots roots;
    roots.library = root;

    auto p = model::newProject();
    p->samples.push_back({"sha256:kick", "$Lib/Samples/kick.wav", "kick.wav", {}});      // played, on disk
    p->samples.push_back({"sha256:snare", "$Lib/Samples/snare.wav", "snare.wav", {}});   // played in scene 3
    p->samples.push_back({"sha256:old", "$Lib/Samples/deleted.wav", "deleted.wav", {}}); // loaded once, replaced
    p->samples.push_back({"sha256:synth", "$Lib/Samples/synth.wav", "synth.wav", {}});   // a PLUGIN track's
    p->scenes[0].tracks[0].playback.sample = "sha256:kick";
    p->scenes[0].tracks[1].playback.sample = "sha256:kick";
    p->scenes[2].tracks[5].playback.sample = "sha256:snare";
    p->scenes[0].tracks[2].type = model::TrackType::Plugin;
    p->scenes[0].tracks[2].playback.sample = "sha256:synth";

    // Every sample a track plays is there: nothing is missing, though the pool names two files that are gone.
    CHECK(files::missingSamples(*p, roots).empty());

    // The user deletes a played sample: it is missing, once, though two tracks play it.
    fs::remove(root / "Samples" / "kick.wav");
    CHECK(files::missingSamples(*p, roots) == std::vector<std::string>{"kick.wav"});

    // A track loads the deleted pool entry again: now that one is missing too.
    p->scenes[1].tracks[0].playback.sample = "sha256:old";
    CHECK(files::missingSamples(*p, roots) == std::vector<std::string>{"kick.wav", "deleted.wav"});

    // A DECK track's song counts as a sample does; on a track of another type it is not played.
    p->samples.push_back({"song:set", "$Lib/Samples/set.wav", "set.wav", {}});
    p->scenes[4].tracks[8].deck.song = "song:set";
    CHECK(files::missingSamples(*p, roots) == std::vector<std::string>{"kick.wav", "deleted.wav"});
    p->scenes[4].tracks[8].type = model::TrackType::Deck;
    CHECK(files::missingSamples(*p, roots) == std::vector<std::string>{"kick.wav", "deleted.wav", "set.wav"});
    p->scenes[4].tracks[8].deck.song.clear();

    // A stock sample the importer could not find ("$Int0/…") resolves to nothing: missing when played.
    p->samples.push_back({"sp16:$Int0/%Smp/1/gone.wav", "$Int0/%Smp/1/gone.wav", "", {}});
    p->scenes[3].tracks[0].playback.sample = "sp16:$Int0/%Smp/1/gone.wav";
    CHECK(files::missingSamples(*p, roots).back() == "$Int0/%Smp/1/gone.wav");
    fs::remove_all(root);
}

TEST_CASE("Stock originals are copy-only and their audio on the other disk is protected", "[library-files]")
{
    namespace sp = services::interop::sp16;
    const auto root = fs::temp_directory_path() / ("stock-guard-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    const auto inside = root / "internal", usb = root / "stick";
    const auto folder = inside / "PIONEER DJ SAMPLER" / "Projects";
    const auto samples = usb / "TORAIZ" / "Samples";
    fs::create_directories(folder);
    fs::create_directories(samples);
    const auto held = samples / "used.wav";
    REQUIRE(base::os::writeFileSynced(held.string(), sp::asBytes("audio")));
    const auto prj = folder / "demo.PRJ";
    const sp::Node pb {"PlaybackData", {{"audioSourceUrl", sp::Var::ofString("$Ext0/%Smp/used.wav")}}, {}};
    const auto original = sp::encodeTree({"ProjectData", {}, {pb}});
    REQUIRE(base::os::writeFileSynced(prj.string(), original));
    files::Catalog catalog;
    catalog.projects = root / "Native";
    catalog.roots.library = inside;
    catalog.stockRoots = {inside, usb};
    catalog.internalVolume = inside;
    catalog.removableVolumes = {usb};
    const files::Change move {held, samples / "moved.wav"};
    const auto refs = files::references(catalog, {&move, 1});
    REQUIRE(refs);
    CHECK(refs->stock == std::vector<fs::path>{prj});
    CHECK_FALSE(files::relocate(catalog, {&move, 1}, refs.value()));
    const auto unused = files::unused(catalog, samples, {});
    REQUIRE(unused);
    CHECK(unused->empty());
    for (const auto* file : {"demo.PRJ", "demo.prj.SP16X", "demo.TPKG", "demo.SCN", "data.RSM"})
    {
        const auto path = folder / file;
        CHECK(files::driveProtection(inside, files::DriveKind::Library, path).lock == files::WriteLock::Tree);
        CHECK(files::driveProtection(inside, files::DriveKind::Usb, path).lock == files::WriteLock::Tree);
    }
    const files::Change copy {prj, usb / "Copy.prj"};
    CHECK_FALSE(files::references(catalog, {&copy, 1}));
    CHECK_FALSE(files::trash(inside, prj));
    CHECK(files::copy(copy));
    CHECK(base::os::readFile(copy.target.string()).value() == original);
    CHECK(base::os::readFile(prj.string()).value() == original);
    CHECK(fs::is_regular_file(held));
    fs::remove_all(root);
}

TEST_CASE("Files protects samples used by stock projects kept outside a Projects folder", "[library-files]")
{
    namespace sp = services::interop::sp16;
    const auto root = fs::temp_directory_path() / ("hdslave-files-backup-" + std::to_string(base::os::processId()));
    fs::remove_all(root);
    const auto disk = root / "Backup 2025" / "PIONEER DJ SAMPLER";
    fs::create_directories(disk / "Projects");
    fs::create_directories(disk / "Samples");
    fs::create_directories(root / "Mine");
    const auto used = disk / "Samples" / "held.wav";
    const auto free = disk / "Samples" / "free.wav";
    constexpr std::string_view data = "generated";
    REQUIRE(base::os::writeFileSynced(used.string(), std::as_bytes(std::span(data))));
    REQUIRE(base::os::writeFileSynced(free.string(), std::as_bytes(std::span(data))));
    const sp::Node pb {"PlaybackData", {{"audioSourceUrl", sp::Var::ofString("$Int0/%Smp/held.wav")}}, {}};
    const sp::Node project {"ProjectData", {}, {pb}};
    for (const auto& prj : {disk / "Projects" / "backup.prj", root / "Mine" / "loose.prj"})
        REQUIRE(base::os::writeFileSynced(prj.string(), sp::writeContainer(project)));

    // The project list only reads the disk's own Projects/ folders: neither copy is listed there.
    const auto listed = sp::findStockProjects(root);
    REQUIRE(listed);
    CHECK(listed.value().projects.empty());
    // A reference check reads them all.
    const auto all = sp::findStockProjects(root, sp::StockScan::References);
    REQUIRE(all);
    CHECK(all.value().projects ==
          std::vector<fs::path>{disk / "Projects" / "backup.prj", root / "Mine" / "loose.prj"});

    files::Catalog catalog;
    catalog.projects = root / "NoNativeProjects";
    catalog.roots.library = root;
    catalog.stockRoots.push_back(root);
    const auto unused = files::unused(catalog, disk / "Samples", {});
    REQUIRE(unused);
    CHECK(unused.value() == std::vector<fs::path>{free});
    const files::Change move {used, disk / "Samples" / "moved.wav"};
    const auto usedBy = files::references(catalog, {&move, 1});
    REQUIRE(usedBy);
    CHECK(usedBy.value().stock == std::vector<fs::path>{disk / "Projects" / "backup.prj"});
    fs::remove_all(root);
}
