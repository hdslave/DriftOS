#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/LibraryFiles.h"
#include "domain/Projects.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

namespace files = domain::libraryFiles;
namespace fs = std::filesystem;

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
    REQUIRE(base::os::writeFileSynced(source.string() + ".dat", bytes));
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
    REQUIRE(files::relocate(catalog, {&change, 1}, refs.value()));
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
        return files::driveProtection(stick, files::DriveKind::Usb, stick / name, source).lock;
    };
    const auto internal = [&](const fs::path& name) {
        return files::driveProtection(library, files::DriveKind::Library, library / name).lock;
    };
    for (const auto* name : {"apps/sampler/main", "AUTOEXEC.bin", "BootMenu.ini", "sampler.CONF",
                             "other-DATA/prefs", "skin-gui", "System Volume Information", ".hdslave-trash",
                             "PIONEER DJ SAMPLER/sYstem/resume"})
        CHECK(usb(name) == Tree);
    CHECK(usb("Music/private.conf") == None);
    CHECK(usb("Music/skin-gui") == None);
    CHECK(usb("PIONEER DJ SAMPLER") == Item);
    for (const auto* name : {"Samples", "Projects", "Midi", "SCENES"})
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
