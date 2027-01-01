#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <map>

using namespace services::store;
namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("resume-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

base::Scope at(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

void volume(edit::CommandBus& bus, int scene, int track, double v)
{
    bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, at(scene, track), v));
    bus.flush();
}

// Modification times: a carried (hard-linked) chunk keeps its time, a rewritten one gets a new one.
std::map<std::string, fs::file_time_type> times(const fs::path& bundle)
{
    std::map<std::string, fs::file_time_type> out;
    for (const auto& e : fs::directory_iterator(bundle))
        out[e.path().filename().string()] = fs::last_write_time(e.path());
    return out;
}

std::unique_ptr<model::Project> load(const fs::path& bundle)
{
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    return std::move(opened.value().project);
}
} // namespace

TEST_CASE("autosave: written after the idle interval, then only the dirty chunks", "[services][autosave]")
{
    const auto dir = scratch("autosave");
    edit::CommandBus bus;
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());
    Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
    autosave.setTarget("Song", project);

    autosave.tick(0, false);
    CHECK_FALSE(autosave.busy()); // nothing unsaved
    volume(bus, 3, 1, 7);
    autosave.tick(1000, false);
    autosave.tick(30000, false);
    CHECK_FALSE(autosave.busy());
    autosave.tick(61001, false);
    REQUIRE(autosave.busy());
    while (autosave.busy())
        autosave.tick(61002, false);
    CHECK(autosave.writes() == 1);
    const auto copy = autosave.file();
    CHECK(load(copy)->scenes[3].tracks[1].volume == 7);
    REQUIRE(Autosave::newerThan(dir / "System" / "autosave", "Song", project));
    CHECK(Autosave::readHeader(copy)->project == project);

    // The next copy rewrites scene 5 only.
    const auto before = times(copy);
    fs::last_write_time(copy / "scene-04.cbor", fs::last_write_time(copy / "scene-04.cbor") - std::chrono::hours(1));
    const auto scene04 = fs::last_write_time(copy / "scene-04.cbor");
    volume(bus, 5, 0, 9);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(fs::last_write_time(copy / "scene-04.cbor") == scene04); // carried (a hard link keeps its time)
    CHECK(fs::last_write_time(copy / "scene-06.cbor") != before.at("scene-06.cbor"));
    const auto restored = load(copy);
    CHECK(restored->scenes[5].tracks[0].volume == 9);
    CHECK(restored->scenes[3].tracks[1].volume == 7);
    CHECK(autosave.writes() == 2);

    // Playing: the longer interval.
    volume(bus, 0, 0, 1);
    autosave.tick(100000, true);
    autosave.tick(100000 + 61000, true);
    CHECK_FALSE(autosave.busy());
    autosave.tick(100000 + 300001, true);
    CHECK(autosave.busy());
    REQUIRE(autosave.writeBlocking().ok());

    // A user save makes the copy stale.
    REQUIRE(saveBundle(bus.project(), project).ok());
    bus.checkpoint();
    autosave.onSaved();
    CHECK_FALSE(fs::exists(copy));
    CHECK_FALSE(Autosave::newerThan(dir / "System" / "autosave", "Song", project));
}

TEST_CASE("autosave: a copy of edits on an older save is not offered", "[services][autosave]")
{
    const auto dir = scratch("stale");
    edit::CommandBus bus;
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());
    Autosave autosave(bus, {.folder = dir / "autosave"});
    autosave.setTarget("Song", project);
    volume(bus, 0, 0, 3);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(Autosave::newerThan(dir / "autosave", "Song", project));
    // The bundle was saved since (by another session): the copy describes another state.
    auto other = model::newProject();
    other->settings.tempo = 99;
    REQUIRE(saveBundle(*other, project).ok());
    CHECK_FALSE(Autosave::newerThan(dir / "autosave", "Song", project));
    // Undoing back to the saved state discards the copy.
    edit::CommandBus bus2;
    Autosave a2(bus2, {.folder = dir / "autosave2"});
    a2.setTarget("Song", project);
    volume(bus2, 0, 0, 3);
    REQUIRE(a2.writeBlocking().ok());
    REQUIRE(fs::exists(a2.file()));
    bus2.undo();
    bus2.flush();
    a2.tick(0, false);
    CHECK_FALSE(fs::exists(a2.file()));
}

TEST_CASE("resume: the last project is found again when another start menu gives its folder another path",
          "[services][resume][older-data]")
{
    const auto dir = scratch("moved");
    const auto recorded = dir / "was" / "Song.sixteen";
    const auto now = dir / "now" / "Song.sixteen";
    const std::vector<fs::path> folders {dir / "none", dir / "other", dir / "now"};
    edit::CommandBus bus;
    REQUIRE(saveBundle(bus.project(), recorded).ok());
    const Resume::Config config {.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"};
    Resume resume(config);
    REQUIRE(resume.markLoaded(recorded, {2, 5, 9, "seq"}).ok());
    Autosave autosave(bus, {.folder = config.autosaveDir});
    autosave.setTarget("Song", recorded);
    volume(bus, 0, 0, 3);
    REQUIRE(autosave.writeBlocking().ok());
    fs::create_directories(now.parent_path());
    fs::rename(recorded, now);
    auto other = model::newProject(); // one of the same name with other content is another project
    other->settings.tempo = 99;
    REQUIRE(saveBundle(*other, dir / "other" / "Song.sixteen").ok());

    auto d = resume.atStartup(true, folders);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(d.source == now);
    CHECK(d.identity == now);
    CHECK(d.selection == Selection {2, 5, 9, "seq"});
    CHECK(d.newerAutosave == autosave.file()); // with its unsaved changes
    CHECK(d.message.empty());

    d = resume.atStartup(true, {dir / "other"});
    CHECK(d.source == resume.copyBundle());
    CHECK(d.identity == recorded);

    // A project on another stick waits for that stick.
    REQUIRE(resume.markLoaded(recorded, {}, now, bundleManifestId(now)).ok());
    d = resume.atStartup(true, folders);
    CHECK(d.source == resume.copyBundle());
    CHECK(d.identity == recorded);
}

TEST_CASE("resume: the last project reopens with its selection, from its copy when gone", "[services][resume]")
{
    const auto dir = scratch("resume");
    const auto project = dir / "Projects" / "Song.sixteen";
    auto p = model::newProject();
    p->settings.tempo = 133;
    REQUIRE(saveBundle(*p, project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    CHECK(resume.atStartup(true).kind == StartupDecision::Kind::NewProject); // nothing yet
    REQUIRE(resume.markLoaded(project, {2, 5, 9, "seq"}).ok());

    auto d = resume.atStartup(true);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(d.source == project);
    CHECK(d.identity == project);
    CHECK(d.selection == Selection {2, 5, 9, "seq"});
    CHECK(d.message.empty());
    CHECK_FALSE(resume.atStartup(false).kind == StartupDecision::Kind::Resume);

    fs::remove_all(project);
    d = resume.atStartup(true);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(d.source == resume.copyBundle());
    CHECK(d.identity == project);
    CHECK_FALSE(d.message.empty());
    CHECK(load(d.source)->settings.tempo == 133);
}

TEST_CASE("resume: a load that never finished, or two early exits, quarantine the project", "[services][resume]")
{
    const auto dir = scratch("crash");
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());

    // The boot load crashed.
    REQUIRE(resume.beginLoad().ok());
    auto d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::NewProject);
    CHECK(fs::exists(resume.crashedDir() / "resume.cbor"));
    CHECK(d.identity == project);
    CHECK(d.setAside.empty()); // it has a file
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK_FALSE(resume.read());

    // Early exits: one is forgiven, two quarantine.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    d = resume.atStartup(true);
    CHECK_FALSE(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(resume.read()->earlyExits == 1);
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::NewProject);

    // A session that settles resets the count.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    resume.atStartup(true);
    CHECK(resume.read()->earlyExits == 1);
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    resume.settle();
    CHECK(resume.read()->earlyExits == 0);
    CHECK(resume.atStartup(true).kind == StartupDecision::Kind::Resume);
}

TEST_CASE("resume: the only copy of a project without a file is kept when it is set aside", "[services][resume]")
{
    const auto dir = scratch("set-aside-untitled");
    const auto kept = dir / "System" / "crashed" / "resume.sixteen";
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = dir / "System" / "autosave",
                            .recordUntitled = [&] { return resume.recordUntitled(); }});
    autosave.setTarget("Untitled", {});
    volume(bus, 1, 1, 11);
    REQUIRE(autosave.writeBlocking().ok());
    REQUIRE(resume.beginLoad().ok());
    auto d = resume.atStartup(true); // cut off while it loaded
    CHECK(d.crashed);
    CHECK(d.setAside == kept);
    CHECK(load(kept)->scenes[1].tracks[1].volume == 11);
    CHECK_FALSE(fs::exists(autosave.file()));

    // Recorded again, but the copy is gone: what an older session set aside is not this project.
    REQUIRE(resume.recordUntitled().ok());
    REQUIRE(resume.beginLoad().ok());
    d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(d.setAside.empty());

    // No room to move it: it stays, and the caller learns where.
    volume(bus, 1, 1, 12);
    REQUIRE(autosave.writeBlocking().ok());
    fs::remove_all(dir / "System" / "crashed");
    std::ofstream(dir / "System" / "crashed") << "a file where the folder goes";
    REQUIRE(resume.beginLoad().ok());
    d = resume.atStartup(true);
    CHECK(d.setAside == autosave.file());
    CHECK(load(autosave.file())->scenes[1].tracks[1].volume == 12);
}

TEST_CASE("resume: a recorded untitled project keeps its selection and its early exits", "[services][resume]")
{
    const auto dir = scratch("record-untitled");
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {2, 5, 9, "seq"}).ok());
    REQUIRE(resume.recordUntitled().ok());
    CHECK(resume.read()->project.empty());
    CHECK(resume.read()->untitledAutosave);
    CHECK(resume.read()->selection == Selection {}); // not the other project's
    REQUIRE(resume.updateSelection({1, 2, 3, "mixer"}).ok());

    // The next copies of the same project write nothing here.
    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = dir / "System" / "autosave",
                            .recordUntitled = [&] { return resume.recordUntitled(); }});
    autosave.setTarget("Untitled", {});
    volume(bus, 1, 1, 11);
    REQUIRE(autosave.writeBlocking().ok());
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    CHECK(resume.atStartup(true).kind == StartupDecision::Kind::Resume);
    volume(bus, 1, 1, 12);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(resume.read()->earlyExits == 1);
    CHECK(resume.read()->selection == Selection {1, 2, 3, "mixer"});
}

TEST_CASE("autosave: only a project without a file is recorded, and a failure to is a failed write",
          "[services][autosave]")
{
    const auto dir = scratch("record");
    edit::CommandBus bus;
    int records = 0;
    bool fails = true;
    Autosave autosave(bus, {.folder = dir / "autosave", .recordUntitled = [&]() -> base::Result<void> {
                                ++records;
                                if (fails)
                                    return base::Result<void>::failure("no room");
                                return {};
                            }});
    autosave.setTarget("Untitled", {});
    volume(bus, 1, 1, 11);
    CHECK_FALSE(autosave.writeBlocking().ok());
    CHECK(records == 1);
    CHECK(autosave.writes() == 0);
    fails = false;
    REQUIRE(autosave.writeBlocking().ok()); // still to write
    CHECK(records == 2);
    CHECK(autosave.writes() == 1);
    CHECK(load(autosave.file())->scenes[1].tracks[1].volume == 11);

    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());
    autosave.setTarget("Song", project);
    volume(bus, 1, 1, 12);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(records == 2);
}

TEST_CASE("resume: a newer autosave of the resumed project is offered", "[services][resume][autosave]")
{
    const auto dir = scratch("offer");
    const auto project = dir / "Projects" / "Song.sixteen";
    edit::CommandBus bus;
    REQUIRE(saveBundle(bus.project(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());
    Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
    autosave.setTarget("Song", project);
    volume(bus, 1, 1, 11);
    REQUIRE(autosave.writeBlocking().ok()); // the POWER key
    const auto d = resume.atStartup(true);
    REQUIRE(d.newerAutosave);
    CHECK(load(*d.newerAutosave)->scenes[1].tracks[1].volume == 11);
}

TEST_CASE("resume: unsaved changes are offered while the project's stick is out, and when it is back",
          "[services][resume][autosave]")
{
    const auto dir = scratch("stick-out");
    const auto project = dir / "usb" / "Song.sixteen", copy = dir / "System" / "autosave" / "Song.sixteen";
    const auto out = [&] { fs::rename(dir / "usb", dir / "out"); };
    edit::CommandBus bus;
    REQUIRE(saveBundle(bus.project(), project).ok());
    const Resume::Config config {.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"};
    Resume resume(config);
    REQUIRE(resume.markLoaded(project, {}, {}, bundleManifestId(project)).ok());
    Autosave with(bus, {.folder = config.autosaveDir});
    with.setTarget("Song", project);
    volume(bus, 0, 0, 3);
    REQUIRE(with.writeBlocking().ok());
    out();
    auto d = resume.atStartup(true);
    CHECK(d.source == resume.copyBundle());
    CHECK(d.message.find("no sample audio") != std::string::npos);
    CHECK(d.newerAutosave == copy);

    Autosave without(bus, {.folder = config.autosaveDir}); // a session that has only the resume copy
    without.setTarget("Song", project);
    without.refreshBase(d.source);
    volume(bus, 0, 0, 5);
    REQUIRE(without.writeBlocking().ok());
    CHECK(resume.atStartup(true).newerAutosave == copy);
    fs::rename(dir / "out", dir / "usb");
    d = resume.atStartup(true);
    CHECK(d.source == project);
    CHECK(d.newerAutosave == copy);
    without.refreshBase(dir / "nothing"); // what cannot be read changes nothing
    volume(bus, 0, 0, 7);
    REQUIRE(without.writeBlocking().ok());
    CHECK(resume.atStartup(true).newerAutosave == copy);

    auto other = model::newProject(); // saved elsewhere since: those changes are of another state
    other->settings.tempo = 99;
    REQUIRE(saveBundle(*other, project).ok());
    REQUIRE(resume.markLoaded(project, {}, {}, bundleManifestId(project)).ok());
    CHECK_FALSE(resume.atStartup(true).newerAutosave);
    out();
    CHECK_FALSE(resume.atStartup(true).newerAutosave);
}

TEST_CASE("autosave: recovery flags belong only to their target", "[services][autosave][project-io]")
{
    const auto dir = scratch("protection");
    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = dir / "autosave"});
    autosave.setTarget("Damaged", dir / "Damaged.sixteen");
    Autosave::Protection protection;
    protection.damagedChunks.set(0).set(base::kScenes);
    protection.readOnly = true;
    autosave.setProtection(protection);
    volume(bus, 0, 0, 3);
    REQUIRE(autosave.writeBlocking());
    const auto protectedCopy = Autosave::readHeader(autosave.file());
    REQUIRE(protectedCopy);
    CHECK(protectedCopy->protection.damagedChunks == protection.damagedChunks);
    CHECK(protectedCopy->protection.readOnly);

    autosave.setTarget("New", dir / "New.sixteen");
    volume(bus, 0, 0, 5);
    REQUIRE(autosave.writeBlocking());
    const auto ordinary = Autosave::readHeader(autosave.file());
    REQUIRE(ordinary);
    CHECK(ordinary->protection.damagedChunks.none());
    CHECK_FALSE(ordinary->protection.readOnly);
}

TEST_CASE("autosave: an import never saved has its name and its source files in the copy", "[services][autosave]")
{
    const auto dir = scratch("import");
    const auto source = dir / "import" / "Song.sixteen" / "source";
    fs::create_directories(source);
    std::ofstream(source / "original.prj") << "the stock file";
    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = dir / "autosave"});
    const auto copied = [&] { return fs::exists(autosave.file() / "source" / "original.prj"); };
    const auto title = [&] {
        const auto header = Autosave::readHeader(autosave.file());
        return header ? header->title : std::string("no header");
    };
    autosave.setTarget({}, {});
    autosave.setImport("Song", dir / "import" / "Song.sixteen");
    for (const double v : {3.0, 5.0}) // whole, then the changes only
    {
        volume(bus, 0, 0, v);
        REQUIRE(autosave.writeBlocking());
        CHECK(title() == "Song");
        CHECK(copied());
    }
    autosave.setTarget({}, {}); // a new project: the same file, nothing of the import's
    volume(bus, 0, 0, 7);
    REQUIRE(autosave.writeBlocking());
    CHECK(title().empty());
    CHECK_FALSE(copied());

    autosave.setImport("../Song", {}); // it becomes a file name: a stick can hold anything
    volume(bus, 0, 0, 9);
    REQUIRE(autosave.writeBlocking());
    CHECK(title().empty());
}
