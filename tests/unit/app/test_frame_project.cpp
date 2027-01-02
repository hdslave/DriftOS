// PROJECT / OPEN / DELETE through the router's "project" view over a real app::Document: create, save, save as,
// list, open, rename (the open project follows), duplicate, delete (not the open one), name validation.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "unit/app/HeldWorkers.h"
#include "unit/services/LibraryTestAudio.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/Commands.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/AudioFile.h"
#include "services/store/Bundle.h"
#include "services/universal/RawTree.h"
#include "services/universal/Universal.h"
#include "unit/app/StickPlatform.h"
#include "unit/services/FileSizeLimit.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "hal/Platform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace
{
const fs::path kSamplerProjects = "PIONEER DJ SAMPLER/Projects";

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("frame-project-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("Frame area: PROJECT source over the document")
{
    const auto dir = scratch("lifecycle");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto* view = static_cast<const gui::screens::ProjectView*>(router.view("project"));
    REQUIRE(view != nullptr);
    REQUIRE(view->source != nullptr);
    auto& src = *view->source;

    CHECK(src.currentName() == "Untitled");
    CHECK_FALSE(src.hasFile());
    CHECK_FALSE(src.validateName("a:b").empty());
    CHECK(src.validateName("Groove").empty());

    bool ok = false;
    std::string error;
    CHECK(src.untitled());
    const auto first = [&] { // SAVE of a project without a file
        src.save(gui::screens::SaveTarget::Save, "Groove", {}, [&](bool k, std::string e) { ok = k, error = std::move(e); });
        doc.waitForSave();
    };
    first();
    REQUIRE(ok);
    CHECK(src.currentName() == "Groove");
    CHECK(src.hasFile());
    CHECK_FALSE(src.untitled());
    CHECK(src.exists("Groove"));

    doc.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 88.0));
    CHECK(src.createNew().empty()); // blank, without a file or a name
    CHECK(src.currentName() == "Untitled");
    CHECK(src.untitled());
    CHECK_FALSE(src.dirty());
    CHECK(doc.bus().project().settings.tempo == model::newProject()->settings.tempo);
    CHECK(src.list(gui::screens::ProjectSort::Name).size() == 1);
    first();
    CHECK_FALSE(ok); // exists
    CHECK(error == "There is a project with this name already");
    REQUIRE(doc.open(doc.projectsDir() / "Groove.sixteen"));

    doc.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    CHECK(src.dirty());
    ok = false;
    src.save(gui::screens::SaveTarget::Save, "", {}, [&](bool k, std::string) { ok = k; });
    CHECK(doc.saving()); // written in the background: a frame finishes it
    doc.waitForSave();
    REQUIRE(ok);
    CHECK_FALSE(src.dirty());
    float shown = -1;
    ok = false;
    src.save(gui::screens::SaveTarget::SaveAs, "Groove_2", [&](float f) { shown = f; }, [&](bool k, std::string) { ok = k; });
    doc.waitForSave();
    REQUIRE(ok);
    CHECK(shown == 1.0f);
    CHECK(src.currentName() == "Groove_2");
    src.save(gui::screens::SaveTarget::SaveTo, "x", {}, [&](bool k, std::string) { ok = k; });
    CHECK_FALSE(ok);

    const auto rev = src.revision();
    auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == "Groove");
    CHECK(rows[1].name == "Groove_2");
    REQUIRE(rows[0].bytes > 0);
    REQUIRE(rows[1].bytes > 0);
    const auto asset = fs::path(rows[0].path) / "samples" / "size-check.wav";
    fs::create_directories(asset.parent_path());
    const std::string extra(2048, 'x');
    std::ofstream(asset, std::ios::binary) << extra;
    const auto bySize = src.list(gui::screens::ProjectSort::Size);
    REQUIRE(bySize.size() == 2);
    CHECK(bySize[0].name == "Groove_2");
    CHECK(bySize[1].name == "Groove");
    CHECK(bySize[1].bytes == *rows[0].bytes + extra.size());

    CHECK_FALSE(src.remove(rows[1], error)); // the open one
    REQUIRE(src.duplicate(rows[0], error));
    REQUIRE(src.rename(rows[1], "Final", error)); // the open project follows the rename
    CHECK(src.currentName() == "Final");
    CHECK(src.revision() != rev);
    rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 3);

    bool opened = false;
    std::vector<std::string> missing;
    src.open(rows[0], {}, [&](bool k, std::string, std::vector<std::string> m) { opened = k, missing = std::move(m); });
    REQUIRE(opened);
    CHECK(src.currentName() == rows[0].name);
    CHECK(doc.bus().project().settings.tempo == 99.0);
    CHECK(missing.empty());
    const auto copy = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Groove COPY"; });
    REQUIRE(copy != rows.end());
    REQUIRE(src.remove(*copy, error));
    CHECK(src.list(gui::screens::ProjectSort::Sequence).size() == 2);
}

TEST_CASE("Frame area: Trash runs on a worker and cannot delete a replacement", "[project-delete]")
{
    const auto dir = scratch("trash-worker");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, dir, [&] { return doc.bundle(); });
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    const auto folder = doc.projectsDir() / "Old.sixteen";
    REQUIRE(doc.saveAs(folder));
    REQUIRE(doc.saveAs(doc.projectsDir() / "Playing.sixteen"));
    const auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 2);
    REQUIRE(rows.front().name == "Old");
    const bool swapped = GENERATE(false, true);
    HeldWorkers held(samples.workers());
    bool finished = false, removed = false, busy = false;
    src.requestRemove(rows.front(), [&](bool ok, std::string) { finished = true; removed = ok; });
    REQUIRE(doc.fileEditInProgress());
    CHECK_FALSE(finished);
    CHECK(fs::is_directory(folder));
    src.requestRemove(rows.front(), [&](bool ok, std::string why) { busy = ! ok && ! why.empty(); });
    REQUIRE(busy);
    if (swapped)
    {
        fs::rename(folder, dir / "unplugged.sixteen");
        fs::create_directories(folder);
        std::ofstream(folder / "replacement") << "keep";
    }
    held.release();
    samples.workers().drain();
    CHECK(finished);
    CHECK(removed == ! swapped);
    CHECK_FALSE(doc.fileEditInProgress());
    CHECK(fs::exists(folder) == swapped);
    if (swapped)
        CHECK(fs::exists(folder / "replacement"));
    CHECK(fs::is_directory(doc.bundle()));
}

TEST_CASE("Frame area: SAVE AS PACKAGE writes <name>.tpkg next to the projects")
{
    const auto dir = scratch("package");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto* view = static_cast<const gui::screens::ProjectView*>(router.view("project"));
    REQUIRE(view != nullptr);
    auto& src = *view->source;
    bool ok = false;
    std::string text;
    const auto tempo = [&](double value) {
        doc.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), value));
    };
    tempo(90);
    src.savePackage("Live Set", [&](bool k, std::string t) { ok = k, text = std::move(t); });
    INFO(text);
    REQUIRE(ok);
    CHECK(text == "Saved Live Set.tpkg");
    const auto package = doc.projectsDir() / "Live Set.tpkg";
    REQUIRE(fs::is_regular_file(package));
    // One of that name stays until the player says REPLACE.
    using gui::screens::PackageTarget;
    CHECK_FALSE(src.wouldReplacePackage(PackageTarget::Projects, "Other Set"));
    CHECK(src.wouldReplacePackage(PackageTarget::Projects, "Live Set"));
    const auto bytes = [&] { return base::os::readFile(package.string()).value(); };
    const auto first = bytes();
    tempo(133);
    const auto done = [&](bool k, std::string t) { ok = k, text = std::move(t); };
    src.savePackage("Live Set", done);
    CHECK_FALSE(ok);
    CHECK(text == "There is a package with this name already");
    CHECK(bytes() == first);
    src.savePackage("Live Set", done, PackageTarget::ReplaceProjects); // the answer to no question
    CHECK_FALSE(ok);
    CHECK(bytes() == first);
    CHECK(src.wouldReplacePackage(PackageTarget::Projects, "Live Set"));
    src.savePackage("Live Set", done, PackageTarget::ReplaceProjects);
    CHECK(ok);
    CHECK(bytes() != first); // opened below
    src.savePackage("a:b", [&](bool k, std::string) { ok = k; });
    CHECK_FALSE(ok);

    // OPEN lists the package as a reference entry and imports it as a new project.
    auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "Live Set");
    CHECK(rows[0].foreign);
    CHECK(rows[0].location == "Live Set.tpkg");
    std::vector<std::string> missing {"x"};
    src.open(rows[0], {}, [&](bool k, std::string e, std::vector<std::string> m) { ok = k, text = std::move(e), missing = std::move(m); });
    INFO(text);
    REQUIRE(ok);
    CHECK(missing.empty());
    CHECK(src.currentName() == "Live Set");
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(fs::is_directory(doc.projectsDir() / "Live Set.sixteen"));
    src.open(rows[0], {}, [&](bool k, std::string, std::vector<std::string>) { ok = k; }); // again: a second copy
    REQUIRE(ok);
    CHECK(src.currentName() == "Live Set 2");
    CHECK(src.list(gui::screens::ProjectSort::Name).size() == 3); // two bundles and the package
}

TEST_CASE("Frame area: EXPORT SCENE writes Scenes/<name>.scn, IMPORT SCENE lists it and replaces the current scene")
{
    const bool onStick = GENERATE(false, true);
    CAPTURE(onStick);
    const auto root = scratch("scenes");
    const auto dir = onStick ? root / "PIONEER DJ SAMPLER" : root;
    app::Document::Config dc;
    dc.dataDir = onStick ? root / "data" / "driftos" : root;
    if (onStick)
        dc.bootUsbRoot = root, dc.olderData = {root / "driftos-data" / "driftos"};
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, dc.dataDir, [&] { return doc.bundle(); }, dc.bootUsbRoot);
    CHECK(fs::exists(dir) != onStick); // the first save makes the sampler's folder
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    CHECK(src.sceneExportName() == "SCENE 1");
    CHECK(src.scenePacks().empty());
    bool ok = false;
    std::string text;
    const auto tempo = [&](double value) {
        doc.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), value));
        doc.bus().checkpoint(); // nothing unsaved: an export's answer waits for no copy
    };
    tempo(90);
    src.exportScene("Intro", [&](bool k, std::string t) { ok = k, text = std::move(t); });
    CHECK_FALSE(ok);
    CHECK(doc.fileEditInProgress());
    samples.workers().drain();
    CHECK_FALSE(doc.fileEditInProgress());
    INFO(text);
    REQUIRE(ok);
    CHECK(text == "Saved Intro.scn");
    const auto written = dir / "Scenes" / "Intro.scn";
    REQUIRE(fs::is_regular_file(written));
    // One of that name stays until the player says REPLACE.
    const auto bytes = [&] { return base::os::readFile(written.string()).value(); };
    const auto first = bytes();
    CHECK_FALSE(src.wouldReplaceScene("Outro"));
    tempo(120);
    for (const bool replace : {false, true})
    {
        CHECK(src.wouldReplaceScene("Intro"));
        src.exportScene("Intro", [&](bool k, std::string t) { ok = k, text = std::move(t); }, -1, replace);
        samples.workers().drain();
        CHECK(ok == replace);
        CHECK(text == (replace ? "Saved Intro.scn" : "There is a scene with this name already"));
        CHECK((bytes() == first) == ! replace);
    }
    const auto packs = src.scenePacks();
    REQUIRE(packs.size() == 1);
    CHECK(packs[0].name == "Intro");
    if (onStick) // a scene that an earlier version exported is listed too
    {
        for (const auto& data : {dc.dataDir, dc.olderData.front()})
        {
            fs::create_directories(data / "Scenes");
            fs::copy_file(dir / "Scenes" / "Intro.scn", data / "Scenes" / "Older.scn");
        }
        CHECK(src.scenePacks().size() == 3);
    }

    ok = false;
    src.importScene(packs[0], [&](bool k, std::string t) { ok = k, text = std::move(t); });
    CHECK_FALSE(ok);
    CHECK(doc.fileEditInProgress());
    samples.workers().drain();
    CHECK_FALSE(doc.fileEditInProgress());
    REQUIRE(ok);
    CHECK(text == "Imported Intro into SCENE 1");
    CHECK(doc.bus().project().scenes[0].name == "Intro");
    CHECK(doc.bus().project().scenes[0].bpm == 120.0);
    CHECK(doc.bus().canUndo());
    CHECK(fs::is_regular_file(dir / "Samples" / "[Imported]" / "Intro" / "uid.spid"));

    ok = false;
    src.importScene(packs[0], [&](bool k, std::string t) { ok = k, text = std::move(t); }, 2);
    samples.workers().drain();
    REQUIRE(ok);
    CHECK(text == "Imported Intro into SCENE 3");
    CHECK(src.sceneExportName(2) == "Intro");
    CHECK(doc.bus().project().settings.currentScene == 0);
    REQUIRE(doc.bus().undo());
    CHECK(doc.bus().project().scenes[2].name.empty());
    CHECK(doc.bus().project().scenes[0].name == "Intro");
}

TEST_CASE("Frame area: OPEN waits for slow samples and two audio blocks but times out on a stall", "[open-audio]")
{
    const auto dir = scratch("slow-open");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, dir, [&] { return doc.bundle(); });
    app::EngineHost engine {2, 0, 44100.0};
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    context.engine = &engine;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    REQUIRE(doc.saveAs(doc.projectsDir() / "Slow.sixteen"));
    const auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    const auto block = [&] { engine.engine().processBlock(); };
    block();
    block(); // the bridge publishes the previous block at the next boundary
    REQUIRE(engine.bridge().engineBlock() > 0);
    bool done = false;
    std::string message;
    src.open(rows.front(), {}, [&](bool ok, std::string text, auto) {
        REQUIRE(ok);
        done = true;
        message = std::move(text);
    });
    samples.workers().drain();
    REQUIRE_FALSE(done);
    const auto wav = dir / "slow.wav";
    REQUIRE(libtest::writeFile(wav, libtest::encode({}, {libtest::sine(512, 440, 44100)})));
    HeldWorkers held(samples.workers());
    samples.pool().request({wav}, [](auto sample, const auto&) { REQUIRE(sample); });
    REQUIRE(samples.pool().pendingCount() == 1);
    router.frame(100);
    SECTION("A recent completion buys time to drain the bridge")
    {
        held.release();
        samples.workers().drain();
        router.frame(30090);
        REQUIRE_FALSE(done);
        block();
        router.frame(30110);
        REQUIRE_FALSE(done);
        block();
        router.frame(30130);
        REQUIRE(done);
        CHECK(message.empty());
    }
    SECTION("A dropped message still warns after a successful drain")
    {
        held.release();
        samples.workers().drain();
        const auto dropped = engine.bridge().dropped();
        for (int i = 0; i < 10000 && engine.bridge().transport(engine::TransportCmd::SetTempo, 120.0); ++i)
        {
        }
        REQUIRE(engine.bridge().dropped() > dropped);
        router.frame(120);
        for (int i = 0; i < 32 && ! done; ++i)
        {
            block();
            router.frame(140 + i * 20);
        }
        REQUIRE(done);
        CHECK(message.find("Audio setup incomplete") != std::string::npos);
    }
    SECTION("An unresponsive decoder still warns")
    {
        router.frame(30110);
        REQUIRE(done);
        CHECK(message.find("Audio setup incomplete") != std::string::npos);
        held.release();
        samples.workers().drain();
    }
    CHECK_FALSE(doc.fileEditInProgress());
}

TEST_CASE("Frame area: SAVE AS PACKAGE exports a snapshot on the worker and refuses a second save")
{
    const auto dir = scratch("package-background");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, dir / "Samples", [&] { return doc.bundle(); });
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    auto project = model::newProject();
    project->settings.tempo = 99.0;
    doc.bus().replaceProject(std::move(project));
    const auto revision = src.revision();
    bool finished = false, ok = false;
    src.savePackage("Background", [&](bool success, std::string) {
        finished = true;
        ok = success;
    });
    CHECK_FALSE(finished);
    CHECK(doc.fileEditInProgress());
    std::string duplicateError;
    src.savePackage("Background", [&](bool success, std::string message) {
        CHECK_FALSE(success);
        duplicateError = std::move(message);
    });
    CHECK(duplicateError == "A file operation is still in progress");

    gui::screens::ProjectEntry other;
    other.name = "Other";
    std::string why;
    CHECK_FALSE(src.rename(other, "Moved", why));
    CHECK(why == duplicateError);
    why.clear();
    CHECK_FALSE(src.duplicate(other, why));
    CHECK(why == duplicateError);
    why.clear();
    CHECK_FALSE(src.remove(other, why));
    CHECK(why == duplicateError);

    project = model::newProject();
    project->settings.tempo = 111.0;
    doc.bus().replaceProject(std::move(project));
    samples.workers().drain();
    REQUIRE(finished);
    REQUIRE(ok);
    CHECK_FALSE(doc.fileEditInProgress());
    CHECK(src.revision() > revision);
    std::vector<gui::screens::ProjectEntry> entries;
    src.requestList(gui::screens::ProjectSort::Name, false, [&](auto rows) { entries = std::move(rows); });
    CHECK(entries.empty());
    CHECK_FALSE(doc.fileEditInProgress());
    samples.workers().drain();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().name == "Background");
    src.open(entries.front(), {}, [](bool, std::string, std::vector<std::string>) {
        FAIL("Cancelled project was applied");
    });
    src.cancel();
    samples.workers().drain();
    CHECK_FALSE(doc.fileEditInProgress());
    CHECK(doc.bus().project().settings.tempo == 111.0);
    bool opened = false;
    src.open(entries.front(), {}, [&](bool success, std::string, std::vector<std::string>) { opened = success; });
    CHECK_FALSE(opened);
    CHECK(doc.fileEditInProgress());
    CHECK(doc.bus().project().settings.tempo == 111.0);
    samples.workers().drain();
    REQUIRE(opened);
    CHECK_FALSE(doc.fileEditInProgress());
    CHECK(doc.bus().project().settings.tempo == 99.0);

    auto missingEntry = entries.front();
    missingEntry.path = (dir / "Projects" / "missing.tpkg").string();
    std::string error;
    src.open(missingEntry, {}, [&](bool success, std::string message, std::vector<std::string>) {
        CHECK_FALSE(success);
        error = std::move(message);
    });
    CHECK(error.empty());
    samples.workers().drain();
    CHECK_FALSE(error.empty());
    CHECK_FALSE(doc.fileEditInProgress());
    CHECK(doc.bus().project().settings.tempo == 99.0);
}

TEST_CASE("Frame area: OPEN preserves new edits and recording guards while the worker reads")
{
    const auto dir = scratch("open-concurrent-edit");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, dir, [&] { return doc.bundle(); });
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    REQUIRE(doc.saveAs(doc.projectsDir() / "Next.sixteen"));
    const auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    doc.newProject();
    std::string message;
    bool called = false;
    src.open(rows.front(), {}, [&](bool ok, std::string why, std::vector<std::string>) {
        called = true;
        CHECK_FALSE(ok);
        message = std::move(why);
    });
    REQUIRE_FALSE(called);
    SECTION("an edit after confirmation")
    {
        REQUIRE(doc.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo,
                                                                   base::Scope::project(), 89.0)));
        samples.workers().drain();
        CHECK(message.find("changed while loading") != std::string::npos);
        CHECK(doc.bus().dirty());
        CHECK(doc.bus().project().settings.tempo == 89.0);
    }
    SECTION("a recording started after confirmation")
    {
        context.projectChangeBlocked = [] { return std::string("Recording"); };
        samples.workers().drain();
        CHECK(message == "Recording");
    }
    CHECK(called);
    CHECK(doc.bundle().empty());
    CHECK_FALSE(doc.fileEditInProgress());
}

TEST_CASE("Frame area: stock export warns about extended bars in the exported scenes")
{
    const auto dir = scratch("extended-package");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto project = model::newProject();
    project->scenes[1].patterns[0].length = 128;
    doc.bus().replaceProject(std::move(project));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    bool ok = false;
    std::string text;
    const auto done = [&](bool k, std::string t) { ok = k, text = std::move(t); };
    src.savePackage("Long Set", done);
    REQUIRE(ok);
    CHECK(text == "Stock plays bars 1–4 only. Saved Long Set.tpkg");
    CHECK(doc.bus().project().scenes[1].patterns[0].length == 128);

    src.exportScene("Short Scene", done);
    REQUIRE(ok);
    CHECK(text == "Saved Short Scene.scn");

    project = model::newProject();
    project->scenes[1].patterns[0].length = 128;
    doc.bus().replaceProject(std::move(project));
    src.exportScene("Long Scene", done, 1);
    REQUIRE(ok);
    CHECK(text == "Stock plays bars 1–4 only. Saved Long Scene.scn");
}

TEST_CASE("Frame area: a stock export says how many settings stock leaves out", "[ember16]")
{
    const auto dir = scratch("drift-only");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto project = model::newProject();
    project->scenes[1].tracks[2].insertFx[0].type = model::EffectType::StereoImager;
    project->scenes[1].patterns[0].length = 128; // has its own sentence
    doc.bus().replaceProject(std::move(project));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    std::string text;
    const auto done = [&](bool ok, std::string t) {
        CHECK(ok);
        text = std::move(t);
    };
    src.savePackage("Set", done);
    CHECK(text == "Stock plays bars 1–4 only. Saved Set.tpkg. Stock leaves out 1 setting");
    src.exportScene("Other", done, 0); // not that scene
    CHECK(text == "Saved Other.scn");
    src.exportScene("This", done, 1);
    CHECK(text == "Stock plays bars 1–4 only. Saved This.scn. Stock leaves out 1 setting");
}

TEST_CASE("Frame area: OPEN lists stock .prj files in the projects folder and re-imports a freesp16 v1 project")
{
    namespace sp = services::interop::sp16;
    const auto dir = scratch("stock");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    // A stock project copied into the projects folder, its name in capitals (a FAT stick's 8.3 name).
    auto stock = model::newProject();
    stock->settings.tempo = 133;
    const auto prj = sp::exportPrj(*stock, {});
    REQUIRE(prj);
    REQUIRE(base::os::writeFileSynced((doc.projectsDir() / "BASIC.PRJ").string(), prj.value()));
    const std::vector<std::byte> foreign {std::byte {0x42}, std::byte {0x03}};
    REQUIRE(base::os::writeFileSynced((doc.projectsDir() / "BASIC.PRJ.sp16x").string(), foreign));
    // A v1 bundle that was imported from it (v1's NativeCodec: meta.json, project.json with "origin"), and one made in
    // v1.
    const auto writeText = [](const fs::path& p, std::string_view t) {
        fs::create_directories(p.parent_path());
        REQUIRE(base::os::writeFileSynced(p.string(), std::as_bytes(std::span(t.data(), t.size()))));
    };
    writeText(doc.projectsDir() / "Basic.sixteen" / "meta.json", R"({ "format": { "name": "sixteen-project" } })");
    writeText(doc.projectsDir() / "Basic.sixteen" / "project.json",
              R"({ "settings": {}, "origin": { "format": "sp16-prj", "file": "Basic.prj", "importer": 2 } })");
    writeText(doc.projectsDir() / "Mine.sixteen" / "project.json", R"({ "settings": {} })");

    auto rows = src.list(gui::screens::ProjectSort::Name);
    const auto row = [&rows](std::string_view name, bool v1) {
        const auto it =
            std::find_if(rows.begin(), rows.end(), [&](const auto& e) { return e.name == name && e.v1 == v1; });
        REQUIRE(it != rows.end());
        return *it;
    };
    REQUIRE(rows.size() == 3);
    const auto prjRow = row("BASIC", false);
    CHECK(prjRow.foreign);
    CHECK(prjRow.location == "BASIC.PRJ");
    const auto v1Row = row("Basic", true);
    CHECK(v1Row.location == "V1");
    CHECK_FALSE(v1Row.foreign);
    const auto mine = row("Mine", true);

    bool ok = false;
    std::string why;
    const auto open = [&](const gui::screens::ProjectEntry& e) {
        src.open(e, {}, [&](bool k, std::string w, std::vector<std::string>) { ok = k, why = std::move(w); });
    };
    open(prjRow); // the .PRJ extension in capitals is still a stock project, not "Project not found"
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == "BASIC");
    CHECK(doc.bus().project().settings.tempo == 133);
    src.savePackage("Exchanged", [&](bool k, std::string w) { ok = k, why = std::move(w); });
    REQUIRE(ok);
    const auto bytes = base::os::readFile((doc.projectsDir() / "Exchanged.tpkg").string());
    REQUIRE(bytes);
    const auto package = sp::readPackage(bytes.value());
    REQUIRE(package);
    CHECK(package->projectSidecar == foreign);

    open(v1Row); // was "This is not a project (no manifest)": now its stock source is imported again
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == "Basic 2"); // the v1 bundle keeps its folder (v1 still opens it)
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(fs::is_regular_file(doc.projectsDir() / "Basic.sixteen" / "project.json"));

    open(mine);
    CHECK_FALSE(ok);
    CHECK(why.find("freesp16 v1") != std::string::npos);
    CHECK(why.find("no manifest") == std::string::npos);
}

namespace
{
// Two sticks on two devices other than the projects': two tmpfs mounts (each its own st_dev).
std::vector<fs::path> otherDevices(const fs::path& projects)
{
    std::vector<fs::path> out;
    const auto volume = base::os::volumeId(projects.string());
    if (! volume)
        return out;
    std::vector<std::uint64_t> seen{volume.value()};
    for (const auto& root : {fs::path(base::os::tempDirectory()), fs::path("/dev/shm")})
    {
        const auto id = base::os::volumeId(root.string());
        if (! id || std::find(seen.begin(), seen.end(), id.value()) != seen.end())
            continue;
        seen.push_back(id.value());
        const auto dir = root / ("freesp16-stick-" + std::to_string(base::os::processId()));
        fs::remove_all(dir);
        fs::create_directories(dir);
        out.push_back(dir);
    }
    return out;
}

bool refusesFolders(const fs::path& folder)
{
    std::error_code ec, ignored;
    const auto probe = folder / "driftos-test";
    if (fs::create_directory(probe, ec))
        fs::remove(probe, ignored);
    return ec.value() == EROFS;
}

// A folder on a read-only file system, if there is one ("" if not). No user can make a folder in these two anyway.
fs::path readOnlyFolder()
{
    for (const fs::path folder : {"/sys", "/System/Library"})
        if (refusesFolders(folder))
            return folder;
    return {};
}

struct UsbRig
{
    fs::path dir;
    std::unique_ptr<StickPlatform> platform;
    std::unique_ptr<app::Document> doc;
    app::AppContext context;
    app::UiRouter router;
    gui::screens::ProjectSource* src = nullptr;
    UsbRig(const std::string& name, std::vector<fs::path> sticks, bool readOnly = false, fs::path internal = {},
           const fs::path& bootUsbRoot = {})
        : dir(scratch(name))
    {
        auto created = hal::createPlatform({{"data_root", (dir / "root").string()}});
        REQUIRE(created.ok());
        platform = std::make_unique<StickPlatform>(std::move(created.value()), std::move(sticks), readOnly, std::move(internal));
        start(bootUsbRoot);
    }
    void start(const fs::path& bootUsbRoot = {})
    {
        app::Document::Config dc;
        dc.dataDir = dir / "data";
        dc.autosave = false;
        dc.bootUsbRoot = bootUsbRoot;
        doc = std::make_unique<app::Document>(dc);
        (void)doc->start(0);
        std::error_code ec; // a stick that refuses it, or a file in its place
        fs::create_directories(doc->projectsDir(), ec);
        context.bus = &doc->bus();
        context.document = doc.get();
        context.platform = platform.get();
        app::registerFrameArea(router, context);
        src = static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    }
    bool save(const std::string& name, std::string& error)
    {
        bool ok = false;
        src->save(gui::screens::SaveTarget::SaveTo, name, {}, [&](bool k, std::string e) { ok = k, error = e; });
        doc->waitForSave();
        return ok;
    }
};
} // namespace

TEST_CASE("Frame area: OPEN resolves stock sample URLs to the matching internal or USB volume", "[stock-project]")
{
    namespace sp = services::interop::sp16;
    const auto mounts = scratch("stock-mounts");
    const auto internal = mounts / "internal", usb = mounts / "usb";
    const bool early = GENERATE(false, true);
    const auto intDisk = internal / (early ? "TORAIZ" : "PIONEER DJ SAMPLER"), extDisk = usb / "TORAIZ";
    const auto folder = early ? "SP-16 Projects" : "Projects";
    for (const auto& disk : {intDisk, extDisk})
    {
        fs::create_directories(disk / folder);
        fs::create_directories(disk / "Samples");
        std::ofstream(disk / "Samples" / "loop.wav") << "RIFF";
    }
    auto project = model::newProject();
    project->samples = {{"internal", {}, "loop", {}}, {"external", {}, "loop", {}}};
    project->scenes[0].tracks[0].playback.sample = "internal";
    project->scenes[0].tracks[1].playback.sample = "external";
    sp::ExportOptions options;
    options.sampleUrl = [](const model::SampleRef& ref) -> std::optional<std::string> {
        return ref.id == "internal" ? "$Int0/%Smp/loop.wav" : "$Ext0/%Smp/loop.wav";
    };
    const auto bytes = sp::exportPrj(*project, {}, options);
    REQUIRE(bytes);
    UsbRig rig("stock-volumes", {usb}, true, internal);
    for (const auto& disk : {intDisk, extDisk})
    {
        const auto source = disk / folder / "Mixed.prj";
        const auto data = early ? sp::encodeTree(sp::readContainer(bytes.value()).value()) : bytes.value();
        REQUIRE(base::os::writeFileSynced(source.string(), data));
        const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& e) { return fs::path(e.path) == source; });
        REQUIRE(row != rows.end());
        bool opened = false;
        rig.src->open(*row, {}, [&](bool ok, std::string, std::vector<std::string>) { opened = ok; });
        REQUIRE(opened);
        const auto& imported = rig.doc->bus().project();
        const auto& tracks = imported.scenes[0].tracks;
        const auto* fromInt = imported.sample(tracks[0].playback.sample);
        const auto* fromUsb = imported.sample(tracks[1].playback.sample);
        REQUIRE(fromInt);
        REQUIRE(fromUsb);
        CHECK(fs::equivalent(fromInt->path, intDisk / "Samples" / "loop.wav"));
        CHECK(fs::equivalent(fromUsb->path, extDisk / "Samples" / "loop.wav"));
    }
    fs::create_directories(extDisk / "SCENES");
    auto scene = sp::packTree(sp::exportTree(*model::newProject(), nullptr)->tree, "Clip", {}, 0);
    REQUIRE(scene);
    auto archive = sp::writePackage(scene.value());
    REQUIRE(archive);
    REQUIRE(base::os::writeFileSynced((extDisk / "SCENES" / "Clip.SCN").string(), archive.value()));
    const auto scenes = rig.src->scenePacks();
    REQUIRE(scenes.size() == 1);
    CHECK(scenes[0].name == "Clip");
    CHECK(scenes[0].location == "STICK 1");
    bool importedScene = false;
    rig.src->importScene(scenes[0], [&](bool ok, std::string) { importedScene = ok; }, 3);
    REQUIRE(importedScene);
    CHECK(rig.doc->bus().project().scenes[3].name == "Clip");
}

TEST_CASE("Frame area: import a stock package on the same workers used by the application", "[.worker-pack]")
{
    const char* package = std::getenv("DRIFTOS_STOCK_PACKAGE");
    if (package == nullptr)
        SKIP("set DRIFTOS_STOCK_PACKAGE to a stock .tpkg with audio");
    app::Document::Config config;
    config.dataDir = scratch("worker-pack");
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    app::SampleHost samples(base::threads::ThreadMap {}, config.dataDir, [&] { return doc.bundle(); });
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    fs::create_directories(doc.projectsDir());
    REQUIRE(fs::copy_file(package, doc.projectsDir() / "Test.tpkg"));
    const auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    for (int pass = 0; pass < 2; ++pass)
    {
        bool done = false;
        src.open(rows.front(), {}, [&](bool ok, std::string message, std::vector<std::string> missing) {
            INFO(message);
            CHECK(ok);
            CHECK(missing.empty());
            done = true;
        });
        samples.workers().drain();
        REQUIRE(done);
        REQUIRE_FALSE(doc.fileEditInProgress());
        const auto& project = doc.bus().project();
        REQUIRE_FALSE(project.samples.empty());
        for (const auto& sample : project.samples)
            REQUIRE(services::library::probeAudioFile(sample.path));
        doc.newProject();
    }
}

TEST_CASE("Frame area: OPEN loads a vendor stock sound pack with all referenced audio", "[.stock-pack]")
{
    const char* package = std::getenv("DRIFTOS_STOCK_PACKAGE");
    if (package == nullptr)
        SKIP("set DRIFTOS_STOCK_PACKAGE to a stock .tpkg with audio");
    UsbRig rig("vendor-pack", {});
    const auto copy = rig.doc->projectsDir() / "Vendor.tpkg";
    std::ifstream source(package, std::ios::binary);
    REQUIRE(source);
    {
        std::ofstream dest(copy, std::ios::binary);
        dest << source.rdbuf();
        REQUIRE(dest);
    }
    const auto stamp = fs::last_write_time(copy);
    const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    bool opened = false;
    std::string why;
    std::vector<std::string> missing;
    rig.src->open(rows.front(), {}, [&](bool ok, std::string message, std::vector<std::string> names) {
        opened = ok;
        why = std::move(message);
        missing = std::move(names);
    });
    INFO(why);
    REQUIRE(opened);
    CHECK(missing.empty());
    const auto& project = rig.doc->bus().project();
    REQUIRE_FALSE(project.samples.empty());
    for (const auto& sample : project.samples)
        CHECK(services::library::probeAudioFile(sample.path));
    CHECK(fs::last_write_time(copy) == stamp);
    UNSCOPED_INFO("Referenced samples: " << project.samples.size());
}

TEST_CASE("Frame area: SAVE AS PACKAGE to USB can use the boot stick and preserves the open project")
{
    using gui::screens::PackageTarget;
    const auto stick = scratch("usb-stock-package");
    UsbRig rig("save-stock-package", {stick});
    REQUIRE(rig.doc->saveAs(rig.doc->projectsDir() / "Open.sixteen"));
    const auto current = rig.doc->bundle();
    std::string why;
    CHECK(rig.src->usbTargets(why) == std::vector<std::string>{"STICK 1"});
    rig.src->chooseUsbTarget(0);

    bool ok = false;
    const auto done = [&](bool saved, std::string message) {
        ok = saved;
        why = std::move(message);
    };
    rig.src->savePackage("My Set", done, PackageTarget::Usb);
    INFO(why);
    REQUIRE(ok);
    CHECK(rig.doc->bundle() == current);
    CHECK(fs::is_regular_file(stick / "PIONEER DJ SAMPLER" / "Projects" / "My Set.tpkg")); // where stock lists it
    CHECK_FALSE(fs::exists(stick / "My Set.tpkg"));
    const auto listed = rig.src->list(gui::screens::ProjectSort::Name);
    CHECK(std::ranges::count(listed, "My Set", &gui::screens::ProjectEntry::name) == 1); // and DriftOS's OPEN too
    CHECK_FALSE(fs::exists(rig.doc->projectsDir() / "My Set.tpkg"));
    CHECK(rig.src->wouldReplacePackage(PackageTarget::Usb, "My Set"));

    rig.src->savePackage("My Set", done, PackageTarget::Usb);
    CHECK_FALSE(ok);
    CHECK(rig.src->wouldReplacePackage(PackageTarget::Usb, "My Set"));
    rig.src->savePackage("My Set", done, PackageTarget::ReplaceUsb);
    CHECK(ok);
}

TEST_CASE("Frame area: SAVE AS PACKAGE uses the stick's own stock folder, whatever its case, and keeps what is in it")
{
    using gui::screens::PackageTarget;
    const auto stick = scratch("usb-stock-package-case");
    const auto projects = stick / "Pioneer DJ Sampler" / "PROJECTS";
    fs::create_directories(projects);
    std::ofstream(projects / "Theirs.prj") << "a stock project";
    std::ofstream(stick / "Set.tpkg") << "an earlier export";
    UsbRig rig("save-stock-package-case", {stick});
    std::string why;
    REQUIRE(rig.src->usbTargets(why).size() == 1);
    rig.src->chooseUsbTarget(0);
    CHECK_FALSE(rig.src->wouldReplacePackage(PackageTarget::Usb, "Set"));
    bool ok = false;
    rig.src->savePackage(
        "Set",
        [&](bool saved, std::string message)
        {
            ok = saved;
            why = std::move(message);
        },
        PackageTarget::Usb);
    INFO(why);
    REQUIRE(ok);
    CHECK(fs::is_regular_file(projects / "Set.tpkg"));
    CHECK(fs::file_size(projects / "Theirs.prj") == 15);
    CHECK(fs::file_size(stick / "Set.tpkg") == 17);
    CHECK_FALSE(fs::exists(stick / "PIONEER DJ SAMPLER"));
}

TEST_CASE("Frame area: the boot stick's folders are listed once, whatever their case", "[usb-project]")
{
    const auto stick = scratch("boot-stick-case");
    const auto sampler = stick / "Pioneer DJ Sampler", projects = sampler / "projects", older = stick / "PROJECTS";
    for (const auto& folder : {projects, older, sampler / "scenes"})
        fs::create_directories(folder);
    for (const auto& bundle : {projects / "Mine.sixteen", older / "Earlier.sixteen"})
        REQUIRE(services::store::saveBundle(*model::newProject(), bundle));
    std::ofstream(projects / "Theirs.prj") << "a stock project";
    std::ofstream(older / "Pack.tpkg") << "a package";
    std::ofstream(sampler / "scenes" / "Intro.scn") << "a scene";
    UsbRig rig("boot-stick-case-data", {stick}, false, {}, stick);
    CHECK(rig.doc->projectsDir().string() == projects.string());
    const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
    for (const auto* name : {"Mine", "Earlier", "Theirs", "Pack"})
    {
        CAPTURE(name);
        REQUIRE(std::ranges::count(rows, name, &gui::screens::ProjectEntry::name) == 1);
        const auto row = std::ranges::find(rows, name, &gui::screens::ProjectEntry::name);
        CHECK_FALSE(row->external); // DriftOS's own
        CHECK(row->locationLabel() == "STICK 1");
    }
    CHECK(rig.src->scenePacks().size() == 1);
    std::string error;
    rig.src->save(gui::screens::SaveTarget::Save, "New", {}, [&](bool, std::string why) { error = std::move(why); });
    rig.doc->waitForSave();
    CHECK(error.empty());
    CHECK(fs::is_directory(projects / "New.sixteen"));
    CHECK(std::ranges::distance(fs::directory_iterator(stick), fs::directory_iterator()) == 2); // no second folder
}

TEST_CASE("Frame area: SAVE AS PACKAGE refuses a replaced or read-only USB destination")
{
    using gui::screens::PackageTarget;
    const auto root = scratch("package-mounts");
    const auto stick = root / "stick";
    fs::create_directories(stick);
    std::string why;
    const auto save = [&](UsbRig& rig) {
        rig.src->savePackage("Show", [&](bool ok, std::string message) {
            CHECK_FALSE(ok);
            why = std::move(message);
        }, PackageTarget::ReplaceUsb);
        CHECK_FALSE(fs::exists(stick / "Show.tpkg"));
        CHECK_FALSE(fs::exists(stick / "PIONEER DJ SAMPLER"));
    };
    SECTION("a different stick was mounted at the same path after confirmation")
    {
        UsbRig rig("package-swapped", {stick});
        REQUIRE(rig.src->usbTargets(why).size() == 1);
        rig.src->chooseUsbTarget(0);
        fs::rename(stick, root / "first");
        fs::create_directories(stick);
        save(rig);
        CHECK(why == "The selected USB stick is no longer available");
    }
    SECTION("read only")
    {
        UsbRig rig("package-locked", {stick}, true);
        REQUIRE(rig.src->usbTargets(why).size() == 1);
        rig.src->chooseUsbTarget(0);
        save(rig);
        CHECK(why == "The USB stick is read-only");
    }
}

TEST_CASE("Frame area: a stale USB row cannot open or change the replacement stick", "[file-workflows]")
{
    const auto root = scratch("usb-row");
    const auto stick = root / "sda1";
    const auto bundle = stick / "Projects" / "Set.sixteen";
    fs::create_directories(bundle.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), bundle));
    UsbRig rig("usb-list", {stick});
    const auto listed = rig.src->list(gui::screens::ProjectSort::Name);
    const auto row = std::find_if(listed.begin(), listed.end(), [](const auto& e) { return e.name == "Set"; });
    REQUIRE(row != listed.end());
    CHECK(row->location == "USB");
    CHECK(row->scenes == 0);
    CHECK(row->path == bundle.string());
    fs::rename(stick, root / "previous");
    fs::create_directories(bundle.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), bundle));
    std::string error;
    CHECK_FALSE(rig.src->rename(*row, "Renamed", error));
    CHECK_FALSE(rig.src->duplicate(*row, error));
    CHECK_FALSE(rig.src->remove(*row, error));
    bool rejected = false;
    rig.src->open(*row, {}, [&](bool ok, std::string why, auto) { rejected = ! ok && ! why.empty(); });
    CHECK(rejected);
    CHECK(fs::is_regular_file(bundle / "manifest.cbor"));
    const auto refreshed = rig.src->list(gui::screens::ProjectSort::Name);
    const auto current = std::find_if(refreshed.begin(), refreshed.end(), [](const auto& e) { return e.name == "Set"; });
    REQUIRE(current != refreshed.end());
    CHECK(current->volumeId != row->volumeId);
    CHECK(rig.src->rename(*current, "Renamed", error));
    CHECK(fs::is_regular_file(bundle.parent_path() / "Renamed.sixteen" / "manifest.cbor"));
}

TEST_CASE("Frame area: SAVE reports missing samples again unless the dialog just named them")
{
    UsbRig rig("save-missing-samples", {});
    const auto library = rig.dir / "Lib";
    rig.doc->setSamples({.sources = [&](const model::Project&, const fs::path&) {
                             domain::projectSamples::Sources from;
                             from.roots.library = library;
                             return from;
                         }});
    const auto use = [&](int count) {
        auto project = model::newProject();
        for (int i = 0; i < count; ++i)
        {
            const auto name = "s" + std::to_string(i + 1);
            project->samples.push_back({name, "$Lib/" + name + ".wav", name, {}});
            project->scenes[0].tracks[static_cast<std::size_t>(i)].playback.sample = name;
        }
        rig.doc->bus().replaceProject(std::move(project));
    };
    const auto save = [&](gui::screens::SaveTarget target, const std::string& name) {
        std::string message = "not called";
        rig.src->save(target, name, {}, [&](bool ok, std::string said) {
            CHECK(ok);
            message = std::move(said);
        });
        rig.doc->waitForSave();
        return message;
    };
    using gui::screens::SaveTarget;
    use(1);
    CHECK(save(SaveTarget::SaveAs, "One") == "Not found, so not in the project: s1. ");
    CHECK(save(SaveTarget::Save, "") == "Not found, so not in the project: s1. ");
    CHECK(save(SaveTarget::SaveAs, "One more") == "Not found, so not in the project: s1. ");
    use(5);
    CHECK(save(SaveTarget::SaveAs, "Five") == "Not found, so not in the project: s1, s2, s3 and 2 more. ");
    CHECK(save(SaveTarget::Save, "") == "Not found, so not in the project: s1, s2, s3 and 2 more. ");
    // One of them is back, and too large for the disk.
    fs::create_directories(library);
    std::ofstream(library / "s1.wav") << "RIFF";
    std::error_code ec;
    fs::resize_file(library / "s1.wav", std::uintmax_t {4} << 40, ec);
    if (! ec)
    {
        const auto said = save(SaveTarget::Save, "");
        CHECK(said.find("1 sample does not fit on ") != std::string::npos);
        CHECK(said.ends_with(". The project plays it from where it is."));
        CHECK(save(SaveTarget::Save, "") == "Not found, so not in the project: s2, s3, s4 and 1 more. ");
    }
    fs::remove(library / "s1.wav");
    rig.doc->setSamples({});
}

TEST_CASE("Frame area: SAVE TO USB saves on the stick chosen, which OPEN lists with its badge")
{
    const auto projects = scratch("save-to-usb-devices");
    auto sticks = otherDevices(projects);
    if (sticks.size() < 2)
        SKIP("needs two file systems other than the build folder's (tmpfs /tmp and /dev/shm)");
    UsbRig rig("save-to-usb", sticks);
    std::string why;
    const auto places = rig.src->usbTargets(why);
    REQUIRE(places.size() == 2);
    CHECK(places[1] == "STICK 2");
    rig.src->chooseUsbTarget(1);
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    const auto bundle = sticks[1] / kSamplerProjects / "Live Set.sixteen";
    CHECK(fs::is_regular_file(bundle / "manifest.cbor"));
    CHECK(fs::is_empty(sticks[0]));
    CHECK(rig.doc->bundle() == bundle); // the open file: SAVE writes there from now on
    CHECK_FALSE(rig.src->wouldReplace(gui::screens::SaveTarget::SaveTo, "Live Set")); // the open bundle
    CHECK_FALSE(rig.src->wouldReplace(gui::screens::SaveTarget::SaveAs, "Live Set")); // no internal copy
    const auto legacy = sticks[1] / "hdslaveos-sp16-projects" / "Earlier Set.sixteen";
    fs::create_directories(legacy.parent_path());
    fs::copy(bundle, legacy, fs::copy_options::recursive);
    const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
    const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Live Set"; });
    REQUIRE(row != rows.end());
    CHECK(row->external);
    CHECK(row->location == "STICK 2");
    CHECK(fs::path(row->path) == bundle);
    const auto earlier = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Earlier Set"; });
    REQUIRE(earlier != rows.end());
    CHECK(earlier->external);
    CHECK(earlier->location == "STICK 2");
    CHECK(fs::path(earlier->path) == legacy);
    REQUIRE(rig.doc->open(legacy));
    for (const auto& s : sticks)
        fs::remove_all(s);
}

TEST_CASE("Frame area: SAVE TO USB supports the boot stick and refuses unavailable destinations")
{
    std::string error;
    SECTION("read-only")
    {
        auto sticks = otherDevices(scratch("save-to-usb-ro-devices"));
        if (sticks.empty())
            SKIP("needs a file system other than the build folder's");
        sticks.resize(1);
        UsbRig rig("save-to-usb-ro", sticks, true);
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == "The USB stick is read-only");
        CHECK(fs::is_empty(sticks[0]));
        fs::remove_all(sticks[0]);
    }
    SECTION("the boot stick can hold a standalone copy beside the app data")
    {
        const auto dir = scratch("save-to-usb-same");
        UsbRig rig("save-to-usb-same", {dir}); // the same file system as the data folder
        std::string why;
        CHECK(rig.src->usbTargets(why) == std::vector<std::string>{"STICK 1"});
        REQUIRE(rig.doc->saveAs(rig.doc->projectsDir() / "Internal.sixteen"));
        REQUIRE(rig.save("Live Set", error));
        CHECK(rig.doc->bundle() == dir / kSamplerProjects / "Live Set.sixteen");
        CHECK(fs::is_regular_file(rig.doc->bundle() / "manifest.cbor"));
        CHECK(fs::is_regular_file(rig.doc->projectsDir() / "Internal.sixteen" / "manifest.cbor"));
    }
    SECTION("no stick")
    {
        UsbRig rig("save-to-usb-none", {});
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == "No USB stick: insert one to save to it");
    }
}

namespace
{
struct ProjectDialogHost final : gui::ScreenHost
{
    explicit ProjectDialogHost(app::UiRouter& router) : router_(router) {}
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view name) const override { return router_.view(name); }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { std::abort(); }
    gui::ParamSource& values() override { std::abort(); }
    const gui::ScreenSpec& current() const override { std::abort(); }
    void showMessage(gui::MessageRequest request) override { message = std::move(request); }
    void showDialog(gui::DialogRequest request) override { dialog = std::move(request); }

    app::UiRouter& router_;
    gui::UiState ui;
    gui::MessageRequest message;
    gui::DialogRequest dialog;
};
} // namespace

TEST_CASE("Frame area: OPEN shows the boot stick after SAVE TO USB", "[usb-project]")
{
    const auto stick = scratch("open-usb-location") / "sda1";
    fs::create_directories(stick);
    UsbRig rig("open-usb-data", {stick}, false, {}, stick);
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    REQUIRE(fs::is_regular_file(stick / kSamplerProjects / "Live Set.sixteen" / "manifest.cbor"));

    ProjectDialogHost host(rig.router);
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerProject(screens, bodies);
    const auto* screen = screens.find("project.open");
    REQUIRE(screen);
    const auto body = bodies.find(screen->bodyComponent)(*screen, {.host = &host});
    gui::FocusState focus;
    gui::TextMeasure measure;
    const gui::tokens::Palette palette {};
    gui::DrawList draw;
    body->build(draw, {palette, measure, 0.0, focus});
    const auto shows = [&](std::string_view text) {
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == text;
        });
    };
    CHECK(shows("Live Set"));
    CHECK(shows("USB"));
    CHECK_FALSE(shows("Internal"));
}

TEST_CASE("Frame area: an export is done once the project it came from can come back", "[cut-off]")
{
    const auto dir = scratch("export-cut-off");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = GENERATE(true, false);
    const bool scene = GENERATE(false, true), saved = GENERATE(false, true);
    CAPTURE(config.autosave, scene, saved);
    {
        app::Document doc(config);
        (void) doc.start(0);
        app::SampleHost samples(base::threads::ThreadMap {}, dir / "Samples", [&] { return doc.bundle(); });
        app::AppContext context;
        context.bus = &doc.bus();
        context.document = &doc;
        context.samples = &samples;
        app::UiRouter router;
        ProjectDialogHost host(router);
        context.host = &host;
        app::registerFrameArea(router, context);
        auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
        const auto edit = [&](double tempo) {
            doc.bus().execute(
                std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), tempo));
        };
        const auto exportIt = [&](std::function<void(bool, std::string)> done) {
            using gui::screens::PackageTarget;
            (void) (scene ? src.wouldReplaceScene("Beat") : src.wouldReplacePackage(PackageTarget::Projects, "Beat"));
            scene ? src.exportScene("Beat", std::move(done), -1, true)
                  : src.savePackage("Beat", std::move(done), PackageTarget::ReplaceProjects);
        };
        edit(101);
        if (saved)
            REQUIRE(doc.save());
        edit(133);

        // No room for the copy: the export is done, and a message to confirm says what is missing.
        const auto folder = dir / "System" / "autosave";
        fs::remove_all(folder);
        fs::create_directories(folder.parent_path());
        std::ofstream(folder) << "a file where the autosave folder goes";
        std::string text;
        bool ok = false;
        const auto done = [&](bool k, std::string t) { ok = k, text = std::move(t); };
        const auto frames = [&] {
            for (int i = 0; i < 2000 && text.empty(); ++i)
            {
                doc.frame(100, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        exportIt(done);
        samples.workers().drain();
        CHECK(text.empty());
        frames();
        const std::string name = scene ? "Beat.scn" : "Beat.tpkg";
        CHECK(ok);
        CHECK(text == "Saved " + name);
        CHECK(host.message.title == "PROJECT NOT BACKED UP");
        REQUIRE(host.message.lines.size() == 2);
        CHECK(host.message.lines[1] == "SAVE the project, and keep the stick in until then.");
        host.message = {};
        REQUIRE(fs::remove(folder));

        text.clear();
        ok = false;
        exportIt(done);
        samples.workers().drain();
        CHECK(text.empty()); // the copy is still being written
        frames();
        CHECK(ok);
        CHECK(text == "Saved " + name);

        text.clear();
        exportIt(done); // nothing new to back up
        samples.workers().drain();
        CHECK(text == "Saved " + name);
        CHECK(host.message.title.empty());
        // The stick is taken out here.
    }
    app::Document doc(config);
    (void) doc.start(0);
    CHECK(doc.bundle().empty() != saved);
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(doc.bus().dirty());
}

namespace
{
// A stock project on INTERNAL, "Hardcore House", and a projects folder nothing can be saved in: a file is where the
// folder goes (permissions would not stop a run as root).
struct UnsavedRig : UsbRig
{
    static constexpr double kTempo = 133;
    const std::vector<std::byte> foreign {std::byte {0x42}, std::byte {0x03}}; // another app's sidecar, in packages
    const fs::path stock, projects, temp;
    bool ok = false;
    std::string message;

    explicit UnsavedRig(const std::string& name, const fs::path& bootUsbRoot = {})
        : UnsavedRig(name, scratch(name + "-internal"), bootUsbRoot)
    {
    }
    UnsavedRig(const std::string& name, const fs::path& internal, const fs::path& bootUsbRoot)
        : UsbRig(name, {}, false, internal, bootUsbRoot), stock(internal / "PIONEER DJ SAMPLER" / "Projects"),
          projects(doc->projectsDir()), temp(platform->storage().paths().temp)
    {
        fs::create_directories(stock);
        auto project = model::newProject();
        project->settings.tempo = kTempo;
        const auto bytes = services::interop::sp16::exportPrj(*project, {});
        REQUIRE(bytes);
        REQUIRE(base::os::writeFileSynced(prj().string(), bytes.value()));
        REQUIRE(base::os::writeFileSynced(prj().string() + ".sp16x", foreign));
        if (bootUsbRoot.empty())
            block(projects);
    }
    fs::path prj() const { return stock / "Hardcore House.prj"; }
    static void block(const fs::path& folder)
    {
        fs::remove_all(folder);
        std::ofstream(folder) << "not a folder";
    }
    void unblock() const
    {
        REQUIRE(fs::remove(projects));
        REQUIRE(fs::create_directories(projects));
    }
    void open(const std::string& name = "Hardcore House")
    {
        const auto rows = src->list(gui::screens::ProjectSort::Name);
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& e) { return e.name == name; });
        REQUIRE(row != rows.end());
        src->open(*row, {},
                  [&](bool k, std::string why, std::vector<std::string>) { ok = k, message = std::move(why); });
    }
    void save(const std::string& name)
    {
        src->save(gui::screens::SaveTarget::Save, name, {},
                  [&](bool k, std::string e) { ok = k, message = std::move(e); });
        doc->waitForSave();
    }
    // How DriftOS is left (POWER, EXIT TO BOOTMENU), and started again.
    void restart()
    {
        REQUIRE(doc->prepareStandby());
        doc.reset();
        start();
    }
    // The temporary copies of imports, whatever their folders are called.
    std::ptrdiff_t copies() const { return std::distance(fs::directory_iterator(temp), fs::directory_iterator()); }
    // The other app's sidecar in a package of the open project: it is kept in the project's source files only.
    std::vector<std::byte> packaged(const std::string& name)
    {
        std::string why;
        src->savePackage(name, [&](bool k, std::string w) { ok = k, why = std::move(w); });
        INFO(why);
        REQUIRE(ok);
        const auto bytes = base::os::readFile((projects / (name + ".tpkg")).string());
        REQUIRE(bytes);
        const auto package = services::interop::sp16::readPackage(bytes.value());
        REQUIRE(package);
        return package->projectSidecar;
    }
};
} // namespace

// A local file only. Exercise the app on a scratch copy and never point a writable root at its source.
TEST_CASE("A private stock file opens from internal and saves as a new project", "[.stock-project-file]")
{
    namespace sp = services::interop::sp16;
    const auto* original = std::getenv("DRIFTOS_STOCK_PROJECT");
    if (! original)
        SKIP("set DRIFTOS_STOCK_PROJECT to a local .prj");
    const auto input = base::os::readFile(original, sp::kMaxPrjBytes);
    REQUIRE(input);
    const auto expected = sp::importPrj(input.value());
    REQUIRE(expected);
    UnsavedRig rig("private-project");
    fs::remove(rig.prj().string() + ".sp16x");
    REQUIRE(base::os::writeFileSynced(rig.prj().string(), input.value()));
    rig.unblock();
    rig.open();
    INFO(rig.message);
    REQUIRE(rig.ok);
    const auto& project = rig.doc->bus().project();
    const auto& baseline = *expected->project;
    CHECK(project.settings.tempo == baseline.settings.tempo);
    CHECK(project.samples.size() == baseline.samples.size());
    std::size_t steps = 0;
    for (const auto& scene : project.scenes)
        for (const auto& pattern : scene.patterns)
            for (const auto& track : pattern.cells)
                for (const auto& cell : track)
                    steps += cell.trig != model::Trig::Off;
    std::printf("OPEN tempo=%g samples=%zu triggers=%zu\n", static_cast<double>(project.settings.tempo),
                project.samples.size(), steps);
    rig.save("New copy");
    INFO(rig.message);
    REQUIRE(rig.ok);
    const auto bundle = rig.doc->bundle();
    const auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    const auto source = sp::readExportSource(*saved->project, bundle);
    REQUIRE(source);
    REQUIRE(source->tree);
    const auto decoded = sp::readProjectContainer(input.value());
    REQUIRE(decoded);
    CHECK(*source->tree == decoded.value());
    CHECK(base::os::readFile((bundle / "source" / "original.prj").string()).value() == input.value());
    CHECK(base::os::readFile(rig.prj().string()).value() == input.value());
}

TEST_CASE("Frame area: internal stock projects keep the original across OPEN and SAVE", "[stock-project]")
{
    namespace sp = services::interop::sp16;
    UnsavedRig rig("stock-recovery");
    const auto bytes = base::os::readFile(rig.prj().string());
    REQUIRE(bytes);
    const auto tree = sp::readContainer(bytes.value());
    REQUIRE(tree);
    auto data = bytes.value();
    auto path = rig.prj();
    SECTION("the project tree without the wrapper")
    {
        data = sp::encodeTree(tree.value());
    }
    SECTION("the zlib stream without the wrapper")
    {
        data.erase(data.begin(), data.begin() + sp::kContainerMagic.size());
    }
    SECTION("a regular project under a package extension")
    {
        path.replace_extension(".TPKG");
        fs::rename(rig.prj(), path);
    }
    REQUIRE(base::os::writeFileSynced(path.string(), data));
    rig.open();
    INFO(rig.message);
    REQUIRE(rig.ok);
    CHECK(rig.doc->bus().project().settings.tempo == UnsavedRig::kTempo);
    rig.unblock();
    rig.save("Recovered");
    REQUIRE(rig.ok);
    CHECK(base::os::readFile(path.string()).value() == data);
    const auto copy = rig.doc->bundle() / "source" / "original.prj";
    REQUIRE(fs::is_regular_file(copy));
    CHECK(base::os::readFile(copy.string()).value() == data);
    rig.packaged("Stock");
    const auto saved = base::os::readFile((rig.projects / "Stock.tpkg").string());
    REQUIRE(saved);
    REQUIRE(sp::readPackage(saved.value()));
}

TEST_CASE("Frame area: OPEN recognizes a stock package with a project extension", "[stock-project]")
{
    UnsavedRig rig("package-under-prj");
    rig.unblock();
    REQUIRE(rig.doc->saveAs(rig.projects / "Original.sixteen"));
    rig.packaged("Pack");
    const auto path = rig.stock / "Pack.PRJ";
    fs::rename(rig.projects / "Pack.tpkg", path);
    const auto before = base::os::readFile(path.string());
    REQUIRE(before);
    rig.open("Pack");
    INFO(rig.message);
    REQUIRE(rig.ok);
    CHECK(base::os::readFile(path.string()).value() == before.value());
}

TEST_CASE("Frame area: OPEN names an unreadable stock file and leaves it untouched", "[stock-project]")
{
    UnsavedRig rig("damaged-stock");
    const auto name = rig.src->currentName();
    std::ofstream(rig.prj(), std::ios::trunc) << "incomplete";
    rig.open();
    CHECK_FALSE(rig.ok);
    CHECK(rig.message.find("Hardcore House.prj") != std::string::npos);
    CHECK(rig.message.find("vltrgzip") == std::string::npos);
    CHECK(rig.src->currentName() == name);
    CHECK(fs::file_size(rig.prj()) == 10);
}

TEST_CASE("Frame area: OPEN shows a stock project it cannot save a copy of; the first SAVE carries its original",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import");
    REQUIRE(rig.copies() == 0);
    rig.open();
    INFO(rig.message);
    REQUIRE(rig.ok);
    CHECK(rig.src->currentName() == "Hardcore House");
    CHECK(rig.doc->bus().project().settings.tempo == UnsavedRig::kTempo);
    CHECK_FALSE(rig.src->hasFile());
    CHECK(rig.src->dirty()); // asked before it is lost
    CHECK(rig.message.starts_with("Hardcore House is open, but DriftOS could not save its copy: "));
    CHECK(rig.message.find(rig.dir.string()) == std::string::npos);
    CHECK(rig.message.find(".tmp-") == std::string::npos);
    CHECK(rig.copies() == 1);

    const bool console = GENERATE(false, true); // the console's SAVE gives no name
    CAPTURE(console);
    std::string error;
    const auto save = [&]
    {
        rig.src->save(gui::screens::SaveTarget::Save, "Hardcore House", {},
                      [&](bool k, std::string e) { rig.ok = k, error = std::move(e); });
        rig.doc->waitForSave();
    };
    if (! console) // the screen's SAVE fails for the same reason, and the project stays
    {
        save();
        CHECK_FALSE(rig.ok);
        CHECK(error.starts_with("Could not save Hardcore House: "));
        CHECK(error.find(rig.dir.string()) == std::string::npos);
        CHECK(rig.src->currentName() == "Hardcore House");
        CHECK(rig.src->dirty());
    }
    rig.unblock();
    CHECK(rig.packaged("Before") == rig.foreign);
    CHECK(rig.src->dirty()); // a package is not a save

    if (console)
        REQUIRE(rig.doc->save());
    else
    {
        save();
        INFO(error);
        REQUIRE(rig.ok);
    }
    const auto bundle = rig.projects / "Hardcore House.sixteen";
    CHECK(rig.doc->bundle() == bundle);
    CHECK_FALSE(rig.src->dirty());
    CHECK(rig.copies() == 0);
    const auto original = base::os::readFile((bundle / "source" / "original.prj").string());
    REQUIRE(original);
    CHECK(original.value() == base::os::readFile(rig.prj().string()).value());
    CHECK(rig.packaged("After") == rig.foreign);
    const auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    CHECK(saved->project->settings.tempo == UnsavedRig::kTempo);
    CHECK(saved->project->origin.file == "Hardcore House.prj");
}

TEST_CASE("Frame area: an unsaved import takes a free project name", "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-name");
    rig.unblock();
    REQUIRE(services::store::saveBundle(*model::newProject(), rig.projects / "Hardcore House.sixteen"));
    fs::permissions(rig.projects, fs::perms::owner_read | fs::perms::owner_exec);
    std::error_code ec;
    const bool blocked = ! fs::create_directory(rig.projects / "probe", ec);
    if (blocked)
        rig.open();
    fs::permissions(rig.projects, fs::perms::owner_all);
    if (! blocked)
        SKIP("folder permissions do not stop this user");
    INFO(rig.message);
    REQUIRE(rig.ok);
    CHECK_FALSE(rig.src->hasFile());
    CHECK(rig.src->currentName() == "Hardcore House 2"); // SAVE offers it: the other project is not in the way
}

TEST_CASE("Frame area: an unsaved import's temporary copy goes when the project does",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-temp");
    rig.open();
    REQUIRE(rig.ok);
    REQUIRE(rig.copies() == 1);
    SECTION("CREATE NEW")
    {
        CHECK_FALSE(rig.src->untitled()); // it has the name it came with
        REQUIRE(rig.src->createNew().empty());
        CHECK(rig.src->currentName() == "Untitled");
        CHECK(rig.src->untitled());
        CHECK(rig.copies() == 0);
    }
    SECTION("another project opened")
    {
        rig.unblock();
        const auto next = rig.projects / "Next.sixteen";
        REQUIRE(services::store::saveBundle(*model::newProject(), next));
        rig.open("Next");
        REQUIRE(rig.ok);
        CHECK(rig.doc->bundle() == next);
        CHECK_FALSE(rig.src->dirty());
        CHECK(rig.copies() == 0);
    }
    SECTION("the same project opened again: the new copy stays")
    {
        rig.open();
        REQUIRE(rig.ok);
        CHECK(rig.copies() == 1);
        rig.unblock();
        CHECK(rig.packaged("Again") == rig.foreign);
    }
    SECTION("another import refused at its end: the open project keeps its own")
    {
        rig.context.projectChangeBlocked = [&, asked = 0]() mutable {
            return asked++ == 0 ? std::string() : std::string("Recording"); // started while the file was read
        };
        rig.open();
        CHECK_FALSE(rig.ok);
        CHECK(rig.message == "Recording");
        CHECK(rig.copies() == 1);
        rig.context.projectChangeBlocked = {};
        rig.unblock();
        CHECK(rig.packaged("Again") == rig.foreign);
    }
    SECTION("leaving DriftOS")
    {
        rig.doc.reset();
        CHECK(rig.copies() == 0);
    }
}

TEST_CASE("Frame area: a cancelled import that could not save its copy leaves nothing behind",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-cancel");
    app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "data", [&] { return rig.doc->bundle(); });
    rig.context.samples = &samples; // OPEN on a worker
    app::UiRouter router;
    app::registerFrameArea(router, rig.context);
    rig.src = static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    gui::screens::ProjectEntry row;
    row.name = "Hardcore House";
    row.path = rig.prj().string();
    row.foreign = true;
    const bool cancel = GENERATE(true, false);
    bool called = false;
    rig.src->open(row, {}, [&](bool k, std::string, std::vector<std::string>) { called = true, rig.ok = k; });
    if (cancel)
        rig.src->cancel();
    samples.workers().drain();
    CHECK(called == ! cancel);
    CHECK_FALSE(rig.doc->fileEditInProgress());
    CHECK(rig.src->currentName() == (cancel ? "Untitled" : "Hardcore House"));
    CHECK(rig.copies() == (cancel ? 0 : 1));
}

TEST_CASE("Frame area: an unsaved import comes back after a restart, with its name and its original",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-restart");
    rig.open();
    REQUIRE(rig.ok);
    const services::store::Resume resume({rig.dir / "data" / "System", rig.dir / "data" / "System" / "autosave"});
    CHECK_FALSE(resume.read()); // its temporary copy is no project to come back to
    rig.restart();
    CHECK(rig.src->currentName() == "Hardcore House");
    CHECK_FALSE(rig.src->hasFile());
    CHECK(rig.src->dirty());
    CHECK(rig.doc->bus().project().settings.tempo == UnsavedRig::kTempo);
    const auto edit = [&](double tempo) {
        rig.doc->bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), tempo));
    };
    SECTION("edited, left and started again: the first SAVE still carries the original")
    {
        for (const double tempo : {99.0, 101.0})
        {
            edit(tempo);
            REQUIRE(rig.doc->prepareStandby()); // POWER cancelled: the next copy writes the changes only
            edit(tempo + 1);
            rig.restart();
            CHECK(rig.src->currentName() == "Hardcore House");
            CHECK(rig.doc->bus().project().settings.tempo == tempo + 1);
        }
        rig.unblock();
        CHECK(rig.packaged("Before") == rig.foreign);
        REQUIRE(rig.doc->save());
        const auto bundle = rig.projects / "Hardcore House.sixteen";
        CHECK(rig.doc->bundle() == bundle);
        const auto original = base::os::readFile((bundle / "source" / "original.prj").string());
        REQUIRE(original);
        CHECK(original.value() == base::os::readFile(rig.prj().string()).value());
        CHECK(rig.packaged("After") == rig.foreign);
        CHECK_FALSE(fs::exists(fs::path(base::os::tempDirectory()) /
                               ("driftos-import-" + std::to_string(base::os::processId()))));
    }
    SECTION("a new project after it takes neither along")
    {
        rig.doc->newProject();
        edit(99);
        rig.restart();
        CHECK(rig.src->currentName() == "Untitled");
        CHECK(rig.doc->bus().project().settings.tempo == 99);
        CHECK_FALSE(fs::exists(rig.doc->autosaveCopy() / "source"));
        CHECK(rig.doc->sourceBundle().empty());
    }
}

TEST_CASE("Frame area: a recovery copy with no room for an unsaved import's original keeps the edits, then both",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-room");
    rig.open();
    REQUIRE(rig.ok);
    const auto original = rig.doc->autosaveCopy() / "source" / "original.prj";
    double tempo = UnsavedRig::kTempo;
    for (int start = 0; start < 2; ++start) // opened, then come back from the copy
    {
        const auto left = [&] {
            const FileSizeLimit limit(8192); // more than a chunk of this project, less than its original
            return rig.doc->prepareStandby().ok();
        }();
        REQUIRE(left);
        const auto copy = services::store::openBundle(rig.doc->autosaveCopy());
        REQUIRE(copy);
        CHECK(copy->project->settings.tempo == tempo);
        CHECK_FALSE(fs::exists(original));
        rig.restart(); // room again, and no edit since
        CHECK(fs::exists(original));
        CHECK(rig.src->currentName() == "Hardcore House");
        rig.doc->bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), ++tempo));
    }
    rig.unblock();
    CHECK(rig.packaged("Again") == rig.foreign);
}

TEST_CASE("Frame area: a save that fails part-way names the project and the system's reason, not the file",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-part-way");
    rig.open();
    REQUIRE(rig.ok);
    rig.unblock();
    const std::string why = std::string(": ") + std::strerror(EFBIG);
    {
        const FileSizeLimit limit(8192); // the staging folder is made, the original does not fit in it
        rig.save("Hardcore House");
    }
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not save Hardcore House" + why);
    CHECK(fs::is_empty(rig.projects));
    CHECK(rig.src->dirty());
    rig.save("Hardcore House");
    INFO(rig.message);
    REQUIRE(rig.ok);
    CHECK(rig.packaged("After") == rig.foreign);

    // The open file's own SAVE is asked for with no name.
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    {
        const FileSizeLimit limit(8);
        rig.save("");
    }
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not save Hardcore House" + why);
}

TEST_CASE("Frame area: on a read-only DriftOS stick, messages name that stick and not where the project came from",
          "[stock-project][unsaved-import]")
{
    const auto stick = readOnlyFolder();
    if (stick.empty())
        SKIP("needs a read-only file system");
    UnsavedRig rig("unsaved-import-stick", stick);
    rig.open();
    REQUIRE(rig.ok);
    CHECK(rig.message == "Hardcore House is open, but DriftOS could not save its copy: the DriftOS stick is read-only. "
                         "Edits can be lost when DriftOS closes, so keep the stick in and use SAVE once it can be "
                         "written.");
    rig.save("Hardcore House");
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not save Hardcore House: the DriftOS stick is read-only");
    const auto done = [&](bool k, std::string why) { rig.ok = k, rig.message = std::move(why); };
    rig.src->exportScene("Intro", done);
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not export Intro: the DriftOS stick is read-only");
    rig.src->savePackage("Intro", done);
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not save Intro: the DriftOS stick is read-only");

    const auto theirs = rig.dir / "freesp16-data" / "freesp16" / "Projects" / "Theirs.sixteen";
    REQUIRE(services::store::saveBundle(*model::newProject(), theirs));
    gui::screens::ProjectEntry row;
    row.name = "Theirs";
    row.path = theirs.string();
    row.foreign = true;
    rig.src->open(row, {}, [&](bool k, std::string why, std::vector<std::string>) { rig.ok = k, rig.message = why; });
    CHECK_FALSE(rig.ok);
    CHECK(rig.message == "Could not import Theirs: the DriftOS stick is read-only");
}

TEST_CASE("Frame area: SAVE TO USB names the USB stick that refuses it", "[usb-project]")
{
    const auto stick = readOnlyFolder();
    // The save writes through the opened folder. Under qemu-arm that is the sysroot's own /sys, which can be written.
    if (const auto opened = base::os::OpenDirectory::open(stick.string()); ! opened || ! refusesFolders(opened->path()))
        SKIP("needs a read-only file system");
    UsbRig rig("usb-refuses", {stick}); // listed as one that can be written
    std::string error;
    CHECK_FALSE(rig.save("Live Set", error));
    CHECK(error == "Could not save Live Set: the USB stick is read-only");
    CHECK(rig.src->currentName() == "Untitled");

    // The plug-in states go to DriftOS's own folder first: a refusal there is not the USB stick's.
    rig.doc->setBeforeSave([](const fs::path&) -> base::Result<void> {
        return base::Error {"Could not write a plug-in state", {}, EROFS};
    });
    CHECK_FALSE(rig.save("Live Set", error));
    CHECK(error == "Could not write a plug-in state");
}

TEST_CASE("Frame area: OPEN refuses a package or another app's project it cannot save, by name and reason",
          "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-refused");
    rig.unblock();
    REQUIRE(rig.doc->saveAs(rig.projects / "Open.sixteen"));
    rig.packaged("Pack");
    fs::rename(rig.projects / "Pack.tpkg", rig.stock / "Pack.tpkg");
    const auto theirs = rig.dir / "freesp16-data" / "freesp16" / "Projects" / "Theirs.sixteen";
    REQUIRE(services::store::saveBundle(*model::newProject(), theirs));
    const auto tempo = params::ParamId::ProjectTempo;
    rig.doc->bus().execute(std::make_unique<edit::SetParam>(tempo, base::Scope::project(), 99.0));
    std::string name;
    rlim_t room = 1 << 20;
    SECTION("a package, no project folder")
    {
        name = "Pack";
        UnsavedRig::block(rig.projects);
    }
    SECTION("a package, no folder for its samples")
    {
        name = "Pack";
        UnsavedRig::block(rig.dir / "data" / "Samples");
    }
    SECTION("another app's project")
    {
        name = "Theirs";
        UnsavedRig::block(rig.projects);
    }
    SECTION("another app's project, its samples do not fit")
    {
        name = "Theirs";
        fs::create_directories(theirs / "samples");
        std::ofstream(theirs / "samples" / "loop.wav") << std::string(65536, 'x');
        room = 32768;
    }
    {
        const FileSizeLimit limit(room);
        rig.open(name);
    }
    INFO(rig.message);
    CHECK_FALSE(rig.ok);
    CHECK(rig.message.starts_with("Could not import " + name + ": "));
    CHECK(rig.message.find("could not be read") == std::string::npos); // no disk is damaged
    CHECK(rig.message.find(rig.dir.string()) == std::string::npos);
    CHECK(rig.src->currentName() == "Open");
    CHECK(rig.src->hasFile());
    CHECK(rig.doc->bus().project().settings.tempo == 99.0);
    CHECK(rig.copies() == 0);
}

TEST_CASE("Frame area: the notice of an unsaved import is titled PROJECT NOT SAVED", "[stock-project][unsaved-import]")
{
    UnsavedRig rig("unsaved-import-notice");
    ProjectDialogHost host(rig.router);
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerProject(screens, bodies);
    const auto* screen = screens.find("project.open");
    REQUIRE(screen);
    const auto body = bodies.find(screen->bodyComponent)(*screen, {.host = &host});
    gui::FocusState focus;
    gui::TextMeasure measure;
    const gui::tokens::Palette palette {};
    gui::UiContext context {palette, measure, 0.0, focus};
    REQUIRE(body->handle({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, context));
    REQUIRE(host.message.title == "OPEN");
    auto confirm = std::move(host.message);
    host.message = {};
    confirm.onResult(1);
    CHECK(host.message.title == "PROJECT NOT SAVED");
    REQUIRE(host.message.lines.size() == 1);
    CHECK(host.message.lines[0].starts_with("Hardcore House is open, but DriftOS could not save its copy: "));
}

TEST_CASE("Frame area: OPEN says once which EMBER16 settings a project has that DriftOS does not use", "[stock-project][ember16]")
{
    namespace sp = services::interop::sp16;
    UnsavedRig rig("ember16-notice");
    rig.unblock();
    const auto bytes = base::os::readFile(rig.prj().string());
    REQUIRE(bytes);
    auto tree = sp::readContainer(bytes.value());
    REQUIRE(tree);
    SECTION("nothing to say") { tree->props.emplace_back("masterKey", sp::Var::ofString("8B")); }
    SECTION("euclid") { tree->props.emplace_back("sp16appEuclid", sp::Var::ofString("9")); }
    const bool unused = tree->prop("sp16appEuclid") != nullptr;
    REQUIRE(base::os::writeFileSynced(rig.prj().string(), sp::writeContainer(tree.value())));

    ProjectDialogHost host(rig.router);
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerProject(screens, bodies);
    const auto* screen = screens.find("project.open");
    REQUIRE(screen);
    const auto body = bodies.find(screen->bodyComponent)(*screen, {.host = &host});
    gui::FocusState focus;
    gui::TextMeasure measure;
    const gui::tokens::Palette palette {};
    gui::UiContext context {palette, measure, 0.0, focus};
    REQUIRE(body->handle({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, context));
    REQUIRE(host.message.title == "OPEN");
    auto confirm = std::move(host.message);
    host.message = {};
    confirm.onResult(1);
    CHECK(rig.src->currentName() == "Hardcore House");
    if (unused)
    {
        CHECK(host.message.title == "PROJECT IMPORTED");
        REQUIRE(host.message.lines.size() == 1);
        CHECK(host.message.lines[0] == "EMBER16 settings that DriftOS does not use: Euclid.");
    }
    else
        CHECK(host.message.title.empty());
}

TEST_CASE("Frame area: SAVE AS asks before replacing a same-named internal project", "[usb-project]")
{
    const auto devices = otherDevices(scratch("usb-save-as-devices"));
    if (devices.empty())
        SKIP("needs a file system other than the build folder's");
    UsbRig rig("usb-save-as", {devices.front()});
    REQUIRE(rig.doc->saveAs(rig.doc->projectsDir() / "Live Set.sixteen"));
    const auto internal = rig.doc->bundle();
    const auto originalTempo = rig.doc->bus().project().settings.tempo;
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    REQUIRE(rig.doc->bundle() != internal);
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    REQUIRE(rig.doc->bus().project().settings.tempo == 99.0);
    ProjectDialogHost host(rig.router);
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerProject(screens, bodies);
    const auto* project = screens.find("project");
    REQUIRE(project);
    const auto body = bodies.find(project->bodyComponent)(*project, {.host = &host});
    gui::FocusState focus;
    gui::TextMeasure measure;
    const gui::tokens::Palette palette {};
    gui::UiContext context {palette, measure, 0.0, focus};
    REQUIRE(body->handle({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 3}, context));
    REQUIRE(body->handle({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, context));
    REQUIRE(host.dialog.title == "SAVE AS");
    host.dialog.onResult(1, "Live Set");
    CHECK(host.message.buttons.size() == 2);
    if (host.message.buttons.size() == 2)
        CHECK(host.message.buttons[1].label == "REPLACE");
    rig.doc->waitForSave();
    REQUIRE(rig.doc->open(internal));
    CHECK(rig.doc->bus().project().settings.tempo == originalTempo);
    CHECK_FALSE(rig.src->wouldReplace(gui::screens::SaveTarget::SaveAs, "Live Set"));

    rig.doc->newProject();
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    host.message = {};
    REQUIRE(body->handle({hal::ControlEvent::Kind::Turn, hal::Control::Selector, -1}, context));
    REQUIRE(body->handle({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, context));
    REQUIRE(host.dialog.title == "SAVE");
    host.dialog.onResult(1, "Live Set");
    REQUIRE(host.message.buttons.size() == 2);
    CHECK(host.message.buttons[1].label == "REPLACE");
    const auto kept = services::store::openBundle(internal);
    REQUIRE(kept);
    CHECK(kept.value().project->settings.tempo == originalTempo);
    for (const auto& device : devices)
        fs::remove_all(device);
}

TEST_CASE("Frame area: SAVE says how many parameters a newer version wrote it replaced by their defaults",
          "[enum-values]")
{
    const auto dir = scratch("unknown-values");
    fs::create_directories(dir / "Projects");
    const auto bundle = dir / "Projects" / "Newer.sixteen";
    auto newer = model::newProject(); // a newer build's PATTERN QUANTIZE (project.cbor), written as the number it is
    newer->settings.patternQuantize = static_cast<model::QuantizeUnit>(77);
    REQUIRE(services::store::saveBundle(*newer, bundle));
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    REQUIRE(doc.open(bundle));
    CHECK_FALSE(doc.readOnly());
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    ProjectDialogHost host(router);
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerProject(screens, bodies);
    const auto* project = screens.find("project");
    REQUIRE(project);
    const auto body = bodies.find(project->bodyComponent)(*project, {.host = &host});
    gui::FocusState focus;
    gui::TextMeasure measure;
    const gui::tokens::Palette palette {};
    gui::UiContext ui {palette, measure, 0.0, focus};
    // The screen remembers its row across bodies (and test cases): from the top row, then down to SAVE.
    REQUIRE(body->handle({hal::ControlEvent::Kind::Turn, hal::Control::Selector, -20}, ui));
    REQUIRE(body->handle({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 2}, ui)); // SAVE

    const auto save = [&](double tempo)
    {
        doc.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), tempo));
        host.message = {};
        REQUIRE(body->handle({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ui));
        CHECK(host.message.buttons.empty()); // SAVE asks nothing
        doc.waitForSave(); // the result comes on a later frame
    };
    gui::screens::PackageResult package; // says so before it is made
    static_cast<const gui::screens::ProjectView*>(router.view("project"))
        ->source->saveDriftPackage({gui::screens::SaveTarget::SaveAs, "Newer"},
                                   [&](gui::screens::PackageResult r) { package = std::move(r); });
    CHECK_FALSE(package.saved);
    CHECK(package.missing == std::vector<std::string> {"1 parameter of a newer version"});

    save(99.0);
    CHECK(host.message.title == "SAVE");
    REQUIRE(host.message.lines.size() == 2);
    CHECK(host.message.lines[0] == "Saved.");
    CHECK(host.message.lines[1] == "1 parameter this version does not know was replaced by its default.");
    auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    CHECK(saved.value().project->settings.tempo == 99.0);
    CHECK(saved.value().report.unknownValues == 0);

    save(100.0); // nothing left to replace: the toast "Saved", no message
    CHECK(host.message.lines.empty());
}

TEST_CASE("Frame area: plain SAVE refuses a vanished USB project volume", "[usb-project]")
{
    const auto devices = otherDevices(scratch("usb-mount-devices"));
    if (devices.empty())
        SKIP("needs a file system other than the build folder's");
    const auto mountRoot = scratch("usb-mount-root");
    const auto mount = mountRoot / "usb";
    fs::create_directory_symlink(devices.front(), mount);
    UsbRig rig("usb-disconnected", {mount});
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    const auto projectPath = fs::path(kSamplerProjects) / "Live Set.sixteen";
    REQUIRE(fs::is_regular_file(devices.front() / projectPath / "manifest.cbor"));
    fs::remove(mount);
    fs::create_directory(mount);
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    REQUIRE(rig.src->dirty());
    bool saved = false;
    rig.src->save(gui::screens::SaveTarget::Save, "", {}, [&](bool ok, std::string e) { saved = ok; error = e; });
    rig.doc->waitForSave();
    CAPTURE(error);
    CHECK_FALSE(saved);
    CHECK(rig.src->dirty());
    CHECK_FALSE(fs::exists(mount / projectPath));
    CHECK_FALSE(rig.doc->save()); // the console SAVE takes the same path through Document

    // A different folder on the same device must not pass the identity check either.
    const auto replacement = devices.front() / "replacement";
    fs::create_directory(replacement);
    REQUIRE(fs::remove(mount));
    fs::create_directory_symlink(replacement, mount);
    CHECK_FALSE(rig.doc->save());
    CHECK_FALSE(fs::exists(replacement / projectPath));
    REQUIRE(fs::remove(mount));
    fs::create_directory_symlink(devices.front(), mount);
    REQUIRE(rig.doc->save());
    CHECK_FALSE(rig.src->dirty());

    // Detach after the UI has prepared the worker's save.
    std::error_code detachError;
    rig.doc->setCompanions(
        [&](const model::Project&, const fs::path&)
        {
            fs::remove(mount, detachError);
            if (! detachError)
                fs::create_directory(mount, detachError);
            return services::store::Folder {};
        });
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 102.0));
    saved = true;
    rig.src->save(gui::screens::SaveTarget::Save, "", {}, [&](bool ok, std::string e) { saved = ok; error = e; });
    rig.doc->waitForSave();
    CHECK_FALSE(detachError);
    CHECK_FALSE(saved);
    CHECK(rig.src->dirty());
    CHECK_FALSE(fs::exists(mount / projectPath));
    const auto kept = services::store::openBundle(devices.front() / projectPath);
    REQUIRE(kept);
    CHECK(kept.value().project->settings.tempo == 99.0);
    for (const auto& device : devices)
        fs::remove_all(device);
}

TEST_CASE("Frame area: OPEN keeps USB export visible if that stick is used to boot", "[usb-project]")
{
    const auto devices = otherDevices(scratch("usb-boot-devices"));
    if (devices.empty())
        SKIP("needs a file system other than the build folder's");
    UsbRig exporting("usb-exporting", {devices.front()});
    std::string error;
    REQUIRE(exporting.save("Live Set", error));
    const auto exported = exporting.doc->bundle();
    REQUIRE(fs::is_regular_file(exported / "manifest.cbor"));
    exporting.doc->waitForSave();
    app::Document::Config dc;
    dc.dataDir = devices.front() / "app-data";
    dc.bootUsbRoot = devices.front();
    dc.olderData = {devices.front() / "driftos-data" / "driftos"};
    dc.autosave = false;
    app::Document booted(dc);
    (void)booted.start(0);
    REQUIRE(booted.projectsDir() == devices.front() / kSamplerProjects);
    const auto legacy = dc.dataDir / "Projects" / "Library Set.sixteen";
    fs::create_directories(legacy.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), legacy));
    const auto older = devices.front() / "Projects" / "Older Set.sixteen"; // 0.0.7 saved here
    fs::create_directories(older.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), older));
    const auto before = dc.olderData.front() / "Projects" / "Recovered.sixteen"; // the data folder of an older version
    fs::create_directories(before.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), before));
    const auto previousExport = devices.front() / "driftos-projects" / "Previous USB Set.sixteen";
    fs::create_directories(previousExport.parent_path());
    REQUIRE(services::store::saveBundle(*model::newProject(), previousExport));
    app::AppContext context;
    context.bus = &booted.bus();
    context.document = &booted;
    context.platform = exporting.platform.get();
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& source = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    std::string why;
    CHECK(source.usbTargets(why) == std::vector<std::string>{"STICK 1"});
    const auto rows = source.list(gui::screens::ProjectSort::Name);
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& e) { return fs::path(e.path) == exported; });
    REQUIRE(row != rows.end());
    CHECK(std::count_if(rows.begin(), rows.end(), [&](const auto& e) { return fs::path(e.path) == exported; }) == 1);
    CHECK(std::any_of(rows.begin(), rows.end(), [&](const auto& e) { return fs::path(e.path) == previousExport; }));
    for (const auto& [path, badge] : {std::pair {legacy, "LIBRARY"}, std::pair {older, "OLDER"}, std::pair {before, "OLDER"}})
    {
        REQUIRE(std::ranges::count(rows, path.string(), &gui::screens::ProjectEntry::path) == 1);
        const auto& found = *std::ranges::find(rows, path.string(), &gui::screens::ProjectEntry::path);
        CHECK(found.location == badge);
        CHECK_FALSE(found.external); // saved and renamed where it is, as a project of the new folder
    }
    bool opened = false;
    source.open(*row, {}, [&](bool ok, std::string, std::vector<std::string>) { opened = ok; });
    REQUIRE(opened);
    CHECK(booted.bundle() == exported);
    REQUIRE(booted.save());
    REQUIRE(booted.open(legacy));
    REQUIRE(booted.save());
    CHECK(booted.bundle() == legacy);
    CHECK(fs::is_regular_file(legacy / "manifest.cbor"));
    REQUIRE(booted.open(older));
    REQUIRE(booted.save());
    CHECK(booted.bundle() == older);
    bool saved = false;
    source.save(gui::screens::SaveTarget::SaveAs, "New Root Set", {}, [&](bool ok, std::string) { saved = ok; });
    booted.waitForSave();
    CHECK(saved);
    CHECK(fs::is_regular_file(devices.front() / kSamplerProjects / "New Root Set.sixteen" / "manifest.cbor"));
    for (const auto& device : devices)
        fs::remove_all(device);
}

TEST_CASE("Frame area: SAVE AS copies assets from the verified USB project", "[usb-project]")
{
    const auto devices = otherDevices(scratch("usb-copy-devices"));
    if (devices.empty())
        SKIP("needs a file system other than the build folder's");
    const auto mount = scratch("usb-copy-mount") / "usb";
    fs::create_directory_symlink(devices.front(), mount);
    UsbRig rig("usb-copy", {mount});
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    const auto original = rig.doc->bundle().lexically_relative(mount);
    const auto asset = fs::path("samples") / "kick.wav";
    const auto writeAsset = [&](const fs::path& path, std::string_view bytes)
    {
        fs::create_directories(path.parent_path());
        REQUIRE(base::os::writeFileSynced(path.string(), std::as_bytes(std::span(bytes.data(), bytes.size()))));
    };
    writeAsset(devices.front() / original / asset, "original");
    rig.doc->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));

    const auto replacement = devices.front() / "replacement";
    auto other = model::newProject();
    other->settings.tempo = 75.0;
    REQUIRE(services::store::saveBundle(*other, replacement / original));
    writeAsset(replacement / original / asset, "replacement");
    REQUIRE(fs::remove(mount));
    fs::create_directory_symlink(replacement, mount);
    const auto copy = rig.doc->projectsDir() / "Recovered.sixteen";
    CHECK_FALSE(rig.doc->saveAs(copy));
    CHECK(rig.src->dirty());
    CHECK_FALSE(fs::exists(copy));
    {
        app::Document resumed({.dataDir = rig.dir / "data", .autosave = false});
        (void) resumed.start(0);
        CHECK(resumed.bundle() == mount / original);
        CHECK(resumed.bus().project().settings.tempo == 120.0);
        CHECK_FALSE(resumed.save());
    }

    // The same project can return under a new mount identity.
    const auto remounted = devices.front() / "remounted";
    fs::create_directories((remounted / original.parent_path()).parent_path());
    fs::rename(devices.front() / original.parent_path(), remounted / original.parent_path());
    REQUIRE(fs::remove(mount));
    fs::create_directory_symlink(remounted, mount);
    REQUIRE(rig.doc->saveAs(copy));
    CHECK_FALSE(rig.src->dirty());
    const auto copied = base::os::readFile((copy / asset).string());
    REQUIRE(copied);
    CHECK(std::string_view(reinterpret_cast<const char*>(copied.value().data()), copied.value().size()) == "original");
    for (const auto& device : devices)
        fs::remove_all(device);
}

namespace
{
std::string readBytes(const fs::path& f)
{
    std::ifstream in(f, std::ios::binary);
    std::ostringstream text; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
    text << in.rdbuf();
    return text.str();
}
void writeBytes(const fs::path& f, const services::store::cbor::Bytes& bytes)
{
    std::ofstream(f, std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
services::store::cbor::Value decodeFile(const fs::path& f)
{
    const auto text = readBytes(f);
    auto v = services::store::cbor::decode(std::as_bytes(std::span(text.data(), text.size())));
    REQUIRE(v);
    return std::move(v.value());
}

// The map at `key` of `map`, added when absent. Throws when `map` is no map, so no null pointer is dereferenced.
services::store::cbor::Value& mapAt(services::store::cbor::Value& map, std::int64_t key)
{
    namespace raw = services::universal::raw;
    if (raw::at(map, key) == nullptr)
        map.set(services::store::cbor::Value(key), services::store::cbor::Value(services::store::cbor::Map {}));
    auto* value = raw::at(map, key);
    if (value == nullptr)
        throw std::logic_error("mapAt: not a map");
    return *value;
}

// A bundle this app saved, made into one freesp16 saved: no writer mark, and SCENE 1 PATTERN 1 with its TRACK LENGTH
// (Pattern 7, an array: TRACK 1 plays 12 of 16 steps).
void asFreesp16(const fs::path& bundle)
{
    namespace store = services::store;
    namespace raw = services::universal::raw;
    using store::cbor::Value;
    const auto chunk = std::string(store::sceneChunkName(0));
    auto scene = decodeFile(bundle / chunk);
    auto& pattern = mapAt(mapAt(scene, raw::tag<&model::Scene::patterns>()), 0);
    pattern.set(Value(raw::tag<&model::Pattern::length>()), Value(16));
    store::cbor::Array lengths(base::kTracks, Value(0));
    lengths[0] = Value(12);
    pattern.set(Value(7), Value(std::move(lengths)));
    const auto bytes = store::cbor::encode(scene);
    writeBytes(bundle / chunk, bytes);

    auto manifest = decodeFile(bundle / "manifest.cbor");
    auto* entries = raw::at(manifest, 4);
    REQUIRE(entries != nullptr);
    for (auto& e : entries->array())
    {
        raw::erase(e, store::kEntryWriterKey);
        raw::erase(e, store::kEntryWriterRevisionKey);
        if (const auto* file = raw::at(e, 1); file != nullptr && file->asText() == chunk)
        {
            e.set(Value(3), Value(static_cast<unsigned long long>(bytes.size())));
            e.set(Value(4), Value(static_cast<unsigned long long>(store::crc32c(bytes))));
        }
    }
    writeBytes(bundle / "manifest.cbor", store::cbor::encode(manifest));
}
} // namespace

TEST_CASE("Frame area: OPEN lists freesp16's projects beside the data folder and imports one as a copy",
          "[universal]")
{
    namespace store = services::store;
    namespace raw = services::universal::raw;
    const auto dir = scratch("universal");
    app::Document::Config dc;
    dc.dataDir = dir / "driftos-data";
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    // freesp16's project on the same stick.
    const auto theirs = dir / "freesp16-data" / "freesp16" / "Projects" / "Theirs.sixteen";
    auto project = model::newProject();
    project->settings.tempo = 97;
    REQUIRE(store::saveBundle(*project, theirs, {.dirty = store::Dirty::all()}));
    asFreesp16(theirs);
    const auto before = readBytes(theirs / "manifest.cbor");
    const auto beforeScene = readBytes(theirs / std::string(store::sceneChunkName(0)));

    const auto rows = src.list(gui::screens::ProjectSort::Name);
    const auto it = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Theirs"; });
    REQUIRE(it != rows.end());
    CHECK(it->foreign);
    CHECK(it->external);
    CHECK(it->location == "FREESP16");

    bool ok = false;
    std::string why;
    const auto open = [&](const gui::screens::ProjectEntry& e) {
        src.open(e, {}, [&](bool k, std::string w, std::vector<std::string>) { ok = k, why = std::move(w); });
    };
    // Not while a SAVE is still writing into Projects (it chose its name first).
    doc.saveInBackground(doc.projectsDir() / "Mine.sixteen", {});
    REQUIRE(doc.saving());
    open(*it);
    CHECK_FALSE(ok);
    CHECK(why == "Wait for SAVE to finish");
    for (int i = 0; i < 2000 && doc.saving(); ++i)
    {
        doc.frame(0, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(doc.saving());
    open(*it);
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == "Theirs");
    CHECK(doc.bundle() == doc.projectsDir() / "Theirs.sixteen");
    CHECK(doc.bus().project().settings.tempo == 97);
    CHECK(doc.bus().project().scenes[0].patterns[0].loops.length[0] == 12); // their TRACK LENGTH
    CHECK(doc.bus().project().scenes[0].stockEnvelopeTiming == true);        // read by freesp16's envelope law
    CHECK(fs::is_regular_file(doc.bundle() / fs::path(services::universal::kReportFile)));
    CHECK(readBytes(theirs / "manifest.cbor") == before); // the other app's bundle is never written
    CHECK(readBytes(theirs / std::string(store::sceneChunkName(0))) == beforeScene);

    // The copy is this app's project now: listed as one.
    const auto again = src.list(gui::screens::ProjectSort::Name);
    CHECK(std::count_if(again.begin(), again.end(), [](const auto& e) { return e.name == "Theirs" && ! e.foreign; }) ==
          1);

    // A freesp16 bundle copied into this app's own folder by hand is read as it is, as before this facility: a build of
    // this app may have saved it since, so it is never converted in place (OPEN from freesp16's folder converts it,
    // above). Its TRACK LENGTH is not read, and a save with no edit leaves it as it was.
    std::error_code ec;
    fs::copy(theirs, doc.projectsDir() / "Copied.sixteen", fs::copy_options::recursive, ec);
    REQUIRE_FALSE(ec);
    const auto mine = src.list(gui::screens::ProjectSort::Name);
    const auto copied = std::find_if(mine.begin(), mine.end(), [](const auto& e) { return e.name == "Copied"; });
    REQUIRE(copied != mine.end());
    CHECK_FALSE(copied->foreign);
    open(*copied);
    INFO(why);
    REQUIRE(ok);
    CHECK(doc.bundle() == doc.projectsDir() / "Copied.sixteen");
    CHECK(why.empty()); // the unmarked scene has a valid checksum and a different field layout
    CHECK(doc.bus().project().scenes[0].patterns[0].loops.length[0] != 12);
    CHECK_FALSE(doc.bus().project().scenes[0].stockEnvelopeTiming.has_value());
    const auto firstScene = readBytes(doc.bundle() / std::string(store::sceneChunkName(0)));
    REQUIRE(doc.save());
    CHECK(readBytes(doc.bundle() / std::string(store::sceneChunkName(0))) == firstScene);
    auto saved = decodeFile(doc.bundle() / "manifest.cbor");
    const auto* written = raw::at(saved, 4);
    REQUIRE(written != nullptr);
    for (const auto& e : written->asArray())
        if (raw::at(e, 1)->asText() == store::sceneChunkName(0))
            CHECK_FALSE(store::writtenByThisApp(e));

    // Only the format difference is exempt. A checksum failure still protects this unmarked scene.
    writeBytes(doc.bundle() / store::sceneChunkName(0), store::cbor::encode(store::cbor::Map {}));
    open(*copied);
    REQUIRE(ok);
    CHECK(why.find("scene 1") != std::string::npos);
    CHECK_FALSE(doc.save());
}

TEST_CASE("Frame area: this app's own folders are never another app's, whatever the data folder is named",
          "[universal]")
{
    namespace store = services::store;
    namespace raw = services::universal::raw;
    const auto dir = scratch("universal-own");
    app::Document::Config dc;
    dc.dataDir = dir / "freesp16"; // on the unit the boot menu's app id names the data folder
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    const auto mine = doc.projectsDir() / "Mine.sixteen";
    REQUIRE(services::universal::appOfFolder(mine) == services::universal::App::Freesp16);

    // A project of this app's from before the writer mark: freesp16's law would move its LFO SPEED.
    auto project = model::newProject();
    project->scenes[0].tracks[0].lfo.speed = 64.0;
    REQUIRE(store::saveBundle(*project, mine, {.dirty = store::Dirty::all()}));
    auto manifest = decodeFile(mine / "manifest.cbor");
    for (auto& e : raw::at(manifest, 4)->array())
    {
        raw::erase(e, store::kEntryWriterKey);
        raw::erase(e, store::kEntryWriterRevisionKey);
    }
    writeBytes(mine / "manifest.cbor", store::cbor::encode(manifest));

    REQUIRE(doc.open(mine));
    CHECK(doc.bus().project().scenes[0].tracks[0].lfo.speed == 64.0);
    CHECK_FALSE(doc.bus().project().scenes[0].stockEnvelopeTiming.has_value());
}

TEST_CASE("Frame area: PROJECT reports damaged scenes separately from missing samples", "[app][project-io]")
{
    const auto dir = scratch("damaged");
    app::Document doc({.dataDir = dir});
    doc.start(0);
    const auto bundle = doc.projectsDir() / "Broken.sixteen";
    auto project = model::newProject();
    project->samples.push_back({"sha256:missing", "$Lib/Missing.wav", "Missing.wav", {}});
    project->samples.push_back({"sha256:unused", "$Lib/Unused.wav", "Unused.wav", {}});
    project->scenes[0].tracks[0].playback.sample = "sha256:missing";
    REQUIRE(services::store::saveBundle(*project, bundle));
    REQUIRE(fs::remove(bundle / "scene-03.cbor"));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto* view = static_cast<const gui::screens::ProjectView*>(router.view("project"));
    REQUIRE(view);
    REQUIRE(view->source);
    auto& src = *view->source;
    const auto entries = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(entries.size() == 1);
    bool opened = false;
    src.open(entries.front(), {}, [&](bool ok, std::string warning, std::vector<std::string> missing) {
        opened = ok;
        CHECK(warning.find("scene 3") != std::string::npos);
        CHECK(missing == std::vector<std::string> {"Missing.wav"});
    });
    REQUIRE(opened);

    // A package of it says so before it is made, as SAVE does.
    gui::screens::PackageResult package;
    const auto make = [&](bool anyway) {
        src.saveDriftPackage({gui::screens::SaveTarget::SaveAs, "Broken", false, anyway},
                             [&](gui::screens::PackageResult r) { package = std::move(r); });
        return fs::exists(doc.projectsDir() / "Broken.driftos");
    };
    CHECK_FALSE(make(false));
    CHECK_FALSE(package.saved);
    CHECK(package.missing == std::vector<std::string> {"scene 3 (damaged)", "Missing.wav"});
    CHECK(make(true));
    CHECK(package.message == "Saved Broken.driftos without what is missing");
}
