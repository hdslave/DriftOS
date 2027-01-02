// SAVE TO (app/SavePlace.h): new projects, samples, renders, scenes and presets go to the USB stick or to the internal
// storage, whichever of the two DriftOS was started from. A start menu's folder on the internal storage is
// <emmc>/sp16boot; only an explicit stock export belongs beside it.
#include "app/Document.h"
#include "app/FxPresetSource.h"
#include "app/PresetsRoot.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/SaveFolder.h"
#include "app/SavePlace.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/File.h"
#include "domain/FxEdits.h"
#include "domain/LibraryFiles.h"
#include "edit/Commands.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/render/RenderHost.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/interop/sp16/Exporter.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "HeldWorkers.h"
#include "StickPlatform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
using gui::screens::SaveTarget;
constexpr const char* kPlayer = "PIONEER DJ SAMPLER";

void writeWav(const fs::path& file, std::size_t frames)
{
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(file.string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16));
    REQUIRE(wav.write(std::vector<std::int16_t>(frames, 1000)));
    REQUIRE(wav.close());
}

struct PlaceRig
{
    fs::path dir, emmc, inside, stick, session;
    bool internal = false; // the setting
    std::unique_ptr<StickPlatform> platform;
    std::shared_ptr<const app::SavePlace> place;
    std::unique_ptr<app::Document> doc;
    std::unique_ptr<app::SampleHost> samples;
    app::AppContext context;
    std::unique_ptr<app::UiRouter> router;
    gui::screens::ProjectSource* src = nullptr;
    bool ok = false;
    std::string why;

    explicit PlaceRig(const std::string& name, bool readOnly = false)
        : dir(fs::absolute(fs::path(APP_ARTIFACT_DIR) / "app" / ("save-place-" + name))), emmc(dir / "emmc"),
          inside(emmc / "sp16boot"), stick(dir / "usb1")
    {
        fs::remove_all(dir);
        fs::create_directories(inside);
        fs::create_directories(stick);
        auto created = hal::createPlatform({{"data_root", (dir / "root").string()}});
        REQUIRE(created.ok());
        platform = std::make_unique<StickPlatform>(std::move(created.value()), std::vector {stick}, readOnly, emmc, false);
    }
    ~PlaceRig() { stop(); }
    void stop()
    {
        if (doc)
            doc->setSamples({});
        router.reset();
        context = {};
        samples.reset();
        doc.reset();
    }
    // As a start menu starts it: from the internal storage, or from the stick.
    void start(bool startedInside, bool resume = false)
    {
        stop();
        session = startedInside ? inside : stick;
        place = std::make_shared<const app::SavePlace>(session, [this] { return platform->storage().volumes(); },
                                                       [this] { return internal; }, stick, emmc);
        app::Document::Config dc;
        dc.dataDir = session / "data" / "driftos";
        dc.autosave = false;
        dc.resume = resume;
        dc.bootUsbRoot = session;
        dc.place = place;
        doc = std::make_unique<app::Document>(dc);
        (void) doc->start(0);
        samples = std::make_unique<app::SampleHost>(base::threads::ThreadMap {}, dc.dataDir,
                                                    [this] { return doc->bundle(); }, session,
                                                    std::vector<fs::path> {}, place);
        volumes();
        context.bus = &doc->bus();
        context.document = doc.get();
        context.samples = samples.get();
        context.platform = platform.get();
        router = std::make_unique<app::UiRouter>();
        app::registerFrameArea(*router, context);
        src = static_cast<const gui::screens::ProjectView*>(router->view("project"))->source;
        samples->projectAway = [this] { return doc->projectAway(); };
    }
    void volumes() // what the program's loop does every two seconds
    {
        samples->setVolumes(app::sampleLocations(platform->storage().volumes(), doc->dataDir(), place->stickRoot()), nullptr);
        samples->followPlace();
    }
    // As the program has it: SAVE copies the samples into the project (COPY SAMPLES INTO PROJECT), or leaves them.
    void follow(bool copy = true)
    {
        doc->setSamples({.sources = [this, copy](const model::Project& p, const fs::path& bundle)
                         { return samples->sources(p, bundle, copy); },
                         .saved = [this](const model::Project& p, const services::library::SavedPaths& paths)
                         { samples->saved(p, paths); }});
        auto roots = samples->tracks().roots();
        roots.bundle = doc->bundle();
        samples->tracks().setRoots(std::move(roots));
    }
    std::string load() // the first track's sample; what is said of it
    {
        samples->tracks().sync(doc->bus().project(), base::SceneIndex(0), base::TrackIndex(0), base::kEngineRate);
        samples->workers().drain();
        samples->frame();
        return samples->differentSamples();
    }
    void insert(std::vector<fs::path> sticks)
    {
        platform->insert(std::move(sticks));
        volumes();
    }
    void pull() // its files go with it
    {
        fs::rename(stick, dir / "pulled");
        insert({});
    }
    void putBack()
    {
        fs::rename(dir / "pulled", stick);
        insert({stick});
    }
    auto result()
    {
        ok = false;
        return [this](bool k, std::string w) { ok = k, why = std::move(w); };
    }
    void save(const std::string& name, SaveTarget target = SaveTarget::SaveAs)
    {
        src->save(target, name, {}, result());
        doc->waitForSave();
    }
    void create(const std::string& name, SaveTarget target = SaveTarget::SaveAs) // CREATE NEW and its first SAVE
    {
        REQUIRE(src->createNew().empty());
        save(name, target);
    }
    void tempo(double value)
    {
        doc->bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), value));
    }
    double tempo() const { return doc->bus().project().settings.tempo; }
    std::optional<gui::screens::ProjectEntry> row(const std::string& name) const
    {
        const auto rows = src->list(gui::screens::ProjectSort::Name);
        const auto found = std::ranges::find(rows, name, &gui::screens::ProjectEntry::name);
        return found == rows.end() ? std::nullopt : std::optional(*found);
    }
    void scene(const std::string& name)
    {
        src->exportScene(name, result());
        samples->workers().drain();
    }
    void package(const std::string& name)
    {
        src->savePackage(name, result());
        samples->workers().drain();
    }
    void open(const std::string& name)
    {
        const auto listed = row(name);
        REQUIRE(listed);
        ok = false;
        src->open(*listed, {}, [this](bool k, std::string w, std::vector<std::string>) { ok = k, why = std::move(w); });
        samples->workers().drain();
    }
    fs::path project(const fs::path& root, const std::string& name) const
    {
        return root / kPlayer / "Projects" / (name + ".sixteen");
    }
    void stockProject(const std::string& name) const // of the stock program, on the internal storage
    {
        fs::create_directories(emmc / kPlayer / "Projects");
        const auto bytes = services::interop::sp16::exportPrj(*model::newProject(), {});
        REQUIRE(bytes);
        REQUIRE(base::os::writeFileSynced((emmc / kPlayer / "Projects" / (name + ".prj")).string(), bytes.value()));
    }
};
} // namespace

TEST_CASE("SAVE TO: what the player makes goes where it says, whichever disk DriftOS was started from", "[save-to]")
{
    const bool startedInside = GENERATE(false, true), internal = GENERATE(false, true);
    CAPTURE(startedInside, internal);
    PlaceRig rig("matrix");
    rig.internal = internal;
    rig.start(startedInside);
    const auto& to = internal ? rig.inside : rig.stick;
    const auto& other = internal ? rig.stick : rig.inside;
    REQUIRE(rig.place->offered());
    CHECK(rig.src->saveProblem().empty());
    CHECK(rig.samples->cannotSave().empty());
    CHECK(rig.samples->samplesDirectory() == to / kPlayer / "Samples");
    CHECK(rig.samples->recordingsDirectory() == to / kPlayer / "Samples" / "Recordings");
    CHECK(rig.samples->rendersDirectory() == to / kPlayer / "RenderedAudio");

    rig.create("Created");
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(fs::is_directory(rig.project(to, "Created")));
    CHECK(rig.doc->bundle() == rig.project(to, "Created"));
    rig.create("Created"); // the name is taken there
    CHECK_FALSE(rig.ok);
    rig.save("Saved");
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(to, "Saved"));
    rig.save({}, SaveTarget::Save); // the open file
    CHECK(rig.ok);
    CHECK(rig.src->wouldReplace(SaveTarget::SaveAs, "Created"));
    CHECK_FALSE(rig.src->wouldReplace(SaveTarget::SaveAs, "New"));
    rig.scene("Intro");
    REQUIRE(rig.ok);
    CHECK(fs::is_regular_file(to / kPlayer / "Scenes" / "Intro.scn"));
    CHECK(rig.src->scenePacks().size() == 1);
    rig.package("Pack");
    REQUIRE(rig.ok);
    const auto package = (internal ? rig.emmc : rig.stick) / kPlayer / "Projects" / "Pack.tpkg";
    CHECK(fs::is_regular_file(package));
    const auto pack = rig.row("Pack");
    REQUIRE(pack);
    CHECK(pack->path == package.string());
    CHECK(pack->locationLabel() == (internal ? "Internal" : "STICK 1"));
    CHECK_FALSE(fs::exists(rig.inside / kPlayer / "Projects" / "Pack.tpkg"));
    CHECK_FALSE(fs::exists(other / kPlayer));
    CHECK(fs::exists(rig.emmc / kPlayer) == internal);

    // Both lists have it, and from both starts it opens and is saved in place.
    for (const bool again : {false, true})
    {
        rig.start(again);
        rig.open("Saved");
        INFO(rig.why);
        REQUIRE(rig.ok);
        CHECK(rig.doc->bundle() == rig.project(to, "Saved"));
        rig.save({}, SaveTarget::Save);
        INFO(rig.why);
        CHECK(rig.ok);
        const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
        REQUIRE(std::ranges::count(rows, "Saved", &gui::screens::ProjectEntry::name) == 1);
        const auto row = std::ranges::find(rows, "Saved", &gui::screens::ProjectEntry::name);
        CHECK(row->locationLabel() == (internal ? "Internal" : "STICK 1"));
    }
    CHECK_FALSE(fs::exists(other / kPlayer / "Projects" / "Saved.sixteen"));
}

TEST_CASE("SAVE TO: renders go there, and the summary names the place", "[save-to]")
{
    const bool startedInside = GENERATE(false, true), internal = GENERATE(false, true);
    CAPTURE(startedInside, internal);
    PlaceRig rig("render");
    rig.internal = internal;
    rig.start(startedInside);
    auto project = model::newProject();
    project->scenes[0].patterns[0].length = 16;
    rig.doc->bus().replaceProject(std::move(project));
    auto& host = *static_cast<const gui::screens::RenderView*>(rig.router->view("render"))->host;
    CHECK(host.destinationName(false) == (internal        ? "Internal / RenderedAudio"
                                          : startedInside ? "USB / RenderedAudio"
                                                          : "This stick / RenderedAudio"));
    gui::screens::RenderRequest request;
    request.mix = true;
    const auto run = [&] {
        for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        {
            rig.router->frame(frame);
            std::this_thread::sleep_for(std::chrono::milliseconds(1)); // the file is completed on another thread
        }
    };
    const auto& to = internal ? rig.inside : rig.stick;
    const auto& other = internal ? rig.stick : rig.inside;
    REQUIRE(host.start(request));
    run();
    INFO(host.status().error);
    CHECK_FALSE(host.status().busy);
    CHECK_FALSE(host.status().failed);
    CHECK(fs::is_regular_file(to / kPlayer / "RenderedAudio" / "Untitled_01_01_1.wav"));
    CHECK_FALSE(fs::exists(other / kPlayer));
    if (startedInside && ! internal) // the stick is out: nothing starts
    {
        rig.insert({});
        CHECK_FALSE(host.start(request));
        CHECK(host.status().error == app::SavePlace::kNoStick);
        CHECK_FALSE(fs::exists(rig.inside / kPlayer));
    }
}

TEST_CASE("SAVE TO follows the setting while DriftOS runs", "[save-to]")
{
    PlaceRig rig("switch");
    rig.start(GENERATE(false, true));
    rig.save("One");
    REQUIRE(rig.ok);
    rig.internal = true;
    rig.save("Two");
    REQUIRE(rig.ok);
    CHECK(rig.samples->cannotSave().empty());
    CHECK(rig.samples->samplesDirectory() == rig.inside / kPlayer / "Samples");
    CHECK(fs::is_directory(rig.project(rig.stick, "One")));
    CHECK(fs::is_directory(rig.project(rig.inside, "Two")));
    // OPEN sorts by the disk of each file, even after SAVE TO has changed.
    std::vector<gui::screens::ProjectEntry> rows;
    rig.src->requestList(gui::screens::ProjectSort::Location, false, [&](auto list) { rows = std::move(list); });
    rig.samples->workers().drain();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == "Two");
    CHECK(rows[1].name == "One");
    gui::screens::sortProjects(rows, gui::screens::ProjectSort::Location, true);
    CHECK(rows[0].name == "One");
    CHECK(rows[1].name == "Two");
    // A project stays where it is: the setting is for new ones.
    rig.open("One");
    REQUIRE(rig.ok);
    rig.save({}, SaveTarget::Save);
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.stick, "One"));
    CHECK_FALSE(fs::exists(rig.project(rig.inside, "One")));
}

TEST_CASE("SAVE TO: without the stick a save says so, writes nothing and offers INTERNAL", "[save-to]")
{
    PlaceRig rig("no-stick");
    rig.platform->insert({});
    rig.start(true);
    CHECK(rig.src->saveProblem() == app::SavePlace::kNoStick);
    CHECK(rig.samples->cannotSave() == app::SavePlace::kNoStick);
    CHECK(rig.samples->samplesDirectory().empty());
    CHECK(rig.samples->rendersDirectory().empty());
    const auto refused = [&](auto action) {
        action();
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == app::SavePlace::kNoStick);
    };
    refused([&] { rig.save("Live", SaveTarget::Save); });
    refused([&] { rig.save("Live"); });
    refused([&] { rig.create("Live"); });
    refused([&] { rig.scene("Live"); });
    refused([&] { rig.package("Live"); });
    CHECK(fs::is_empty(rig.stick)); // the empty mount point: what is written there is gone at power-off
    CHECK_FALSE(fs::exists(rig.inside / kPlayer));

    // POWER needs no answer: what was never saved is kept in DriftOS's own data.
    rig.doc->bus().markModified(edit::DirtyChunks::all());
    CHECK(rig.doc->prepareStandby());
    CHECK(fs::is_empty(rig.stick));

    rig.save("Live", SaveTarget::Internal); // what the screens offer
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.inside, "Live"));
    rig.create("Next", SaveTarget::Internal);
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.inside, "Next"));

    rig.insert({rig.stick});
    CHECK(rig.src->saveProblem().empty());
    CHECK(rig.samples->samplesDirectory() == rig.stick / kPlayer / "Samples");
    rig.save("Back");
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.stick, "Back"));
}

TEST_CASE("SAVE TO: a stick that went out is not written by its old name", "[save-to]")
{
    PlaceRig rig("pulled");
    rig.start(true);
    rig.save("Live");
    REQUIRE(rig.ok);
    const auto volume = rig.doc->placeVolume();
    REQUIRE(volume);
    fs::rename(rig.stick, rig.dir / "pulled-stick"); // out, and the empty mount point is left
    fs::create_directories(rig.stick);
    rig.save({}, SaveTarget::Save);
    CHECK_FALSE(rig.ok);
    bool saved = true;
    rig.doc->saveInBackground(rig.project(rig.stick, "Next"), [&](base::Result<void> r) { saved = r.ok(); }, volume);
    rig.doc->waitForSave();
    CHECK_FALSE(saved);
    CHECK(fs::is_empty(rig.stick));
    CHECK(rig.doc->bundle() == rig.project(rig.stick, "Live")); // still the open project, still to save
}

TEST_CASE("SAVE TO: a project whose stick went out is saved inside with SAVE AS", "[save-to]")
{
    PlaceRig rig("rescue");
    rig.start(true);
    rig.save("Live");
    REQUIRE(rig.ok);
    const auto samples = rig.project(rig.stick, "Live") / "samples";
    fs::create_directories(samples);
    std::ofstream(samples / "kick.wav") << "kick";
    const bool in = GENERATE(true, false);
    CAPTURE(in);
    if (! in)
    {
        fs::rename(rig.stick, rig.dir / "pulled-stick");
        fs::create_directories(rig.stick);
        rig.insert({});
    }
    rig.doc->bus().markModified(edit::DirtyChunks::all());
    if (! in) // anywhere else it waits for its stick
    {
        CHECK_FALSE(rig.doc->saveAs(rig.dir / "Elsewhere.sixteen"));
        CHECK_FALSE(fs::exists(rig.dir / "Elsewhere.sixteen"));
        CHECK(rig.doc->bus().dirty());
    }
    rig.save("Live", SaveTarget::Internal);
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(rig.why == (in ? "" : "Saved without the files that only the missing USB stick has."));
    CHECK(rig.doc->bundle() == rig.project(rig.inside, "Live"));
    CHECK(fs::exists(rig.project(rig.inside, "Live") / "samples" / "kick.wav") == in);
    CHECK_FALSE(rig.doc->bus().dirty());
    rig.save({}, SaveTarget::Save); // it is the open project now
    CHECK(rig.ok);
    CHECK(rig.why.empty());
    CHECK(fs::is_empty(rig.stick) == ! in);
}

TEST_CASE("SAVE TO: REPLACE is for the stick it was asked about", "[save-to]")
{
    PlaceRig rig("replace");
    rig.start(true);
    const bool openInside = GENERATE(false, true); // else the open project's own stick is out too
    CAPTURE(openInside);
    rig.save("One");
    REQUIRE(rig.ok);
    rig.save("Two", openInside ? SaveTarget::Internal : SaveTarget::SaveAs);
    REQUIRE(rig.ok);
    REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "One"));
    const bool swapped = GENERATE(false, true);
    CAPTURE(swapped);
    if (swapped)
    {
        fs::rename(rig.stick, rig.dir / "first-stick");
        fs::create_directories(rig.stick);
    }
    rig.save("One");
    CHECK(rig.ok == ! swapped);
    if (swapped)
    {
        CHECK(fs::is_empty(rig.stick));
        CHECK_FALSE(rig.src->wouldReplace(SaveTarget::SaveAs, "One")); // asked again: nothing to replace there
    }
}

TEST_CASE("SAVE TO: a USB default can export to INTERNAL without replacing a different package", "[save-to]")
{
    using gui::screens::PackageTarget;
    PlaceRig rig("stock-internal");
    rig.start(false);
    const auto save = [&](PackageTarget target) {
        rig.src->savePackage("Set", rig.result(), target);
        rig.samples->workers().drain();
    };
    const auto folder = rig.emmc / kPlayer / "Projects";
    save(PackageTarget::Internal);
    REQUIRE(rig.ok);
    REQUIRE(fs::is_regular_file(folder / "Set.tpkg"));
    CHECK_FALSE(fs::exists(rig.stick / kPlayer / "Projects" / "Set.tpkg"));
    CHECK_FALSE(rig.src->wouldReplacePackage(PackageTarget::Projects, "Set"));
    REQUIRE(rig.src->wouldReplacePackage(PackageTarget::Internal, "Set"));
    fs::rename(folder / "Set.tpkg", folder / "Earlier.tpkg");
    std::ofstream(folder / "Set.tpkg") << "newer";
    save(PackageTarget::ReplaceInternal);
    CHECK_FALSE(rig.ok);
    CHECK(rig.why == "The package to replace changed. Try again.");
    REQUIRE(fs::file_size(folder / "Set.tpkg") == 5);
    REQUIRE(rig.src->wouldReplacePackage(PackageTarget::Internal, "Set"));
    save(PackageTarget::ReplaceInternal);
    CHECK_FALSE(rig.ok); // even with consent, an unreadable package cannot be safely replaced
    CHECK(fs::file_size(folder / "Set.tpkg") == 5);
    fs::rename(folder / "Set.tpkg", folder / "Unreadable.tpkg");
    fs::rename(folder / "Earlier.tpkg", folder / "Set.tpkg");
    REQUIRE(rig.src->wouldReplacePackage(PackageTarget::Internal, "Set"));
    save(PackageTarget::ReplaceInternal);
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(fs::file_size(folder / "Set.tpkg") > 5);
}

TEST_CASE("SAVE TO: starting with INTERNAL away keeps the setting and never writes into the empty mount", "[save-to]")
{
    PlaceRig rig("computer");
    rig.platform->mountInternal({});
    rig.internal = true;
    rig.start(false);
    CHECK(rig.src->offersInternal());
    CHECK(rig.src->savesToInternal());
    CHECK_FALSE(rig.place->insideReady());
    rig.package("Missing");
    CHECK_FALSE(rig.ok);
    CHECK_FALSE(fs::exists(rig.emmc / kPlayer));
    CHECK_FALSE(fs::exists(rig.inside / kPlayer));
    rig.internal = false;
    rig.package("Stick");
    REQUIRE(rig.ok);
    CHECK(fs::is_regular_file(rig.stick / kPlayer / "Projects" / "Stick.tpkg"));
    rig.platform->mountInternal(rig.emmc);
    rig.internal = true;
    rig.package("Back");
    REQUIRE(rig.ok);
    CHECK(fs::is_regular_file(rig.emmc / kPlayer / "Projects" / "Back.tpkg"));
}

TEST_CASE("SAVE TO: REPLACE for a package or a scene is for the stick it was asked about", "[save-to]")
{
    PlaceRig rig("replace-export");
    rig.start(true);
    const bool scene = GENERATE(false, true), swapped = GENERATE(false, true);
    CAPTURE(scene, swapped);
    const auto tempo = [&](double value) {
        rig.tempo(value);
        rig.doc->bus().checkpoint(); // nothing unsaved: an export's answer waits for no copy
    };
    tempo(90);
    scene ? rig.scene("Beat") : rig.package("Beat");
    REQUIRE(rig.ok);
    const auto file = rig.stick / kPlayer / (scene ? "Scenes/Beat.scn" : "Projects/Beat.tpkg");
    const auto bytes = [&] { return base::os::readFile(file.string()).value(); };
    const auto first = bytes();
    tempo(133);
    using gui::screens::PackageTarget;
    REQUIRE((scene ? rig.src->wouldReplaceScene("Beat") : rig.src->wouldReplacePackage(PackageTarget::Projects, "Beat")));
    if (swapped)
    {
        fs::rename(rig.stick, rig.dir / "first-stick");
        fs::create_directories(file.parent_path());
        REQUIRE(base::os::writeFileSynced(file.string(), first));
    }
    scene ? rig.src->exportScene("Beat", rig.result(), -1, true)
          : rig.src->savePackage("Beat", rig.result(), PackageTarget::ReplaceProjects);
    rig.samples->workers().drain();
    INFO(rig.why);
    CHECK(rig.ok == ! swapped);
    CHECK((bytes() == first) == swapped);
}

// An older kernel can give the next stick in a port the first one's numbers: here the same folder stays.
TEST_CASE("SAVE TO: another stick with the same numbers is known by what is on it", "[save-to]")
{
    PlaceRig rig("same-numbers");
    rig.start(true);
    rig.tempo(90);
    rig.save("One");
    rig.save("Two");
    REQUIRE(rig.ok);
    const auto one = rig.project(rig.stick, "One");
    const auto tempoOf = [](const fs::path& bundle) { return services::store::openBundle(bundle)->project->settings.tempo; };
    const auto swap = [&] {
        auto other = model::newProject();
        other->settings.tempo = 77;
        fs::remove_all(one);
        REQUIRE(services::store::saveBundle(*other, one));
    };
    SECTION("REPLACE")
    {
        REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "One"));
        swap();
        rig.save("One");
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == "The project on the USB stick changed. Save again.");
        CHECK(tempoOf(one) == 77);
        REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "One")); // asked again, about that one
        rig.save("One");
        INFO(rig.why);
        CHECK(rig.ok);
        CHECK(tempoOf(one) == 90);
        rig.save({}, SaveTarget::Save); // the open project now, whatever was replaced
        CHECK(rig.ok);
    }
    SECTION("DELETE, RENAME and DUPLICATE")
    {
        const auto row = rig.row("One");
        REQUIRE(row);
        swap();
        std::string error;
        const auto refused = [&](bool done) {
            CHECK_FALSE(done);
            CHECK(error == "The USB stick changed. Refresh the project list.");
        };
        refused(rig.src->remove(*row, error));
        refused(rig.src->rename(*row, "Other", error));
        refused(rig.src->duplicate(*row, error));
        CHECK(tempoOf(one) == 77);
        const auto now = rig.row("One");
        REQUIRE(now);
        CHECK(rig.src->rename(*now, "Other", error));
        CHECK(tempoOf(rig.project(rig.stick, "Other")) == 77);
    }
    SECTION("REPLACE for a package and a scene")
    {
        for (const bool scene : {false, true})
        {
            CAPTURE(scene);
            const auto folder = rig.stick / kPlayer / (scene ? "Scenes" : "Projects");
            const auto file = folder / (scene ? "Beat.scn" : "Beat.tpkg"), other = folder / (scene ? "Other.scn" : "Other.tpkg");
            const auto make = [&](const char* name, double tempo) {
                rig.tempo(tempo);
                rig.doc->bus().checkpoint(); // nothing unsaved: an export's answer waits for no copy
                scene ? rig.scene(name) : rig.package(name);
                INFO(rig.why);
                REQUIRE(rig.ok);
            };
            using gui::screens::PackageTarget;
            const auto replace = [&] {
                scene ? rig.src->exportScene("Beat", rig.result(), -1, true)
                      : rig.src->savePackage("Beat", rig.result(), PackageTarget::ReplaceProjects);
                rig.samples->workers().drain();
            };
            const auto asked = [&] {
                return scene ? rig.src->wouldReplaceScene("Beat")
                             : rig.src->wouldReplacePackage(PackageTarget::Projects, "Beat");
            };
            make("Other", 77);
            make("Beat", 90);
            REQUIRE(asked());
            fs::remove(file);
            fs::copy_file(other, file); // another stick's of that name
            const auto time = fs::last_write_time(file) - std::chrono::hours(1);
            fs::last_write_time(file, time);
            const auto still = [&] { return fs::last_write_time(file) - time < std::chrono::minutes(1); };
            replace();
            CHECK_FALSE(rig.ok);
            CHECK(rig.why == (scene ? "The scene to replace changed. Try again." : "The package to replace changed. Try again."));
            CHECK(still());
            REQUIRE(asked());
            replace();
            INFO(rig.why);
            CHECK(rig.ok);
            CHECK_FALSE(still());
        }
    }
}

TEST_CASE("SAVE TO: a save that was cut off on a stick is put right before its name counts as free", "[save-to]")
{
    PlaceRig rig("cut-off");
    rig.start(true);
    rig.tempo(90);
    rig.save("One");
    rig.save("Two");
    REQUIRE(rig.ok);
    rig.tempo(120);
    const auto one = rig.project(rig.stick, "One");
    fs::rename(one, services::store::AtomicWriter::backupOf(one)); // the power went between two renames
    const auto kept = [&] {
        REQUIRE(fs::exists(one));
        CHECK(services::store::openBundle(one)->project->settings.tempo == 90);
    };
    SECTION("OPEN lists it")
    {
        CHECK(rig.row("One"));
        kept();
    }
    SECTION("SAVE AS asks")
    {
        CHECK(rig.src->wouldReplace(SaveTarget::SaveAs, "One"));
        kept();
    }
    SECTION("SAVE AS without the question")
    {
        rig.save("One");
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == "There is a project with this name already");
        kept();
    }
    SECTION("a new project's first SAVE")
    {
        rig.create("One");
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == "There is a project with this name already");
        kept();
    }
    SECTION("a save whose plug-in states cannot be written")
    {
        rig.doc->setBeforeSave([](const fs::path&) { return base::Result<void>::failure("no"); });
        CHECK_FALSE(rig.doc->saveAs(one));
        rig.doc->setBeforeSave({});
        kept();
    }
    SECTION("not while a file operation writes there")
    {
        rig.doc->setFileEditInProgress(true);
        CHECK_FALSE(rig.row("One"));
        CHECK_FALSE(fs::exists(one));
        rig.doc->setFileEditInProgress(false);
    }
}

TEST_CASE("SAVE TO: a deleted project goes into the Trash of its own disk, and FILES can restore it", "[save-to]")
{
    namespace files = domain::libraryFiles;
    PlaceRig rig("delete");
    const bool startedInside = GENERATE(true, false); // then the project is on the stick, else on INTERNAL
    CAPTURE(startedInside);
    rig.start(startedInside);
    const auto target = startedInside ? SaveTarget::SaveAs : SaveTarget::Internal;
    rig.save("One", target);
    rig.save("Two", target);
    INFO(rig.why);
    REQUIRE(rig.ok);
    const auto disk = startedInside ? rig.stick : rig.inside;
    const auto root = startedInside ? disk : disk / kPlayer; // as FILES shows it
    const auto one = rig.project(disk, "One");
    const auto id = services::store::bundleManifestId(one);
    const auto row = rig.row("One");
    REQUIRE(row);
    std::string error;
    REQUIRE(rig.src->remove(*row, error));
    CHECK_FALSE(fs::exists(one));
    CHECK_FALSE(rig.row("One"));
    CHECK_FALSE(fs::exists(rig.doc->systemDir() / "trash")); // no copy on the other disk
    const auto items = files::trashed(root);
    REQUIRE(items);
    REQUIRE(items->size() == 1);
    CHECK(items->front().original == one);
    CHECK(services::store::bundleManifestId(items->front().savedFile()) == id);
    SECTION("restored")
    {
        REQUIRE(files::restore(root, items->front()));
        CHECK(services::store::bundleManifestId(one) == id);
        CHECK(files::trashed(root)->empty());
        CHECK(rig.row("One"));
    }
    SECTION("its name is taken now")
    {
        rig.save("One", target);
        REQUIRE(rig.ok);
        rig.tempo(99);
        rig.save({}, SaveTarget::Save);
        CHECK_FALSE(files::restore(root, items->front()));
        CHECK(services::store::openBundle(one)->project->settings.tempo == 99);
        CHECK(files::trashed(root)->size() == 1);
    }
    SECTION("emptied")
    {
        const auto later = std::chrono::system_clock::now() + std::chrono::hours {24 * 8};
        CHECK(files::emptyTrashOlderThan(root, 7, later)->removed.size() == 1);
        CHECK(files::trashed(root)->empty());
    }
}

TEST_CASE("SAVE TO: a project is replaced only after the question about that one", "[save-to]")
{
    PlaceRig rig("replace-port");
    const auto other = rig.dir / "usb2";
    rig.start(true);
    rig.save("One");
    rig.save("Two");
    REQUIRE(rig.ok);
    fs::create_directories(other / kPlayer / "Projects");
    fs::copy(rig.project(rig.stick, "One"), rig.project(other, "One"), fs::copy_options::recursive);
    const auto refused = [&] {
        rig.save("One");
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == "There is a project with this name already");
        CHECK(rig.doc->bundle() == rig.project(rig.stick, "Two"));
    };
    refused(); // no question
    REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "One"));
    rig.insert({other}); // another stick, in the other port
    refused();
    REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "One"));
    rig.save("One");
    INFO(rig.why);
    CHECK(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(other, "One"));
}

TEST_CASE("SAVE TO: a scene whose stick goes out while it is imported is not imported", "[save-to]")
{
    PlaceRig rig("import-scene");
    rig.start(true);
    rig.internal = true;
    rig.scene("Intro");
    REQUIRE(rig.ok);
    rig.internal = false;
    rig.volumes();
    const auto rows = rig.src->scenePacks();
    REQUIRE(rows.size() == 1);
    const bool swapped = GENERATE(false, true);
    CAPTURE(swapped);
    HeldWorkers held(rig.samples->workers());
    rig.src->importScene(rows.front(), rig.result(), 1);
    if (swapped)
    {
        fs::rename(rig.stick, rig.dir / "first-stick");
        fs::create_directories(rig.stick);
    }
    held.release();
    rig.samples->workers().drain();
    INFO(rig.why);
    CHECK(rig.ok == ! swapped);
    if (swapped)
        CHECK(rig.why == app::SaveFolder::kWentOut);
}

TEST_CASE("SAVE TO: a read-only stick is named before anything is written", "[save-to]")
{
    PlaceRig rig("read-only", true);
    rig.start(true);
    CHECK(rig.src->saveProblem() == app::SavePlace::kReadOnly);
    rig.save("Live");
    CHECK_FALSE(rig.ok);
    CHECK(rig.why == app::SavePlace::kReadOnly);
    CHECK(fs::is_empty(rig.stick));
}

TEST_CASE("SAVE TO: an internal storage that is not mounted is never written", "[save-to]")
{
    PlaceRig rig("unmounted");
    rig.internal = true;
    rig.start(false);
    rig.save("Live");
    REQUIRE(rig.ok);
    fs::rename(rig.emmc, rig.dir / "exported"); // what a computer has now: the mount point is a folder of the unit's flash
    fs::create_directories(rig.emmc);
    rig.platform->mountInternal({});
    rig.volumes();
    CHECK(rig.samples->cannotSave() == app::SavePlace::kNoInternal);
    CHECK(rig.samples->samplesDirectory().empty());
    CHECK(rig.samples->recordingsInside().empty());
    CHECK(rig.src->saveProblem().empty()); // nothing to offer
    const auto refused = [&](auto action) {
        action();
        CHECK_FALSE(rig.ok);
        CHECK(rig.why == app::SavePlace::kNoInternal);
    };
    refused([&] { rig.save("Next"); });
    refused([&] { rig.scene("Next"); });
    refused([&] { rig.package("Next"); });
    rig.save("Next", SaveTarget::Internal);
    CHECK_FALSE(rig.ok);
    const presets::PresetFiles files(app::presetsRoot(rig.session, rig.place, "FX"), "effect",
                                     presets::PresetFiles::Folder::Plain);
    CHECK_FALSE(files.save("reverb", "Hall", "{}", false));
    rig.save({}, SaveTarget::Save); // the project that was open
    CHECK_FALSE(rig.ok);
    CHECK(rig.why == app::SavePlace::kInsideGone);
    CHECK(fs::is_empty(rig.emmc));
}

TEST_CASE("SAVE TO: the last project comes back from either place", "[save-to]")
{
    PlaceRig rig("resume");
    rig.internal = GENERATE(false, true);
    CAPTURE(rig.internal);
    const auto& to = rig.internal ? rig.inside : rig.stick;
    const bool startedInside = GENERATE(false, true);
    CAPTURE(startedInside);
    rig.start(startedInside, true);
    rig.save("Live");
    REQUIRE(rig.ok);
    REQUIRE(rig.doc->prepareStandby());
    rig.start(startedInside, true);
    CHECK(rig.doc->bundle() == rig.project(to, "Live"));
    rig.save({}, SaveTarget::Save);
    INFO(rig.why);
    CHECK(rig.ok);
}

TEST_CASE("SAVE checks a resume copy's missing WAVs again after another track is added", "[save-to][resume]")
{
    PlaceRig rig("resume-without-audio");
    rig.start(false, true);
    auto project = model::newProject();
    project->samples.push_back({"kick", "$Bundle/Kick.wav", "Kick", {}});
    project->samples.push_back({"hat", "$Bundle/Hat.wav", "Hat", {}});
    project->scenes[0].tracks[0].playback.sample = "kick";
    project->scenes[0].tracks[1].playback.sample = "hat";
    rig.doc->bus().replaceProject(std::move(project));
    rig.save("Live");
    REQUIRE(rig.ok);
    const auto bundle = rig.doc->bundle();
    fs::create_directories(bundle / "samples");
    writeWav(bundle / "samples/Kick.wav", 512);
    writeWav(bundle / "samples/Hat.wav", 1024);
    const auto check = [&]() {
        std::vector<std::string> names;
        bool called = false;
        rig.src->checkSaveSamples([&](std::string error, std::vector<std::string> missing) {
            CHECK(error.empty());
            names = std::move(missing);
            called = true;
        });
        rig.samples->workers().drain();
        REQUIRE(called);
        return names;
    };
    CHECK(check().empty());
    REQUIRE(rig.doc->prepareStandby());
    rig.stop();
    fs::rename(bundle, rig.dir / "removed.sixteen");
    rig.start(false, true);
    rig.follow();
    REQUIRE(rig.doc->startNotice().find("no sample audio") != std::string::npos);
    const std::vector<std::string> missing {"Kick", "Hat"};
    CHECK(check() == missing);
    CHECK_FALSE(fs::exists(bundle)); // the check did not recreate anything
    rig.save({}, SaveTarget::Save); // SAVE ANYWAY
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(rig.doc->missingInLastSave() == missing);
    CHECK(check() == missing);
    auto changed = std::make_unique<model::Project>(rig.doc->bus().project());
    changed->samples.push_back({"clap", "$Bundle/Clap.wav", "Clap", {}});
    changed->scenes[0].tracks[2].playback.sample = "clap";
    rig.doc->bus().replaceProject(std::move(changed));
    fs::create_directories(bundle / "samples");
    writeWav(bundle / "samples/Clap.wav", 512);
    CHECK(check() == missing);
    writeWav(bundle / "samples/Kick.wav", 512);
    CHECK(check() == std::vector<std::string> {"Hat"});
    writeWav(bundle / "samples/Hat.wav", 1024);
    CHECK(check().empty());
}

TEST_CASE("SAVE TO: unsaved changes survive a start without the project's stick", "[save-to]")
{
    PlaceRig rig("unsaved-without");
    rig.start(true, true);
    rig.save("Live");
    REQUIRE(rig.ok);
    rig.tempo(150);
    REQUIRE(rig.doc->prepareStandby());
    const bool swapped = GENERATE(false, true); // another stick, with a project of the same name
    CAPTURE(swapped);
    rig.pull();
    if (swapped)
    {
        auto other = model::newProject();
        other->settings.tempo = 77;
        fs::create_directories(rig.stick / kPlayer / "Projects");
        REQUIRE(services::store::saveBundle(*other, rig.project(rig.stick, "Live")));
        rig.insert({rig.stick});
    }
    const auto session = [&](double before) {
        rig.start(true, true);
        CHECK(rig.doc->bundle() == rig.project(rig.stick, "Live"));
        CHECK(rig.tempo() == before);
        CHECK(rig.doc->bus().dirty());
        for (int i = 0; i < 5; ++i)
            rig.doc->frame(i * 20.0, false);
        CHECK(fs::exists(rig.doc->autosaveCopy()));
        rig.doc->setFileEditInProgress(true); // FILES moved something: the same-named project is still another one
        rig.doc->setFileEditInProgress(false);
    };
    session(150);
    rig.tempo(160);
    REQUIRE(rig.doc->prepareStandby());
    session(160);
    rig.tempo(170);
    REQUIRE(rig.doc->prepareStandby());
    if (swapped)
    {
        fs::remove_all(rig.stick);
        CHECK(rig.tempo() == 170);
    }
    rig.putBack();
    session(170);
    rig.save({}, SaveTarget::Save);
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(services::store::openBundle(rig.project(rig.stick, "Live"))->project->settings.tempo == 170);
}

TEST_CASE("SAVE TO: a sample keeps its name in the project from both starts", "[save-to]")
{
    PlaceRig rig("aliases");
    const auto usb = rig.stick / kPlayer / "Samples" / "kick.wav", in = rig.inside / kPlayer / "Samples" / "kick.wav";
    for (const auto& file : {usb, in}) // the same name in both places: they must not be mixed up
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << file.string();
    }
    for (const bool startedInside : {false, true})
    {
        CAPTURE(startedInside);
        rig.start(startedInside);
        const auto& library = rig.samples->library();
        CHECK(library.aliasPathOf(usb) == "$Ext:DriftOSSamples/kick.wav");
        CHECK(library.aliasPathOf(in) == "$Ext:DriftOSInternalSamples/kick.wav");
        CHECK(library.resolve("$Ext:DriftOSSamples/kick.wav") == usb);
        CHECK(library.resolve("$Ext:DriftOSInternalSamples/kick.wav") == in);
        CHECK(library.resolve("$Ext:DriftOSBootSamples/kick.wav") == rig.stick / "Samples" / "kick.wav"); // from before
    }
}

TEST_CASE("SAVE TO: a sample whose stick is out is missing, whatever has its name on the internal storage", "[save-to]")
{
    PlaceRig rig("same-name");
    const auto player = rig.inside / kPlayer;
    const std::vector<std::pair<std::string, fs::path>> inside {
        {"$Ext:DriftOSSamples/Recordings/LIVE 1.wav", player / "Samples" / "Recordings" / "LIVE 1.wav"},
        {"$Ext:DriftOSRenders/mix.wav", player / "RenderedAudio" / "mix.wav"},
        {"$Ext:DriftOSBootSamples/hat.wav", rig.inside / "Samples" / "hat.wav"}};
    for (const auto& [alias, file] : inside)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "another recording";
    }
    rig.start(GENERATE(false, true));
    for (const bool in : {true, false})
    {
        CAPTURE(in);
        rig.insert(in ? std::vector {rig.stick} : std::vector<fs::path> {});
        for (const auto& [alias, file] : inside)
        {
            CAPTURE(alias);
            const auto found = rig.samples->library().resolve(alias);
            CHECK(found != file);
            std::error_code ec;
            const bool exists = found && fs::exists(*found, ec);
            CHECK_FALSE(exists);
        }
    }
    CHECK(rig.samples->library().resolve("$Ext:DriftOSInternalSamples/Recordings/LIVE 1.wav") == inside.front().second);
}

TEST_CASE("SAVE TO: a project that 0.0.7 made inside keeps its own samples", "[save-to]")
{
    // That version called <inside>/Samples "$Ext:DriftOSBootSamples", the name of the stick's folder.
    PlaceRig rig("older-inside");
    const auto inside = rig.inside / "Samples" / "Recordings" / "LIVE 1.wav";
    const auto sticks = rig.stick / "Samples" / "Recordings" / "LIVE 1.wav";
    fs::create_directories(inside.parent_path());
    fs::create_directories(sticks.parent_path());
    std::ofstream(inside) << "the take";
    const auto id = services::library::contentIdOfFile(inside);
    REQUIRE(id);
    enum { Inside, Stick, Unsaved };
    const int where = GENERATE(+Inside, +Stick, +Unsaved);
    const bool same = GENERATE(true, false);
    const std::string onStick = GENERATE("", "another", "the take");
    CAPTURE(where, same, onStick);
    if (! onStick.empty())
        std::ofstream(sticks) << onStick;
    rig.start(true, true);
    auto project = model::newProject();
    const std::string older = "$Ext:DriftOSBootSamples/Recordings/LIVE 1.wav";
    project->samples.push_back({same ? id.value() : "sha256:0", older, "LIVE 1", {}});
    project->scenes[0].tracks[0].playback.sample = project->samples.front().id;
    rig.doc->bus().replaceProject(std::move(project));
    const auto check = [&] {
        const auto& samples = rig.doc->bus().project().samples;
        REQUIRE(samples.size() == 1);
        const bool own = same && ! (where == Stick && onStick == "the take");
        CHECK(samples.front().path == (own ? "$Ext:DriftOSInternalOlder/Recordings/LIVE 1.wav" : older));
        const auto file = rig.samples->library().resolve(samples.front().path);
        CHECK((file == inside) == own);
    };
    if (where == Unsaved)
    {
        rig.doc->bus().markModified(edit::DirtyChunks::all());
        rig.doc->shutdown();
        rig.start(true, true);
        CHECK(rig.doc->bundle().empty());
        return check();
    }
    rig.save("Old", where == Stick ? SaveTarget::SaveAs : SaveTarget::Internal);
    REQUIRE(rig.ok);
    rig.start(true);
    rig.open("Old");
    INFO(rig.why);
    REQUIRE(rig.ok);
    check();
    rig.start(true, true); // and as the last project
    if (! rig.doc->bundle().empty())
        check();
    CHECK(fs::file_size(inside) == 8);
}

TEST_CASE("SAVE TO: FILES changes a project's link only for the recording it has", "[save-to]")
{
    namespace files = domain::libraryFiles;
    PlaceRig rig("files-links");
    const auto write = [](const fs::path& file, const char* text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << text;
        return services::library::contentIdOfFile(file).value();
    };
    const auto old = rig.inside / "Samples" / "LIVE 1.wav", oldStick = rig.stick / "Samples" / "LIVE 1.wav";
    const auto take = rig.stick / kPlayer / "Samples" / "LIVE 1.wav", kick = rig.stick / "Packs" / "kick.wav";
    const auto mine = write(old, "inside");
    write(oldStick, "stick b");
    const auto taken = write(take, "stick b, new"), kicked = write(kick, "kick");
    rig.start(true);
    files::Catalog catalog;
    catalog.roots = rig.samples->library().roots();
    catalog.stick = rig.stick;
    const auto kickPath = services::library::modelPathOf(kick, catalog.roots); // named after the drive
    REQUIRE(kickPath.starts_with("$Ext:"));

    // The project's sample, the file that its name means now, and the one that it has.
    enum { Older, OthersOlder, Mine, Others, MyKick, OthersKick };
    const int which = GENERATE(+Older, +OthersOlder, +Mine, +Others, +MyKick, +OthersKick);
    const bool older = which == Older || which == OthersOlder;
    const std::string path = older                              ? "$Ext:DriftOSBootSamples/LIVE 1.wav" // by 0.0.7, inside
                             : which == Mine || which == Others ? "$Ext:DriftOSSamples/LIVE 1.wav"
                                                                : kickPath;
    const std::string id = which == Older ? mine : which == Mine ? taken + "#2" : which == MyKick ? kicked : "sha256:a";
    const auto named = older ? oldStick : which == Mine || which == Others ? take : kick;
    const auto used = which == Older ? old : which == Mine || which == MyKick ? named : fs::path {};
    CAPTURE(which, path);
    auto project = model::newProject();
    project->samples.push_back({id, path, "LIVE 1", {}});
    const auto bundle = rig.inside / kPlayer / "Projects" / "Set.sixteen";
    fs::create_directories(bundle.parent_path());
    REQUIRE(services::store::saveBundle(*project, bundle));
    catalog.projects = bundle.parent_path();
    catalog.roots.bundle = bundle;
    for (const auto& file : {old, oldStick, take, kick})
    {
        CAPTURE(file.string());
        const files::Change rename {file, file.parent_path() / "Mine.wav"}, trash {file, {}};
        const auto refs = files::references(catalog, {&rename, 1});
        REQUIRE(refs);
        CHECK(refs->native.size() == (file == used ? 1u : 0u));
        CHECK(refs->others.size() == (file == named && file != used ? 1u : 0u));

        // The open project, which has no older name: opening it changes that
        auto open = project->samples;
        const auto others = files::otherRecordings(catalog, open, {&rename, 1});
        CHECK(others.size() == (file == named && file != used ? 1u : 0u));
        const auto other = [&](const model::SampleRef& ref) { return ! others.empty() && others.front() == ref; };
        CHECK(files::uses(open, catalog.roots, {&rename, 1}, other) == (which != Older && file == used));
        CHECK(files::uses(open, catalog.roots, {&trash, 1}) == (file == named || file == used || (older && file == old)));
        CHECK(files::rebind(open, catalog.roots, {&rename, 1}, other) == (file == named && file == used));

        // Nothing that could be a project's goes to the Trash: nor what has its name inside, changed since.
        const auto kept = files::references(catalog, {&trash, 1});
        REQUIRE(kept);
        CHECK(kept->native.size() == (file == named || file == used || (older && file == old) ? 1u : 0u));
        const auto unused = files::unused(catalog, file.parent_path(), {});
        REQUIRE(unused);
        CHECK(unused->empty() == (kept->native.size() == 1));
    }
    if (used.empty())
        return;
    const files::Change rename {used, used.parent_path() / "Mine.wav"};
    const auto refs = files::references(catalog, {&rename, 1});
    REQUIRE(refs);
    REQUIRE(files::relocate(catalog, {&rename, 1}, refs.value()));
    const auto after = services::store::openBundle(bundle);
    REQUIRE(after);
    const auto& ref = after.value().project->samples.front();
    CHECK(rig.samples->library().resolve(ref.path) == rename.target);
    CHECK(ref.name == (which == MyKick ? "LIVE 1" : "Mine"));
}

TEST_CASE("SAVE TO: another stick's recording of the same name is loaded and named", "[save-to]")
{
    PlaceRig rig("other-stick");
    const bool own = GENERATE(true, false); // DriftOS's folder, or one of the player's
    const auto take = (own ? rig.stick / kPlayer / "Samples" : rig.stick / "Packs") / "LIVE 1.wav";
    fs::create_directories(take.parent_path());
    writeWav(take, 441);
    const auto id = services::library::contentIdOfFile(take);
    REQUIRE(id);
    const bool different = GENERATE(false, true), onStick = GENERATE(false, true), startedInside = GENERATE(true, false);
    CAPTURE(own, different, onStick, startedInside);
    if (different)
        writeWav(take, 882);
    rig.start(startedInside);
    auto project = model::newProject();
    const auto path = services::library::modelPathOf(take, rig.samples->library().roots());
    CHECK(path.starts_with("$Ext:"));
    CHECK(path.starts_with("$Ext:DriftOSSamples/") == own);
    project->samples.push_back({id.value() + "#2", path, "LIVE 1", {}});
    project->scenes[0].tracks[0].playback.sample = project->samples.front().id;
    rig.doc->bus().replaceProject(std::move(project));
    rig.save("Set", onStick ? SaveTarget::SaveAs : SaveTarget::Internal);
    REQUIRE(rig.ok);
    auto& tracks = rig.samples->tracks();
    auto roots = tracks.roots();
    roots.bundle = rig.doc->bundle(); // as the engine's sample hook sets it
    tracks.setRoots(std::move(roots));
    tracks.sync(rig.doc->bus().project(), base::SceneIndex(0), base::TrackIndex(0), base::kEngineRate);
    rig.samples->workers().drain();
    rig.samples->frame();
    CHECK(tracks.current(base::SceneIndex(0), base::TrackIndex(0)) != nullptr);
    CHECK(rig.samples->differentSamples() ==
          (different && ! onStick ? "Not the recording this project used: LIVE 1" : ""));
    CHECK(rig.samples->differentSamples().empty()); // once
}

TEST_CASE("SAVE TO: a project on one stick never takes another recording from a second one", "[save-to]")
{
    PlaceRig rig("second-stick");
    const bool startedInside = GENERATE(false, true), sampler = GENERATE(false, true), different = GENERATE(false, true);
    CAPTURE(startedInside, sampler, different);
    const auto second = rig.dir / "usb2";
    const auto kick = (sampler ? second / kPlayer / "Samples" : second / "Packs") / "Kick.wav";
    fs::create_directories(kick.parent_path());
    writeWav(kick, 441);
    const auto id = services::library::contentIdOfFile(kick);
    REQUIRE(id);
    if (different)
        writeWav(kick, 882); // another second stick is in now, with its own Kick
    rig.start(startedInside);
    rig.insert({rig.stick, second});
    auto& tracks = rig.samples->tracks();
    const auto path = services::library::modelPathOf(kick, rig.samples->library().roots());
    REQUIRE(path.starts_with("$Ext:STICK 2/"));
    auto project = model::newProject();
    project->samples.push_back({id.value(), path, "Kick", {}});
    project->scenes[0].tracks[0].playback.sample = id.value();
    rig.doc->bus().replaceProject(std::move(project));
    rig.save("Set");
    REQUIRE(rig.ok);
    REQUIRE(rig.doc->bundle() == rig.project(rig.stick, "Set"));
    rig.follow();

    const bool loaded = GENERATE(false, true); // else SAVE comes before the load has ended
    CAPTURE(loaded);
    if (loaded)
    {
        tracks.sync(rig.doc->bus().project(), base::SceneIndex(0), base::TrackIndex(0), base::kEngineRate);
        rig.samples->workers().drain();
        rig.samples->frame();
        CHECK(tracks.current(base::SceneIndex(0), base::TrackIndex(0)) != nullptr);
        CHECK(rig.samples->differentSamples() == (different ? "Not the recording this project used: Kick" : ""));
    }
    rig.save({}, SaveTarget::Save);
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(rig.doc->missingInLastSave() == (different ? std::vector<std::string> {"Kick"} : std::vector<std::string> {}));
    CHECK(rig.doc->bus().project().samples.at(0).path == (different ? path : "$Bundle/Kick.wav"));
    CHECK(fs::exists(rig.doc->bundle() / "samples" / "Kick.wav") == ! different);
    rig.doc->setSamples({});
}

TEST_CASE("SAVE TO: SAVE AS to a stick does not make its other recording of a sample's name the project's", "[save-to]")
{
    PlaceRig rig("saved-as-there");
    const bool different = GENERATE(true, false), loaded = GENERATE(false, true), song = GENERATE(false, true),
               copies = GENERATE(true, false);
    CAPTURE(different, loaded, song, copies);
    const auto kick = rig.stick / kPlayer / "Samples" / "Kick.wav";
    fs::create_directories(kick.parent_path());
    writeWav(kick, 441);
    const auto id = services::library::contentIdOfFile(kick);
    REQUIRE(id);
    if (different)
        writeWav(kick, 882); // another stick is in now
    rig.internal = true;
    rig.start(true);
    const auto path = services::library::modelPathOf(kick, rig.samples->library().roots());
    REQUIRE(path.starts_with("$Ext:"));
    auto project = model::newProject();
    project->samples.push_back({id.value(), path, "Kick", {}});
    auto& track = project->scenes[0].tracks[0];
    if (song)
    {
        track.type = model::TrackType::Deck;
        track.deck.song = id.value();
    }
    else
        track.playback.sample = id.value();
    rig.doc->bus().replaceProject(std::move(project));
    rig.save("Set"); // samples stay where they are: the hooks come after it
    REQUIRE(rig.ok);
    rig.follow(copies);
    const std::string said = different && ! song ? "Not the recording this project used: Kick" : "";
    if (loaded)
        CHECK(rig.load() == said);
    rig.internal = false;
    const auto check = [&](bool copied) {
        INFO(rig.why);
        REQUIRE(rig.ok);
        rig.follow(copied);
        REQUIRE(rig.doc->bundle() == rig.project(rig.stick, "Set 2"));
        const bool there = copied && ! different;
        CHECK(rig.doc->missingInLastSave() ==
              (copied && different ? std::vector<std::string> {"Kick"} : std::vector<std::string> {}));
        CHECK(rig.doc->bus().project().samples.at(0).path == (there ? "$Bundle/Kick.wav" : path));
        CHECK(fs::exists(rig.doc->bundle() / "samples" / "Kick.wav") == there);
    };
    for (const auto target : {SaveTarget::SaveAs, SaveTarget::Save, SaveTarget::Save})
    {
        rig.save(target == SaveTarget::SaveAs ? "Set 2" : "", target);
        check(copies);
    }
    CHECK_FALSE(rig.doc->bus().dirty());

    // The next day, from that stick: the project says itself that the file beside it need not be its own.
    rig.start(false);
    rig.open("Set 2");
    REQUIRE(rig.ok);
    rig.follow();
    if (loaded && ! song)
        CHECK(rig.load() == said);
    rig.save({}, SaveTarget::Save);
    check(true);
}

TEST_CASE("SAVE TO: a sample that a DriftOS package lacks is not taken from the other machine by its name",
          "[save-to][drift-package]")
{
    PlaceRig rig("package-lacks");
    const bool different = GENERATE(true, false);
    CAPTURE(different);
    const auto kick = rig.stick / kPlayer / "Samples" / "Kick.wav";
    fs::create_directories(kick.parent_path());
    writeWav(kick, 441);
    const auto id = services::library::contentIdOfFile(kick);
    REQUIRE(id);
    rig.start(false);
    const auto path = services::library::modelPathOf(kick, rig.samples->library().roots());
    auto project = model::newProject();
    project->samples.push_back({id.value(), path, "Kick", {}});
    project->scenes[0].tracks[0].playback.sample = id.value();
    rig.doc->bus().replaceProject(std::move(project));
    rig.save("Set");
    REQUIRE(rig.ok);
    rig.follow();
    fs::remove(kick);
    gui::screens::PackageResult result;
    rig.src->saveDriftPackage({SaveTarget::SaveAs, "One", {}, true}, [&](gui::screens::PackageResult r) { result = std::move(r); });
    rig.samples->workers().drain();
    INFO(result.message);
    REQUIRE(result.saved);
    CHECK_FALSE(rig.doc->bus().project().samples.at(0).elsewhere); // the open project stays where it is

    writeWav(kick, different ? 882 : 441); // the other machine's own
    rig.start(false);
    rig.open("One");
    INFO(rig.why);
    REQUIRE(rig.ok);
    rig.follow();
    rig.save({}, SaveTarget::Save);
    REQUIRE(rig.ok);
    CHECK(rig.doc->missingInLastSave() == (different ? std::vector<std::string> {"Kick"} : std::vector<std::string> {}));
    CHECK(rig.doc->bus().project().samples.at(0).path == (different ? path : "$Bundle/Kick.wav"));
}

TEST_CASE("SAVE TO: a DriftOS package that is cancelled, or cut short by POWER, is not made", "[save-to][drift-package]")
{
    PlaceRig rig("package-cancel");
    rig.start(false);
    rig.save("Set");
    REQUIRE(rig.ok);
    const auto file = rig.stick / kPlayer / "Projects" / "One.driftos";
    enum class Stop { None, Player, Power };
    for (const auto stop : {Stop::Player, Stop::Power, Stop::None})
    {
        CAPTURE(static_cast<int>(stop));
        std::promise<void> go;
        const auto ready = go.get_future().share();
        for (int i = 0; i < rig.samples->workers().threads(); ++i) // so that the package cannot be done before
            rig.samples->workers().run([ready] { ready.wait(); }, [] {});
        gui::screens::PackageResult result {true, "nothing happened"};
        rig.src->saveDriftPackage({SaveTarget::SaveAs, "One"}, [&](gui::screens::PackageResult r) { result = std::move(r); });
        CHECK(rig.doc->fileEditInProgress());
        if (stop == Stop::Player)
            rig.src->cancelPackage();
        if (stop == Stop::Power)
            rig.doc->finishSoon();
        go.set_value();
        rig.samples->workers().drain();
        INFO(result.message);
        CHECK_FALSE(rig.doc->fileEditInProgress());
        CHECK(result.saved == (stop == Stop::None));
        CHECK(result.missing.empty());
        CHECK(fs::exists(file) == (stop == Stop::None));
    }
}

TEST_CASE("SAVE TO: another stick with a project of the same name does not lend it its samples", "[save-to]")
{
    PlaceRig rig("same-project-name");
    const auto kick = rig.dir / "Kick.wav";
    writeWav(kick, 441);
    rig.start(true, true);
    auto project = model::newProject();
    project->samples.push_back({services::library::contentIdOfFile(kick).value(), kick.string(), "Kick", {}});
    project->scenes[0].tracks[0].playback.sample = project->samples.front().id;
    rig.doc->bus().replaceProject(std::move(project));
    rig.follow();
    rig.save("Set");
    REQUIRE(rig.ok);
    REQUIRE(rig.doc->bus().project().samples.at(0).path == "$Bundle/Kick.wav");
    fs::remove(kick);
    rig.tempo(150);
    REQUIRE(rig.doc->prepareStandby());
    rig.pull();
    const auto theirs = rig.project(rig.stick, "Set") / "samples" / "Kick.wav";
    REQUIRE(services::store::saveBundle(*model::newProject(), rig.project(rig.stick, "Set")));
    fs::create_directories(theirs.parent_path());
    writeWav(theirs, 882);
    rig.insert({rig.stick});
    rig.start(true, true);
    REQUIRE(rig.tempo() == 150); // from the recovery copy
    REQUIRE(rig.doc->projectAway());
    rig.follow();
    CHECK(rig.load() == "Not the recording this project used: Kick");
    rig.save("Set", SaveTarget::Internal);
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(rig.doc->missingInLastSave() == std::vector<std::string> {"Kick"});
    CHECK_FALSE(fs::exists(rig.doc->bundle() / "samples" / "Kick.wav"));
}

TEST_CASE("SAVE TO: POWER does not wait until a SAVE has copied every sample", "[save-to]")
{
    PlaceRig rig("power-save");
    rig.start(false);
    auto project = model::newProject();
    constexpr int kSamples = 6;
    for (int i = 0; i < kSamples; ++i)
    {
        const auto name = "Long " + std::to_string(i);
        const auto file = rig.dir / (name + ".wav");
        writeWav(file, 2'000'000 + static_cast<std::size_t>(i));
        project->samples.push_back({services::library::contentIdOfFile(file).value(), file.string(), name, {}});
        project->scenes[0].tracks[static_cast<std::size_t>(i)].playback.sample = project->samples.back().id;
    }
    rig.doc->bus().replaceProject(std::move(project));
    rig.follow();
    rig.src->save(SaveTarget::SaveAs, "Set", {}, rig.result());
    rig.doc->finishSoon();
    rig.doc->waitForSave();
    INFO(rig.why);
    REQUIRE(rig.ok); // the project itself is there
    const auto& saved = rig.doc->bus().project().samples;
    REQUIRE(saved.size() == kSamples);
    CHECK_FALSE(saved.back().path.starts_with("$Bundle/"));
    int found = 0;
    for (const auto& ref : saved)
        found += ref.path.starts_with("$Bundle/") ? fs::exists(rig.doc->bundle() / "samples" / ref.path.substr(8)) : fs::exists(ref.path);
    CHECK(found == kSamples); // each is where the project says
}

TEST_CASE("SAVE TO: a sample is compared with the project's when it is on another disk than the project", "[save-to]")
{
    PlaceRig rig("which-disk");
    const bool startedInside = GENERATE(false, true), sampler = GENERATE(false, true);
    CAPTURE(startedInside, sampler);
    const auto second = rig.dir / "usb2";
    if (sampler)
        fs::create_directories(second / kPlayer / "Samples");
    fs::create_directories(second);
    rig.start(startedInside);
    rig.insert({rig.stick, second});
    auto& tracks = rig.samples->tracks();
    const std::string stick = "$Ext:STICK 1/Kick.wav", ownStick = "$Ext:DriftOSSamples/Kick.wav",
                      other = "$Ext:STICK 2/Kick.wav", inside = "$Ext:DriftOSInternalSamples/Kick.wav",
                      library = "$Lib/Samples/Kick.wav";
    const auto compared = [&](const fs::path& bundle) {
        auto roots = tracks.roots();
        roots.bundle = bundle;
        tracks.setRoots(std::move(roots));
        // What is in the project goes with it, but not when its stick is out.
        CHECK(tracks.verify({"", "$Bundle/Kick.wav", "", true}) == (! bundle.empty() && ! fs::exists(bundle)));
        std::vector<std::string> out;
        for (const auto& path : {stick, ownStick, other, inside, library})
        {
            CHECK(tracks.verify({"", path, "", true}));
            if (tracks.verify({"", path, ""}))
                out.push_back(path);
        }
        return out;
    };
    using Paths = std::vector<std::string>;
    const auto made = [](const fs::path& bundle) {
        fs::create_directories(bundle);
        return bundle;
    };
    // The data folder ($Lib) is where DriftOS was started from.
    const auto onStick = startedInside ? Paths {other, inside, library} : Paths {other, inside};
    const auto onInside = startedInside ? Paths {stick, ownStick, other} : Paths {stick, ownStick, other, library};
    CHECK(compared(made(rig.project(rig.stick, "Set"))) == onStick);
    CHECK(compared(made(rig.project(rig.inside, "Set"))) == onInside);
    CHECK(compared(made(rig.project(second, "Set"))) == Paths {stick, ownStick, inside, library});
    CHECK(compared({}) == (startedInside ? onInside : onStick)); // never saved
    // The project's stick is out, and another one is where it was.
    CHECK(compared(rig.project(rig.stick, "Gone")) == Paths {stick, ownStick, other, inside, library});
}

TEST_CASE("SAVE TO: a DriftOS package is made from the stick that holds the project, not from another one in its place",
          "[save-to][drift-package]")
{
    PlaceRig rig("package-source");
    rig.start(true);
    rig.save("Set");
    REQUIRE(rig.ok);
    gui::screens::PackageResult result;
    const auto package = [&](const std::string& name) {
        result = {};
        rig.src->saveDriftPackage({SaveTarget::Internal, name}, [&](gui::screens::PackageResult r) { result = std::move(r); });
        rig.samples->workers().drain();
        return fs::exists(rig.inside / kPlayer / "Projects" / (name + ".driftos"));
    };
    CHECK(package("One"));
    INFO(result.message);
    CHECK(result.saved);
    rig.pull();
    fs::create_directories(rig.stick);
    auto other = model::newProject();
    other->settings.tempo = 77;
    REQUIRE(services::store::saveBundle(*other, rig.project(rig.stick, "Set")));
    rig.insert({rig.stick});
    CHECK_FALSE(package("Two"));
    CHECK_FALSE(result.saved);
    CHECK(result.message ==
          "The open USB project is unavailable or has changed. Reconnect the stick that holds the open project.");
    fs::remove_all(rig.stick);
    rig.putBack();
    CHECK(package("Two"));
    CHECK(result.saved);
}

TEST_CASE("SAVE TO: a REPLACE that was cancelled says nothing about the next save", "[save-to]")
{
    PlaceRig rig("replace-cancelled");
    rig.start(true);
    rig.save("On stick");
    REQUIRE(rig.ok);
    rig.save("Inside", SaveTarget::Internal);
    REQUIRE(rig.ok);
    REQUIRE(rig.src->wouldReplace(SaveTarget::SaveAs, "On stick")); // the question, and CANCEL
    rig.insert({});
    rig.save({}, SaveTarget::Save);
    INFO(rig.why);
    CHECK(rig.ok);
}

TEST_CASE("SAVE TO: started inside, the stick's names follow the port it is in", "[save-to]")
{
    PlaceRig rig("ports");
    const auto second = rig.dir / "usb2";
    const auto file = second / kPlayer / "Samples" / "kick.wav";
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "kick";
    rig.start(true);
    rig.insert({second});
    const auto& library = rig.samples->library();
    CHECK(library.resolve("$Ext:DriftOSSamples/kick.wav") == file);
    CHECK(library.aliasPathOf(file) == "$Ext:DriftOSSamples/kick.wav");
    rig.insert({rig.stick});
    CHECK(library.resolve("$Ext:DriftOSSamples/kick.wav") == rig.stick / kPlayer / "Samples" / "kick.wav");
}

TEST_CASE("SAVE TO: a stock project opens as a copy in the chosen place, and without the stick unsaved", "[save-to]")
{
    PlaceRig rig("import");
    rig.stockProject("House");
    rig.start(true);
    rig.open("House");
    INFO(rig.why);
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.stick, "House"));
    rig.insert({});
    rig.open("House");
    REQUIRE(rig.ok);
    CHECK(rig.why.starts_with("House is open, but DriftOS could not save its copy."));
    CHECK(rig.doc->bundle().empty());
    CHECK_FALSE(fs::exists(rig.inside / kPlayer));
    rig.internal = true;
    rig.open("House");
    REQUIRE(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.inside, "House"));
    CHECK(std::distance(fs::directory_iterator(rig.emmc / kPlayer / "Projects"), fs::directory_iterator()) == 1);
}

TEST_CASE("SAVE TO: a package is opened only with a place for the files it brings", "[save-to]")
{
    PlaceRig rig("open-package");
    rig.start(true);
    rig.internal = true;
    rig.package("Beat");
    INFO(rig.why);
    REQUIRE(rig.ok);
    rig.internal = false;
    rig.insert({});
    const auto before = rig.doc->bus().generation();
    rig.open("Beat");
    CHECK_FALSE(rig.ok);
    CHECK(rig.why == app::SavePlace::kNoStick);
    CHECK(rig.doc->bus().generation() == before); // the open project stays
    CHECK_FALSE(fs::exists(rig.project(rig.inside, "Beat")));
    rig.internal = true;
    rig.open("Beat");
    CHECK(rig.ok);
    CHECK(rig.doc->bundle() == rig.project(rig.inside, "Beat"));
}

TEST_CASE("SAVE TO: presets are saved in the chosen place and read from both", "[save-to]")
{
    PlaceRig rig("presets");
    const bool startedInside = GENERATE(false, true);
    CAPTURE(startedInside);
    rig.start(startedInside);
    const presets::PresetFiles files(app::presetsRoot(rig.session, rig.place, "FX"), "effect",
                                     presets::PresetFiles::Folder::Plain);
    const auto file = [&](const fs::path& root, const char* name) {
        return root / "data" / "presets" / "FX" / "reverb" / ("p-" + std::string(name) + ".preset");
    };
    REQUIRE(files.save("reverb", "Hall", "{}", false));
    CHECK(fs::is_regular_file(file(rig.stick, "Hall")));
    rig.internal = true;
    REQUIRE(files.save("reverb", "Room", "{}", false));
    CHECK(fs::is_regular_file(file(rig.inside, "Room")));
    CHECK(files.names("reverb") == std::vector<std::string> {"Hall", "Room"});
    CHECK(files.exists("reverb", "Hall"));
    REQUIRE(files.remove("reverb", "Hall")); // where it is
    CHECK_FALSE(fs::exists(file(rig.stick, "Hall")));
    rig.internal = false;
    rig.platform->insert({});
    CHECK(files.exists("reverb", "Room")); // inside: it needs no stick
    CHECK(files.read("reverb", "Room").value() == "{}");
    const auto saved = files.save("reverb", "Plate", "{}", false);
    CHECK(saved.ok() == ! startedInside); // started from the stick, the session is the stick
    if (startedInside)
        CHECK(saved.error().message == app::SavePlace::kNoStick);
    CHECK(files.names("reverb").front() == (startedInside ? "Room" : "Plate"));
    CHECK(files.rename("reverb", "Room", "Cave").value());
    CHECK(fs::is_regular_file(file(rig.inside, "Cave")));
    REQUIRE(files.remove("reverb", "Cave"));
    CHECK_FALSE(files.exists("reverb", "Cave"));
}

TEST_CASE("SAVE TO: DELETE and RENAME touch only the preset that was listed", "[save-to]")
{
    PlaceRig rig("preset-listed");
    rig.start(true);
    const presets::PresetFiles files(app::presetsRoot(rig.session, rig.place, "FX"), "effect",
                                     presets::PresetFiles::Folder::Plain);
    REQUIRE(files.save("reverb", "Hall", "stick", false).value());
    rig.pull();
    rig.internal = true;
    REQUIRE(files.save("reverb", "Hall", "inside", false).value());
    rig.internal = false;
    rig.putBack();
    const auto listed = files.listed("reverb");
    REQUIRE(listed.size() == 1);
    CHECK(files.read("reverb", "Hall").value() == "stick");
    rig.pull(); // while the question is open: INTERNAL's Hall has the name now
    CHECK_FALSE(files.remove("reverb", "Hall", listed.front().file));
    CHECK_FALSE(files.rename("reverb", "Hall", "Mine", listed.front().file));
    REQUIRE(files.exists("reverb", "Hall"));
    CHECK(files.read("reverb", "Hall").value() == "inside");
    rig.putBack();
    CHECK(files.rename("reverb", "Hall", "Mine", listed.front().file).value());
    CHECK(files.read("reverb", "Mine").value() == "stick");
    CHECK(files.read("reverb", "Hall").value() == "inside");
    CHECK(files.remove("reverb", "Hall", files.listed("reverb").front().file));
    CHECK(files.names("reverb") == std::vector<std::string> {"Mine"});
}

TEST_CASE("SAVE TO: SAVE asks before it writes over a preset that the sound is not from", "[save-to]")
{
    using Saved = gui::PresetSource::Saved;
    PlaceRig rig("preset-save");
    rig.start(true);
    auto& bus = rig.doc->bus();
    int track = 0;
    const auto root = app::presetsRoot(rig.session, rig.place, "FX");
    const auto make = [&] {
        return std::make_unique<app::FxPresetSource>(bus, root, 0, [&](int& s, int& t) { s = 0, t = track; });
    };
    auto source = make();
    const presets::PresetFiles files(root, "effect", presets::PresetFiles::Folder::Plain);
    std::uint64_t token = 0;
    std::string why;
    std::vector<gui::PresetItem> items;
    const auto select = [&](int t) {
        track = t;
        REQUIRE(source->list(items, token));
    };
    const auto turn = [&](double value) { REQUIRE(domain::setFxKnob(bus, 0, 0, track, 0, value)); };
    for (const int t : {0, 1})
        REQUIRE(domain::selectFxType(bus, 0, 0, t, model::EffectType::InsertDelay));

    select(0);
    turn(0.2);
    CHECK_FALSE(source->savesInPlace(token, "Bass")); // a new one: a save without REPLACE
    REQUIRE(source->save(token, "Bass", false, why) == Saved::Done);
    turn(0.3);
    CHECK(source->savesInPlace(token, "bass"));
    REQUIRE(source->save(token, "bass", true, why) == Saved::Done);
    const auto mine = files.read("delay", "Bass").value();

    // The stick is out, and track 2 has INTERNAL's preset of that name.
    rig.pull();
    rig.internal = true;
    select(1);
    turn(0.8);
    REQUIRE(source->save(token, "Bass", false, why) == Saved::Done);
    const auto other = files.read("delay", "Bass").value();
    REQUIRE(other != mine);
    CHECK(source->savesInPlace(token, "Bass"));
    select(0);
    CHECK_FALSE(source->savesInPlace(token, "Bass")); // track 1's sound is from the stick's
    source = make();                                  // and after a restart
    select(0);
    CHECK_FALSE(source->savesInPlace(token, "Bass"));
    CHECK(source->save(token, "Bass", false, why) == Saved::Exists);
    CHECK(files.read("delay", "Bass").value() == other);

    // Both have one: each sound's own needs no question.
    rig.putBack();
    CHECK_FALSE(source->savesInPlace(token, "Bass"));
    rig.internal = false;
    CHECK(source->savesInPlace(token, "Bass"));
    select(1);
    CHECK_FALSE(source->savesInPlace(token, "Bass"));
    rig.internal = true;
    CHECK(source->savesInPlace(token, "Bass"));

    // REPLACE is about INTERNAL's: the stick's has the name now.
    select(0);
    turn(0.5);
    CHECK(source->save(token, "Bass", false, why) == Saved::Exists);
    rig.internal = false;
    CHECK(source->save(token, "Bass", true, why) == Saved::Exists);
    CHECK(files.read("delay", "Bass").value() == mine);
    rig.internal = true;
    CHECK(files.read("delay", "Bass").value() == other);
    CHECK(source->save(token, "Bass", false, why) == Saved::Exists);
    REQUIRE(source->save(token, "Bass", true, why) == Saved::Done);
    CHECK(source->savesInPlace(token, "Bass")); // no second question
    select(1);
    CHECK_FALSE(source->savesInPlace(token, "Bass"));
}

TEST_CASE("SAVE TO: a preset is not reported as saved when its place went out", "[save-to]")
{
    const auto dir = fs::absolute(fs::path(APP_ARTIFACT_DIR) / "app" / "save-place-preset-out");
    fs::remove_all(dir);
    int reads = 0;
    bool out = false;
    const presets::PresetFiles files(presets::Root([&] {
                                         ++reads;
                                         return out && reads > 1 ? presets::Places {{}, {}, "No stick"}
                                                                 : presets::Places {dir.string()};
                                     }),
                                     "effect", presets::PresetFiles::Folder::Plain);
    CHECK(files.save("reverb", "Hall", "{}", false));
    reads = 0, out = true;
    const auto saved = files.save("reverb", "Room", "{}", false);
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message == "No stick");
    CHECK_FALSE(fs::exists("/reverb")); // never below no folder at all
}

TEST_CASE("SAVE TO is offered only with a start menu and an internal storage that can be written", "[save-to]")
{
    const auto volumes = [](bool internal, bool readOnly) {
        return [internal, readOnly] {
            std::vector<hal::Volume> all;
            if (internal)
                all.push_back({"internal", "INTERNAL", "/mnt/emmc", "vfat", false, readOnly});
            return all;
        };
    };
    const auto no = [] { return false; };
    CHECK(app::SavePlace("/media/usb1/sda1", volumes(true, false), no).offered());
    CHECK_FALSE(app::SavePlace({}, volumes(true, false), no).offered());
    const app::SavePlace protect("/media/usb1/sda1", volumes(true, true), [] { return true; }), none("/media/usb1/sda1");
    for (const auto* place : {&protect, &none}) // as before there was a choice
    {
        CHECK_FALSE(place->offered());
        CHECK(place->root() == "/media/usb1/sda1");
        CHECK(place->problem().empty());
        CHECK_FALSE(place->insideReady());
        CHECK_FALSE(place->now().stick);
    }
    CHECK(app::SavePlace().root().empty());
    // Started inside, the choice is there whatever state that storage is in, and it is not written.
    for (const auto& now : {volumes(true, true), volumes(false, false)})
    {
        bool internal = false;
        const app::SavePlace place("/mnt/emmc/sp16boot", now, [&] { return internal; });
        CHECK(place.startedInside());
        CHECK_FALSE(place.insideReady());
        CHECK(place.problem() == app::SavePlace::kNoStick);
        internal = true;
        CHECK(place.problem() == app::SavePlace::kNoInternal);
        CHECK(place.root().empty());
    }
}

TEST_CASE("SaveFolder writes on the disk it was made for", "[save-to]")
{
    const auto dir = fs::absolute(fs::path(APP_ARTIFACT_DIR) / "app" / "save-folder");
    fs::remove_all(dir);
    const auto stick = dir / "usb1", inside = dir / "emmc" / "sp16boot";
    fs::create_directories(stick);
    bool in = true;
    const app::SavePlace place(inside, [&] {
        std::vector<hal::Volume> all {{"internal", "INTERNAL", (dir / "emmc").string(), "vfat"}};
        if (in)
            all.push_back({"sda1", "STICK", stick.string(), "vfat", true});
        return all;
    }, [] { return false; }, stick);
    const auto write = [](const fs::path& folder) -> base::Result<fs::path> {
        fs::create_directories(folder);
        std::ofstream(folder / "a.wav") << "a";
        return folder / "a.wav";
    };
    const app::SaveFolder folder(place, stick / "Samples"), internal(place, inside / "Samples");
    REQUIRE(folder.problem().empty());
    CHECK(folder.write(write).value() == stick / "Samples" / "a.wav"); // its lasting name
    CHECK(fs::is_regular_file(stick / "Samples" / "a.wav"));
    CHECK(folder.check());
    const auto pulled = folder.write([&](const fs::path& there) {
        auto made = write(there);
        fs::rename(stick, dir / "first-stick");
        fs::create_directories(stick); // another one in its place
        return made;
    });
    REQUIRE_FALSE(pulled);
    CHECK(pulled.error().message == app::SaveFolder::kWentOut);
    CHECK_FALSE(folder.write(write));
    CHECK_FALSE(folder.check());
    CHECK(fs::is_empty(stick));
    CHECK(internal.write(write).value() == inside / "Samples" / "a.wav");
    in = false;
    CHECK(app::SaveFolder(place, stick / "Samples").problem() == app::SavePlace::kNoStick);
    CHECK_FALSE(app::SaveFolder(place, stick / "Samples").write(write));
}

TEST_CASE("SAVE TO takes the first port's stick, else one that can be written", "[save-to]")
{
    std::vector<hal::Volume> all {{"internal", "INTERNAL", "/mnt/emmc", "vfat"},
                                  {"b", "B", "/media/usb2/sdb1", "vfat", true, true},
                                  {"c", "C", "/media/usb2/sdc1", "vfat", true}};
    const app::SavePlace place("/mnt/emmc/sp16boot", [&] { return all; }, [] { return false; });
    REQUIRE(place.startedInside());
    CHECK(place.root() == "/media/usb2/sdc1");
    all.push_back({"a", "A", "/media/usb1/sda1", "vfat", true});
    CHECK(place.root() == "/media/usb1/sda1");
    CHECK(place.stickRoot() == "/media/usb1/sda1");
}
