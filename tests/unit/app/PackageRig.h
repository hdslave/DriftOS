// An SP-16 for the tests of packages and of what goes into a project: its folders, its plug-ins, the open project and the
// PROJECT screens' source.
#pragma once

#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/scan/Scanner.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace packagerig
{
namespace fs = std::filesystem;
using gui::screens::PackageRequest;
using gui::screens::PackageResult;
using gui::screens::ProjectEntry;
using gui::screens::ProjectSort;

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
    // `installed`: test plug-ins (tests/fixtures/clap), by their file names without ".clap".
    explicit Machine(fs::path root, const std::vector<std::string>& installed, const fs::path& pluginFolder = {})
        : dir(std::move(root))
    {
        if (! pluginFolder.empty())
            plugins = pluginFolder;
        fs::create_directories(plugins);
        for (const auto& fixture : installed)
            fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / (fixture + ".clap"), plugins / (fixture + ".clap"),
                          fs::copy_options::skip_existing);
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
} // namespace packagerig
#endif
