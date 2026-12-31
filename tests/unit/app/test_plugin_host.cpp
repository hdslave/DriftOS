// app/PluginHost: the project's PLUGIN tracks become mounted plug-ins (the binary from a scan of the search path, the
// state from the bundle's plugins/ store); the engine's scene window decides which are live; a plug-in that is not
// installed stays unmounted; autosave writes a changed state and records its id in the project without an undo step;
// a track that is no longer a PLUGIN track is unmounted; a reopened project mounts the saved state. PLUGIN FX slots the
// same way (a type change away keeps the plug-in in the slot with its state of then; an undoable state remounts it),
// SELECT EFFECT PLUGIN and the effect panel's keys over the plug-in's page, and a slot's EDITOR (the fixture's /2
// screen: opened, rendered by the frame hook, its input, closed once no effect page shows it).
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/TrackShared.h"
#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "domain/Performer.h"
#include "domain/PluginState.h"
#include "domain/Render.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/PluginXy.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/screens/plugin/PluginView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/FixtureProbe.h"
#include "fixtures/clap/Sp16Conformance.h"

#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/scan/Scanner.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
constexpr int kTrack = 2;

std::unique_ptr<model::Project> withPlugin(const model::Project& from, int scene, int track, std::string id,
                                           std::string state = {})
{
    auto p = std::make_unique<model::Project>(from);
    auto& t = p->scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    t.type = model::TrackType::Plugin;
    t.plugin.id = std::move(id);
    t.plugin.state = std::move(state);
    return p;
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-host-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries; // outlives the engine (its queues may still hold plug-ins)
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        // Only the well-behaved fixture on the search path (the crash / hang fixtures sit next to it).
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    }
    ~Rig() { fs::remove_all(dir); }
    app::PluginHost::Options options(bool background = false) const
    {
        app::PluginHost::Options o;
        o.scan.probeExe = CLAP_PROBE_TOOL;
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = background;
        o.autosaveMs = 1u << 30; // save() by hand
        o.sessionFolder = (dir / "session").string();
        return o;
    }
    std::unique_ptr<app::PluginHost> host(bool background = false)
    {
        return std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; },
                                                 options(background));
    }
    const model::PluginInstrument& slot(int scene, int track) const
    {
        return bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    }
};
} // namespace

TEST_CASE("PluginHost: LV2 and CLAP select, mount and save through the same host")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "lv2:urn:hdslave:test:synth");
    p = withPlugin(*p, 0, kTrack + 1, "test.synth.clap");
    rig.bus.replaceProject(std::move(p));

    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.frame(1, 0, -1);
    REQUIRE(host.scanner() != nullptr);
    REQUIRE(host.tracks().live(0, kTrack));
    REQUIRE(host.tracks().live(0, kTrack + 1));
    auto& lv2 = host.tracks().node(0, kTrack)->instance();
    CHECK(lv2.info().name == "LV2 MIDI Tone");
    REQUIRE(lv2.setValue(2, 0.7));
    REQUIRE(host.saveFor(rig.bundle));
    CHECK_FALSE(rig.slot(0, kTrack).state.empty());
}

TEST_CASE("PluginHost: background save preserves a valid bundle state when the session file is damaged",
          "[plugin][state]")
{
    Rig rig;
    app::Document document({.dataDir = rig.dir, .resume = false, .autosave = false});
    auto options = rig.options();
    const plugin::clap::StateStore session(options.sessionFolder);
    const plugin::clap::StateStore saved((rig.bundle / "plugins").string());
    const std::string_view good = "known good state";
    const auto bytes = std::as_bytes(std::span(good.data(), good.size()));
    const auto id = session.put(bytes);
    REQUIRE(id);
    document.bus().replaceProject(withPlugin(document.bus().project(), 2, kTrack, "test.synth.clap", id.value()));
    REQUIRE(document.saveAs(rig.bundle));
    REQUIRE(saved.put(bytes));
    REQUIRE(plugin::clap::writeFileAtomically(session.pathOf(id.value()), {}));

    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, document.bus(),
                         [&] { return document.bundle(); }, std::move(options));
    host.attach(document);
    bool savedOk = false;
    document.saveInBackground({}, [&](base::Result<void> r) { savedOk = r.ok(); });
    document.waitForSave();
    CHECK(savedOk);
    CHECK(saved.get(id.value()).ok());
    host.detach(document);
}

TEST_CASE("PluginHost: the shared documentation tree stays out of both plug-in scans", "[plugin][scan]")
{
    Rig rig;
    const auto plugins = rig.dir / "Plugins";
    const auto docs = rig.dir / "PluginDocs";
    const auto misplaced = docs / "Test-docs";
    fs::create_directories(plugins);
    fs::create_directories(misplaced);
    fs::rename(rig.clapDir / "synth.clap", plugins / "synth.clap");
    fs::copy_file(plugins / "synth.clap", misplaced / "unlisted.clap");
    fs::copy(LV2_FIXTURE_DIR, plugins / "instrument.lv2", fs::copy_options::recursive);
    fs::copy(LV2_FIXTURE_DIR, misplaced / "unlisted.lv2", fs::copy_options::recursive);
    fs::create_directory_symlink(misplaced, rig.dir / "docs-alias");

    auto options = rig.options();
    options.scan.documentationFolder = docs;
    // Additional search paths can include the stick root or point into its documentation.
    options.searchPaths = {plugins.string(), rig.dir.string(), misplaced.string(), (rig.dir / "docs-alias").string()};
    options.lv2Paths = options.searchPaths;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.requestScan();
    REQUIRE(host.scanner() != nullptr);
    REQUIRE(host.scanner()->files().size() == 2);
    REQUIRE(host.scanner()->find(fs::canonical(plugins / "synth.clap").string()) != nullptr);
    REQUIRE(host.scanner()->find(fs::canonical(plugins / "instrument.lv2").string()) != nullptr);
    CHECK(host.scanner()->probesRun() == 1);
    CHECK(host.scanner()->plugin("test.synth.clap") != nullptr);
    CHECK(host.scanner()->plugin("lv2:urn:hdslave:test:synth") != nullptr);
}

TEST_CASE("PluginHost: a stick's plug-ins beside a shared folder without any", "[plugin][scan]")
{
    Rig rig;
    const auto root = fs::canonical(rig.dir);
    const auto shared = root / "sp16boot" / "Plugins", stick = root / "stick", onStick = stick / "Plugins";
    fs::create_directories(shared);
    fs::create_directories(onStick);
    fs::rename(rig.clapDir / "synth.clap", onStick / "synth.clap");
    fs::copy(LV2_FIXTURE_DIR, onStick / "instrument.lv2", fs::copy_options::recursive);
    const auto open = [&]
    {
        auto options = rig.options();
        options.searchPaths = {shared.string(), onStick.string(), (root / "no stick" / "Plugins").string()};
        options.lv2Paths = options.searchPaths;
        return std::make_unique<app::PluginHost>(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                                                 [&] { return rig.bundle; }, std::move(options));
    };

    SECTION("they are found, and USB STOP can tell when one is loaded")
    {
        auto host = open();
        CHECK_FALSE(host->loadedFrom(stick)); // no scan yet
        host->scanAtBoot();
        std::string where;
        REQUIRE(host->scanner()->plugin("test.synth.clap", &where) != nullptr);
        CHECK(where == (onStick / "synth.clap").string());
        REQUIRE(host->scanner()->plugin("lv2:urn:hdslave:test:synth") != nullptr);
        CHECK_FALSE(host->loadedFrom(stick)); // the check runs in a program of its own

        rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "lv2:urn:hdslave:test:synth"));
        host->frame(1, 0, -1);
        REQUIRE(host->tracks().live(0, kTrack));
        CHECK(host->loadedFrom(stick));
        CHECK_FALSE(host->loadedFrom(shared.parent_path()));
        rig.bus.replaceProject(std::make_unique<model::Project>());
        host->frame(2, 0, -1);
        CHECK_FALSE(host->loadedFrom(stick));

        rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap"));
        host->frame(3, 0, -1);
        REQUIRE(host->tracks().live(0, kTrack));
        CHECK(host->loadedFrom(stick));
        CHECK_FALSE(host->loadedFrom(root / "sti")); // a folder, not the start of a name
        rig.bus.replaceProject(std::make_unique<model::Project>());
        host->frame(4, 0, -1);
        CHECK(host->loadedFrom(stick)); // a CLAP binary stays loaded
    }
    SECTION("the shared folder's copy comes first")
    {
        fs::copy_file(onStick / "synth.clap", shared / "synth.clap");
        auto host = open();
        host->scanAtBoot();
        std::string where;
        REQUIRE(host->scanner()->plugin("test.synth.clap", &where) != nullptr);
        CHECK(where == (shared / "synth.clap").string());
    }
    SECTION("the stick went after an earlier start")
    {
        fs::rename(stick, root / "pulled");
        auto host = open();
        host->scanAtBoot();
        CHECK(host->scanner()->files().empty());
        rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap"));
        host->frame(1, 0, -1);
        CHECK_FALSE(host->tracks().live(0, kTrack));
        CHECK(host->lastError() == "The plug-in is not installed");
        CHECK(rig.slot(0, kTrack).id == "test.synth.clap"); // the project keeps it for the next start with the stick
    }
}

TEST_CASE("PluginHost: new assignments respect DSP headroom and an occupied slot can be reused at the limit")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap");
    auto& fx3 = p->scenes[2].tracks[kTrack].insertFx[2];
    fx3.type = model::EffectType::Plugin;
    fx3.plugin.id = "test.stereo";
    rig.bus.replaceProject(std::move(p));
    float load = 0.79f;
    auto options = rig.options();
    options.maxActive = 1;
    options.dspCeiling = 0.8f;
    options.audioLoad = [&] { return load; };
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    CHECK_FALSE(host.checkSelection(0, false));
    CHECK(host.checkSelection(0, true));
    CHECK(host.checkSelection(1, false));
    CHECK_FALSE(host.checkSelection(2, false)); // a saved FX3 assignment counts before it is live
    load = 0.8f;
    CHECK_FALSE(host.checkSelection(0, true));
    CHECK_FALSE(host.checkSelection(1, false));
    host.frame(1, 0, -1);
    CHECK(host.tracks().live(0, kTrack)); // recall still works while the DSP budget is reached
}

TEST_CASE("PluginHost: one edit bringing instruments into the playing and the queued scene counts both")
{
    Rig rig;
    auto options = rig.options();
    options.maxActive = 1;
    app::PluginHost host(
        rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; }, std::move(options));
    const auto edit = [&]
    {
        auto g = std::make_unique<edit::CommandGroup>("PASTE SCENE");
        for (int s : {0, 1})
        {
            auto t =
                std::make_unique<model::Track>(rig.bus.project().scenes[static_cast<std::size_t>(s)].tracks[kTrack]);
            t->type = model::TrackType::Plugin;
            t->plugin.id = "test.synth.clap";
            g->add(std::make_unique<edit::Exchange<model::Track>>(
                "TRACK", edit::trackSlot(base::SceneIndex {s}, base::TrackIndex {kTrack}), std::move(t), true));
        }
        return rig.bus.execute(std::move(g));
    };
    std::vector<std::string> said; // the host's notices: an edit made with no view to say why it was refused
    host.setNotice([&](const std::string& text) { said.push_back(text); });
    host.requestScan();
    host.frame(1, 0, 1); // scene 1 queued: both would be live at once
    REQUIRE(host.scanned());
    CHECK_FALSE(edit());
    CHECK(host.lastError() == "Active plug-in limit reached");
    CHECK(said == std::vector<std::string> {"Active plug-in limit reached"});
    CHECK(rig.slot(0, kTrack).id.empty());
    host.frame(2, 0, -1); // one at a time
    const bool done = edit();
    INFO(host.lastError());
    CHECK(done);
    CHECK(said.size() == 1);
}

TEST_CASE("PluginHost: a project whose PLUGIN tracks are all frozen scans for their instruments, for an Unfreeze")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap");
    p->scenes[0].tracks[kTrack].plugin.frozen = model::FrozenLoop {};
    rig.bus.replaceProject(std::move(p));
    auto host = rig.host(true);
    for (std::uint32_t i = 1; i < 1000 && ! host->scanned(); ++i)
    {
        host->frame(i, 0, -1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(host->scanned());
}

TEST_CASE("PluginHost: Freeze of an instrument that could not be loaded says so, rather than to wait for it")
{
    Rig rig;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "no.such.plugin"));
    auto host = rig.host();
    host->frame(1, 0, -1);
    const auto state = host->freezeState(0, kTrack);
    REQUIRE_FALSE(state);
    CHECK(state.error().message == "The instrument could not be loaded");
}

TEST_CASE("PluginHost: SELECT PLUGIN counts an outgoing instrument until it detaches")
{
    constexpr auto kSynth = "lv2:urn:hdslave:test:synth";
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, kSynth);
    rig.bus.replaceProject(withPlugin(*p, 1, kTrack, ""));
    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    options.maxActive = 1;
    app::PluginHost host(
        rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; }, std::move(options));
    host.frame(1, 0, -1);
    auto* outgoing = host.tracks().node(0, kTrack);
    REQUIRE(outgoing != nullptr);

    const engine::BlockContext block{};
    std::array<float, engine::kBlockFrames> left{}, right{};
    bool started;
    {
        base::rt::ScopedRealtimeThread audio;
        engine::notes::NoteEvent note{};
        note.kind = engine::notes::NoteKind::On;
        note.key = 60;
        note.velocity = 100;
        outgoing->instance().pushNote(note);
        started = outgoing->instance().process(block, nullptr, nullptr, left.data(), right.data());
    }
    REQUIRE(started);
    host.frame(2, 1, -1);
    REQUIRE_FALSE(host.tracks().live(0, kTrack));
    REQUIRE(host.tracks().node(0, kTrack) == outgoing);
    REQUIRE(outgoing->instance().processingNow());

    app::AppContext context;
    context.bus = &rig.bus;
    context.plugins = &host;
    app::UiRouter router;
    app::track::Shared shared(context);
    app::track::registerPlugins(router, shared);
    const auto* picker = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    REQUIRE(picker != nullptr);
    const auto choice = std::find_if(picker->plugins.begin(), picker->plugins.end(),
                                     [&](const auto& plugin) { return plugin.id == kSynth; });
    REQUIRE(choice != picker->plugins.end());
    const auto index = static_cast<int>(choice - picker->plugins.begin());
    CHECK_FALSE(router.command({"plugin.select", 1, kTrack, index}));
    CHECK(rig.slot(1, kTrack).id.empty());

    host.frame(2100, 1, -1); // tail window expired, the audio thread can finish detaching
    {
        base::rt::ScopedRealtimeThread audio;
        outgoing->instance().process(block, nullptr, nullptr, left.data(), right.data());
    }
    host.frame(2101, 1, -1);
    REQUIRE(host.tracks().node(0, kTrack) == nullptr);
    REQUIRE(router.command({"plugin.select", 1, kTrack, index}));
    host.frame(2102, 1, -1);
    CHECK(host.tracks().live(1, kTrack));
}

TEST_CASE("PluginHost: PLUGIN tracks are mounted from the project; states autosave into the bundle")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap");
    p = withPlugin(*p, 5, kTrack, "test.synth.clap");
    p = withPlugin(*p, 1, kTrack + 1, "no.such.plugin");
    rig.bus.replaceProject(std::move(p));

    std::string saved;
    {
        auto host = rig.host();
        std::uint32_t now = 0;
        host->frame(now, 0, -1);
        CHECK(host->scanned());
        auto& tracks = host->tracks();
        CHECK(tracks.live(0, kTrack));
        CHECK(tracks.mounted(5, kTrack));
        CHECK_FALSE(tracks.live(5, kTrack)); // not in the scene window
        CHECK_FALSE(tracks.mounted(1, kTrack + 1));
        CHECK_FALSE(host->lastError().empty());
        rig.engine.engine().processBlock();
        CHECK(rig.engine.engine().instrument(0, kTrack) == tracks.node(0, kTrack));

        host->frame(now += 16, 0, 5); // scene 6 queued: ready before the switch
        CHECK(tracks.live(5, kTrack));

        // Nothing changed: nothing written, the project untouched.
        CHECK(host->save() == 0);
        CHECK(rig.slot(0, kTrack).state.empty());
        // An edit of the plug-in: its state is written once and its id recorded, without an undo step.
        auto* node = tracks.node(0, kTrack);
        REQUIRE(node != nullptr);
        REQUIRE(node->instance().setValue(1, 0.5));
        rig.engine.engine().processBlock();
        CHECK(host->save() >= 1);
        saved = rig.slot(0, kTrack).state;
        CHECK(saved.rfind("sha256:", 0) == 0);
        CHECK(fs::is_regular_file(plugin::clap::StateStore((rig.dir / "session").string()).pathOf(saved)));
        CHECK_FALSE(fs::exists(rig.bundle / "plugins")); // the bundle gets states from a SAVE only
        CHECK_FALSE(rig.bus.canUndo());
        CHECK(rig.bus.dirty());
        host->frame(now += 16, 0, 5);
        CHECK(tracks.node(0, kTrack) == node); // its own write is not a reason to mount again

        // The track becomes a SAMPLE track: unmounted.
        auto q = std::make_unique<model::Project>(rig.bus.project());
        q->scenes[5].tracks[kTrack].type = model::TrackType::Sample;
        const auto keep = q->scenes[0].tracks[kTrack];
        rig.bus.replaceProject(std::move(q));
        host->frame(now += 16, 0, -1);
        CHECK_FALSE(tracks.mounted(5, kTrack));
        CHECK(tracks.mounted(0, kTrack));
        CHECK(rig.slot(0, kTrack) == keep.plugin);
        for (int k = 0; k < 8 && tracks.busy(); ++k)
        {
            rig.engine.engine().processBlock();
            host->frame(now += 3000, 0, -1);
        }
    }
    rig.engine.engine().processBlock();
    rig.engine.bridge().collect();

    // Reopened: the saved state comes back from the bundle.
    rig.bus.replaceProject(withPlugin(model::Project {}, 0, kTrack, "test.synth.clap", saved));
    auto host = rig.host();
    host->frame(0, 0, -1);
    REQUIRE(host->tracks().mounted(0, kTrack));
    CHECK(host->tracks().ref(0, kTrack)->stateFile == saved);
    CHECK(host->tracks().lastError().empty());
}

TEST_CASE("PluginHost: a track exchange moves the mounted plug-in with its track; nothing mounts again",
          "[track-exchange]")
{
    Rig rig;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap"));
    rig.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { rig.engine.sync().apply(c, p); });
    auto host = rig.host();
    const int hook = rig.engine.sync().addExchangeHook([&](int s, int a, int b) { host->exchange(s, a, b); });
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    auto& tracks = host->tracks();
    auto* node = tracks.node(0, kTrack);
    REQUIRE(node != nullptr);
    rig.engine.engine().processBlock();
    REQUIRE(rig.engine.engine().instrument(0, kTrack) == node);

    constexpr int kOther = kTrack + 3;
    auto swap = domain::scenes::exchangeTracks(rig.bus.project(), 0, kTrack, kOther);
    REQUIRE(swap != nullptr);
    rig.bus.execute(std::move(swap));
    rig.engine.engine().processBlock();
    host->frame(now += 16, 0, -1);
    CHECK(tracks.node(0, kOther) == node); // the same instance: not mounted again
    CHECK(tracks.live(0, kOther));
    CHECK_FALSE(tracks.mounted(0, kTrack));
    CHECK(rig.engine.engine().instrument(0, kOther) == node);
    CHECK(rig.engine.engine().instrument(0, kTrack) == nullptr);

    REQUIRE(rig.bus.undo());
    rig.engine.engine().processBlock();
    host->frame(now += 16, 0, -1);
    CHECK(tracks.node(0, kTrack) == node);
    CHECK(rig.engine.engine().instrument(0, kTrack) == node);
    rig.engine.sync().removeExchangeHook(hook);
}

TEST_CASE("PluginHost: both pickers reuse the completed boot scan with the search folder offline", "[plugin][scan]")
{
    Rig rig;
    fs::copy(LV2_FIXTURE_DIR, rig.clapDir / "test.lv2", fs::copy_options::recursive);
    auto options = rig.options(true); // ordinary requests would use a worker
    options.lv2Paths = options.searchPaths;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.scanAtBoot();
    REQUIRE(host.scanned());
    REQUIRE_FALSE(host.scanning());
    REQUIRE(host.scanGeneration() == 1);
    fs::rename(rig.clapDir, rig.dir / "offline");

    app::AppContext context;
    context.bus = &rig.bus;
    context.plugins = &host;
    app::UiRouter router;
    app::track::Shared shared(context);
    app::track::registerPlugins(router, shared);
    app::track::registerEffects(router, shared);
    for (int i = 0; i < 2; ++i)
    {
        REQUIRE(router.command({"plugin.scan"}));
        const auto* instruments = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
        REQUIRE(instruments != nullptr);
        CHECK_FALSE(instruments->scanning);
        CHECK(std::ranges::any_of(instruments->plugins,
                                  [](auto p) { return p.id == "test.synth.clap" && p.version == "1.2.3-sp16.4"; }));
        CHECK(std::ranges::any_of(instruments->plugins,
                                  [](auto p) { return p.id == "test.synth.midi" && p.version.empty(); }));
        const auto* effects = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
        REQUIRE(effects != nullptr);
        CHECK_FALSE(effects->scanning);
        CHECK(std::ranges::any_of(effects->plugins, [](auto p) {
            return p.id == "lv2:urn:hdslave:test:gain" && p.version == "2.4" && p.format == "LV2";
        }));
        host.frame(16, 0, -1);
        CHECK_FALSE(host.scanning());
        CHECK(host.scanGeneration() == 1);
    }
}

TEST_CASE("PluginHost: project resume mounts the saved instrument from the boot scan", "[plugin][scan]")
{
    Rig rig;
    const app::Document::Config config{.dataDir = rig.dir, .autosave = false};
    {
        app::Document original(config);
        original.start(0);
        original.bus().replaceProject(withPlugin(original.bus().project(), 0, kTrack, "test.synth.clap"));
        REQUIRE(original.saveAs(original.projectsDir() / "Song.sixteen"));
        original.shutdown();
    }
    app::Document resumed(config);
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, resumed.bus(),
                         [&] { return resumed.bundle(); }, rig.options(true));
    host.scanAtBoot();
    REQUIRE(host.scanned());
    resumed.start(0);
    host.attach(resumed);
    host.frame(16, 0, -1);
    CHECK(host.tracks().live(0, kTrack));
    CHECK_FALSE(host.scanning());
    CHECK(host.scanGeneration() == 1);
    host.detach(resumed);
}

TEST_CASE("PluginHost: boot reuses an unchanged cache and drops removed plug-ins", "[plugin][scan]")
{
    Rig rig;
    const auto cache = rig.dir / "plugin-scan.cache";
    auto options = rig.options(true);
    options.scan.cacheFile = cache.string();
    const auto boot = [&] {
        auto host = std::make_unique<app::PluginHost>(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                                                      [&] { return rig.bundle; }, options);
        host->scanAtBoot();
        REQUIRE(host->scanned());
        return host;
    };
    REQUIRE(boot()->scanner()->probesRun() == 1);
    REQUIRE(fs::exists(cache));
    fs::last_write_time(cache, fs::last_write_time(cache) - std::chrono::hours(1));
    const auto stamp = fs::last_write_time(cache);
    {
        const auto host = boot();
        CHECK(host->scanner()->probesRun() == 0);
        CHECK(host->scanner()->plugin("test.synth.clap") != nullptr);
        CHECK(fs::last_write_time(cache) == stamp);
    }
    const auto binary = rig.clapDir / "synth.clap";
    fs::last_write_time(binary, fs::last_write_time(binary) + std::chrono::seconds(5));
    CHECK(boot()->scanner()->probesRun() == 1);
    CHECK(boot()->scanner()->probesRun() == 0);
    fs::remove(binary);
    const auto empty = boot();
    CHECK(empty->scanner()->files().empty());
    empty->requestScan();
    CHECK_FALSE(empty->scanning());
    CHECK(empty->scanGeneration() == 1);
    plugin::scan::Scanner saved(options.scan);
    REQUIRE(saved.loadCache());
    CHECK(saved.files().empty());
}

TEST_CASE("PluginHost: the scan runs in the background; slots wait for it")
{
    Rig rig;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap"));
    auto host = rig.host(true);
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    for (int k = 0; k < 1000 && ! host->scanned(); ++k)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        host->frame(now += 10, 0, -1);
    }
    REQUIRE(host->scanned());
    CHECK(host->tracks().live(0, kTrack));
}
TEST_CASE("PluginHost: SELECT PLUGIN lists the scanned instruments; a choice mounts it on the track")
{
    Rig rig;
    auto host = rig.host(); // scans synchronously here, so any scan request is immediately visible
    app::AppContext ctx;
    ctx.plugins = host.get();
    app::GuiHost gui(rig.bus, &rig.engine, {}, {}, ctx);
    auto& shell = gui.shell();
    auto& router = gui.router();

    REQUIRE(shell.open("track.menu"));
    shell.values().set("track.type", shell.state().trackScope(), static_cast<float>(model::TrackType::Plugin));
    REQUIRE(rig.bus.project().scenes[0].tracks[0].type == model::TrackType::Plugin);
    gui::DrawList dl;
    shell.frame(dl, 1000.0);
    host->frame(1000, 0, -1);
    CHECK(std::ranges::any_of(dl.commands(), [&](const auto& c) {
        return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "PLUGIN : NONE";
    }));
    CHECK_FALSE(host->scanned()); // just showing the empty PLUGIN track never starts a scan
    CHECK_FALSE(host->tracks().mounted(0, 0));

    REQUIRE(shell.open("plugin.select"));
    REQUIRE(host->scanned()); // opening the picker starts the scan
    const auto* view = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    REQUIRE(view != nullptr);
    REQUIRE(view->plugins.size() >= 2); // the fixture's instruments, A→Z
    for (std::size_t i = 1; i < view->plugins.size(); ++i)
    {
        auto lower = [](std::string_view v) {
            std::string t(v);
            for (auto& c : t)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return t;
        };
        CHECK(lower(view->plugins[i - 1].name) <= lower(view->plugins[i].name)); // A→Z without case
    }
    CHECK(view->current == -1);
    CHECK(view->currentName.empty());
    int synth = -1;
    for (std::size_t i = 0; i < view->plugins.size(); ++i)
        if (view->plugins[i].id == "test.synth.clap")
            synth = static_cast<int>(i);
    REQUIRE(synth >= 0);
    // What the plug-in says it is: the first line of it.
    CHECK(view->plugins[static_cast<std::size_t>(synth)].description == "A test synth with CLAP notes");
    // Its category, from the tags it declares.
    const auto category = [&](std::string_view id) {
        const auto at = std::ranges::find(view->plugins, id, &gui::popups::PluginChoice::id);
        REQUIRE(at != view->plugins.end());
        return at->category;
    };
    CHECK(category("test.synth.clap") == gui::PluginCategory::Other);
    CHECK(category("test.live.clap") == gui::PluginCategory::SynthFx);

    // SELECT PLUGIN on the empty track is one undo step, and the host mounts it.
    REQUIRE(router.command({"plugin.select", 0, 0, synth}));
    CHECK(rig.slot(0, 0).id == "test.synth.clap");
    CHECK(rig.slot(0, 0).name == "Synth (CLAP notes)");
    view = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    CHECK(view->current == synth);
    CHECK(view->currentName == "Synth (CLAP notes)");
    host->frame(16, 0, -1);
    CHECK(host->tracks().mounted(0, 0));

    gui::UiState state;
    app::fillUiState(state, rig.bus.project(), nullptr);
    CHECK(state.tracks[0].pluginName == "Synth (CLAP notes)");

    auto legacy = std::make_unique<model::Project>(rig.bus.project());
    legacy->scenes[0].tracks[0].plugin.name.clear();
    app::fillUiState(state, *legacy, nullptr);
    CHECK(state.tracks[0].pluginName == "test.synth.clap");
    app::fillUiState(state, *legacy, nullptr, nullptr, host->scanner());
    CHECK(state.tracks[0].pluginName == "Synth (CLAP notes)");

    REQUIRE(router.command({"plugin.select", 0, 0, -1})); // NONE
    CHECK(rig.slot(0, 0).id.empty());
    host->frame(32, 0, -1);
    CHECK_FALSE(host->tracks().mounted(0, 0));
    app::fillUiState(state, rig.bus.project(), nullptr, nullptr, host->scanner());
    CHECK(state.tracks[0].pluginName.empty());
    REQUIRE(rig.bus.undo());
    CHECK(rig.slot(0, 0).id == "test.synth.clap");
    CHECK_FALSE(router.command({"plugin.select", 0, 0, 99}));
}

namespace
{
// PLUGIN FX slots: the effect fixture next to the instrument.
struct FxRig : Rig
{
    FxRig() { fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap"); }
    const model::EffectSlot& fx(int slot, int scene, int track = kTrack) const
    {
        return domain::fxSlotOf(bus.project(), slot, scene, track);
    }
    // The current scene's FX settings into the engine (what EngineSync installs on an edit), then one block.
    void block()
    {
        REQUIRE(engine.bridge().install(engine::bridge::InstallKind::Scene, 0, 0,
                                        engine::scene::buildSceneImage(bus.project(), 0, engine.engine().fx())));
        for (int k = 0; k < 4; ++k)
            engine.engine().processBlock();
    }
};

std::unique_ptr<model::Project> withFxPlugin(const model::Project& from, int slot, int scene, int track, std::string id,
                                             std::string state = {})
{
    auto p = std::make_unique<model::Project>(from);
    auto& s = const_cast<model::EffectSlot&>(domain::fxSlotOf(*p, slot, scene, track));
    s.type = model::EffectType::Plugin;
    s.params[5] = 1.0;
    s.plugin.id = std::move(id);
    s.plugin.state = std::move(state);
    return p;
}
} // namespace

TEST_CASE("PluginHost: remembered track and FX plug-ins need DSP admission when reactivated")
{
    FxRig rig;
    constexpr auto kGain = "lv2:urn:hdslave:test:gain";
    auto p = withPlugin(rig.bus.project(), 0, kTrack + 1, "test.synth.clap");
    p = withPlugin(*p, 0, kTrack, "lv2:urn:hdslave:test:synth");
    p = withFxPlugin(*p, 0, 0, kTrack, kGain);
    p->scenes[0].tracks[kTrack].type = model::TrackType::Sample;
    const_cast<model::EffectSlot&>(domain::fxSlotOf(*p, 0, 0, kTrack)).type = model::EffectType::Off;
    rig.bus.replaceProject(std::move(p));

    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    options.maxActive = 1;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    app::AppContext context;
    context.plugins = &host;
    app::GuiHost gui(rig.bus, &rig.engine, {}, {}, context);
    auto& router = gui.router();
    auto& values = gui.shell().values();
    host.frame(1, 0, -1);
    REQUIRE(host.tracks().live(0, kTrack + 1));
    const auto* grid = static_cast<const gui::popups::FxSelectView*>(router.view("fx.select"));
    REQUIRE(grid != nullptr);
    const auto pluginType = std::find_if(grid->insert.begin(), grid->insert.end(), [](auto c) { return c.picker; });
    REQUIRE(pluginType != grid->insert.end());
    const auto typeIndex = static_cast<int>(pluginType - grid->insert.begin());
    const auto* picker = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(picker != nullptr);
    const auto gain = std::find_if(picker->plugins.begin(), picker->plugins.end(), [&](auto c) { return c.id == kGain; });
    REQUIRE(gain != picker->plugins.end());
    const auto gainIndex = static_cast<int>(gain - picker->plugins.begin());
    const auto plug = static_cast<float>(model::TrackType::Plugin);
    const auto sample = static_cast<float>(model::TrackType::Sample);

    CHECK_FALSE(router.command({"fx.select", 0, kTrack, typeIndex}));
    CHECK_FALSE(router.command({"fx.pluginSelect", 0, kTrack, gainIndex}));
    values.set("track.type", kTrack, plug);
    CHECK(values.get("track.type", kTrack) == sample);
    CHECK(rig.fx(0, 0).type == model::EffectType::Off);
    CHECK(rig.fx(0, 0).plugin.id == kGain);
    CHECK_FALSE(rig.bus.canUndo());

    values.set("track.type", kTrack + 1, sample);
    for (std::uint32_t frame = 2; frame < 6; ++frame)
    {
        host.frame(frame, 0, -1);
        rig.engine.engine().processBlock();
    }
    REQUIRE(host.checkSelection(0, false));

    SECTION("TRACK TYPE restores the remembered instrument")
    {
        values.set("track.type", kTrack, plug);
        CHECK(values.get("track.type", kTrack) == plug);
        host.frame(16, 0, -1);
        CHECK(host.tracks().live(0, kTrack));
    }
    SECTION("SELECT EFFECT PLUGIN restores the same remembered effect")
    {
        REQUIRE(router.command({"fx.pluginSelect", 0, kTrack, gainIndex}));
        CHECK(rig.fx(0, 0).type == model::EffectType::Plugin);
        host.frame(16, 0, -1);
        CHECK(host.fx().live(0, engine::fxbank::insertSlot(kTrack, 0)));
    }
}

TEST_CASE("PluginHost: SAVE and RENDER capture a Worker response before the next UI frame", "[serial]")
{
    FxRig rig;
    constexpr auto kGain = "lv2:urn:hdslave:test:gain";
    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, kTrack, kGain));
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.frame(1, 0, -1);
    auto* node = host.fx().node(0, engine::fxbank::insertSlot(kTrack, 0));
    REQUIRE(node != nullptr);
    auto& inst = node->instance();
    REQUIRE(inst.setValue(4, 0.8));

    engine::BlockContext context{};
    std::array<float, engine::kBlockFrames> in, left{}, right{};
    in.fill(0.5f);
    const auto run = [&] {
        base::rt::ScopedRealtimeThread audio;
        return inst.process(context, in.data(), in.data(), left.data(), right.data());
    };
    REQUIRE(run());
    REQUIRE(left[0] == Catch::Approx(0.4));
    REQUIRE(host.saveFor(rig.bundle));
    const auto before = rig.fx(0, 0).plugin.state;
    REQUIRE_FALSE(before.empty());
    REQUIRE_FALSE(inst.stateDirty());

    const auto due = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    do
    {
        REQUIRE(run());
        if (left[0] == Catch::Approx(0.8))
            break;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    } while (std::chrono::steady_clock::now() < due);
    REQUIRE(left[0] == Catch::Approx(0.8));
    REQUIRE_FALSE(inst.stateDirty()); // the Worker response is still waiting for Instance::idle()

    SECTION("SAVE stores the new state")
    {
        REQUIRE(host.saveFor(rig.bundle));
        CHECK(rig.fx(0, 0).plugin.state != before);
    }
    SECTION("RENDER takes the fresh bytes without recording a project edit")
    {
        auto copy = std::make_unique<model::Project>(rig.bus.project());
        const auto snapshot = host.forRender(*copy);
        const auto& after = domain::fxSlotOf(*copy, 0, 0, kTrack).plugin.state;
        REQUIRE(after != before);
        REQUIRE(snapshot.state(after));
        CHECK(rig.fx(0, 0).plugin.state == before);
    }
}

TEST_CASE("PluginHost: SAVE reports a rejected LV2 snapshot and retains the previous reference")
{
    FxRig rig;
    const bool effect = GENERATE(false, true);
    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    const auto* id = effect ? "lv2:urn:hdslave:test:gain" : "lv2:urn:hdslave:test:synth-state";
    auto p = effect ? withFxPlugin(rig.bus.project(), 0, 0, kTrack, id)
                    : withPlugin(rig.bus.project(), 0, kTrack, id);
    rig.bus.replaceProject(std::move(p));
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.frame(1, 0, -1);
    auto* fx = host.fx().node(0, engine::fxbank::insertSlot(kTrack, 0));
    auto* track = host.tracks().node(0, kTrack);
    REQUIRE((effect ? fx != nullptr : track != nullptr));
    auto& inst = effect ? fx->instance() : track->instance();
    const auto ref = [&] { return effect ? rig.fx(0, 0).plugin.state : rig.slot(0, kTrack).state; };
    REQUIRE(host.saveFor(rig.bundle));
    const auto previous = ref();
    REQUIRE_FALSE(previous.empty());
    REQUIRE(inst.setValue(effect ? 4 : 2, 1.0));
    rig.block(); // the fixture rejects state saves after this value reaches its audio callback
    REQUIRE_FALSE(inst.saveState());

    const auto result = host.saveFor(rig.bundle);
    REQUIRE_FALSE(result);
    CHECK(result.error().detail == id);
    CHECK(ref() == previous);

    REQUIRE(inst.setValue(effect ? 4 : 2, 0.6));
    rig.block();
    REQUIRE(host.saveFor(rig.bundle));
    CHECK(ref() != previous);
}

TEST_CASE("PluginHost: a value a plug-in changed itself leaves unsaved changes, and is autosaved", "[plugin][state][save]")
{
    // A plug-in with clap.state that reports the value its own screen moved, and does not call mark_dirty.
    const bool effect = GENERATE(false, true);
    const bool seen = GENERATE(true, false); // a UI frame came between its report and what follows
    CAPTURE(effect, seen);
    constexpr clap_id kGain = 1;
    const auto* id = effect ? "test.live.clap" : "test.synth.clap";
    const auto with = [&](const model::Project& from, std::string state)
    {
        return effect ? withFxPlugin(from, 0, 0, kTrack, id, std::move(state))
                      : withPlugin(from, 0, kTrack, id, std::move(state));
    };
    FxRig rig;
    rig.bus.replaceProject(with(rig.bus.project(), {}));
    auto options = rig.options();
    options.autosaveMs = 2000;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    std::uint32_t now = 1;
    host.frame(now, 0, -1);
    const auto live = [&]() -> plugin::clap::Instance&
    {
        auto* fx = host.fx().node(0, engine::fxbank::insertSlot(kTrack, 0));
        auto* track = host.tracks().node(0, kTrack);
        REQUIRE((effect ? fx != nullptr : track != nullptr));
        return effect ? fx->instance() : track->instance();
    };
    const auto stateId = [&] { return effect ? rig.fx(0, 0).plugin.state : rig.slot(0, kTrack).state; };
    rig.block();
    host.frame(now += 3000, 0, -1);
    REQUIRE_FALSE(rig.bus.dirty()); // it plays, untouched: nothing to save
    REQUIRE(stateId().empty());
    REQUIRE(live().setValue(kGain, 1.5)); // a knob turned in DriftOS, and saved
    rig.block();
    REQUIRE(host.saveFor(rig.bundle));
    rig.bus.checkpoint();
    const auto knob = stateId();
    REQUIRE(knob.rfind("sha256:", 0) == 0);

    auto& introspect = plugintest::introspect(live());
    struct Restore
    {
        FixtureIntrospect& fx;
        ~Restore() { fx.reset(); }
    } restore {introspect};
    introspect.selfGain = 0.25;
    live().host()->request_process(live().host());
    rig.block();
    if (seen)
    {
        host.frame(now += 16, 0, -1);
        REQUIRE(live().value(kGain) == 0.25);
    }

    SECTION("the autosave writes it and the project has unsaved changes")
    {
        CHECK_FALSE(rig.bus.dirty()); // not due yet
        host.frame(now += 3000, 0, -1);
        CHECK(rig.bus.dirty());
        CHECK_FALSE(rig.bus.canUndo());
        const auto first = stateId();
        CHECK(first != knob);
        rig.bus.checkpoint(); // the project was saved
        host.frame(now += 3000, 0, -1);
        rig.block();
        host.frame(now += 3000, 0, -1);
        CHECK_FALSE(rig.bus.dirty()); // once: nothing changed since
        CHECK(stateId() == first);
        rig.bus.replaceProject(with(model::Project {}, first)); // opened again
        host.frame(now += 16, 0, -1);
        CHECK(live().value(kGain) == 0.25);
    }
    SECTION("SAVE has it before an autosave is due")
    {
        introspect.stampState = true; // every save gives other bytes: a needless one shows
        REQUIRE(host.saveFor(rig.bundle));
        const auto saved = stateId();
        CHECK(saved != knob);
        CHECK(rig.bus.dirty());
        rig.bus.checkpoint();
        for (int k = 0; k < 3; ++k)
        {
            rig.block();
            host.frame(now += 3000, 0, -1);
        }
        CHECK(stateId() == saved); // the autosaves after it find nothing left to write
        CHECK_FALSE(rig.bus.dirty());
    }
    SECTION("it is there again after another scene has played")
    {
        const auto there = [&]
        {
            return effect ? host.fx().node(0, engine::fxbank::insertSlot(kTrack, 0)) != nullptr
                          : host.tracks().hasInstance(0, kTrack);
        };
        const auto play = [&](int scene)
        {
            for (int k = 0; k < 8; ++k) // long enough for a track's plug-in to ring out and go
            {
                rig.block();
                host.frame(now += 1000, scene, -1);
            }
        };
        play(5);
        REQUIRE_FALSE(there());
        play(0);
        REQUIRE(there());
        CHECK(live().value(kGain) == 0.25);
    }
}

TEST_CASE("PluginHost: PLUGIN FX slots are mounted from the project; their states autosave without an undo step")
{
    FxRig rig;
    const int fx1 = engine::fxbank::insertSlot(kTrack, 0);
    auto p = withFxPlugin(rig.bus.project(), 0, 0, kTrack, "test.stereo"); // FX1
    p = withFxPlugin(*p, 3, 0, 0, "test.mono");                            // MASTER
    p = withFxPlugin(*p, 2, 4, 0, "test.stereo");                          // SEND of scene 5
    p = withFxPlugin(*p, 1, 1, kTrack, "no.such.effect");                  // FX2 of scene 2
    rig.bus.replaceProject(std::move(p));

    std::string saved;
    {
        auto host = rig.host();
        std::uint32_t now = 0;
        host->frame(now, 0, -1);
        auto& fx = host->fx();
        CHECK(fx.live(0, fx1));
        CHECK(fx.live(0, engine::fxbank::kMasterSlot));
        CHECK(fx.mounted(4, engine::fxbank::kSendSlot));
        CHECK_FALSE(fx.live(4, engine::fxbank::kSendSlot)); // not in the scene window
        CHECK_FALSE(fx.mounted(1, engine::fxbank::insertSlot(kTrack, 1)));
        rig.block();
        CHECK(rig.engine.engine().fxPlugin(0, fx1) == fx.node(0, fx1));
        CHECK(rig.engine.engine().fx().plugin(fx1) == fx.node(0, fx1));

        // An edit of the plug-in: its state is written once and its id recorded, without an undo step.
        CHECK(host->save() == 0);
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 60.0));
        rig.block(); // the slot runs the plug-in: the edit reaches it
        CHECK(host->save() >= 1);
        saved = rig.fx(0, 0).plugin.state;
        CHECK(saved.rfind("sha256:", 0) == 0);
        CHECK_FALSE(rig.bus.canUndo());
        auto* node = fx.node(0, fx1);
        host->frame(now += 16, 0, -1);
        CHECK(fx.node(0, fx1) == node); // its own record is not a reason to mount again

        // An undoable state (a preset loaded, say): the plug-in comes back with the old one on undo.
        REQUIRE(domain::setFxPluginState(rig.bus, 0, 0, kTrack, ""));
        host->frame(now += 16, 0, -1);
        CHECK(fx.node(0, fx1) != node);
        CHECK(fx.ref(0, fx1)->stateFile.empty());
        REQUIRE(rig.bus.undo());
        CHECK(rig.fx(0, 0).plugin.state == saved);
        host->frame(now += 16, 0, -1);
        CHECK(fx.ref(0, fx1)->stateFile == saved);

        // An edit not autosaved yet, then the slot becomes CHORUS: unmounted, and the plug-in is kept in the slot
        // with its state of then; undo (PLUGIN again) mounts it with that state.
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 70.0));
        rig.block();
        REQUIRE(domain::selectFxType(rig.bus, 0, 0, kTrack, model::EffectType::Chorus));
        host->frame(now += 16, 0, -1);
        CHECK_FALSE(fx.mounted(0, fx1));
        CHECK(rig.fx(0, 0).plugin.id == "test.stereo");
        const auto kept = rig.fx(0, 0).plugin.state;
        CHECK(kept.rfind("sha256:", 0) == 0);
        CHECK(kept != saved);
        rig.block();
        CHECK(rig.engine.engine().fxPlugin(0, fx1) == nullptr);
        REQUIRE(rig.bus.undo());
        CHECK(rig.fx(0, 0).type == model::EffectType::Plugin);
        CHECK(rig.fx(0, 0).plugin.state == kept); // the undo kept the state recorded after the edit
        host->frame(now += 16, 0, -1);
        REQUIRE(fx.live(0, fx1));
        CHECK(fx.node(0, fx1)->instance().value(42) == 70.0);
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 60.0)); // back to the saved state for the reopen below
        rig.block();
        CHECK(host->save() >= 1);
        CHECK(rig.fx(0, 0).plugin.state == saved); // the same content, the same id
    }
    rig.engine.engine().processBlock();
    rig.engine.bridge().collect();

    // Reopened: the saved state comes back from the bundle.
    rig.bus.replaceProject(withFxPlugin(model::Project{}, 0, 0, kTrack, "test.stereo", saved));
    auto host = rig.host();
    host->frame(0, 0, -1);
    REQUIRE(host->fx().live(0, fx1));
    CHECK(host->fx().ref(0, fx1)->stateFile == saved);
    CHECK(host->fx().lastError().empty());
    CHECK(host->fx().node(0, fx1)->instance().value(42) == 60.0); // the state as the plug-in loaded it
}

TEST_CASE("PluginHost: a track exchange moves a PLUGIN insert with its track; nothing mounts again",
          "[track-exchange]")
{
    FxRig rig;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, kTrack, "test.mono")); // FX1
    rig.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { rig.engine.sync().apply(c, p); });
    auto host = rig.host();
    const int hook = rig.engine.sync().addExchangeHook([&](int s, int a, int b) { host->exchange(s, a, b); });
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    auto& fx = host->fx();
    const int from = engine::fxbank::insertSlot(kTrack, 0);
    constexpr int kOther = kTrack + 3;
    const int to = engine::fxbank::insertSlot(kOther, 0);
    rig.block();
    auto* node = fx.node(0, from);
    REQUIRE(node != nullptr);
    REQUIRE(rig.engine.engine().fx().plugin(from) == node);
    const auto generation = fx.generation(0, from);
    auto* screen = fx.screen(0, from);
    REQUIRE(screen);
    REQUIRE(screen->open());
    REQUIRE(screen->touch(SIXTEEN_TOUCH_DOWN, 10, 12));

    auto swap = domain::scenes::exchangeTracks(rig.bus.project(), 0, kTrack, kOther);
    REQUIRE(swap != nullptr);
    rig.bus.execute(std::move(swap));
    for (int k = 0; k < 4; ++k)
        rig.engine.engine().processBlock();
    host->frame(now += 16, 0, -1);
    CHECK(fx.node(0, to) == node); // the same instance: not mounted again
    CHECK(fx.live(0, to));
    REQUIRE(fx.screen(0, to) == screen);
    CHECK_FALSE(screen->isOpen());
    CHECK_FALSE(screen->touchHeld());
    REQUIRE(screen->open());
    CHECK_FALSE(screen->touch(SIXTEEN_TOUCH_UP, 12, 14));
    CHECK_FALSE(fx.mounted(0, from));
    CHECK(fx.generation(0, to) != generation);
    CHECK(rig.engine.engine().fxPlugin(0, to) == node);
    CHECK(rig.engine.engine().fxPlugin(0, from) == nullptr);
    CHECK(rig.engine.engine().fx().plugin(to) == node);
    CHECK(rig.engine.engine().fx().plugin(from) == nullptr);

    REQUIRE(rig.bus.undo());
    for (int k = 0; k < 4; ++k)
        rig.engine.engine().processBlock();
    host->frame(now += 16, 0, -1);
    CHECK(fx.node(0, from) == node);
    CHECK(rig.engine.engine().fx().plugin(from) == node);
    rig.engine.sync().removeExchangeHook(hook);
}

TEST_CASE("matrix: quick-link turns update only the playing instrument's modulation", "[matrix][quick-link]")
{
    Rig rig;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, 0, "test.synth.clap"));
    auto& sync = rig.engine.sync();
    rig.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    sync.installScene(rig.bus.project(), 0);
    auto host = rig.host();
    app::AppContext ctx;
    ctx.plugins = host.get();
    app::GuiHost gui(rig.bus, &rig.engine, {}, {}, ctx);
    host->frame(16, 0, -1);
    auto& engine = rig.engine.engine();
    engine.processBlock();
    REQUIRE(host->tracks().live(0, 0));
    const auto* node = host->tracks().node(0, 0);
    using Quick = gui::screens::QuickRoutes;
    const auto* quick = gui.shell().viewAs<Quick>("mod.quick");
    REQUIRE(quick);
    REQUIRE(rig.engine.bridge().postNote({.pad = 0, .velocity = 110}));
    engine.processBlock();

    const auto before = sync.stats();
    for (int n = 1; n <= 40; ++n)
    {
        const auto result = quick->route("plugin.k1", false, 1);
        REQUIRE(result.status == Quick::Linked);
        CHECK(result.amount == n);
        rig.bus.flush();
        engine.processBlock();
        const auto offsets = engine.lfos().pluginOffsets(0);
        REQUIRE(offsets.size() == 1);
        CHECK(offsets.front().target.id == 1); // Gain
        CHECK(engine.lfos().pluginOffsets(1).empty());
        rig.engine.collect();
    }
    CHECK(sync.stats().modulations == before.modulations + 40);
    CHECK(host->tracks().node(0, 0) == node);
    // Creating the link is a separate edit from the coalesced amount gesture.
    REQUIRE(rig.bus.undo());
    rig.bus.flush();
    engine.processBlock();
    CHECK(quick->route("plugin.k1", false, 0).amount == 1);
    REQUIRE(rig.bus.undo());
    rig.bus.flush();
    engine.processBlock();
    CHECK(engine.lfos().pluginOffsets(0).empty());
    REQUIRE(rig.bus.redo());
    rig.bus.flush();
    engine.processBlock();
    CHECK(engine.lfos().pluginOffsets(0).size() == 1);
    CHECK(sync.stats().scenes == before.scenes);
    CHECK(sync.stats().failed == before.failed);

    // The same parameter can have both sources. A shortcut removes the source selected on screen.
    CHECK(quick->route("plugin.k1", true, 5).status == Quick::Linked);
    auto& shell = gui.shell();
    REQUIRE(shell.open("track.plugin"));
    gui::DrawList draw;
    double now = 1000;
    shell.state().reduceMotion = true;
    const auto frame = [&] {
        draw.clear();
        gui.router().frame(now);
        shell.frame(draw, now);
        now += 25;
    };
    frame(); // Entering a screen clears the previous quick control.
    gui.control({.kind = hal::ControlEvent::Kind::Press, .control = hal::Control::Shift, .source = hal::kSourcePanel},
                now++);
    const auto show = [&](int source) {
        frame();
        const int x = source == 2 ? 485 : 436; // LFO and AT in the track's context bar
        gui.touch({hal::TouchEvent::Kind::Down, x, 60}, now++);
        gui.touch({hal::TouchEvent::Kind::Up, x, 60}, now++);
        frame();
        REQUIRE(shell.state().quickSource == source);
        REQUIRE(shell.strip().model().columns[0].spec);
    };
    const auto tap = [&] {
        gui.touch({hal::TouchEvent::Kind::Down, 50, 450}, now++);
        gui.touch({hal::TouchEvent::Kind::Up, 50, 450}, now++);
        rig.bus.flush();
        engine.processBlock();
    };
    show(2);
    tap();
    CHECK(quick->route("plugin.k1", false, 0).status == Quick::Free);
    CHECK(quick->route("plugin.k1", true, 0).amount == 5);
    show(1);
    tap();
    CHECK(quick->route("plugin.k1", true, 0).status == Quick::Free);
    CHECK(engine.lfos().pluginOffsets(0).empty());
    const auto unlinked = sync.stats();
    tap(); // the empty slot should remain clear without posting another update
    CHECK(sync.stats().modulations == unlinked.modulations);
    REQUIRE(rig.bus.undo());
    CHECK(quick->route("plugin.k1", true, 0).amount == 5);
    CHECK(quick->route("plugin.k1", false, 0).status == Quick::Free);
    CHECK(sync.stats().scenes == before.scenes);
}

TEST_CASE("matrix: a replaced insert stays visible offline and recovers its links when restored", "[matrix]")
{
    FxRig rig;
    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    auto host = std::make_unique<app::PluginHost>(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                                                  [&] { return rig.bundle; }, std::move(options));
    app::AppContext ctx;
    ctx.plugins = host.get();
    app::GuiHost gui(rig.bus, &rig.engine, {}, {}, ctx);
    auto& router = gui.router();
    using Quick = gui::screens::QuickRoutes;
    const auto* quick = gui.shell().viewAs<Quick>("mod.quick");
    const auto* matrix = gui.shell().viewAs<gui::screens::MatrixView>("mod.matrix");
    REQUIRE(quick);
    REQUIRE(matrix);
    const auto* picker = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(picker);
    int stereo = -1, lv2 = -1;
    for (unsigned i = 0; i < picker->plugins.size(); ++i)
    {
        if (picker->plugins[i].id == "test.stereo")
            stereo = static_cast<int>(i);
        if (picker->plugins[i].id == "lv2:urn:hdslave:test:gain")
            lv2 = static_cast<int>(i);
    }
    REQUIRE(stereo >= 0);
    REQUIRE(lv2 >= 0);
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, lv2}));
    host->frame(16, 0, -1);
    REQUIRE(host->fx().live(0, 0));
    const auto& links = rig.bus.project().scenes[0].tracks[0].lfo.links;
    CHECK(quick->route("fx1.plugin.c1", true, 14).status == Quick::Linked);
    CHECK(quick->route("fx1.plugin.c1", false, 7).status == Quick::Linked);
    REQUIRE(links.size() == 2);
    CHECK(links[0].insert == 0);
    CHECK(links[0].symbol == "gain");
    CHECK(links[1].source == 1);
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, stereo}));
    CHECK(quick->route("fx1.plugin.c1", false, 9).status == Quick::Unsupported);
    host->frame(32, 0, -1);
    REQUIRE(host->fx().live(0, 0));
    // This Gain is a stepped control on a different device. Neither route can move it.
    CHECK(quick->route("fx1.plugin.c1", true, 9).status == Quick::Unsupported);
    CHECK(host->fx().node(0, 0)->instance().value(42) == 25.0);
    const auto rows = matrix->rows();
    REQUIRE(rows.size() == 2);
    CHECK_FALSE(rows[0].available);
    CHECK_FALSE(rows[1].available);
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, lv2}));
    host->frame(48, 0, -1);
    CHECK(matrix->rows()[0].available);
    CHECK(quick->route("fx1.plugin.c1", false, 0).amount == 7);
}

TEST_CASE("PluginHost: SELECT EFFECT PLUGIN lists the effects; a choice makes the slot PLUGIN; the panel's keys turn "
          "the plug-in's page")
{
    FxRig rig;
    auto options = rig.options();
    options.lv2Paths = {LV2_FIXTURE_DIR};
    auto host = std::make_unique<app::PluginHost>(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                                                  [&] { return rig.bundle; }, std::move(options));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);

    // SELECT FX's PLUGIN caption reads "fx.pluginSelect.peek", which starts no scan; the picker's own view does.
    const auto* peek = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect.peek"));
    REQUIRE(peek != nullptr);
    CHECK_FALSE(host->scanned());
    CHECK_FALSE(host->scanning());
    CHECK_FALSE(peek->scanned);
    CHECK(peek->plugins.empty());
    const auto* view = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(view != nullptr);
    REQUIRE(host->scanned());
    std::vector<std::string> names;
    int stereo = -1, lv2 = -1;
    for (std::size_t i = 0; i < view->plugins.size(); ++i)
    {
        names.emplace_back(view->plugins[i].name);
        if (view->plugins[i].id == "lv2:urn:hdslave:test:gain")
            lv2 = static_cast<int>(i);
        if (view->plugins[i].id == "test.stereo")
            stereo = static_cast<int>(i);
        CHECK(view->plugins[i].id != "test.instrument"); // effects only
        CHECK(view->plugins[i].id != "test.synth.clap");
        CHECK(view->plugins[i].id != "test.unsupported"); // 6 channels
    }
    CHECK(names == std::vector<std::string>{"Live stereo", "LV2 Gain", "Mono gain", "Stereo gain",
                                            "Track listener"}); // A→Z
    peek = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect.peek"));
    CHECK(peek->scanned); // after the scan, the caption's view lists the same effects
    CHECK(peek->plugins.size() == names.size());
    REQUIRE(stereo >= 0);
    REQUIRE(lv2 >= 0);
    CHECK(view->current[0] == -1);
    CHECK(view->plugins[static_cast<std::size_t>(stereo)].description == "Turns both sides up or down");
    CHECK(view->plugins[static_cast<std::size_t>(lv2)].description.empty()); // an LV2 bundle says nothing here

    // SELECT FX lists PLUGIN as a picker (it opens this list instead of choosing).
    const auto* grid = static_cast<const gui::popups::FxSelectView*>(router.view("fx.select"));
    REQUIRE(grid != nullptr);
    int pickers = 0;
    for (const auto& c : grid->insert)
        pickers += c.picker ? 1 : 0;
    CHECK(pickers == 1);
    CHECK(std::any_of(grid->send.begin(), grid->send.end(), [](const auto& c) { return c.picker; }));
    CHECK(std::any_of(grid->master.begin(), grid->master.end(), [](const auto& c) { return c.picker; }));

    // FX1 of track 1, scene 1: one undo step; the host mounts it.
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, stereo}));
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Plugin);
    CHECK(rig.fx(0, 0, 0).plugin.id == "test.stereo");
    CHECK(rig.fx(0, 0, 0).plugin.name == "Stereo gain");
    CHECK(rig.fx(0, 0, 0).params[5] == 1.0); // MIX 100 %
    view = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    CHECK(view->current[0] == stereo);
    host->frame(16, 0, -1);
    REQUIRE(host->fx().live(0, 0));

    // The panel: the plug-in's name and page; knobs 1–5 = the page, knob 6 = MIX.
    const auto* panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    REQUIRE(panel != nullptr);
    CHECK(panel->slots[0].name == "Stereo gain");
    CHECK(panel->slots[0].format == "CLAP");
    CHECK(panel->slots[0].loaded);
    CHECK_FALSE(panel->slots[0].screen);
    CHECK(panel->slots[0].pageCount == 1);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    REQUIRE(slots != nullptr);
    const auto& cols = slots->slots[0].columns;
    CHECK(cols[0] == "fx1.plugin.c1");
    CHECK(cols[5] == "fx1.plugin.mix");
    auto& values = router.values();
    const auto* gain = values.spec("fx1.plugin.c1");
    REQUIRE(gain != nullptr);
    CHECK(gain->label == "Gain");
    CHECK(values.spec("fx1.plugin.c2") == nullptr); // an empty slot of the page
    CHECK(values.get("fx1.plugin.c1", 0) == 25.0f);
    values.set("fx1.plugin.c1", 0, values.get("fx1.plugin.c1", 0) + gain->coarseStep * 4);
    CHECK(host->fx().node(0, 0)->instance().value(42) == 29.0); // stepped: one step a detent
    CHECK(values.get("fx1.plugin.mix", 0) == 1.0f);
    char text[32];
    CHECK(gain->formatValue(30.0f, text, sizeof text) > 0);
    CHECK_FALSE(router.command({"fx.plugin.editor", 0, 0, 1})); // no screen

    // During a replacement the previous instance must never supply the new assignment's controls.
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, lv2}));
    CHECK(values.spec("fx1.plugin.c1") == nullptr);
    host->frame(24, 0, -1);
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    CHECK(panel->slots[0].name == "LV2 Gain");
    CHECK(panel->slots[0].format == "LV2");
    CHECK(panel->slots[0].loaded);
    CHECK_FALSE(panel->slots[0].screen);
    REQUIRE(values.spec("fx1.plugin.c1") != nullptr);
    CHECK(values.spec("fx1.plugin.c1")->maxValue == 1.0f);
    values.set("fx1.plugin.c1", 0, 0.75f);
    CHECK_THAT(values.get("fx1.plugin.c1", 0), Catch::Matchers::WithinAbs(0.75, 0.001));
    slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].name == "LV2 Gain");
    CHECK(slots->slots[0].visual.empty());

    // NONE: the slot goes Off; undo brings the plug-in back.
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, -1}));
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Off);
    host->frame(32, 0, -1);
    CHECK_FALSE(host->fx().mounted(0, 0));
    REQUIRE(rig.bus.undo());
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Plugin);
    CHECK_FALSE(router.command({"fx.pluginSelect", 0, 0, 99}));
}

namespace
{
// The shell as PluginFx sees it: the screen shown and the selection.
struct PageHost final : gui::ScreenHost
{
    PageHost() { page.id = "track.fx1"; }
    using gui::ScreenHost::showToast;
    gui::ScreenSpec page{};
    gui::UiState ui;
    gui::EngineFeeds feeds_;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
    gui::ParamSource* source = nullptr;
};
} // namespace

namespace
{
// The effect fixture's instrument ("test.instrument": sixteen drums when the test asks for their names) on track 1,
// chosen as a player chooses it.
struct ChosenRig : FxRig
{
    base::Result<base::os::DynLib> lib = base::os::DynLib::open((clapDir / "effects.clap").string());
    ClapFixtureProbe* probe = nullptr;
    std::unique_ptr<app::PluginHost> plugins;
    app::AppContext ctx;
    std::unique_ptr<app::UiRouter> pages = std::make_unique<app::UiRouter>();
    app::UiRouter& router = *pages;
    std::unique_ptr<app::track::Shared> shared;
    std::vector<std::string> said;
    ChosenRig()
    {
        REQUIRE(lib);
        probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
        REQUIRE(probe != nullptr);
        plugins = host();
        plugins->requestScan();
        plugins->setNotice([this](const std::string& text) { said.push_back(text); });
        ctx.bus = &bus;
        ctx.plugins = plugins.get();
        shared = std::make_unique<app::track::Shared>(ctx);
        app::track::registerPlugins(router, *shared);
        app::track::registerPluginPage(router, *shared);
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                     static_cast<double>(model::TrackType::Plugin)));
        engine.engine().router().setTrackParam(0, 0, engine::notes::TrackField::Type,
                                               static_cast<float>(model::TrackType::Plugin));
    }
    ~ChosenRig()
    {
        pages.reset(); // the page's part lets go of the instance before the host goes
        plugins.reset();
        probe->noteNames = 0;
        probe->noteNamesOther = false;
        probe->refuseStarts = false;
    }
    void choose(std::string_view id)
    {
        const auto* view = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
        const auto at = std::find_if(view->plugins.begin(), view->plugins.end(), [&](const auto& p) { return p.id == id; });
        REQUIRE(at != view->plugins.end());
        REQUIRE(router.command({"plugin.select", 0, 0, static_cast<int>(at - view->plugins.begin())}));
    }
    void frames(int n = 4)
    {
        for (int k = 0; k < n; ++k)
        {
            plugins->frame(now += 16, 0, -1);
            engine.engine().processBlock();
        }
    }
    const model::Track& track() const { return bus.project().scenes[0].tracks[0]; }
    std::uint32_t now = 0;
};
} // namespace

TEST_CASE("PluginHost: the keys a chosen instrument names go on the pads, and follow its names",
          "[plugin][pads][clap-rules]")
{
    ChosenRig rig;
    rig.probe->noteNames = 16;
    rig.choose("test.instrument");
    CHECK(rig.track().midiScale == model::MidiScale {}); // not before it runs
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    const auto& scale = rig.track().midiScale;
    REQUIRE(scale.type == model::scales::kDrumMap);
    CHECK(scale.drumNotes.front() == 40);
    CHECK(scale.drumNotes.back() == 55);
    CHECK(scale.drumNames[1] == "Drum 2");
    CHECK(scale.drumMapName == "Instrument");

    const auto changed = rig.lib.value().function<ClapFixtureNoteNamesChangedFn>("clap_fixture_note_names_changed");
    REQUIRE(changed != nullptr);
    SECTION("other names")
    {
        rig.probe->noteNamesOther = true;
        changed();
        rig.frames();
        CHECK(scale.drumNames[1] == "Other 2");
        REQUIRE(rig.bus.undo()); // still one step for the map
        CHECK(scale == model::MidiScale {});
        CHECK(rig.track().plugin.id == "test.instrument");
        changed();
        rig.frames();
        CHECK(scale == model::MidiScale {}); // the player took it away
        CHECK(rig.bus.canRedo());
    }
    SECTION("another instrument")
    {
        rig.choose("test.synth.clap");
        CHECK(scale == model::MidiScale {});
        rig.frames();
        CHECK(scale == model::MidiScale {}); // it names no keys
        REQUIRE(rig.bus.undo());
        CHECK(scale.type == model::scales::kDrumMap);
    }
}

TEST_CASE("PluginHost: a project opened with a plug-in that names its keys keeps its pads", "[plugin][pads][clap-rules]")
{
    ChosenRig rig;
    rig.probe->noteNames = 16;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, 0, "test.instrument"));
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    CHECK(rig.track().midiScale == model::MidiScale {});
    CHECK_FALSE(rig.bus.canUndo());
    rig.lib.value().function<ClapFixtureNoteNamesChangedFn>("clap_fixture_note_names_changed")();
    rig.frames();
    CHECK(rig.track().midiScale == model::MidiScale {});
}

TEST_CASE("PluginHost: on its open page a plug-in can take its named keys off the pads and put them back",
          "[plugin][pads][clap-rules]")
{
    ChosenRig rig;
    const auto changed = rig.lib.value().function<ClapFixtureNoteNamesChangedFn>("clap_fixture_note_names_changed");
    REQUIRE(changed != nullptr);
    const auto name = [&](std::uint32_t count) {
        rig.probe->noteNames = count;
        changed();
        rig.frames();
        rig.router.view("plugin.page");
    };
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, 0, "test.instrument"));
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    const auto scale = [&] { return rig.track().midiScale; }; // of the project there is now
    name(16);
    CHECK(scale() == model::MidiScale {}); // its page is closed, so nobody asked for it
    name(0);
    CHECK(scale() == model::MidiScale {});
    rig.router.view("plugin.page");
    REQUIRE(rig.router.command({"plugin.screen", 1, 0, 0}));
    REQUIRE(rig.plugins->tracks().node(0, 0)->instance().steps().source() != nullptr);

    SECTION("the pads were never on them")
    {
        name(16);
        CHECK(scale() == model::MidiScale {}); // when its names went, the player had the pads elsewhere
    }
    SECTION("nor when the plug-in was loaded anew")
    {
        rig.router.command({"plugin.screen", 0, 0, 0});
        const auto type = [&](model::TrackType t) {
            rig.bus.execute(std::make_unique<edit::SetParam>(
                params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                static_cast<double>(t), edit::Coalesce::No));
            rig.frames();
            rig.router.view("plugin.page");
        };
        type(model::TrackType::Sample);
        CHECK_FALSE(rig.plugins->tracks().live(0, 0));
        type(model::TrackType::Plugin);
        REQUIRE(rig.plugins->tracks().live(0, 0));
        REQUIRE(rig.router.command({"plugin.screen", 1, 0, 0}));
        name(16);
        CHECK(scale() == model::MidiScale {});
    }
    SECTION("back and forth")
    {
        rig.bus.replaceProject(withPlugin(model::Project {}, 0, 0, "test.instrument"));
        rig.frames();
        rig.router.view("plugin.page");
        for (int k = 0; k < 2; ++k)
        {
            name(16);
            CHECK(scale().type == model::scales::kDrumMap);
            CHECK_FALSE(rig.bus.canUndo());
            name(0);
            CHECK(scale() == model::MidiScale {});
        }
    }
}

TEST_CASE("PluginHost: a chosen instrument that hears the live input says so once", "[plugin][clap-rules]")
{
    ChosenRig rig;
    rig.choose("test.live.clap");
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    CHECK(rig.said == std::vector<std::string> {"Live stereo HEARS LINE IN"});
    const auto* page = static_cast<const gui::screens::PluginPageView*>(rig.router.view("plugin.page"));
    REQUIRE(page != nullptr);
    CHECK(page->status == gui::screens::PluginPageView::Status::Live);
    CHECK(page->lineIn);
    rig.choose("test.synth.clap");
    rig.frames();
    CHECK(rig.said.size() == 1);
    page = static_cast<const gui::screens::PluginPageView*>(rig.router.view("plugin.page"));
    CHECK_FALSE(page->lineIn);
}

TEST_CASE("PluginHost: the page says when a plug-in refused to start", "[plugin][clap-rules]")
{
    ChosenRig rig;
    rig.probe->refuseStarts = true;
    rig.choose("test.instrument");
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    REQUIRE(rig.plugins->tracks().node(0, 0)->instance().setValue(42, 40.0)); // the audio thread has something for it
    rig.frames();
    REQUIRE(rig.plugins->tracks().node(0, 0)->instance().startRefused());
    const auto* page = static_cast<const gui::screens::PluginPageView*>(rig.router.view("plugin.page"));
    CHECK(page->status == gui::screens::PluginPageView::Status::Missing);
    CHECK(page->error == "COULD NOT START");
}

TEST_CASE("PluginHost: a parameter the plug-in asks to have forgotten leaves the project", "[plugin][clap-rules]")
{
    ChosenRig rig;
    rig.choose("test.instrument");
    rig.frames();
    REQUIRE(rig.plugins->tracks().live(0, 0));
    REQUIRE(domain::plugins::setHomePin(rig.bus, 0, 0, 0, "42"));
    REQUIRE(domain::plugins::setHomePin(rig.bus, 0, 0, 1, "43"));
    const auto clear = rig.lib.value().function<ClapFixtureClearFn>("clap_fixture_clear_param");
    REQUIRE(clear != nullptr);
    clear(42, CLAP_PARAM_CLEAR_AUTOMATIONS);
    rig.frames(1);
    CHECK(rig.track().plugin.homePins[0] == "42"); // a pin is no automation
    clear(42, CLAP_PARAM_CLEAR_ALL);
    rig.frames(1);
    CHECK(rig.track().plugin.homePins == std::array<std::string, 2> {"", "43"});
    REQUIRE(rig.bus.undo());
    CHECK(rig.track().plugin.homePins[0] == "42");
}

TEST_CASE("Plugin XY edits only the assigned device and rejects a stale pad", "[device-rack][plugin-xy]")
{
    FxRig rig;
    auto project = withFxPlugin(rig.bus.project(), 0, 0, 0, "test.stereo");
    rig.bus.replaceProject(withFxPlugin(*project, 1, 0, 0, "test.stereo"));
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                         [&] { return rig.bundle; }, rig.options());
    PageHost page;
    page.page.id = "track.rack.xy";
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = &host;
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host.frame(0, 0, -1);
    const auto* view = static_cast<const gui::screens::PluginXyView*>(router.view("fx.plugin.xy"));
    REQUIRE(view);
    auto& pad = *view->source;
    const auto first = pad.bind(0, 0);
    REQUIRE(pad.choices(first).size() == 1);
    const auto id = pad.choices(first).front().id;
    CHECK(pad.read(first).axes[0].id == UINT32_MAX);
    REQUIRE(pad.assign(first, 0, id));
    host.frame(8, 0, -1);
    CHECK(pad.bind(0, 0) == first);
    CHECK_FALSE(pad.assign(first, 1, id));
    CHECK_FALSE(pad.assign(first, 1, 999));
    pad.touchPad(first, 0, 0.1f, 0.5f);
    pad.touchPad(first, 1, 0.756f, 0.9f);
    CHECK(host.fx().node(0, 0)->instance().value(id) == 76);
    pad.touchPad(first, 2, 0.8f, 0.9f);
    CHECK(host.fx().node(0, 0)->instance().value(id) == 80);
    REQUIRE(rig.bus.undo());
    CHECK(pad.read(first).axes[0].id == UINT32_MAX);
    REQUIRE(rig.bus.redo());
    REQUIRE(pad.read(first).axes[0].id == id);

    page.ui.rackSlot = base::FxSlot::Fx2;
    const auto second = pad.bind(1, 0);
    CHECK(pad.read(second).axes[0].id == UINT32_MAX);
    REQUIRE(pad.assign(second, 1, id));
    pad.touchPad(second, 0, 1, 0.1f);
    pad.touchPad(second, 2, 1, 0.1f);
    CHECK(host.fx().node(0, domain::fxEngineSlot(1, 0))->instance().value(id) == 10);
    CHECK(host.fx().node(0, 0)->instance().value(id) == 80);
    CHECK_FALSE(pad.assign(first, 0, UINT32_MAX));

    REQUIRE(domain::selectFxPlugin(rig.bus, 1, 0, 0, "test.mono", "Mono", {}));
    host.frame(20, 0, -1);
    CHECK(pad.read(second).plugin.empty());
    pad.touchPad(second, 0, 0, 0);
    CHECK_FALSE(pad.assign(second, 0, id));
    const auto replacement = pad.bind(1, 0);
    CHECK(pad.read(replacement).axes[1].id == UINT32_MAX);
    CHECK(host.fx().node(0, domain::fxEngineSlot(1, 0))->instance().value(id) == 25);

    // OPEN replaced the model, but this frame still holds the old instance at the same address.
    auto oldPreset = host.presetFxSlot(0, 1, 0);
    REQUIRE(oldPreset);
    auto next = withFxPlugin(*model::newProject(), 1, 0, 0, "test.mono");
    next->scenes[0].tracks[0].insertFx[1].plugin.xyParams[0] = id;
    rig.bus.replaceProject(std::move(next));
    CHECK(pad.read(replacement).plugin.empty());
    pad.touchPad(replacement, 0, 0.9f, 0.1f);
    pad.touchPad(replacement, 2, 0.9f, 0.1f);
    CHECK(host.fx().node(0, domain::fxEngineSlot(1, 0))->instance().value(id) == 25);
    CHECK_FALSE(pad.assign(replacement, 0, UINT32_MAX));
    CHECK(rig.fx(1, 0, 0).plugin.xyParams[0] == id);
    host.keepFxState(0, 1, 0);
    CHECK(rig.fx(1, 0, 0).plugin.state.empty());
    CHECK_FALSE(host.presetFxSlot(0, 1, 0));
    CHECK_FALSE(oldPreset->instance());
    host.frame(40, 0, -1);
    rig.block();
    host.frame(60, 0, -1);
    REQUIRE(host.presetFxSlot(0, 1, 0));
    CHECK_FALSE(oldPreset->instance());
}

TEST_CASE("shared rack XY stays on its bus and discards a touch interrupted by a popup or scene change",
          "[device-rack][plugin-xy]")
{
    const auto slot = GENERATE(base::FxSlot::Send2, base::FxSlot::Master2);
    const auto index = static_cast<int>(slot);
    FxRig rig;
    auto first = withFxPlugin(rig.bus.project(), index, 0, 0, "test.stereo");
    rig.bus.replaceProject(withFxPlugin(*first, index, 1, 0, "test.stereo"));
    auto host = rig.host();
    host->frame(0, 0, 1);
    PageHost page;
    page.page.id = "track.rack.xy";
    page.ui.rackSlot = slot;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    auto& pad = *static_cast<const gui::screens::PluginXyView*>(router.view("fx.plugin.xy"))->source;
    const auto target = pad.bind(index, page.ui.trackScope());
    REQUIRE(pad.assign(target, 0, 42));
    auto* a = host->fx().node(0, domain::fxEngineSlot(index, 0));
    auto* b = host->fx().node(1, domain::fxEngineSlot(index, 0));
    REQUIRE(a);
    REQUIRE(b);
    pad.touchPad(target, 0, 0.2f, 0);
    page.ui.selectedTrack = 4;
    pad.touchPad(target, 1, 0.4f, 0);
    REQUIRE(a->instance().value(42) == 40);
    SECTION("a modal opened and closed before the next frame")
    {
        ++page.ui.popupSerial;
        pad.touchPad(target, 2, 0.8f, 0);
        CHECK(a->instance().value(42) == 40);
        pad.touchPad(target, 0, 0.6f, 0);
        pad.touchPad(target, 2, 0.7f, 0);
        CHECK(a->instance().value(42) == 70);
    }
    SECTION("a scene switch leaves the identically addressed plug-in alone")
    {
        page.ui.scene = 2;
        router.frame(30);
        pad.touchPad(target, 2, 0.8f, 0);
        CHECK(a->instance().value(42) == 40);
        CHECK(b->instance().value(42) == 25);
        const auto next = pad.bind(index, page.ui.trackScope());
        REQUIRE(pad.assign(next, 1, 42));
        pad.touchPad(next, 0, 0, 0.3f);
        pad.touchPad(next, 2, 0, 0.6f);
        CHECK(a->instance().value(42) == 40);
        CHECK(b->instance().value(42) == 60);
    }
}

TEST_CASE("reordered copies of a plug-in keep separate XY mappings and sounds on a cold reopen",
          "[device-rack][plugin-xy]")
{
    FxRig rig;
    for (bool reopen : {false, true})
    {
        app::Document document({.dataDir = rig.dir, .resume = false, .autosave = false});
        auto& bus = document.bus();
        if (reopen)
            REQUIRE(document.open(rig.bundle));
        else
            for (int slot : {0, 1})
                REQUIRE(domain::selectFxPlugin(bus, slot, 0, 0, "test.stereo", "Gain", {}));
        auto options = rig.options();
        if (reopen)
            options.sessionFolder = (rig.dir / "new-session").string();
        app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100, bus,
                             [&] { return document.bundle(); }, std::move(options));
        host.attach(document);
        app::AppContext ctx;
        ctx.bus = &bus;
        ctx.plugins = &host;
        app::UiRouter router;
        app::track::Shared shared(ctx);
        app::track::registerEffects(router, shared);
        host.frame(0, 0, -1);
        auto& pad = *static_cast<const gui::screens::PluginXyView*>(router.view("fx.plugin.xy"))->source;
        for (int slot : {0, 1})
        {
            CAPTURE(reopen, slot);
            const auto target = pad.bind(slot, 0);
            REQUIRE(pad.choices(target).size() == 1);
            const auto id = pad.choices(target).front().id;
            if (! reopen)
            {
                REQUIRE(pad.assign(target, slot, id));
                pad.touchPad(target, 0, 0.15f, 0.85f);
                pad.touchPad(target, 2, 0.31f, 0.79f);
            }
            const auto state = pad.read(target);
            CHECK(state.axes[slot].id == id);
            CHECK(state.axes[1 - slot].id == UINT32_MAX);
            CHECK(host.fx().node(0, domain::fxEngineSlot(slot, 0))->instance().value(id) == (slot == 0 ? 31 : 79));
        }
        if (! reopen)
        {
            REQUIRE(domain::moveFxDevice(bus, 0, 0, base::FxSlot::Fx2, -1));
            REQUIRE(document.saveAs(rig.bundle));
        }
        const auto& order = bus.project().scenes[0].tracks[0].insertOrder;
        CHECK(order[0] == 1);
        CHECK(order[1] == 0);
        host.detach(document);
    }
}

TEST_CASE("PluginHost: an undo step that would lose a sound it cannot keep is refused and says why", "[device-rack][undo]")
{
    FxRig rig;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.stereo"));
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                         [&] { return rig.bundle; }, rig.options());
    std::vector<std::string> said;
    host.setNotice([&](const std::string& text) { said.push_back(text); });
    auto other = std::make_unique<model::Track>(rig.bus.project().scenes[0].tracks[0]);
    other->volume = 11;
    REQUIRE(rig.bus.execute(edit::makeExchange(
        "PASTE TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {0}), std::move(other))));
    host.frame(0, 0, -1);
    auto* controls = host.fx().controls(0, 0);
    REQUIRE(controls);
    controls->movePad({42, CLAP_INVALID_ID}, {91, 0});
    controls->releasePad();

    const fs::path session = rig.options().sessionFolder;
    fs::remove_all(session);
    REQUIRE(plugin::clap::writeFileAtomically(session.string(), {})); // a file: no sound can be kept there
    CHECK_FALSE(rig.bus.undo());
    CHECK(rig.bus.project().scenes[0].tracks[0].volume == 11);
    REQUIRE(said.size() == 1);
    CHECK_FALSE(said[0].empty());
    fs::remove(session);
    CHECK(rig.bus.undo());
    CHECK(rig.bus.project().scenes[0].tracks[0].volume != 11);
    CHECK(said.size() == 1);
}

TEST_CASE("Plugin XY: saving immediately after a preset undo keeps the restored sound", "[device-rack][plugin-xy]")
{
    FxRig rig;
    const plugin::clap::StateStore session(rig.options().sessionFolder);
    const auto before = session.put(std::array{std::byte{31}});
    const auto after = session.put(std::array{std::byte{72}});
    REQUIRE(before);
    REQUIRE(after);
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.stereo", before.value()));
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                         [&] { return rig.bundle; }, rig.options());
    REQUIRE(domain::setFxPluginState(rig.bus, 0, 0, 0, after.value()));
    host.frame(0, 0, -1);
    auto* controls = host.fx().controls(0, 0);
    REQUIRE(controls);
    controls->movePad({42, CLAP_INVALID_ID}, {91, 0});
    controls->releasePad();
    REQUIRE(rig.bus.undo());
    REQUIRE(rig.fx(0, 0, 0).plugin.state == before.value());
    REQUIRE(host.saveFor(rig.bundle));
    CHECK(rig.fx(0, 0, 0).plugin.state == before.value());
}

TEST_CASE("Plugin XY delivers its release point after the audio edit queue fills", "[device-rack][plugin-xy]")
{
    FxRig rig;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.stereo"));
    auto options = rig.options();
    options.presetsFolder = (rig.dir / "presets").string();
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                         [&] { return rig.bundle; }, std::move(options));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = &host;
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host.frame(0, 0, -1);
    auto& pad = *static_cast<const gui::screens::PluginXyView*>(router.view("fx.plugin.xy"))->source;
    const auto target = pad.bind(0, 0);
    REQUIRE(pad.assign(target, 0, 42));
    auto& inst = host.fx().node(0, 0)->instance();
    for (bool pressWhileFull : {false, true})
    {
        if (! pressWhileFull)
            pad.touchPad(target, 0, 0.2f, 0);
        int queued = 0;
        while (queued < 2048 && inst.edit(42, 40))
            ++queued;
        REQUIRE(queued > 0);
        REQUIRE(queued < 2048);
        REQUIRE_FALSE(inst.edit(42, 47));
        CHECK(inst.value(42) == 40);
        if (pressWhileFull)
            pad.touchPad(target, 0, 0.2f, 0);
        pad.touchPad(target, 1, 0.75f, 0);
        pad.touchPad(target, 2, 0.91f, 0);
        // Both the slot snapshot and the PRESETS browser must take the finger's final value before the next block.
        auto presetSlot = host.presetFxSlot(0, 0, 0);
        REQUIRE(presetSlot);
        auto saved = host.presets().save(*presetSlot, "XY Release", true);
        REQUIRE(saved);
        REQUIRE(saved.value());
        const auto preset = host.presets().users().read("test.stereo", "XY Release");
        REQUIRE(preset);
        CHECK(preset.value().bytes == std::vector<std::byte>{std::byte{91}});
        const auto snapshot = host.fx().state(0, 0);
        REQUIRE(snapshot);
        CHECK(snapshot.value() == std::vector<std::byte>{std::byte{91}});
        rig.block();
        host.frame(100, 0, -1);
        router.frame(100);
        rig.block();
        std::vector<double> values;
        inst.pluginValues(values);
        REQUIRE(values.size() == 1);
        CHECK(values[0] == 91);
    }

    // Loading another preset takes an undo snapshot through the same user-facing path.
    int queued = 0;
    while (queued < 2048 && inst.edit(42, 32))
        ++queued;
    REQUIRE(queued > 0);
    REQUIRE(queued < 2048);
    pad.touchPad(target, 0, 0.83f, 0);
    pad.touchPad(target, 2, 0.83f, 0);
    auto slot = host.presetFxSlot(0, 0, 0);
    REQUIRE(slot);
    app::PluginPresets::Entry init;
    init.kind = app::PluginPresets::Entry::Kind::Init;
    REQUIRE(host.presets().load(*slot, init));
    REQUIRE(rig.bus.undo());
    const plugin::clap::StateStore session(rig.options().sessionFolder);
    const auto restored = session.get(rig.fx(0, 0, 0).plugin.state);
    REQUIRE(restored);
    CHECK(restored.value() == std::vector<std::byte>{std::byte{83}});
}

TEST_CASE("Plugin XY retains the LV2 control when a bundle renumbers its ports", "[device-rack][plugin-xy]")
{
    FxRig rig;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "lv2:urn:hdslave:test:gain"));
    for (bool reindexed : {false, true})
    {
        auto opts = rig.options();
        const fs::path original = LV2_FIXTURE_DIR;
        const auto bundle = reindexed ? original.parent_path() / "reindexed.lv2" : original;
        opts.lv2Paths = {bundle.string()};
        app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus,
                             [&] { return rig.bundle; }, std::move(opts));
        app::AppContext ctx;
        ctx.bus = &rig.bus;
        ctx.plugins = &host;
        app::UiRouter router;
        app::track::Shared shared(ctx);
        app::track::registerEffects(router, shared);
        host.frame(0, 0, -1);
        auto& pad = *static_cast<const gui::screens::PluginXyView*>(router.view("fx.plugin.xy"))->source;
        const auto target = pad.bind(0, 0);
        REQUIRE(pad.choices(target).size() == 1);
        const auto id = pad.choices(target).front().id;
        REQUIRE(id == (reindexed ? 5u : 4u));
        if (! reindexed)
            REQUIRE(pad.assign(target, 0, id));
        REQUIRE(pad.read(target).axes[0].name == "Gain");
        CHECK(pad.read(target).axes[0].id == id);
        CHECK_FALSE(pad.assign(target, 1, id));
        pad.touchPad(target, 0, 0.875f, 0);
        pad.touchPad(target, 2, 0.875f, 0);
        CHECK(host.fx().node(0, 0)->instance().value(id) == 0.875);
        if (reindexed)
        {
            REQUIRE(pad.assign(target, 0, UINT32_MAX));
            CHECK(rig.fx(0, 0, 0).plugin.xySymbols.empty());
            REQUIRE(rig.bus.undo());
            CHECK(pad.read(target).axes[0].id == id);
            REQUIRE(domain::assignFxPluginAxis(rig.bus, 0, 0, 0, 0, id, "removed_gain"));
            CHECK(pad.read(target).axes[0].unavailable);
            CHECK(pad.read(target).axes[0].id == UINT32_MAX);
            pad.touchPad(target, 0, 0.1f, 0);
            pad.touchPad(target, 2, 0.1f, 0);
            CHECK(host.fx().node(0, 0)->instance().value(id) == 0.875);
            REQUIRE(pad.assign(target, 1, id));
            CHECK(pad.read(target).axes[1].id == id);
        }
    }
}

TEST_CASE("PluginHost: a PLUGIN slot's EDITOR: the plug-in's screen opens, renders, takes its input, closes when no "
          "effect page shows it")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe != nullptr);
    const int opens = probe->screenOpens, closes = probe->screenCloses, touches = probe->screenTouches;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.mono")); // FX1 of track 1
    float audioLoad = 0.0f;
    auto options = rig.options();
    options.audioLoad = [&audioLoad] { return audioLoad; };
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    PageHost page;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = &host;
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host.frame(0, 0, -1);
    REQUIRE(host.fx().live(0, 0));

    const auto* panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    REQUIRE(panel != nullptr);
    CHECK(panel->slots[0].screen);
    CHECK_FALSE(panel->slots[0].editor);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.mix"); // SLOT MIX: knob 6 is MIX
    CHECK(slots->slots[0].visual.empty()); // no built-in visual: the compressor's meters are not a plug-in's

    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    CHECK(probe->screenOpens == opens + 1);
    router.frame(100); // the frame hook renders it
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    CHECK(panel->slots[0].editor);
    REQUIRE(panel->pixels != nullptr);
    CHECK(panel->width == 64);
    CHECK(panel->height == 32);
    CHECK(panel->pixels[0] == 0xff323232u); // the gain's grey (25 · 2)
    CHECK(probe->screenRenders >= 1);
    // The EDITOR's image: the same pixels, a serial the first render moved, the rectangles it changed.
    CHECK(panel->image.pixels == panel->pixels);
    CHECK(panel->image.width == 64);
    CHECK(panel->image.height == 32);
    CHECK(panel->image.serial >= 3); // opened (+2: drawn whole), rendered (+1)
    CHECK_FALSE(panel->image.dirty.empty());
    slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.c6");
    CHECK(slots->slots[0].pluginMixKey == "fx1.plugin.mix");

    REQUIRE(router.command({"fx.plugin.touch", 0, 10, 20}));
    CHECK(probe->screenTouches == touches + 1);
    CHECK(probe->touchX == 10);
    CHECK(probe->touchY == 20);
    CHECK(router.command({"fx.plugin.selector", 0, 1, 0}));
    CHECK(router.command({"fx.plugin.selector", 1, 0, 0}));

    // The screen saver blanks the screen: the EDITOR is not rendered until it wakes.
    app::PowerHost power(nullptr, nullptr, 100);
    ctx.power = &power;
    power.frame(100 + domain::PowerPolicy::kScreenSaverMs + 1000, nullptr);
    REQUIRE(power.dimmed());
    const int renders = probe->screenRenders;
    router.frame(120);
    router.frame(160);
    CHECK(probe->screenRenders == renders);
    REQUIRE_FALSE(power.operation(170));
    router.frame(180);
    CHECK(probe->screenRenders == renders + 1);
    ctx.power = nullptr;

    page.page.id = "track.rack";
    page.ui.rackSlot = base::FxSlot::Fx1;
    router.frame(185);
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    REQUIRE(panel->slots[0].editor);
    slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.mix");
    // Keep the chain responsive to the audio budget while the inline panel animates.
    audioLoad = 0.8f;
    REQUIRE(router.command({"fx.plugin.selector", 0, 1, 0}));
    router.frame(213);
    router.frame(279);
    CHECK(probe->screenRenders == renders + 1);
    router.frame(280);
    CHECK(probe->screenRenders == renders + 2);
    audioLoad = 0.79f;
    REQUIRE(router.command({"fx.plugin.selector", 0, 1, 0}));
    router.frame(313);
    CHECK(probe->screenRenders == renders + 3);

    page.page.id = "track.rack.editor";
    router.frame(320);
    slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.c6");
    CHECK(probe->screenOpens == opens + 1);
    CHECK(probe->screenCloses == closes);
    page.page.id = "track.fx2"; // leaving FX1 closes its editor even on another effect page
    router.frame(330);
    CHECK(probe->screenCloses == closes + 1);
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    CHECK_FALSE(panel->slots[0].editor);
    CHECK(panel->pixels == nullptr);
    CHECK(panel->image.pixels == nullptr);
    CHECK_FALSE(router.command({"fx.plugin.touch", 0, 1, 1}));

    page.page.id = "track.fx1";
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 0})); // SLOT MIX
    CHECK(probe->screenCloses == closes + 2);
}

TEST_CASE("rack editor releases the original contact when interrupted", "[device-rack][plugin][editor]")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe);
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.mono"));
    auto host = rig.host();
    PageHost page;
    page.page.id = "track.rack";
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host->frame(0, 0, -1);
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    REQUIRE(router.command({"fx.plugin.touch", 0, 6, 4}));
    REQUIRE(router.command({"fx.plugin.touch", 1, 16, 14}));
    const int touches = probe->screenTouches;
    SECTION("modal or navigation ends the contact on its last pixel")
    {
        SECTION("popup between frames") { ++page.ui.popupSerial; }
        SECTION("same device opened full size") { page.page.id = "track.rack.editor"; }
        router.frame(20);
        CHECK(probe->screenTouches == touches + 1);
        CHECK(probe->touchPhase == 2);
        CHECK(probe->touchX == 16);
        CHECK(probe->touchY == 14);
    }
    SECTION("a preset put a fresh instance in the same rack slot")
    {
        auto slot = host->presetFxSlot(0, 0, 0);
        REQUIRE(slot);
        const app::PluginPresets::Entry init{app::PluginPresets::Entry::Kind::Init, "INIT", {}, {}};
        REQUIRE(host->presets().load(*slot, init));
        router.frame(20);
    }
    const int after = probe->screenTouches;
    CHECK_FALSE(router.command({"fx.plugin.touch", 1, 42, 20}));
    CHECK_FALSE(router.command({"fx.plugin.touch", 2, 42, 20}));
    CHECK(probe->screenTouches == after);
    REQUIRE(router.command({"fx.plugin.touch", 0, 26, 12}));
    REQUIRE(router.command({"fx.plugin.touch", 2, 32, 18}));
    CHECK(probe->screenTouches == after + 2);
}

TEST_CASE("PluginFx: once SHIFT has a plug-in control of its own, its other knobs keep theirs, turned finely",
          "[app][plugin][fx]")
{
    using Keys = std::array<std::string_view, 6>;
    const Keys columns{"fx1.plugin.c1", "fx1.plugin.c2", "fx1.plugin.c3", "", "fx1.plugin.c5", "fx1.plugin.mix"};
    Keys none{};
    CHECK(app::track::shiftFallback(columns, none) == 0); // no SHIFT page: SHIFT already turns every knob finely
    CHECK(none == Keys{});
    Keys shifted{"fx1.plugin.c7", "", "", "", "", "fx1.plugin.c6"}; // slot 7 on knob 1, slot 6 under MIX
    CHECK(app::track::shiftFallback(columns, shifted) == 0b010110);
    CHECK(shifted == Keys{"fx1.plugin.c7", "fx1.plugin.c2", "fx1.plugin.c3", "", "fx1.plugin.c5", "fx1.plugin.c6"});
}

TEST_CASE("PluginHost: a SEND or MASTER EDITOR stays open and shown across a track change; an insert's closes",
          "[app][plugin][editor]")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe != nullptr);
    // MASTER and FX1 of track 1 hold the gain with a screen.
    rig.bus.replaceProject(withFxPlugin(*withFxPlugin(rig.bus.project(), 3, 0, 0, "test.mono"), 0, 0, 0, "test.mono"));
    auto host = rig.host();
    PageHost page;
    page.ui.selectedTrack = 1;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host->frame(0, 0, -1);
    REQUIRE(host->fx().live(0, engine::fxbank::kMasterSlot));
    const auto panel = [&] { return static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin")); };

    page.page.id = "mixer.busFx";
    page.ui.rackSlot = base::FxSlot::Master; // the mixer's DEVICE CHAIN shows MASTER
    REQUIRE(router.command({"fx.plugin.editor", 3, 0, 1}));
    router.frame(100);
    REQUIRE(panel()->slots[3].editor);
    const int closes = probe->screenCloses;
    page.ui.selectedTrack = 5; // MASTER belongs to no track: its EDITOR is the same one
    router.frame(200);
    CHECK(probe->screenCloses == closes);
    CHECK(panel()->slots[3].editor);
    CHECK(panel()->pixels != nullptr);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[3].columns[5] == "master.plugin.mix"); // the DEVICE CHAIN keeps knob 6 on the device MIX
    REQUIRE(router.command({"fx.plugin.editor", 3, 4, 0}));  // its own toggle closes it from here
    CHECK(probe->screenCloses == closes + 1);
    CHECK_FALSE(panel()->slots[3].editor);

    page.ui.selectedTrack = 1;
    page.page.id = "track.fx1";
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    router.frame(300);
    REQUIRE(panel()->slots[0].editor);
    page.ui.selectedTrack = 5; // an insert's: another track's slot shows, so it closes
    router.frame(400);
    CHECK(probe->screenCloses == closes + 2);
}

TEST_CASE("PluginHost: a plug-in that leaves its track or FX slot keeps the turns not autosaved yet for undo",
          "[app][plugin][undo]")
{
    FxRig rig;
    auto host = rig.host();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerPlugins(router, shared);
    app::track::registerEffects(router, shared);
    const auto indexOf = [](const auto& list, std::string_view id)
    {
        for (std::size_t i = 0; i < list.size(); ++i)
            if (list[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(router.command({"plugin.scan"}));
    const auto* tracks = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    const auto* effects = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(tracks != nullptr);
    REQUIRE(effects != nullptr);
    const int midi = indexOf(tracks->plugins, "test.synth.midi"), mono = indexOf(effects->plugins, "test.mono");
    REQUIRE(midi >= 0);
    REQUIRE(mono >= 0);

    // Track 1 with the synth, FX1 with the stereo gain, both saved, then turned (no autosave since).
    rig.bus.replaceProject(
        withFxPlugin(*withPlugin(rig.bus.project(), 0, 0, "test.synth.clap"), 0, 0, 0, "test.stereo"));
    std::uint32_t now = 0;
    const auto frames = [&]
    {
        for (int k = 0; k < 3; ++k)
        {
            rig.block();
            host->frame(now += 16, 0, -1);
        }
    };
    frames();
    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, 0));
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.5));
    REQUIRE(host->fx().node(0, 0)->instance().setValue(42, 60.0));
    frames();
    REQUIRE(host->save() == 2);
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.3));
    REQUIRE(host->fx().node(0, 0)->instance().setValue(42, 70.0));
    frames();

    SECTION("TRACK TYPE away and back")
    {
        rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                         base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                                                         static_cast<double>(model::TrackType::Sample)));
        frames();
        REQUIRE_FALSE(host->tracks().mounted(0, 0));
        REQUIRE(rig.bus.undo());
    }
    SECTION("SELECT PLUGIN another one, then undo")
    {
        REQUIRE(router.command({"plugin.select", 0, 0, midi}));
        frames();
        REQUIRE(host->tracks().ref(0, 0)->pluginId == "test.synth.midi");
        REQUIRE(rig.bus.undo());
    }
    SECTION("SELECT EFFECT PLUGIN another one, then undo")
    {
        REQUIRE(router.command({"fx.pluginSelect", 0, 0, mono}));
        frames();
        REQUIRE(host->fx().ref(0, 0)->pluginId == "test.mono");
        REQUIRE(rig.bus.undo());
    }
    frames();
    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(1) == Catch::Approx(0.3));
    CHECK(host->fx().node(0, 0)->instance().value(42) == 70.0);
}
TEST_CASE("PluginHost: the session store adopts the states a project names, from its bundle; a save takes them from "
          "there")
{
    Rig rig;
    const auto bytes = [](unsigned char c) { return std::vector<std::byte>(8, std::byte {c}); };
    const plugin::clap::StateStore bundleStore((rig.bundle / "plugins").string());
    const plugin::clap::StateStore session((rig.dir / "session").string());
    const auto inBundle = bundleStore.put(bytes(1)).value();
    const auto stale = session.put(bytes(2)).value(); // the project before's
    // A plug-in that is not installed: nothing mounts, the states are only files here.
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "no.such.plugin", inBundle));
    auto host = rig.host();
    host->frame(0, 0, -1);
    CHECK(fs::is_regular_file(session.pathOf(inBundle))); // copied in: SAVE AS, a move of the bundle need it not
    CHECK_FALSE(fs::exists(session.pathOf(stale)));
    fs::remove_all(rig.bundle / "plugins");
    CHECK(host->store().get(inBundle)); // from the session now
    const auto files = host->companions(rig.bus.project());
    REQUIRE(files.files.size() == 1);
    CHECK(files.files[0].first == plugin::clap::StateStore::fileNameOf(inBundle));
    CHECK(files.files[0].second == fs::path(session.pathOf(inBundle)));

    // OPEN of another project: the session follows it.
    rig.bus.replaceProject(withPlugin(model::Project {}, 0, kTrack, "no.such.plugin"));
    host->frame(16, 0, -1);
    CHECK(session.ids().empty());
}
TEST_CASE("PluginHost: paced loading opens a binary in the background; its slots wait, then come up a few a frame",
          "[plugin][loader]")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap");
    p = withPlugin(*p, 0, kTrack + 1, "test.synth.clap");
    p = withPlugin(*p, 0, kTrack + 2, "test.synth.clap");
    p = withPlugin(*p, 3, kTrack, "test.synth.clap"); // outside the window: mounted as stored state
    rig.bus.replaceProject(std::move(p));
    const auto binary = (rig.clapDir / "synth.clap").string();
    auto options = rig.options();
    options.pacedLoading = true;
    options.pace.bytesPerSecond = fs::file_size(binary) * 1000 / 150; // 150 ms
    options.mountsPerFrame = 2;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    const auto liveCount = [&] {
        return host.tracks().live(0, kTrack) + host.tracks().live(0, kTrack + 1) + host.tracks().live(0, kTrack + 2);
    };
    std::uint32_t now = 1;
    host.frame(now, 0, -1);
    REQUIRE(host.scanner() != nullptr);
    REQUIRE(host.loader() != nullptr);
    CHECK(liveCount() == 0); // its binary is being read
    CHECK_FALSE(host.projectReady());
    CHECK_FALSE(host.tracks().mounted(3, kTrack));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (liveCount() == 0 && std::chrono::steady_clock::now() < until)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        host.frame(now += 16, 0, -1);
    }
    REQUIRE(host.loader()->state(binary) == plugin::clap::LibraryLoader::State::Ready);
    const auto load = host.loader()->load(binary);
    REQUIRE(load.has_value());
    CHECK(load->plannedMs >= 149);
    CHECK(load->readMs + 1 >= load->plannedMs);
    CHECK_FALSE(host.projectReady());
    CHECK(liveCount() == 2); // Options::mountsPerFrame of the window's slots on the frame it is ready
    CHECK(host.tracks().mounted(3, kTrack)); // stored state costs no instance: not counted
    host.frame(now += 16, 0, -1);
    CHECK(liveCount() == 3);
    CHECK(host.projectReady());
}

TEST_CASE("PluginHost: a queued scene mounts every ready plug-in in its first frame", "[plugin][loader]")
{
    Rig rig;
    constexpr int queued = 1, current = 2;
    auto p = withPlugin(rig.bus.project(), queued, kTrack, "test.synth.clap");
    p = withPlugin(*p, queued, kTrack + 1, "test.synth.clap");
    p = withPlugin(*p, current, kTrack, "test.synth.clap");
    p = withPlugin(*p, current, kTrack + 1, "test.synth.clap");
    rig.bus.replaceProject(std::move(p));
    REQUIRE(rig.libraries.acquire((rig.clapDir / "synth.clap").string()));

    auto options = rig.options();
    options.pacedLoading = true;
    options.mountsPerFrame = 1;
    app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                         std::move(options));
    host.frame(1, current, queued);
    CHECK(host.tracks().live(queued, kTrack));
    CHECK(host.tracks().live(queued, kTrack + 1));
    CHECK(host.tracks().live(current, kTrack));
    CHECK_FALSE(host.tracks().live(current, kTrack + 1));
    host.frame(17, current, queued);
    CHECK(host.tracks().live(current, kTrack + 1));
}

// The sp16plugins conformance plug-in (sp16plugins/conformance) checks every call its host makes against SPEC.md. It
// runs where it is installed on the plug-in search path (CLAP_PATH can point at the folder it was built in).
TEST_CASE("PluginHost: the sp16plugins conformance plug-in sees no rule broken", "[plugin][clap-rules][conformance]")
{
    std::string kit;
    for (const auto& path : plugin::scan::Scanner::findBinaries(plugin::scan::Scanner::defaultSearchPaths()))
        if (fs::path(path).filename() == "sp16plugins-conformance.clap")
            kit = path;
    if (kit.empty())
        SKIP("sp16plugins-conformance.clap is not installed (CLAP_PATH can point at its folder)");

    base::os::DynLib lib; // outlives the host: the report is read once the host has let go of everything
    sp16plugins_conformance_report_fn report = nullptr;
    {
        Rig rig;
        const auto copy = rig.clapDir / "sp16plugins-conformance.clap"; // away from the kit's deliberately broken ones
        fs::copy_file(kit, copy);
        auto opened = base::os::DynLib::open(copy.string());
        REQUIRE(opened);
        lib = std::move(opened.value());
        report = lib.function<sp16plugins_conformance_report_fn>(SP16PLUGINS_CONFORMANCE_REPORT_SYMBOL);
        REQUIRE(report != nullptr);
        auto p = withPlugin(rig.bus.project(), 0, 0, SP16PLUGINS_CONFORMANCE_INSTRUMENT_ID);
        p = withPlugin(*p, 0, 1, SP16PLUGINS_CONFORMANCE_PARAMS_ONLY_ID);
        p = withFxPlugin(*p, 0, 0, 0, SP16PLUGINS_CONFORMANCE_STEREO_FX_ID); // FX1 of track 1
        p = withFxPlugin(*p, 1, 0, 1, SP16PLUGINS_CONFORMANCE_MONO_FX_ID);   // FX2 of track 2
        for (int track = 0; track < 2; ++track)
            for (std::size_t step = 0; step < 16; step += 3)
                p->scenes[0].patterns[0].cells[static_cast<std::size_t>(track)][step].trig = model::Trig::Full;
        rig.bus.replaceProject(std::move(p));
        auto& sync = rig.engine.sync();
        rig.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& project) { sync.apply(c, project); });
        sync.installScene(rig.bus.project(), 0);
        sync.installPattern(rig.bus.project(), 0, 0);

        plugintest::AudioThread audio; // process() is never on the main thread
        app::PluginHost host(rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&] { return rig.bundle; },
                             rig.options());
        std::uint32_t now = 0;
        const auto run = [&](int frames) {
            for (int f = 0; f < frames; ++f)
            {
                host.frame(now += 16, 0, -1);
                rig.bus.flush();
                audio.run([&] {
                    for (int b = 0; b < 11; ++b) // 16 ms
                        rig.engine.engine().processBlock();
                });
                rig.engine.collect();
            }
        };
        run(8);
        REQUIRE(host.tracks().live(0, 0));
        REQUIRE(host.tracks().live(0, 1));
        REQUIRE(host.fx().live(0, engine::fxbank::insertSlot(0, 0)));
        REQUIRE(host.fx().live(0, engine::fxbank::insertSlot(1, 1)));
        domain::Performer perf(rig.bus, &rig.engine.bridge());

        for (int track = 0; track < 2; ++track)
        {
            perf.setSelected(track);
            perf.setPadMode(domain::PadMode::Scale);
            for (int pad = 0; pad < 16; ++pad)
                perf.padPress(pad, 100);
            run(4);
            for (int pad = 0; pad < 16; ++pad)
                perf.padRelease(pad);
            run(4);
        }
        perf.play();
        run(40);

        auto& synth = host.tracks().node(0, 0)->instance();
        {
            plugin::clap::PluginScreen screen(synth);
            REQUIRE(screen.version() == 2);
            REQUIRE(screen.open());
            for (int phase = 0; phase < 3; ++phase)
            {
                screen.frame(now);
                screen.touch(phase, 100 + phase, 100);
                run(3);
            }
            screen.selectorTurn(1);
            screen.selectorPush();
            screen.frame(now);
            run(4);
        }
        for (auto* instance : {&synth, &host.tracks().node(0, 1)->instance()})
            for (const auto& param : instance->params())
                if (! param.readOnly())
                {
                    CHECK(instance->beginEdit(param.id));
                    CHECK(instance->edit(param.id, param.minValue + 0.7 * (param.maxValue - param.minValue)));
                    CHECK(instance->endEdit(param.id));
                    run(1);
                }
        synth.requestRestart(); // with notes of the pattern held
        run(20);
        CHECK(host.save(true) > 0);

        // Another instrument takes the track while everything sounds; the transport stops; Undo brings the first back.
        REQUIRE(domain::plugins::setTrackPlugin(rig.bus, 0, 0, SP16PLUGINS_CONFORMANCE_PARAMS_ONLY_ID, "Params"));
        run(200);
        CHECK(host.tracks().live(0, 0));
        perf.stop();
        run(20);
        REQUIRE(rig.bus.undo());
        run(200);
        REQUIRE(host.tracks().live(0, 0));
    }

    const auto* seen = report(SP16PLUGINS_CONFORMANCE_FINAL);
    for (std::uint32_t i = 0; i < seen->violation_count; ++i)
    {
        const auto& v = seen->violations[i];
        FAIL_CHECK("SPEC " << v.section << " " << v.code << " " << v.plugin_id << " x" << v.count << ": " << v.message);
    }
    for (std::uint32_t i = 0; i < seen->warning_count; ++i)
        UNSCOPED_INFO("SPEC " << seen->warnings[i].section << ": " << seen->warnings[i].message);
    CHECK(seen->violation_total == 0);
    CHECK(seen->live_instances == 0);
    CHECK(seen->held_notes == 0);
    CHECK(seen->note_ons > 40);
    CHECK(seen->note_ons <= seen->note_offs + seen->note_chokes);
    CHECK(seen->param_values > 0);
    CHECK(seen->renders_v2 > 0);
    CHECK(seen->state_saves > 0);
    CHECK(seen->state_loads > 0);
    CHECK(seen->max_block <= 64);
}
#endif
