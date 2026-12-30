// SAVE AS PACKAGE for DriftOS and OPEN, through the PROJECT source with real plug-ins: the package takes the plug-in and
// its settings as they are now, the other machine offers to install it, and the track plays it once it is installed.
// Also: the package beside the projects and on a stick, REPLACE, and what is refused.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/DriftPackage.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/screens/project/ProjectSource.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/scan/Scanner.h"
#include "HeldWorkers.h"
#include "StickPlatform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PackageRequest;
using gui::screens::PackageResult;
using gui::screens::ProjectEntry;
using gui::screens::ProjectSort;
using gui::screens::SaveTarget;
constexpr const char* kSynth = "test.synth.clap";
constexpr const char* kSynthLabel = "Synth (CLAP notes) 1.2.3-sp16.4";

// Not in the artifacts folder: a test container may not run what is there.
struct Scratch
{
    explicit Scratch(const std::string& name)
        : path(fs::path(base::os::tempDirectory()) / (name + "-" + std::to_string(base::os::processId())))
    {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator= (const Scratch&) = delete;
    const fs::path& dir() const { return path; }
    fs::path path;
};

// An SP-16: its data folder, its plug-ins, the open project and the PROJECT screens' source.
struct Machine
{
    explicit Machine(fs::path root, bool withSynth, const fs::path& pluginFolder = {}) : dir(std::move(root))
    {
        if (! pluginFolder.empty())
            plugins = pluginFolder;
        fs::create_directories(plugins);
        if (withSynth)
            fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", plugins / "Synth.clap");
        app::Document::Config config;
        config.dataDir = dir / "data";
        config.autosave = false;
        document = std::make_unique<app::Document>(config);
        (void) document->start(0);
        fs::create_directories(document->projectsDir());
        app::PluginHost::Options options;
        options.scan.probeExe = CLAP_PROBE_TOOL;
        options.scan.workDir = dir.string();
        options.searchPaths = {plugins.string()};
        options.installFolder = plugins.string();
        options.background = false;
        options.autosaveMs = 1u << 30;
        options.sessionFolder = (dir / "session").string();
        host = std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, document->bus(),
                                                 [this] { return document->sourceBundle(); }, options);
        host->attach(*document);
        context.bus = &document->bus();
        context.document = document.get();
        context.plugins = host.get();
        app::registerFrameArea(router, context);
        source = static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    }
    ~Machine() { host->detach(*document); }

    void makePlugin(int track, const std::string& id)
    {
        document->bus().execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {track}),
            static_cast<double>(model::TrackType::Plugin)));
        REQUIRE(domain::plugins::setTrackPlugin(document->bus(), 0, track, id, id));
        host->frame(1, 0, -1);
    }
    PackageResult package(PackageRequest request)
    {
        PackageResult out;
        source->saveDriftPackage(request, [&](PackageResult r) { out = std::move(r); });
        return out;
    }
    ProjectEntry listed(const std::string& name)
    {
        for (auto& e : source->list(ProjectSort::Name))
            if (e.name == name && e.foreign)
                return e;
        FAIL("not listed: " << name);
        return {};
    }
    std::string open(const std::string& name) // why not
    {
        std::string why = "nothing happened";
        source->open(listed(name), {}, [&](bool ok, std::string message, std::vector<std::string> missing) {
            why = ok && missing.empty() ? message : "failed: " + message;
        });
        return why;
    }

    fs::path dir, plugins = dir / "Plugins";
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine {2, 0, 44100.0};
    std::unique_ptr<app::Document> document;
    std::unique_ptr<app::PluginHost> host;
    app::AppContext context;
    app::UiRouter router;
    gui::screens::ProjectSource* source = nullptr;
};
} // namespace

TEST_CASE("DriftOS package: a project moves to another machine with its plug-in, which is installed when the player agrees",
          "[drift-package]")
{
    Scratch tmp {"app-drift-package"};
    std::string state;
    {
        Machine a(tmp.dir() / "A", true);
        a.makePlugin(2, kSynth);
        REQUIRE(a.host->tracks().live(0, 2));
        REQUIRE(a.host->tracks().node(0, 2)->instance().setValue(1, 0.25)); // not saved anywhere yet
        CHECK_FALSE(a.source->wouldReplaceDriftPackage(SaveTarget::SaveAs, "Set"));
        const auto saved = a.package({SaveTarget::SaveAs, "Set"});
        INFO(saved.message);
        REQUIRE(saved.saved);
        CHECK(saved.message == "Saved Set.driftos");
        CHECK(a.document->bundle().empty()); // the open project stays what it was
        state = a.document->bus().project().scenes[0].tracks[2].plugin.state;
        REQUIRE_FALSE(state.empty());

        // The same name again: only after the question.
        CHECK_FALSE(a.package({SaveTarget::SaveAs, "Set", true}).saved);
        CHECK(a.source->wouldReplaceDriftPackage(SaveTarget::SaveAs, "Set"));
        CHECK(a.package({SaveTarget::SaveAs, "Set", true}).saved);
        CHECK_FALSE(a.package({SaveTarget::SaveAs, "a:b"}).saved);
        fs::create_directories(tmp.dir() / "B" / "data" / "Projects");
        fs::copy_file(a.document->projectsDir() / "Set.driftos", tmp.dir() / "Set.driftos");
    }
    Machine b(tmp.dir() / "B", false);
    fs::copy_file(tmp.dir() / "Set.driftos", b.document->projectsDir() / "Set.driftos");
    CHECK(b.open("Set").empty());
    CHECK(b.document->bundle() == b.document->projectsDir() / "Set.sixteen");
    CHECK(b.document->bus().project().scenes[0].tracks[2].plugin.state == state);
    b.host->frame(1, 0, -1);
    CHECK_FALSE(b.host->tracks().live(0, 2));

    auto plugins = b.source->packagePlugins();
    CHECK(plugins.offered == std::vector<std::string> {kSynthLabel});
    CHECK(plugins.unknown == plugins.offered);
    CHECK(plugins.absent.empty());
    CHECK(plugins.other.empty());
    CHECK(fs::is_empty(b.plugins)); // nothing is installed by itself

    bool installed = false;
    std::string message;
    b.source->installPlugins([&](bool ok, std::string text) { installed = ok, message = std::move(text); });
    INFO(message);
    REQUIRE(installed);
    CHECK(message == "Installed Synth (CLAP notes)");
    CHECK(fs::is_regular_file(b.plugins / "Synth.clap"));
    b.host->frame(2, 0, -1);
    REQUIRE(b.host->tracks().live(0, 2));
    CHECK(b.host->tracks().node(0, 2)->instance().value(1) == Catch::Approx(0.25));
    plugins = b.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.other.empty()); // the same version

    REQUIRE(b.document->save()); // an ordinary project from here on
    CHECK(fs::exists(b.document->bundle() / "plugins" / plugin::clap::StateStore::fileNameOf(state)));
}

TEST_CASE("DriftOS package: a plug-in is installed on the stick that has the Plugins folder, or not at all",
          "[drift-package]")
{
    Scratch tmp {"app-drift-package-stick"};
    const auto stick = tmp.dir() / "usb1", emptied = tmp.dir() / "pulled";
    {
        Machine a(tmp.dir() / "A", true);
        a.makePlugin(2, kSynth);
        REQUIRE(a.package({SaveTarget::SaveAs, "Set"}).saved);
        fs::create_directories(tmp.dir() / "B" / "data" / "Projects");
        fs::copy_file(a.document->projectsDir() / "Set.driftos", tmp.dir() / "B" / "data" / "Projects" / "Set.driftos");
    }
    enum class Stick { In, OutBefore, OutDuring };
    const auto when = GENERATE(Stick::In, Stick::OutBefore, Stick::OutDuring);
    CAPTURE(static_cast<int>(when));
    Machine b(tmp.dir() / "B", false, stick / "Plugins");
    auto base = hal::createPlatform({{"data_root", (tmp.dir() / "root").string()}});
    REQUIRE(base.ok());
    StickPlatform platform(std::move(base.value()), {stick}, false);
    app::SampleHost samples(base::threads::ThreadMap {}, tmp.dir() / "B" / "data", [&] { return b.document->bundle(); });
    b.context.platform = &platform;
    b.context.samples = &samples; // file operations on its workers
    app::UiRouter router;
    app::registerFrameArea(router, b.context);
    auto& source = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    bool open = false;
    source.open(b.listed("Set"), {}, [&](bool ok, std::string, std::vector<std::string>) { open = ok; });
    samples.workers().drain();
    REQUIRE(open);
    bool there = true; // as the platform has it
    b.host->findInstallFolder = [&] { return there ? (stick / "Plugins").string() : std::string {}; };
    const auto pull = [&] { // its mount point stays, and what is written there is lost
        fs::rename(stick, emptied);
        fs::create_directories(stick / "Plugins");
        there = false;
    };
    if (when == Stick::OutBefore)
        pull();
    bool installed = false;
    std::string message = "nothing happened";
    {
        HeldWorkers held(samples.workers());
        source.installPlugins([&](bool ok, std::string text) { installed = ok, message = std::move(text); });
        if (when == Stick::OutDuring)
            pull();
    }
    samples.workers().drain();
    INFO(message);
    CHECK(installed == (when == Stick::In));
    CHECK(fs::exists(stick / "Plugins" / "Synth.clap") == (when == Stick::In));
    CHECK_FALSE(message.empty());
    CHECK(message != "nothing happened");
    if (when != Stick::In)
        CHECK(fs::is_empty(stick / "Plugins"));
}

TEST_CASE("DriftOS package: a plug-in that is not installed is named, and SAVE ANYWAY leaves it out", "[drift-package]")
{
    Scratch tmp {"app-drift-absent"};
    Machine a(tmp.dir() / "A", false);
    a.makePlugin(2, "not.here");
    auto saved = a.package({SaveTarget::SaveAs, "Set"});
    CHECK_FALSE(saved.saved);
    CHECK(saved.message.empty());
    CHECK(saved.missing == std::vector<std::string> {"not.here (plug-in)"});
    CHECK(a.source->list(ProjectSort::Name).empty());
    saved = a.package({SaveTarget::SaveAs, "Set", false, true});
    INFO(saved.message);
    REQUIRE(saved.saved);
    CHECK(saved.message == "Saved Set.driftos without what is missing");
    CHECK(a.open("Set").empty());
    const auto plugins = a.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.absent == std::vector<std::string> {"not.here"});
}

TEST_CASE("DriftOS package: another version of the plug-in stays", "[drift-package]")
{
    Scratch tmp {"app-drift-version"};
    Machine a(tmp.dir() / "A", true);
    a.makePlugin(2, kSynth);
    domain::driftPackage::Source source;
    source.plugins = {{kSynth, "Synth (CLAP notes)", "0.9", a.plugins / "Synth.clap"}};
    source.anyway = true;
    REQUIRE(domain::driftPackage::save(a.document->bus().project(), a.document->projectsDir() / "Old.driftos", source));
    CHECK(a.open("Old").empty());
    const auto plugins = a.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.other == std::vector<std::string> {std::string(kSynthLabel) + " (saved with 0.9)"});
}

TEST_CASE("DriftOS package: a file that is no package leaves the open project and the projects folder alone",
          "[drift-package]")
{
    Scratch tmp {"app-drift-bad"};
    Machine a(tmp.dir() / "A", false);
    a.document->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 91.0));
    std::ofstream(a.document->projectsDir() / "Bad.driftos") << "not a package";
    CHECK(a.open("Bad").starts_with("failed: "));
    CHECK(a.document->bus().project().settings.tempo == 91.0);
    CHECK(a.source->list(ProjectSort::Name).size() == 1); // the file itself
}

TEST_CASE("DriftOS package: one that is unpacked but not opened leaves no project behind", "[drift-package]")
{
    Scratch tmp {"app-drift-refused"};
    Machine a(tmp.dir() / "A", false);
    REQUIRE(a.package({SaveTarget::SaveAs, "Set"}).saved);
    int asked = 0;
    a.context.projectChangeBlocked = [&asked] { return std::string(asked++ == 0 ? "" : "A recording has started"); };
    CHECK(a.open("Set") == "failed: A recording has started");
    CHECK(asked == 2);
    CHECK_FALSE(fs::exists(a.document->projectsDir() / "Set.sixteen"));
    CHECK(fs::exists(a.document->projectsDir() / "Set.driftos"));
    a.context.projectChangeBlocked = {};
    CHECK(a.open("Set").empty());
    CHECK(fs::exists(a.document->projectsDir() / "Set.sixteen"));
}
#endif
