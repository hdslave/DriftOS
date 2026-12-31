// The open document across sessions: a new project at first start, save into Projects/, resume at the next start,
// unsaved changes autosaved at shutdown and restored at the next start, resume=0 starting fresh, a failed save that
// leaves no new bundle behind, and a standby's checked write that keeps the project unsaved when it fails.
#include "app/Document.h"

#include "app/SettingsValues.h"
#include "base/Log.h"
#include "base/os/File.h"
#include "domain/LibraryFiles.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/system/OlderData.h"
#include "services/library/Locations.h"
#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"
#include "unit/app/SlowDrive.h"
#include "unit/services/OldRetrigs.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("document-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

app::Document::Config config(const fs::path& dir, bool resume = true)
{
    app::Document::Config c;
    c.dataDir = dir;
    c.resume = resume;
    return c;
}

void setTempo(app::Document& d, double bpm)
{
    d.bus().execute(std::make_unique<edit::SetParam>(ParamId::ProjectTempo, base::Scope::project(), bpm));
}

double tempo(app::Document& d) { return d.bus().project().settings.tempo; }

// Frames until `done`, as the UI loop runs them while a worker writes.
template<class Done>
bool framesUntil(app::Document& d, double nowMs, Done done)
{
    for (int i = 0; i < 2000 && ! done(); ++i)
    {
        d.frame(nowMs, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
}
} // namespace

TEST_CASE("document: new, save, resume at the next start", "[app][document]")
{
    const auto dir = scratch("resume");
    {
        app::Document d(config(dir));
        d.start(0);
        CHECK(d.bundle().empty());
        CHECK(d.name() == "Untitled");
        setTempo(d, 133);
        REQUIRE(d.save().ok());
        CHECK(d.bundle() == dir / "Projects" / "Untitled.sixteen");
        CHECK(fs::is_regular_file(d.bundle() / "manifest.cbor"));
        CHECK_FALSE(d.bus().dirty());
        d.shutdown();
    }
    app::Document d(config(dir));
    const auto log = d.start(0);
    CHECK(d.bundle() == dir / "Projects" / "Untitled.sixteen");
    CHECK(tempo(d) == 133);
    CHECK_FALSE(d.bus().dirty());
    bool resumed = false;
    for (const auto& l : log)
        resumed = resumed || l.find("resumed") != std::string::npos;
    CHECK(resumed);

    // A second new project does not overwrite the first.
    d.newProject();
    REQUIRE(d.save().ok());
    CHECK(d.bundle() == dir / "Projects" / "Untitled 2.sixteen");
}

TEST_CASE("document: SAVE says how many values this build does not name it replaced, in the chunks it rewrites",
          "[app][document][enum-values]")
{
    const auto dir = scratch("unknown-values");
    fs::create_directories(dir / "Projects");
    const auto bundle = dir / "Projects" / "Newer.sixteen";
    auto newer = model::newProject(); // a newer build's values, written as the numbers they are
    newer->scenes[0].tracks[0].insertFx[0].type = static_cast<model::EffectType>(99);       // scene-01.cbor
    newer->settings.patternQuantize = static_cast<model::QuantizeUnit>(77);                 // project.cbor
    newer->settings.tempo = 141;
    REQUIRE(services::store::saveBundle(*newer, bundle));
    const auto scene = base::os::readFile((bundle / "scene-01.cbor").string());
    REQUIRE(scene);

    app::Document d(config(dir, false));
    REQUIRE(d.open(bundle));
    CHECK_FALSE(d.readOnly());
    CHECK(tempo(d) == 141);
    setTempo(d, 120); // project.cbor only: scene-01.cbor is carried over, with its value
    REQUIRE(d.save().ok());
    CHECK(d.replacedByLastSave() == 1);
    const auto carried = base::os::readFile((bundle / "scene-01.cbor").string());
    REQUIRE(carried);
    CHECK(carried.value() == scene.value());
    auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened);
    CHECK(reopened.value().project->settings.tempo == 120);
    CHECK(reopened.value().unknownValues[0] == 0);
    CHECK(reopened.value().unknownValues[1] == 1);

    setTempo(d, 121);
    REQUIRE(d.save().ok());
    CHECK(d.replacedByLastSave() == 0); // project.cbor holds the default now

    const auto copy = dir / "Projects" / "Copy.sixteen";
    REQUIRE(d.saveAs(copy).ok()); // every chunk
    CHECK(d.replacedByLastSave() == 1);
    auto copied = services::store::openBundle(copy);
    REQUIRE(copied);
    CHECK(copied.value().report.unknownValues == 0);
    setTempo(d, 122);
    REQUIRE(d.save().ok());
    CHECK(d.replacedByLastSave() == 0);
    d.shutdown();
}

TEST_CASE("document: a sample move and the next save each report only what they replaced", "[app][document][enum-values]")
{
    namespace files = domain::libraryFiles;
    namespace store = services::store;
    const bool external = GENERATE(false, true);
    const auto dir = scratch(external ? "relink-usb" : "relink");
    const auto bundle = dir / (external ? "Usb" : "Projects") / "Set.sixteen";
    fs::create_directories(bundle.parent_path());
    fs::create_directories(dir / "Samples");
    const auto source = dir / "Samples" / "a.wav";
    REQUIRE(base::os::writeFileSynced(source.string(), {}));
    auto newer = model::newProject();
    newer->samples.push_back({"sha256:a", "$Lib/Samples/a.wav", "a.wav", {}});
    newer->settings.patternQuantize = static_cast<model::QuantizeUnit>(77);
    newer->scenes[0].tracks[0].insertFx[0].type = static_cast<model::EffectType>(99);
    REQUIRE(store::saveBundle(*newer, bundle));
    app::Document doc(config(dir, false));
    REQUIRE(doc.open(bundle));
    files::Catalog catalog;
    catalog.projects = doc.projectsDir();
    catalog.roots.library = dir;
    catalog.roots.bundle = bundle;
    const files::Change move {source, dir / "Samples" / "b.wav"};
    const auto refs = files::references(catalog, {&move, 1});
    REQUIRE(refs);
    CHECK(refs->replaced == 1);
    files::RelinkedProject change;
    doc.setFileEditInProgress(true);
    REQUIRE(files::relocate(catalog, {&move, 1}, refs.value(), &change));
    doc.setFileEditInProgress(false);
    REQUIRE_FALSE(change.before.empty());
    CHECK(change.after == store::bundleManifestId(bundle));
    doc.sampleLinksUpdated(bundle, change.before, change.after);
    CHECK(doc.isCurrentBundle(bundle));
    auto pool = doc.bus().project().samples;
    auto names = pool;
    names.front().name = "a";
    REQUIRE(files::rebind(names, catalog.roots, {&move, 1}));
    CHECK(names.front().name == "b");
    REQUIRE(files::rebind(pool, catalog.roots, {&move, 1}));
    CHECK(pool.front().name == "b.wav");
    REQUIRE(doc.bus().execute(edit::makeSetValue("RELINK MOVED FILES", domain::samplePoolValue(), std::move(pool),
                                                 edit::Coalesce::No)));
    setTempo(doc, 137);
    REQUIRE(doc.save());
    CHECK(doc.replacedByLastSave() == 0);
    REQUIRE(doc.saveAs(dir / "Copy.sixteen"));
    CHECK(doc.replacedByLastSave() == 1);
    doc.setFileEditInProgress(true);
    CHECK_FALSE(doc.save());
    CHECK(doc.replacedByLastSave() == 0);
    doc.setFileEditInProgress(false);
}

TEST_CASE("document: unsaved changes at shutdown come back at the next start", "[app][document]")
{
    const auto dir = scratch("autosave");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save().ok());
        setTempo(d, 150); // not saved
        d.shutdown();
        CHECK(fs::exists(dir / "System" / "autosave" / "Untitled.sixteen"));
    }
    {
        app::Document d(config(dir));
        d.start(0);
        CHECK(tempo(d) == 150);
        CHECK(d.bus().dirty()); // restored, not saved
        REQUIRE(d.save().ok());
        d.shutdown();
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 150);
    CHECK_FALSE(d.bus().dirty());
}

TEST_CASE("document: another launcher's new data folder still opens the last project with its unsaved changes",
          "[app][document][older-data]")
{
    const auto dir = scratch("another-launcher");
    const auto stick = dir / "stick", bound = dir / "root-data"; // the start menu binds a folder of the stick here
    fs::create_directories(stick / "driftos-data");
    fs::create_directory_symlink(stick / "driftos-data", bound);
    {
        app::Document d(config(bound / "driftos")); // an earlier version
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save().ok());
        setTempo(d, 150);
        d.shutdown();
    }
    fs::remove(bound);
    fs::create_directories(stick / "data");
    fs::create_directory_symlink(stick / "data", bound);
    const auto data = (bound / "driftos").string();
    const auto older = platform::shared::olderDataFolders(stick.string(), "driftos", data);
    REQUIRE(platform::shared::takeOverData(data, older));

    auto options = config(data);
    options.bootUsbRoot = stick;
    options.olderData.assign(older.begin(), older.end());
    app::Document d(options);
    d.start(0);
    const auto project = stick / "driftos-data/driftos/Projects/Untitled.sixteen";
    CHECK(d.startNotice().empty());
    CHECK(d.bundle() == project); // read and saved where it is
    CHECK(tempo(d) == 150);
    CHECK(d.bus().dirty());
    REQUIRE(d.save().ok());
    CHECK(services::store::openBundle(project)->project->settings.tempo == 150);
    CHECK(fs::is_regular_file(stick / "driftos-data/driftos/System/resume.cbor")); // the older folder keeps its own
}

TEST_CASE("document: resume=0 starts a new project, frame() settles the resume watch", "[app][document]")
{
    const auto dir = scratch("fresh");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 90);
        REQUIRE(d.save().ok());
        d.frame(services::store::Resume::kSettleMs + 1, false);
        d.shutdown();
    }
    app::Document d(config(dir, false));
    d.start(0);
    CHECK(d.bundle().empty());
    CHECK(tempo(d) == model::ProjectSettings {}.tempo); // not a whole Project (4 MB) on the stack
}

TEST_CASE("document: UTILITY's RESUME decides what the next start opens, resume=0 wins", "[app][document]")
{
    CHECK(app::resumesLastProject(nullptr));
    CHECK_FALSE(app::resumesLastProject(nullptr, false));

    const auto dir = scratch("resume-setting");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 90);
        REQUIRE(d.save().ok());
        d.frame(services::store::Resume::kSettleMs + 1, false);
        d.shutdown();
    }
    const auto file = dir / "settings.txt"; // the choice as the next start reads it
    const auto opens = [&](bool allowed) {
        const app::SettingsValues settings(file);
        app::Document d(config(dir, app::resumesLastProject(&settings, allowed)));
        d.start(0);
        return ! d.bundle().empty(); // not shut down: the last project stays the one to resume
    };
    CHECK(opens(true)); // ON, the default
    CHECK_FALSE(opens(false));
    app::SettingsValues settings(file);
    settings.set("project.resume", 0, 0);
    REQUIRE(settings.save());
    CHECK_FALSE(opens(true));
    settings.set("project.resume", 0, 1);
    REQUIRE(settings.save());
    CHECK(opens(true));
    CHECK_FALSE(opens(false));
}

TEST_CASE("document: SAVE AS preserves bundled samples and stock import files", "[app][document]")
{
    const auto dir = scratch("save-as-assets");
    const auto original = dir / "Projects" / "Original.sixteen";
    const auto target = dir / "Projects" / "Copy.sixteen";
    auto project = model::newProject();
    project->samples.push_back({"drum", "$Bundle/Kits/kick.wav", "Kick", {}});
    project->scenes[0].tracks[0].playback.sample = "drum";
    REQUIRE(services::store::saveBundle(*project, original));
    const auto relativeSample = fs::path("samples/Kits/kick.wav");
    const auto relativeStock = fs::path("source/original.prj");
    fs::create_directories((original / relativeSample).parent_path());
    fs::create_directories((original / relativeStock).parent_path());
    std::ofstream(original / relativeSample) << "original sample";
    std::ofstream(original / relativeStock) << "original stock project";
    std::ofstream(original / "source/original.prj.sp16x").close();
    if (GENERATE(false, true))
    {
        REQUIRE(services::store::saveBundle(*model::newProject(), target));
        fs::create_directories((target / relativeSample).parent_path());
        fs::create_directories((target / relativeStock).parent_path());
        std::ofstream(target / relativeSample) << "destination sample";
        std::ofstream(target / "source/stale") << "destination import data";
    }

    app::Document d(config(dir, false));
    REQUIRE(d.open(original));
    const auto saved = d.saveAs(target);
    INFO((saved ? std::string() : saved.error().message + " " + saved.error().detail));
    REQUIRE(saved);
    REQUIRE(d.open(target));
    const auto* sample = d.bus().project().sample(d.bus().project().scenes[0].tracks[0].playback.sample);
    REQUIRE(sample != nullptr);
    services::library::SampleRoots roots;
    roots.bundle = d.bundle();
    const auto file = services::library::resolveSamplePath(sample->path, roots);
    REQUIRE(file == target / relativeSample);
    const auto audio = base::os::readFile(file->string());
    REQUIRE(audio);
    CHECK(audio.value() == base::os::readFile((original / relativeSample).string()).value());
    CHECK_FALSE(fs::equivalent(*file, original / relativeSample));
    REQUIRE(fs::is_regular_file(target / relativeStock));
    CHECK(base::os::readFile((target / relativeStock).string()).value() ==
          base::os::readFile((original / relativeStock).string()).value());
    CHECK(fs::file_size(target / "source/original.prj.sp16x") == 0);
    CHECK_FALSE(fs::exists(target / "source/stale"));
}

TEST_CASE("document: first SAVE AS replacing another project drops its stale bundled assets", "[app][document]")
{
    const auto dir = scratch("save-as-replace");
    const auto target = dir / "Projects/Copy.sixteen";
    auto previous = model::newProject();
    previous->origin.format = "sp16-prj";
    REQUIRE(services::store::saveBundle(*previous, target));
    fs::create_directories(target / "samples");
    fs::create_directories(target / "source");
    std::ofstream(target / "samples/old.wav") << "old sample";
    std::ofstream(target / "source/original.prj") << "old stock project";

    app::Document d(config(dir, false));
    d.start(0);
    REQUIRE(d.bundle().empty());
    setTempo(d, 138);
    REQUIRE(d.saveAs(target));
    CHECK_FALSE(fs::exists(target / "samples/old.wav"));
    CHECK_FALSE(fs::exists(target / "source/original.prj"));
    REQUIRE(d.open(target));
    CHECK(d.bus().project().origin.format.empty());
    CHECK(tempo(d) == 138);
}

TEST_CASE("document: a save that fails leaves no new bundle behind, whatever the before-save hook wrote into it",
          "[app][document]")
{
    const auto dir = scratch("failed-save");
    app::Document d(config(dir, false));
    d.start(0);
    bool hookFails = false;
    d.setBeforeSave(
        [&hookFails](const fs::path& bundle) -> base::Result<void>
        {
            // As the plug-in host does: its states beside the project, in the bundle the save writes.
            std::error_code ec;
            fs::create_directories(bundle / "plugins", ec);
            std::ofstream(bundle / "plugins" / "state") << "x";
            if (hookFails)
                return base::Result<void>::failure("The plug-in state could not be written");
            return {};
        });
    SECTION("the hook fails a first SAVE")
    {
        hookFails = true;
        CHECK_FALSE(d.save().ok());
        CHECK_FALSE(fs::exists(dir / "Projects" / "Untitled.sixteen"));
    }
    SECTION("the hook fails a SAVE AS")
    {
        hookFails = true;
        CHECK_FALSE(d.saveAs(d.projectsDir() / "Other.sixteen").ok());
        CHECK_FALSE(fs::exists(d.projectsDir() / "Other.sixteen"));
        CHECK(d.bundle().empty()); // still the open file
    }
    SECTION("the project cannot be written (a name the save's staging folder cannot have)")
    {
        const auto bundle = d.projectsDir() / (std::string(240, 'a') + ".sixteen");
        CHECK_FALSE(d.saveAs(bundle).ok());
        CHECK_FALSE(fs::exists(bundle));
    }
    SECTION("an existing bundle keeps what it has")
    {
        REQUIRE(d.saveAs(d.projectsDir() / "Kept.sixteen").ok());
        hookFails = true;
        CHECK_FALSE(d.save().ok());
        CHECK(fs::is_regular_file(d.projectsDir() / "Kept.sixteen" / "manifest.cbor"));
    }
    d.setBeforeSave({});
}

TEST_CASE("document: a recording frozen since the last SAVE and restored without a working copy is saved",
          "[app][document]")
{
    const auto dir = scratch("frozen-restore");
    struct Root
    {
        ~Root() { services::store::freeze::setWorkingRoot({}); }
    } root;
    std::string id;
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.save().ok()); // before the Freeze
        const std::vector<std::byte> wav(4096, std::byte {7});
        auto audio = services::store::freeze::create(wav);
        REQUIRE(audio);
        id = audio.value().id;
        auto track = std::make_unique<model::Track>(d.bus().project().scenes[0].tracks[0]);
        track->type = model::TrackType::Plugin;
        track->plugin.id = "test.synth.clap";
        track->plugin.frozen = model::FrozenLoop {};
        track->plugin.frozen->audio = audio.value();
        REQUIRE(d.bus().execute(edit::makeExchange("TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {0}),
                                                   std::move(track))));
        d.shutdown(); // the autosave copy holds the recording, the bundle does not
    }
    // No room for working copies at the next start: the restored track names a recording only the copy holds.
    const auto blocked = dir / "blocked";
    std::ofstream(blocked) << "x";
    services::store::freeze::setWorkingRoot(blocked);
    app::Document d(config(dir));
    d.start(0);
    const auto& frozen = d.bus().project().scenes[0].tracks[0];
    REQUIRE(frozen.isFrozen());
    REQUIRE_FALSE(frozen.plugin.frozen->audio.file);
    services::store::freeze::setWorkingRoot({});
    SECTION("a new project stops looking in the previous project's recovery copy")
    {
        const auto copy = d.autosaveCopy();
        REQUIRE(fs::is_regular_file(copy / "frozen" / (id + ".wav")));
        d.newProject();
        CHECK(d.autosaveCopy() != copy);
        CHECK_FALSE(d.bus().project().scenes[0].tracks[0].isFrozen());
    }
    SECTION("SAVE")
    {
        REQUIRE(d.save().ok());
        CHECK(fs::is_regular_file(d.bundle() / "frozen" / (id + ".wav")));
    }
    SECTION("SAVE AS")
    {
        const auto other = dir / "Projects" / "Other.sixteen";
        REQUIRE(d.saveAs(other).ok());
        CHECK(fs::is_regular_file(other / "frozen" / (id + ".wav")));
    }
    SECTION("a background save takes the restored recording and keeps later edits dirty")
    {
        bool saved = false;
        d.saveInBackground({}, [&](base::Result<void> r) { saved = r.ok(); });
        REQUIRE(d.saving());
        setTempo(d, 142);
        d.waitForSave();
        REQUIRE(saved);
        CHECK(d.bus().dirty());
        CHECK(fs::is_regular_file(d.bundle() / "frozen" / (id + ".wav")));
    }
    SECTION("a rename, then SAVE: the copy the restore came from, not the renamed project's")
    {
        const auto copy = d.autosaveCopy();
        REQUIRE(fs::is_regular_file(copy / "frozen" / (id + ".wav")));
        const auto renamed = d.bundle().parent_path() / "Renamed.sixteen";
        fs::rename(d.bundle(), renamed);
        d.moved(renamed);
        CHECK(d.autosaveCopy() == copy); // where a MISSING WAV track's recording is looked for
        REQUIRE(d.save().ok());
        CHECK(fs::is_regular_file(renamed / "frozen" / (id + ".wav")));
    }
}

TEST_CASE("document: a SAVE refused for a damaged scene chunk keeps the recordings that scene names",
          "[app][document]")
{
    const auto dir = scratch("frozen-unread");
    struct Root
    {
        ~Root() { services::store::freeze::setWorkingRoot({}); }
    } root;
    services::store::freeze::setWorkingRoot(dir / "work");
    const auto bundle = dir / "Projects" / "Song.sixteen";
    std::array<std::string, 2> ids;
    {
        auto p = model::newProject();
        for (std::size_t s = 0; s < ids.size(); ++s)
        {
            auto audio = services::store::freeze::create(std::vector<std::byte>(4096, static_cast<std::byte>(s + 1)));
            REQUIRE(audio);
            ids[s] = audio.value().id;
            auto& t = p->scenes[s].tracks[0];
            t.type = model::TrackType::Plugin;
            t.plugin.id = "test.synth.clap";
            t.plugin.frozen = model::FrozenLoop {};
            t.plugin.frozen->audio = audio.value();
        }
        REQUIRE(services::store::saveBundle(*p, bundle));
    }
    const auto wav = [&](std::size_t s) { return bundle / "frozen" / (ids[s] + ".wav"); };
    REQUIRE(fs::is_regular_file(wav(1)));
    // Scene 2's chunk becomes unreadable at its manifest size (a bad sector): the project holds its defaults.
    const auto chunk = bundle / "scene-02.cbor";
    const auto size = fs::file_size(chunk);
    std::ofstream(chunk, std::ios::binary | std::ios::trunc) << std::string(size, '\xff');
    app::Document d(config(dir, false));
    d.start(0);
    REQUIRE(d.open(bundle).ok());
    REQUIRE_FALSE(d.bus().project().scenes[1].tracks[0].isFrozen());
    const auto volume = [&](int scene)
    {
        d.bus().execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {3}), 50.0));
    };
    // A damaged chunk protects the bundle (SAVE AS with a new name keeps the original): the SAVE writes nothing, so
    // the chunk and both recordings stay as they are.
    volume(0);
    const auto saved = d.save();
    REQUIRE_FALSE(saved.ok());
    CHECK(saved.error().message == "Use SAVE AS with a new name to keep the original project.");
    CHECK(fs::file_size(chunk) == size);
    CHECK(fs::is_regular_file(wav(0)));
    CHECK(fs::is_regular_file(wav(1)));
}

TEST_CASE("document: a SAVE refused for a damaged scene chunk keeps the plug-in states that scene names",
          "[app][document]")
{
    const auto dir = scratch("plugins-unread");
    const auto session = dir / "session";
    fs::create_directories(session);
    const std::array<std::string, 2> states {"one.clapstate", "two.clapstate"};
    for (const auto& f : states)
        std::ofstream(session / f) << f;
    // As app/PluginHost's hook: every state the project names, from the bundle when it holds it, else the session.
    const auto companions = [&](const model::Project& p, const fs::path& openBundle)
    {
        services::store::Folder folder {"plugins", {}};
        for (const auto& scene : p.scenes)
            for (const auto& track : scene.tracks)
                if (const auto& id = track.plugin.state; ! id.empty())
                {
                    const auto saved = openBundle / "plugins" / id;
                    folder.files.emplace_back(id, ! openBundle.empty() && fs::exists(saved) ? saved : session / id);
                }
        return folder;
    };
    const auto bundle = dir / "Projects" / "Song.sixteen";
    {
        auto p = model::newProject();
        for (std::size_t s = 0; s < states.size(); ++s)
        {
            auto& t = p->scenes[s].tracks[0];
            t.type = model::TrackType::Plugin;
            t.plugin.id = "test.synth.clap";
            t.plugin.state = states[s];
        }
        services::store::SaveOptions options;
        options.folders.push_back(companions(*p, {}));
        REQUIRE(services::store::saveBundle(*p, bundle, options));
    }
    const auto state = [&](std::size_t s) { return bundle / "plugins" / states[s]; };
    REQUIRE(fs::is_regular_file(state(1)));
    // Scene 2's chunk becomes unreadable at its manifest size (a bad sector): the project holds its defaults.
    const auto chunk = bundle / "scene-02.cbor";
    const auto size = fs::file_size(chunk);
    std::ofstream(chunk, std::ios::binary | std::ios::trunc) << std::string(size, '\xff');
    app::Document d(config(dir, false));
    d.start(0);
    d.setCompanions(companions);
    REQUIRE(d.open(bundle).ok());
    REQUIRE(d.bus().project().scenes[1].tracks[0].plugin.state.empty());
    const auto volume = [&](int scene)
    {
        d.bus().execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {3}), 50.0));
    };
    // A damaged chunk protects the bundle: the SAVE writes nothing, so the chunk and both states stay.
    volume(0);
    REQUIRE_FALSE(d.save().ok());
    CHECK(fs::file_size(chunk) == size);
    CHECK(fs::is_regular_file(state(0)));
    CHECK(fs::is_regular_file(state(1)));
    d.setCompanions({});
}

TEST_CASE("document: a damaged scene, in the bundle or its autosave copy, keeps the plug-in states the bundle holds",
          "[app][document]")
{
    enum class Case
    {
        Since,
        Written,
        Restored,
        Copy
    };
    std::optional<Case> c;
    // A damaged chunk in the bundle protects it (SAVE AS with a new name keeps the original): no SAVE writes it.
    SECTION("a damaged chunk at its manifest size: the SAVE is refused, nothing goes") { c = Case::Since; }
    SECTION("a damaged chunk cut short: the same") { c = Case::Written; }
    SECTION("unsaved changes restored from the autosave copy: the same") { c = Case::Restored; }
    // The copy's damage protects the bundle too, though the scene it could not give whole is the bundle's.
    SECTION("a scene the autosave copy cannot give whole: the same") { c = Case::Copy; }
    REQUIRE(c.has_value()); // a section name that matches nothing runs none
    const auto dir = scratch("plugins-unread-kept");
    const auto session = dir / "session";
    fs::create_directories(session);
    for (const auto* f : {"one.clapstate", "two.clapstate", "three.clapstate", "four.clapstate"})
        std::ofstream(session / f) << f;
    // As app/PluginHost's hook: every state the project names, from the bundle when it holds it, else the session.
    const auto companions = [&](const model::Project& p, const fs::path& openBundle)
    {
        services::store::Folder folder {"plugins", {}};
        for (const auto& scene : p.scenes)
            for (const auto& track : scene.tracks)
                if (const auto& id = track.plugin.state; ! id.empty())
                {
                    const auto saved = openBundle / "plugins" / id;
                    folder.files.emplace_back(id, ! openBundle.empty() && fs::exists(saved) ? saved : session / id);
                }
        return folder;
    };
    const auto bundle = dir / "Projects" / "Song.sixteen";
    {
        auto p = model::newProject();
        for (std::size_t s = 0; s < 2; ++s)
        {
            auto& t = p->scenes[s].tracks[0];
            t.type = model::TrackType::Plugin;
            t.plugin.id = "test.synth.clap";
            t.plugin.state = s == 0 ? "one.clapstate" : "two.clapstate";
        }
        services::store::SaveOptions options;
        options.folders.push_back(companions(*p, {}));
        REQUIRE(services::store::saveBundle(*p, bundle, options));
    }
    const auto kept = [&](const char* id) { return fs::is_regular_file(bundle / "plugins" / id); };
    // Scene 2's chunk becomes unreadable: at its manifest size, so a save carries it, or cut short, so one writes it.
    const auto chunk = bundle / "scene-02.cbor";
    const auto size = fs::file_size(chunk);
    const auto damaged = *c == Case::Written ? size / 2 : size;
    const auto damage = [&](const fs::path& file, std::uintmax_t bytes)
    { std::ofstream(file, std::ios::binary | std::ios::trunc) << std::string(bytes, '\xff'); };
    if (*c != Case::Copy)
        damage(chunk, damaged);
    const auto volume = [](app::Document& d)
    {
        d.bus().execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {3}), 50.0));
    };
    const auto state = [](app::Document& d, const char* id)
    { REQUIRE(domain::plugins::recordPluginState(d.bus(), 0, 0, id)); };
    if (*c == Case::Restored || *c == Case::Copy)
    {
        {
            app::Document d(config(dir));
            d.start(0);
            REQUIRE(d.open(bundle).ok());
            volume(d); // scene 1, not saved
            d.shutdown();
            if (*c == Case::Copy) // the copy's scene 2 chunk is unreadable, the bundle's whole
                damage(d.autosaveCopy() / "scene-02.cbor", fs::file_size(d.autosaveCopy() / "scene-02.cbor"));
        }
        app::Document d(config(dir));
        d.start(0);
        d.setCompanions(companions);
        REQUIRE(d.bus().project().scenes[0].tracks[3].volume != model::Track {}.volume); // restored
        CHECK(d.bus().project().scenes[1].tracks[0].plugin.state == (*c == Case::Copy ? "two.clapstate" : ""));
        REQUIRE_FALSE(d.save().ok());
        CHECK(fs::file_size(chunk) == size);
        CHECK(kept("one.clapstate"));
        CHECK(kept("two.clapstate"));
        d.setCompanions({});
        return;
    }
    app::Document d(config(dir, false));
    d.start(0);
    d.setCompanions(companions);
    REQUIRE(d.open(bundle).ok());
    REQUIRE(d.bus().project().scenes[1].tracks[0].plugin.state.empty());
    if (*c == Case::Since)
        state(d, "three.clapstate");
    else
        volume(d);
    REQUIRE_FALSE(d.save().ok());
    CHECK(fs::file_size(chunk) == damaged);
    CHECK(kept("one.clapstate"));
    CHECK(kept("two.clapstate"));
    d.setCompanions({});
}

TEST_CASE("document: a failed SAVE or SAVE AS keeps pending recovery edits", "[app][document]")
{
    const auto dir = scratch("failed-save-recovery");
    app::Document d(config(dir));
    d.start(0);
    const bool saveAs = GENERATE(false, true);
    if (saveAs)
    {
        setTempo(d, 101);
        REQUIRE(d.save());
    }
    const auto original = d.bundle();
    const auto name = d.name();
    setTempo(d, 149);
    d.bus().flush(); // an edit already sent to autosave before the user requests a save

    if (saveAs)
    {
        // The name fits, but the atomic writer's staging suffix makes it too long.
        CHECK_FALSE(d.saveAs(d.projectsDir() / (std::string(240, 'a') + ".sixteen")));
    }
    else
    {
        d.setBeforeSave([](const fs::path&) { return base::Result<void>::failure("Could not write plug-in state"); });
        CHECK_FALSE(d.save());
    }
    CHECK(d.bundle() == original);
    REQUIRE(d.prepareStandby());
    const auto recovery = services::store::Autosave::newerThan(dir / "System/autosave", name, original);
    REQUIRE(recovery);
    const auto restored = services::store::openBundle(*recovery);
    REQUIRE(restored);
    CHECK(restored.value().project->settings.tempo == 149);
}

TEST_CASE("document: a failed save keeps the open project's contents and checkpoint", "[app][document]")
{
    app::Document d(config(scratch("failed-save-checkpoint"), false));
    d.start(0);
    setTempo(d, 123);
    REQUIRE(d.save());
    const auto old = d.bundle();
    const auto unwritable = d.projectsDir() / (std::string(240, 'a') + ".sixteen");
    CHECK_FALSE(d.saveAs(unwritable));
    CHECK_FALSE(d.bus().dirty());
    setTempo(d, 149);
    CHECK(d.bundle() == old);
    REQUIRE(d.bus().undo());
    CHECK_FALSE(d.bus().dirty());
    d.newProject();
    CHECK(d.bundle().empty());
    CHECK(d.untitled());
    CHECK_FALSE(d.bus().dirty());
    CHECK_FALSE(d.bus().canUndo());
}

TEST_CASE("document: the start after CREATE NEW does not go back to the project before", "[app][document]")
{
    const auto dir = scratch("create-then-start");
    const bool leaves = GENERATE(true, false); // else the power goes
    CAPTURE(leaves);
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.saveAs(d.projectsDir() / "Before.sixteen"));
        d.newProject();
        if (leaves)
            d.shutdown();
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(d.untitled());
    CHECK(d.startNotice().empty());
    CHECK(tempo(d) == model::newProject()->settings.tempo);
}

TEST_CASE("document: CREATE NEW forgets the restored copy and the unread scenes of the project open before",
          "[app][document]")
{
    const auto dir = scratch("create-forgets");
    struct Root
    {
        ~Root() { services::store::freeze::setWorkingRoot({}); }
    } root;
    services::store::freeze::setWorkingRoot(dir / "work");
    SECTION("the autosave copy a restore came from")
    {
        {
            app::Document d(config(dir));
            d.start(0);
            REQUIRE(d.save().ok());
            setTempo(d, 140);
            d.shutdown(); // unsaved: the next start restores them from the autosave copy
        }
        app::Document d(config(dir));
        d.start(0);
        const auto copy = d.autosaveCopy();
        REQUIRE(tempo(d) == 140);
        d.newProject();
        CHECK(d.autosaveCopy() != copy);
    }
    SECTION("a scene chunk the open project was not read from: the new project's recordings go when unfrozen")
    {
        const auto damaged = dir / "Projects" / "Damaged.sixteen";
        REQUIRE(services::store::saveBundle(*model::newProject(), damaged));
        const auto chunk = damaged / "scene-02.cbor";
        std::ofstream(chunk, std::ios::binary | std::ios::trunc) << std::string(fs::file_size(chunk), '\xff');
        app::Document d(config(dir, false));
        d.start(0);
        REQUIRE(d.open(damaged).ok());
        d.newProject();
        REQUIRE(d.saveAs(d.projectsDir() / "Fresh.sixteen"));
        auto audio = services::store::freeze::create(std::vector<std::byte>(4096, std::byte {5}));
        REQUIRE(audio);
        const auto wav = d.bundle() / "frozen" / (audio.value().id + ".wav");
        const auto exchange = [&](bool frozen)
        {
            auto track = std::make_unique<model::Track>(d.bus().project().scenes[0].tracks[0]);
            track->type = model::TrackType::Plugin;
            track->plugin.id = "test.synth.clap";
            track->plugin.frozen.reset();
            if (frozen)
            {
                track->plugin.frozen = model::FrozenLoop {};
                track->plugin.frozen->audio = audio.value();
            }
            REQUIRE(d.bus().execute(edit::makeExchange(
                "TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {0}), std::move(track))));
        };
        exchange(true);
        REQUIRE(d.save().ok());
        REQUIRE(fs::is_regular_file(wav));
        exchange(false); // scene 1 alone: the new bundle's scene 2 chunk is carried, and it is the project's own
        REQUIRE(d.save().ok());
        CHECK_FALSE(fs::exists(wav));
    }
}

TEST_CASE("document: a standby writes the unsaved changes and checks it; a failed write keeps them for the next try",
          "[app][document]")
{
    const auto dir = scratch("standby");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save().ok());
        setTempo(d, 157); // unsaved, younger than the autosave interval
        const auto folder = dir / "System" / "autosave";
        fs::remove_all(folder);
        std::ofstream(folder) << "a file where the autosave folder goes";
        const auto failed = d.prepareStandby();
        REQUIRE_FALSE(failed.ok());
        CHECK(failed.error().message == "Could not write the unsaved changes"); // the screen's text
        CHECK(d.bus().dirty());
        CHECK(tempo(d) == 157);

        REQUIRE(fs::remove(folder));
        REQUIRE(d.prepareStandby().ok());
        CHECK(fs::exists(folder / "Untitled.sixteen"));
        d.shutdown(); // nothing left to write
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 157);
    CHECK(d.bus().dirty()); // restored, still unsaved
}

TEST_CASE("document: standby resumes the current untitled project", "[app][document]")
{
    const auto dir = scratch("standby-untitled");
    auto options = config(dir);
    options.autosave = false;
    const auto previous = dir / "Projects" / "Untitled.sixteen";
    const bool edited = GENERATE(true, false);
    {
        app::Document d(options);
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.saveAs(previous));
        setTempo(d, 105);
        REQUIRE(d.prepareStandby());

        // Leave a recovery copy from an earlier untitled project.
        d.newProject();
        setTempo(d, 138);
        REQUIRE(d.prepareStandby());

        REQUIRE(d.open(previous));
        d.newProject();
        if (edited)
            setTempo(d, 157);
        REQUIRE(d.prepareStandby());
    }
    app::Document resumed(options);
    resumed.start(0);
    CHECK(resumed.bundle().empty());
    CHECK(resumed.bus().dirty() == edited);
    CHECK(tempo(resumed) == (edited ? 157 : model::newProject()->settings.tempo));
    const auto saved = services::store::openBundle(previous);
    REQUIRE(saved);
    CHECK(saved.value().project->settings.tempo == 101);
    const auto previousRecovery =
        services::store::Autosave::newerThan(dir / "System" / "autosave", previous.stem().string(), previous);
    REQUIRE(previousRecovery);
    const auto recovered = services::store::openBundle(*previousRecovery);
    REQUIRE(recovered);
    CHECK(recovered.value().project->settings.tempo == 105);
}


// The boot stick pulled out, or the power cut: the program ends without shutdown() or a standby.
TEST_CASE("document: a project never saved comes back from its autosave when the program was cut off",
          "[app][document][cut-off]")
{
    const auto dir = scratch("cut-off");
    const auto other = dir / "Projects" / "Other.sixteen";
    auto options = config(dir);
    options.autosaveIdleMs = 1000;
    const bool savedBefore = GENERATE(false, true);
    CAPTURE(savedBefore);
    {
        app::Document d(options);
        d.start(0);
        if (savedBefore) // the last project with a file, which the start opened before this one had a copy
        {
            setTempo(d, 101);
            REQUIRE(d.saveAs(other));
            d.newProject();
        }
        setTempo(d, 138);
        d.frame(10000, false);
        d.frame(10999, false);
        CHECK(d.snapshotSerial() == (savedBefore ? 1 : 0)); // a second has not passed
        const auto before = d.snapshotSerial();
        REQUIRE(framesUntil(d, 11000, [&] { return d.snapshotSerial() > before; }));
        setTempo(d, 150); // after the copy: lost
    }
    {
        app::Document d(options);
        d.start(0);
        CHECK(d.bundle().empty());
        CHECK(tempo(d) == 138);
        CHECK(d.bus().dirty()); // restored, not saved

        SECTION("saved, it is that file's from then on")
        {
            setTempo(d, 141);
            REQUIRE(d.save());
            const auto file = d.bundle();
            REQUIRE_FALSE(file.empty());
            app::Document next(options);
            next.start(0);
            CHECK(next.bundle() == file);
            CHECK(tempo(next) == 141);
            CHECK_FALSE(next.bus().dirty());
        }
        SECTION("cut off again before the next copy, it is still there")
        {
            setTempo(d, 160);
            app::Document next(options);
            next.start(0);
            CHECK(tempo(next) == 138);
        }
        SECTION("another project opened after it is the one that comes back")
        {
            REQUIRE(services::store::saveBundle(*model::newProject(), dir / "Projects" / "Third.sixteen"));
            REQUIRE(d.open(dir / "Projects" / "Third.sixteen"));
            app::Document next(options);
            next.start(0);
            CHECK(next.bundle() == dir / "Projects" / "Third.sixteen");
        }
    }
    if (savedBefore)
        CHECK(services::store::openBundle(other).value().project->settings.tempo == 101);
}

TEST_CASE("document: a project never saved comes back after an ordinary exit", "[app][document][cut-off]")
{
    const auto dir = scratch("untitled-shutdown");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 133);
        d.shutdown(); // a termination signal: no standby
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 133);
    CHECK(d.bus().dirty());
}

TEST_CASE("document: a project never saved that stops the program at every start is set aside",
          "[app][document][cut-off]")
{
    const auto dir = scratch("cut-off-guard");
    auto options = config(dir);
    // Started from the boot menu, new projects go to the stick, another mount than the data folder: nothing there can be
    // renamed into it.
    const bool fromMenu = GENERATE(false, true);
    CAPTURE(fromMenu);
    if (fromMenu)
        options.bootUsbRoot = dir / "stick";
    options.autosaveIdleMs = 1000;
    {
        app::Document d(options);
        d.start(0);
        setTempo(d, 138);
        d.frame(10000, false);
        REQUIRE(framesUntil(d, 11000, [&] { return d.snapshotSerial() > 0; }));
        d.shutdown();
    }
    {
        app::Document d(options); // an early exit: before the settle time, though a copy was written again
        d.start(0);
        REQUIRE(tempo(d) == 138);
        setTempo(d, 139);
        d.frame(100, false);
        REQUIRE(framesUntil(d, 1100, [&] { return d.snapshotSerial() > 0; }));
    }
    {
        app::Document d(options);
        d.start(0);
        CHECK(tempo(d) == 139);
    }
    const auto state = dir / "System" / "plugin-session" / "ab" / "state.bin"; // what one of its plug-ins holds
    fs::create_directories(state.parent_path());
    std::ofstream(state) << "a synth's sound";
    REQUIRE(services::store::saveBundle(*model::newProject(), dir / "Projects" / "Recovered.sixteen")); // of last time
    {
        app::Document d(options);
        d.start(0);
        CHECK(tempo(d) == model::ProjectSettings {}.tempo);
        CHECK_FALSE(d.bus().dirty());
        CHECK(d.startNotice() == "The last project was not reopened because DriftOS stopped twice soon after opening "
                                 "it. It was never saved, so it is in the project list as \"Recovered 2\".");
        d.frame(0, false); // the new project's first frame drops the copy that is not its own
        REQUIRE(d.open(dir / "Projects" / "Recovered 2.sixteen"));
        CHECK(tempo(d) == 139);
        CHECK(fs::exists(d.bundle() / "plugins" / "ab" / "state.bin"));
        CHECK_FALSE(fs::exists(dir / "System" / "plugin-session")); // moved, with no copy to run out of room
        CHECK_FALSE(fs::exists(d.bundle() / "autosave.cbor"));
        setTempo(d, 140);
        REQUIRE(d.save());
    }
    app::Document d(options);
    d.start(0);
    CHECK(d.startNotice().empty());
    CHECK(tempo(d) == 140);
}

TEST_CASE("document: a saved project set aside is named as one to open; a copy that does not open says why",
          "[app][document][cut-off]")
{
    const auto dir = scratch("set-aside-notice");
    const auto options = config(dir);
    const bool saved = GENERATE(true, false);
    {
        app::Document d(options);
        d.start(0);
        setTempo(d, 138);
        if (saved)
            REQUIRE(d.save());
        else
            d.shutdown();
    }
    if (saved)
    {
        fs::create_directories(dir / "System" / "resuming"); // cut off while it loaded
        app::Document d(options);
        d.start(0);
        CHECK(d.bundle().empty());
        CHECK(d.startNotice() == "The last project was not reopened because DriftOS stopped while loading it. You can "
                                 "open it from the project list, as it was last saved.");

        const auto file = dir / "Projects" / "Untitled.sixteen";
        REQUIRE(d.open(file));
        fs::rename(file, dir / "Projects" / "Elsewhere.sixteen");
        fs::create_directories(dir / "System" / "resuming");
        app::Document next(options);
        next.start(0);
        CHECK(next.startNotice() == "The last project was not reopened because DriftOS stopped while loading it.");
        return;
    }
    std::ofstream(dir / "System" / "autosave" / "untitled" / "Untitled.sixteen" / "manifest.cbor") << "torn";
    app::Document d(options);
    d.start(0);
    CHECK(tempo(d) == model::ProjectSettings {}.tempo);
    CHECK(d.startNotice().starts_with("The last project did not open: "));
    CHECK(d.startNotice().ends_with("It was never saved. Its copy is in the System/crashed folder of DriftOS's data."));
    CHECK(fs::exists(dir / "System" / "crashed" / "resume.sixteen" / "manifest.cbor"));
}

TEST_CASE("document: unsaved changes that cannot be read back are named at the start", "[app][document][cut-off]")
{
    const auto dir = scratch("unreadable-recovery");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save());
        setTempo(d, 157);
        d.shutdown();
    }
    std::ofstream(dir / "System" / "autosave" / "Untitled.sixteen" / "manifest.cbor") << "torn";
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 101);
    CHECK(d.startNotice() == "The unsaved changes of the last session could not be read.");
}

TEST_CASE("document: a stick pulled out while the recovery copy was replaced still brings the project back",
          "[app][document][cut-off]")
{
    const auto dir = scratch("cut-off-in-copy");
    const bool saved = GENERATE(false, true);
    CAPTURE(saved);
    {
        app::Document d(config(dir));
        d.start(0);
        if (saved)
            REQUIRE(d.save());
        setTempo(d, 138);
        d.shutdown();
    }
    // AtomicWriter had moved the old copy out of the way and not yet put the new one there.
    const auto copy = dir / "System" / "autosave" / (saved ? "" : "untitled") / "Untitled.sixteen";
    REQUIRE(fs::exists(copy));
    fs::rename(copy, copy.string() + ".bak");
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 138);
    CHECK(d.bus().dirty());
}

TEST_CASE("document: unsaved changes keep their recovery copy when the project is renamed", "[app][document][cut-off]")
{
    const auto dir = scratch("rename-recovery");
    const auto renamed = dir / "Projects" / "Renamed.sixteen";
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save());
        setTempo(d, 157);
        d.frame(0, false);
        fs::rename(d.bundle(), renamed);
        d.moved(renamed);
        bool done = false;
        d.writeRecovery([&](const base::Result<void>& r) { done = r.ok(); });
        REQUIRE(framesUntil(d, 100, [&] { return done; }));
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(d.bundle() == renamed);
    CHECK(tempo(d) == 157);
    CHECK(d.bus().dirty());
}

TEST_CASE("document: changes undone after their recovery copy do not come back", "[app][document][cut-off]")
{
    const auto dir = scratch("undone-recovery");
    auto options = config(dir);
    options.autosave = GENERATE(true, false);
    const bool saved = GENERATE(true, false);
    const int exit = GENERATE(0, 1, 2); // cut off, a signal, POWER
    CAPTURE(options.autosave, saved, exit);
    const double before = saved ? 101 : model::ProjectSettings {}.tempo;
    {
        app::Document d(options);
        d.start(0);
        if (saved)
        {
            setTempo(d, 101);
            REQUIRE(d.save());
        }
        setTempo(d, 157);
        bool done = false;
        d.writeRecovery([&](const base::Result<void>& r) { done = r.ok(); });
        if (exit == 0)
            REQUIRE(framesUntil(d, 100, [&] { return done; }));
        // At an exit the copy may still be in flight.
        while (d.bus().dirty())
            REQUIRE(d.bus().undo());
        if (exit == 0)
            d.frame(200, false);
        else if (exit == 1)
            d.shutdown();
        else
            REQUIRE(d.prepareStandby());
    }
    app::Document d(options);
    d.start(0);
    CHECK(tempo(d) == before);
    CHECK_FALSE(d.bus().dirty());
}

TEST_CASE("document: the recovery copy an export asks for holds the plug-ins' states of now", "[app][document][cut-off]")
{
    const auto dir = scratch("write-recovery-states");
    const bool written = GENERATE(true, false);
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        d.setBeforeSave([&](const fs::path&) -> base::Result<void> { // PluginHost puts the states' ids in the project
            setTempo(d, 120);
            if (! written)
                return base::Result<void>::failure("no room for a state");
            return {};
        });
        std::optional<base::Result<void>> told;
        d.writeRecovery([&](const base::Result<void>& r) { told = r; });
        REQUIRE(framesUntil(d, 100, [&] { return told.has_value(); }));
        CHECK(told->ok() == written);
        d.setBeforeSave({});
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 120); // whatever a state's write said
}

TEST_CASE("document: writeRecovery puts the unsaved changes on the disk and then says so", "[app][document][cut-off]")
{
    const auto dir = scratch("write-recovery");
    auto options = config(dir);
    options.autosave = GENERATE(true, false); // the timed copies off: this one is asked for
    const bool saved = GENERATE(true, false);
    CAPTURE(options.autosave, saved);
    const auto folder = dir / "System" / "autosave";
    std::optional<base::Result<void>> told;
    const auto done = [&](const base::Result<void>& r) { told = r; };
    {
        app::Document d(options);
        d.start(0);
        d.writeRecovery(done);
        REQUIRE(told); // nothing unsaved: at once
        CHECK(told->ok());
        if (saved)
        {
            setTempo(d, 101);
            REQUIRE(d.save());
        }
        setTempo(d, 157);

        fs::remove_all(folder);
        fs::create_directories(folder.parent_path());
        std::ofstream(folder) << "a file where the autosave folder goes";
        told.reset();
        d.writeRecovery(done);
        CHECK_FALSE(told); // from a later frame
        REQUIRE(framesUntil(d, 100, [&] { return told.has_value(); }));
        CHECK_FALSE(told->ok());
        REQUIRE(fs::remove(folder));

        told.reset();
        d.writeRecovery(done);
        CHECK_FALSE(told);
        REQUIRE(framesUntil(d, 100, [&] { return told.has_value(); }));
        CHECK(told->ok());

        told.reset();
        d.writeRecovery(done);
        REQUIRE(told); // it is all there
        CHECK(told->ok());
    }
    app::Document d(options);
    d.start(0);
    CHECK(d.bundle().empty() != saved);
    CHECK(tempo(d) == 157);
    CHECK(d.bus().dirty());
}

// A copy made while music plays rests between its pieces, and a drive may hold it up: whoever waited would stand still.
TEST_CASE("document: writeRecovery does not wait for an older copy, it follows it", "[app][document][cut-off][slow-drive]")
{
    if (! slowdrive::Hold::works())
        SKIP("the drive cannot be held up here");
    const bool moving = GENERATE(false, true); // files are moved by the time the older copy is there
    CAPTURE(moving);
    const auto dir = scratch("write-recovery-behind");
    const auto options = config(dir);
    {
        app::Document d(options);
        d.start(0);
        setTempo(d, 101);
        d.frame(1000, false);
        slowdrive::Hold drive;
        double now = 1000 + 61'000;
        for (int i = 0; i < 5000 && drive.waiting() == 0; ++i) // the timed copy: taken over some frames, then written
        {
            d.frame(now++, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(drive.waiting() == 1);
        setTempo(d, 157);
        int first = 0, second = 0;
        d.writeRecovery([&](const base::Result<void>& r) { first += r.ok() ? 1 : 100; });
        d.writeRecovery([&](const base::Result<void>& r) { second += r.ok() ? 1 : 100; });
        for (int i = 0; i < 20; ++i)
            d.frame(now++, false);
        CHECK(first + second == 0);
        CHECK(drive.waiting() == 1);
        drive.release();
        if (moving)
        {
            d.setFileEditInProgress(true);
            const slowdrive::Hold during; // whoever writes among them is seen waiting
            for (int i = 0; i < 200; ++i)
            {
                d.frame(now++, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(slowdrive::Hold::waiting() == 0);
            CHECK(first + second == 0);
            d.setFileEditInProgress(false);
        }
        REQUIRE(framesUntil(d, now, [&] { return first != 0 && second != 0; }));
        CHECK(first == 1);
        CHECK(second == 1);
    }
    app::Document d(options);
    d.start(0);
    CHECK(tempo(d) == 157);
    CHECK(d.bus().dirty());
}

TEST_CASE("document: a stick taken out soon after every start is no crash once the recovery copy was asked for",
          "[app][document][cut-off]")
{
    const auto dir = scratch("write-recovery-watch");
    const auto options = config(dir);
    for (int session = 0; session < 4; ++session) // each well under Resume::kSettleMs
    {
        CAPTURE(session);
        app::Document d(options);
        d.start(0);
        REQUIRE(tempo(d) == (session == 0 ? model::ProjectSettings {}.tempo : 100 + session));
        setTempo(d, 101 + session);
        bool done = false;
        d.writeRecovery([&](const base::Result<void>& r) { done = r.ok(); });
        REQUIRE(framesUntil(d, 100, [&] { return done; }));
    }
}

TEST_CASE("document: a recovery copy waits longer while music plays, and is made once it stops", "[app][document]")
{
    const auto dir = scratch("autosave-playing");
    app::Document d(config(dir));
    d.start(0);
    setTempo(d, 101);
    d.frame(1000, true);
    d.frame(1000 + 61'000, true);
    CHECK_FALSE(d.snapshotPending());
    d.frame(1000 + 62'000, false); // stopped: the edit is over a minute old
    CHECK(d.snapshotPending());
    d.shutdown();

    app::Document playing(config(scratch("autosave-playing-on")));
    playing.start(0);
    setTempo(playing, 101);
    playing.frame(1000, true);
    playing.frame(1000 + 299'000, true);
    CHECK_FALSE(playing.snapshotPending());
    playing.frame(1000 + 300'000, true);
    CHECK(playing.snapshotPending());
    playing.shutdown();
}

TEST_CASE("document: file operations pause recovery writes and refresh the saved base before resuming",
          "[app][document]")
{
    const auto dir = scratch("file-edit");
    app::Document d(config(dir));
    d.start(0);
    setTempo(d, 101);
    REQUIRE(d.save());
    const auto bundle = d.bundle();
    const auto recovery = dir / "System" / "autosave";
    d.setFileEditInProgress(true);
    setTempo(d, 141);
    d.frame(100000, false);
    d.frame(200000, false);
    CHECK_FALSE(services::store::Autosave::newerThan(recovery, d.name(), bundle));
    CHECK_FALSE(d.prepareStandby());

    // Simulate the file manager committing the new saved project references.
    auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    saved.value().project->settings.tempo = 108;
    REQUIRE(services::store::saveBundle(*saved.value().project, bundle));
    d.setFileEditInProgress(false);
    REQUIRE(d.prepareStandby());
    const auto candidate = services::store::Autosave::newerThan(recovery, d.name(), bundle);
    REQUIRE(candidate);
    auto restored = services::store::openBundle(*candidate);
    REQUIRE(restored);
    CHECK(restored.value().project->settings.tempo == 141);
}

TEST_CASE("document: a save rebuilds the companions' folder from exactly the files the hook names", "[app][document]")
{
    const auto dir = scratch("companions");
    app::Document d(config(dir, false));
    d.start(0);
    const auto session = dir / "session";
    fs::create_directories(session);
    for (const char* f : {"a.clapstate", "b.clapstate"})
        std::ofstream(session / f) << f;
    std::vector<std::string> named {"a.clapstate"};
    d.setCompanions(
        [&](const model::Project&, const fs::path& openBundle)
        {
            services::store::Folder f {"plugins", {}};
            for (const auto& n : named)
            {
                const auto saved = openBundle / "plugins" / n;
                f.files.emplace_back(n, ! openBundle.empty() && fs::exists(saved) ? saved : session / n);
            }
            return f;
        });
    REQUIRE(d.saveAs(d.projectsDir() / "Song.sixteen").ok());
    const auto store = d.bundle() / "plugins";
    CHECK(fs::is_regular_file(store / "a.clapstate"));
    CHECK_FALSE(fs::exists(store / "b.clapstate"));
    std::ofstream(store / "stray.clapstate") << "left by an older version";

    named = {"a.clapstate", "b.clapstate"}; // the project names another one now
    setTempo(d, 101);
    REQUIRE(d.save().ok());
    CHECK(fs::is_regular_file(store / "a.clapstate")); // from the bundle itself
    CHECK(fs::is_regular_file(store / "b.clapstate"));
    CHECK_FALSE(fs::exists(store / "stray.clapstate")); // named by nothing: not carried over

    named.clear();
    setTempo(d, 102);
    REQUIRE(d.save().ok());
    CHECK_FALSE(fs::exists(store / "a.clapstate"));
    d.setCompanions({});
}

TEST_CASE("document: a background save finishes in frame(); edits made meanwhile stay unsaved", "[app][document]")
{
    const auto dir = scratch("background");
    app::Document d(config(dir, false));
    d.start(0);
    setTempo(d, 121);
    int calls = 0;
    base::Result<void> got;
    d.saveInBackground(d.projectsDir() / "Bg.sixteen",
                       [&](base::Result<void> r)
                       {
                           ++calls;
                           got = std::move(r);
                       });
    CHECK(d.saving());
    CHECK(d.bundle().empty()); // the open file until the save is written (a failed one leaves it so)
    setTempo(d, 140);          // while the worker writes the snapshot
    for (int i = 0; i < 2000 && d.saving(); ++i)
    {
        d.frame(0, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(d.saving());
    CHECK(calls == 1);
    CHECK(got.ok());
    CHECK(d.bundle() == d.projectsDir() / "Bg.sixteen");
    CHECK(d.bus().dirty()); // the edit after the snapshot is not in the bundle
    auto opened = services::store::openBundle(d.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->settings.tempo == 121);

    SECTION("waitForSave() finishes it on the caller, and a failure is reported there")
    {
        d.saveInBackground({}, [&](base::Result<void> r) { ++calls, got = std::move(r); });
        d.waitForSave();
        CHECK_FALSE(d.saving());
        CHECK(calls == 2);
        CHECK(got.ok());
        CHECK_FALSE(d.bus().dirty());
    }
    SECTION("a save that cannot start (the before-save hook refuses it) answers at once")
    {
        app::Document ro(config(scratch("background-refused"), false));
        ro.start(0);
        bool answered = false;
        ro.setBeforeSave([](const fs::path&) -> base::Result<void> { return base::Result<void>::failure("no"); });
        ro.saveInBackground(ro.projectsDir() / "X.sixteen", [&](base::Result<void> r) { answered = ! r.ok(); });
        CHECK(answered);
        CHECK_FALSE(ro.saving());
        ro.setBeforeSave({});
    }
}

// How often the last save rested, from its line in the log ("doc: save", "autosave").
struct RestLog
{
    explicit RestLog(const fs::path& dir) : file((dir / "log.txt").string()), level(base::Log::instance().level())
    {
        REQUIRE(base::Log::instance().openFile(file));
        base::Log::instance().setLevel(base::LogLevel::Debug);
    }
    ~RestLog() { base::Log::instance().setLevel(level); }
    int last(const std::string& of) const
    {
        base::Log::instance().sync();
        std::ifstream in(file);
        int n = -1;
        for (std::string line; std::getline(in, line);)
            if (const auto end = line.find(" rests,"); end != std::string::npos && line.find(" " + of) < end)
                n = std::stoi(line.substr(line.rfind(' ', end - 1) + 1));
        return n;
    }
    std::string file;
    base::LogLevel level;
};

// A save looks through each scene at least three times over, 64 KB at a time.
constexpr int kWholeSaveRests = base::kScenes * static_cast<int>(3 * sizeof(model::Scene) / (80 * 1024));

TEST_CASE("document: a SAVE while music plays is copied in pieces, and rests until the transport stops",
          "[app][document]")
{
    const auto dir = scratch("save-playing");
    app::Document d(config(dir));
    d.start(0);
    setTempo(d, 121);
    const auto bundle = d.projectsDir() / "Live.sixteen";
    int calls = 0;
    base::Result<void> got;
    const auto done = [&](base::Result<void> r) { ++calls, got = std::move(r); };
    const auto finish = [&](bool playing)
    {
        for (int i = 0; i < 20'000 && d.saving(); ++i)
        {
            d.frame(0, playing);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_FALSE(d.saving());
    };
    const RestLog log(dir);
    const auto rests = [&] { return log.last("doc: save"); };
    d.frame(0, true);
    const auto serial = d.snapshotSerial(); // the next one: the snapshot is taken, the worker writes
    const auto writing = [&] { return d.snapshotSerial() != serial; };
    d.saveInBackground(bundle, done);
    REQUIRE(d.saving());
    CHECK(d.snapshotPending());
    for (int i = 0; i < 20; ++i)
        d.frame(0, true);
    REQUIRE(d.saving());
    CHECK_FALSE(writing()); // still being copied
    CHECK(calls == 0);
    setTempo(d, 122); // the save has the project as it is once the copy is complete

    SECTION("it plays on")
    {
        finish(true);
        CHECK(got.ok());
        CHECK_FALSE(d.bus().dirty());
        CHECK(rests() >= kWholeSaveRests);

        setTempo(d, 90); // every scene is copied already: it starts within a frame or two
        const auto before = d.snapshotSerial();
        d.saveInBackground({}, done);
        for (int i = 0; i < 2; ++i)
            d.frame(0, true);
        CHECK(d.snapshotSerial() != before);
        finish(true);
        CHECK(calls == 2);
        CHECK(services::store::openBundle(bundle).value().project->settings.tempo == 90);
        setTempo(d, 122);
        REQUIRE(d.save().ok());
        --calls;
    }
    SECTION("STOP while it is copied: the rest at once, and no rests")
    {
        d.frame(0, false);
        CHECK(writing());
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // from its start, not from the next frame
        finish(false);
        CHECK(rests() == 0);
    }
    SECTION("STOP or a wait while it is written: no more rests")
    {
        const bool waits = GENERATE(false, true);
        CAPTURE(waits);
        // Another try when this thread was held up and the save got far before it was told.
        int least = kWholeSaveRests;
        for (int attempt = 0; attempt < 5 && least > kWholeSaveRests / 4; ++attempt)
        {
            if (attempt > 0)
                d.saveInBackground(bundle, done);
            const auto before = attempt > 0 ? d.snapshotSerial() : serial;
            for (int i = 0; i < 1000 && d.snapshotSerial() == before; ++i)
                d.frame(0, true);
            REQUIRE(d.saving());
            if (waits)
                d.waitForSave();
            else
                finish(false);
            least = std::min(least, rests());
            CHECK(calls == 1);
            calls = attempt < 4 && least > kWholeSaveRests / 4 ? 0 : 1;
        }
        CHECK(least <= kWholeSaveRests / 4);
    }
    SECTION("whoever waits while it is copied gets it at once")
    {
        d.waitForSave();
        CHECK_FALSE(d.saving());
    }
    SECTION("leaving: written, with nobody to tell")
    {
        d.shutdown();
        CHECK_FALSE(d.saving());
        CHECK(calls == 0);
        ++calls;
    }
    SECTION("a standby")
    {
        REQUIRE(d.prepareStandby().ok());
        CHECK_FALSE(d.saving());
    }
    SECTION("another project: the one asked for is saved first")
    {
        d.newProject();
        CHECK_FALSE(d.saving());
        CHECK(tempo(d) == 120);
    }
    SECTION("the project read meanwhile is applied: the one asked for is saved first")
    {
        auto other = model::newProject();
        other->settings.tempo = 77;
        const auto path = d.projectsDir() / "Other.sixteen";
        REQUIRE(services::store::saveBundle(*other, path));
        auto prepared = app::Document::readProject(path, d.projectFolders(), {});
        REQUIRE(prepared);
        REQUIRE(d.applyOpen(std::move(prepared).value()));
        CHECK(tempo(d) == 77);
        CHECK(d.bundle() == path);
    }
    CHECK(calls == 1);
    CHECK(got.ok());
    const auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    CHECK(saved->project->settings.tempo == 122);
}

TEST_CASE("document: a SAVE while music plays that cannot start says so", "[app][document]")
{
    app::Document d(config(scratch("save-playing-refused"), false));
    d.start(0);
    d.frame(0, true);
    int calls = 0;
    std::string why;
    const auto done = [&](base::Result<void> r) { ++calls, why = r ? "" : r.error().message; };
    d.setBeforeSave([](const fs::path&) -> base::Result<void> { return base::Result<void>::failure("no"); });
    d.saveInBackground(d.projectsDir() / "X.sixteen", done);
    for (int i = 0; i < 1000 && d.saving(); ++i)
        d.frame(0, true);
    CHECK_FALSE(d.saving());
    CHECK(calls == 1);
    CHECK(why == "no");

    // The pieces it had copied are let go: the next SAVE copies a frame at a time again, after the hook's own edits.
    for (int s = 0; s < base::kScenes; ++s)
        d.bus().execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {0}), 40.0));
    int hooks = 0;
    d.setBeforeSave(
        [&](const fs::path& bundle) -> base::Result<void>
        {
            CHECK(bundle == (hooks == 0 ? fs::path {} : d.projectsDir() / "Y.sixteen"));
            ++hooks;
            d.bus().execute(std::make_unique<edit::SetParam>(
                ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {9}, base::TrackIndex {3}), 41.0));
            return {};
        });
    const auto serial = d.snapshotSerial();
    d.saveInBackground(d.projectsDir() / "Y.sixteen", done);
    CHECK(hooks == 1); // before the scenes it changes are copied
    int frames = 0;
    for (; frames < 1000 && d.snapshotSerial() == serial; ++frames)
        d.frame(0, true);
    CHECK(frames > 2 * base::kScenes);
    d.waitForSave();
    CHECK(calls == 2);
    CHECK(why.empty());
    CHECK(hooks == 2);
    CHECK(services::store::openBundle(d.projectsDir() / "Y.sixteen").value().project->scenes[9].tracks[3].volume == 41);
    d.setBeforeSave({});

    // Refused at once: the project may be another one when the file operation is over.
    d.setFileEditInProgress(true);
    d.saveInBackground(d.projectsDir() / "X.sixteen", done);
    CHECK_FALSE(d.saving());
    CHECK(calls == 3);
    CHECK_FALSE(why.empty());
    d.setFileEditInProgress(false);
    CHECK_FALSE(fs::exists(d.projectsDir() / "X.sixteen"));

    // Leaving: nobody is there to be told of a refusal either.
    d.setBeforeSave([](const fs::path&) -> base::Result<void> { return base::Result<void>::failure("no"); });
    d.saveInBackground(d.projectsDir() / "X.sixteen", done);
    REQUIRE(d.saving());
    d.shutdown();
    CHECK_FALSE(d.saving());
    CHECK(calls == 3);
}

TEST_CASE("document: whoever waits also gets the save that another save's completion asked for", "[app][document]")
{
    app::Document d(config(scratch("save-from-completion"), false));
    d.start(0);
    d.frame(0, true);
    const auto first = d.projectsDir() / "A.sixteen", second = d.projectsDir() / "B.sixteen",
               third = d.projectsDir() / "C.sixteen";
    std::vector<int> done;
    d.saveInBackground(first, [&](base::Result<void>) {
        done.push_back(1);
        d.saveInBackground(second, [&](base::Result<void> r) { done.push_back(r ? 2 : -2); });
    });
    SECTION("a wait") { d.waitForSave(); }
    SECTION("another SAVE") // replaces neither
    {
        d.saveInBackground(third, [&](base::Result<void> r) { done.push_back(r ? 3 : -3); });
        CHECK(done == std::vector {1, 2});
        d.waitForSave();
        CHECK(done == std::vector {1, 2, 3});
        CHECK(d.bundle() == third);
        done.pop_back();
    }
    CHECK_FALSE(d.saving());
    CHECK(done == std::vector {1, 2});
    CHECK(fs::exists(first / "manifest.cbor"));
    CHECK(fs::exists(second / "manifest.cbor"));
}

TEST_CASE("document: a SAVE while a recovery copy is written waits for it without hurrying it", "[app][document]")
{
    const auto dir = scratch("save-over-autosave");
    app::Document d(config(dir));
    d.start(0);
    const RestLog log(dir);
    setTempo(d, 101);
    d.frame(0, true);
    double now = 300'000;
    d.frame(now, true);
    REQUIRE(d.snapshotPending());
    const bool written = GENERATE(false, true); // the copy is being made, or written already
    CAPTURE(written);
    const auto folder = d.dataDir() / "System" / "autosave"; // made when the writing starts
    for (int i = 0; written && i < 1000 && ! fs::exists(folder); ++i)
        d.frame(++now, true);
    CHECK(fs::exists(folder) == written);
    bool saved = false;
    d.saveInBackground(d.projectsDir() / "Song.sixteen", [&](base::Result<void> r) { saved = r.ok(); });
    for (int i = 0; i < 20'000 && d.saving(); ++i)
    {
        d.frame(++now, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(saved);
    CHECK_FALSE(d.bus().dirty());
    if (written)
        CHECK(log.last("autosave:") >= kWholeSaveRests);
    else
        CHECK(log.last("autosave:") == -1); // it never came to it
    CHECK(log.last("doc: save") >= kWholeSaveRests);
    CHECK_FALSE(fs::exists(d.autosaveCopy()));
}

TEST_CASE("document: damaged projects need a new destination after open and resume", "[app][document][project-io]")
{
    namespace store = services::store;
    const auto dir = scratch("recovery");
    const auto original = dir / "Projects" / "Set.sixteen";
    const auto copy = dir / "Projects" / "Saved.sixteen";
    auto p = model::newProject();
    p->settings.tempo = 139;
    p->scenes[1].name = "Bridge";
    p->scenes[2].name = "Verse";
    REQUIRE(store::saveBundle(*p, original));
    const auto source = (original / "scene-03.cbor").string();
    const auto damaged = store::cbor::encode(store::toCbor(p->scenes[1]));
    REQUIRE(base::os::writeFileSynced(source, damaged));
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.open(original));
        CHECK(d.recoveryWarning().find("scene 3") != std::string::npos);
        CHECK(d.bus().project().scenes[1].name == "Bridge");
        CHECK(d.bus().project().scenes[2].name.empty());
        CHECK(tempo(d) == 139);
        int hooks = 0;
        d.setBeforeSave([&](const fs::path&) { ++hooks; return base::Result<void> {}; });
        CHECK_FALSE(d.save());
        CHECK_FALSE(d.saveAs(original));
        bool blocked = false;
        d.saveInBackground({}, [&](base::Result<void> r) { blocked = ! r; });
        CHECK(blocked);
        CHECK(hooks == 0);
        setTempo(d, 123);
        d.shutdown();
    }
    app::Document d(config(dir));
    d.start(0);
    REQUIRE(d.bundle() == original);
    CHECK(tempo(d) == 123);
    CHECK_FALSE(d.recoveryWarning().empty());
    REQUIRE_FALSE(d.save());
    REQUIRE(d.saveAs(copy));
    CHECK(d.recoveryWarning().empty());
    setTempo(d, 120);
    REQUIRE(d.save());
    const auto saved = store::openBundle(copy);
    REQUIRE(saved);
    CHECK(saved->project->settings.tempo == 120);
    CHECK(saved->report.damaged == 0);
    const auto untouched = base::os::readFile(source);
    REQUIRE(untouched);
    CHECK(untouched.value() == damaged);
    REQUIRE(d.open(original));
    d.newProject();
    CHECK(d.recoveryWarning().empty());
}

TEST_CASE("document: a damaged autosave stays protected after a second restart", "[app][document][project-io]")
{
    namespace store = services::store;
    const auto dir = scratch("autosave-recovery");
    const auto original = dir / "Projects" / "Set.sixteen";
    auto p = model::newProject();
    p->scenes[1].name = "Keep this scene";
    REQUIRE(store::saveBundle(*p, original));
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.open(original));
        setTempo(d, 123);
        d.shutdown();
    }
    const auto copy = store::Autosave::newerThan(dir / "System/autosave", "Set", original);
    REQUIRE(copy);
    REQUIRE(fs::remove(*copy / "scene-02.cbor"));
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.bundle() == original);
        REQUIRE(tempo(d) == 123);
        REQUIRE(d.recoveryWarning().find("scene 2") != std::string::npos);
        REQUIRE_FALSE(d.save());
        setTempo(d, 135);
        d.shutdown(); // rewrites the autosave with valid checksums and a defaulted scene
    }
    app::Document resumed(config(dir));
    resumed.start(0);
    REQUIRE(tempo(resumed) == 135);
    CHECK(resumed.recoveryWarning().find("scene 2") != std::string::npos);
    CHECK_FALSE(resumed.save());
    const auto intact = store::openBundle(original);
    REQUIRE(intact);
    CHECK(intact->project->scenes[1].name == "Keep this scene");
    REQUIRE(resumed.saveAs(dir / "Projects" / "Recovered.sixteen"));
    CHECK(resumed.recoveryWarning().empty());
}

TEST_CASE("document: the next SAVE rewrites only clean chunks with migrated plug-in IDs", "[app][document][plugin-ids]")
{
    const auto dir = scratch("plugin-ids");
    fs::create_directories(dir / "Projects");
    const auto bundle = dir / "Projects" / "Old.sixteen";
    auto p = model::newProject();
    p->scenes[2].tracks[0].plugin.id = "com.hdslave.riptide";
    p->midiLearn.push_back({1, 74, "plugin", 0, "usb-b", 2, "com.hdslave.riptide", "17"});
    REQUIRE(services::store::saveBundle(*p, bundle));
    app::Document doc(config(dir, false));
    REQUIRE(doc.open(bundle));
    CHECK_FALSE(doc.bus().dirty());
    CHECK(doc.bus().dirtyChunks().scenes.to_ulong() == 4);
    CHECK(doc.bus().dirtyChunks().project);
    CHECK(doc.bus().project().scenes[2].tracks[0].plugin.id == "com.hdslave.mist");
    REQUIRE(doc.save());
    auto saved = services::store::openBundle(bundle);
    REQUIRE(saved);
    CHECK_FALSE(saved->report.migratedPluginIds);
    CHECK(saved->project->midiLearn[0].pluginId == "com.hdslave.mist");
    CHECK(saved->project->scenes[2].tracks[0].plugin.id == "com.hdslave.mist");
    doc.shutdown();
}

TEST_CASE("document: an older import's RETRIGGER SPEEDs are corrected when it opens and saved with the next SAVE",
          "[app][document][retrig]")
{
    const auto dir = scratch("old-retrigs");
    fs::create_directories(dir / "Projects");
    const auto bundle = dir / "Projects" / "Rolls.sixteen";
    interop_test::importedBy(17, interop_test::retrigStock(), bundle);
    const auto speed = [](const model::Project& p, std::size_t track) { return p.scenes[0].tracks[track].seq.retriggerSpeed; };
    const auto onDisk = [&](std::size_t track) {
        auto saved = services::store::openBundle(bundle);
        REQUIRE(saved);
        return speed(*saved->project, track);
    };
    REQUIRE(onDisk(0) == 2);
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.open(bundle));
        CHECK(speed(d.bus().project(), 0) == 5);
        CHECK_FALSE(d.bus().dirty()); // nothing for the player to save
        d.shutdown();
        CHECK(onDisk(0) == 2);
    }
    {
        app::Document d(config(dir)); // the start that resumes it
        d.start(0);
        REQUIRE(d.bundle() == bundle);
        CHECK(speed(d.bus().project(), 0) == 5);
        CHECK_FALSE(d.bus().dirty());
        // A speed that the older version had read, now chosen; not saved.
        d.bus().execute(std::make_unique<edit::SetParam>(ParamId::SeqRetriggerSpeed, base::Scope::ofTrack(base::SceneIndex(0), base::TrackIndex(1)), 0.0));
        REQUIRE(speed(d.bus().project(), 1) == 0);
        d.shutdown();
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(d.bus().dirty()); // the unsaved change is back
    CHECK(speed(d.bus().project(), 0) == 5);
    CHECK(speed(d.bus().project(), 1) == 0);
    REQUIRE(d.save());
    CHECK(onDisk(0) == 5);
    CHECK(onDisk(1) == 0);
    REQUIRE(d.open(bundle));
    CHECK(speed(d.bus().project(), 0) == 5);
    CHECK(speed(d.bus().project(), 1) == 0);
    CHECK(d.bus().dirtyChunks().scenes.none());
    d.shutdown();
}

TEST_CASE("document: a scene that the autosave copy cannot give whole comes back with its RETRIGGER correction",
          "[app][document][retrig]")
{
    const auto dir = scratch("old-retrigs-copy");
    fs::create_directories(dir / "Projects");
    const auto bundle = dir / "Projects" / "Rolls.sixteen";
    interop_test::importedBy(17, interop_test::retrigStock(), bundle);
    fs::path copy;
    {
        app::Document d(config(dir));
        d.start(0);
        REQUIRE(d.open(bundle));
        setTempo(d, 149);
        d.shutdown();
        copy = d.autosaveCopy();
    }
    {
        // As an earlier version left it: its speeds, no mark, and one scene that cannot be read.
        auto older = services::store::openBundle(copy);
        auto speeds = services::store::openBundle(bundle);
        REQUIRE((older && speeds));
        REQUIRE(older->project->origin.stockRetrigs != 0);
        older->project->origin.stockRetrigs = 0;
        older->project->scenes = speeds->project->scenes;
        REQUIRE(services::store::saveBundle(*older->project, copy));
        const auto chunk = copy / "scene-01.cbor";
        const auto size = fs::file_size(chunk);
        std::ofstream(chunk, std::ios::binary | std::ios::trunc) << std::string(size, '\xff');
    }
    app::Document d(config(dir));
    d.start(0);
    REQUIRE(d.bus().project().settings.tempo == 149); // restored
    for (std::size_t s : {0u, 7u})
        CHECK(d.bus().project().scenes[s].tracks[0].seq.retriggerSpeed == (s == 0 ? 5 : 4));
    CHECK(d.bus().project().origin.stockRetrigs == services::interop::sp16::kAllStockRetrigs);
    d.shutdown();
}
