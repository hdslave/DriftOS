// Live instrument and insert edits must survive track and scene operations before the next autosave.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/StickFolders.h"
#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/Packages.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"

#include "fixtures/clap/StateProbe.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
constexpr const char* kSynth = "test.state.synth";
constexpr const char* kEffect = "test.state.effect";
constexpr int kTrack = 2;
constexpr std::uint32_t kFrameMs = 16;
constexpr std::uint32_t kLevel = 1;

model::PluginInstrument& instrument(model::Project& p, int scene, int track)
{
    return p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-save-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen", session = dir / "session";
    base::os::DynLib library; // the fixture stays loaded, with its counts, for the whole test
    ClapStateProbe* probe = nullptr;
    plugin::clap::DsoRegistry libraries; // outlives the engine (its queues may still hold plug-ins)
    app::EngineHost engine {2, 0, 44100.0};
    app::Document document;
    edit::CommandBus& bus = document.bus();
    std::unique_ptr<app::PluginHost> host;
    std::uint32_t now = kFrameMs;
    int scene = 0;

    Rig() : document({.dataDir = cleared(dir) / "data", .resume = false, .autosave = false})
    {
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_state_fixture.clap", clapDir / "state.clap");
        auto opened = base::os::DynLib::open((clapDir / "state.clap").string());
        REQUIRE(opened);
        library = std::move(opened.value());
        const auto probeFn = library.function<ClapStateProbeFn>("clap_state_probe");
        REQUIRE(probeFn != nullptr);
        probe = probeFn();
        probe->stateBytes = 64;
        probe->failSaves = false;
        auto p = std::make_unique<model::Project>(bus.project());
        p->scenes[0].tracks[kTrack].type = model::TrackType::Plugin;
        instrument(*p, 0, kTrack).id = kSynth;
        bus.replaceProject(std::move(p));
    }
    ~Rig()
    {
        if (hook_ >= 0)
        {
            engine.sync().removeExchangeHook(hook_);
            bus.setApplyHook({});
        }
        if (host)
            host->detach(document);
        host.reset();
        fs::remove_all(dir);
    }
    static const fs::path& cleared(const fs::path& d)
    {
        fs::remove_all(d);
        return d;
    }
    app::PluginHost& start()
    {
        // Give the render engine the same instrument and insert routes as the document.
        engine.sync().installScene(bus.project(), 0);
        engine.engine().processBlock();
        app::PluginHost::Options o;
        o.scan.probeExe = CLAP_PROBE_TOOL;
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.sessionFolder = session.string();
        host = std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; },
                                                 std::move(o));
        host->attach(document);
        host->scanAtBoot();
        frame();
        REQUIRE(host->tracks().live(0, kTrack));
        return *host;
    }
    // The engine and the host follow the project's edits, as in the program (two tracks that change places).
    void follow()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        hook_ = engine.sync().addExchangeHook([this](int s, int a, int b) { host->exchange(s, a, b); });
    }
    void addInsert(int track)
    {
        auto p = std::make_unique<model::Project>(bus.project());
        auto& t = p->scenes[0].tracks[static_cast<std::size_t>(track)];
        t.insertFx[0].type = model::EffectType::Plugin;
        t.insertFx[0].plugin.id = kEffect;
        bus.replaceProject(std::move(p));
    }
    double heard(int track = kTrack) const { return host->tracks().node(scene, track)->instance().value(kLevel); }
    void frame()
    {
        engine.engine().processBlock();
        host->frame(now += kFrameMs, scene, -1);
    }
    void rest(std::uint32_t ms)
    {
        for (std::uint32_t t = 0; t < ms; t += kFrameMs)
            frame();
    }
    // A knob that turns for `ms`, one new value a frame; the last value.
    double turn(std::uint32_t ms, int track = kTrack)
    {
        double value = 0;
        for (std::uint32_t t = 0; t < ms; t += kFrameMs)
        {
            value = static_cast<double>(++turns_ % 997) / 997.0;
            REQUIRE(host->tracks().node(0, track)->instance().setValue(kLevel, value));
            frame();
        }
        return value;
    }
    const std::string& named(int track = kTrack) const { return instrumentOf(track).state; }
    const model::PluginInstrument& instrumentOf(int track) const
    {
        return bus.project().scenes[0].tracks[static_cast<std::size_t>(track)].plugin;
    }
    // The knob in a stored state (-1: there is none under this name).
    double level(const std::string& id) const { return levelIn(host->store(), id); }
    static double levelIn(const plugin::clap::StateStore& store, const std::string& id)
    {
        const auto bytes = store.get(id);
        double value = -1;
        if (bytes && bytes.value().size() >= sizeof(value))
            std::memcpy(&value, bytes.value().data(), sizeof(value));
        return value;
    }

private:
    int turns_ = 0, hook_ = -1;
};
} // namespace

TEST_CASE("plug-in saves: an edit of whole tracks and scenes, its undo and its redo have the sounds that were heard",
          "[plugin][state][undo]")
{
    constexpr int kOther = kTrack + 3, kScene = 5;
    Rig rig;
    rig.addInsert(kTrack);
    auto& host = rig.start();
    rig.follow();
    app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "data", [&] { return rig.document.bundle(); });
    app::AppContext context;
    context.bus = &rig.bus;
    context.document = &rig.document;
    context.samples = &samples;
    context.plugins = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto command = [&](std::string_view id, int x, int y = 0, int z = 0)
    { return router.command({id, x, y, z}); };
    const auto effect = [&](int track) -> plugin::clap::Instance& {
        return host.fx().node(rig.scene, engine::fxbank::insertSlot(track, 0))->instance();
    };
    rig.turn(320);
    rig.rest(3000);
    const auto older = rig.named();
    REQUIRE_FALSE(older.empty());
    const double last = rig.turn(320); // the project names the state from before these turns
    REQUIRE(effect(kTrack).setValue(kLevel, 0.125));
    rig.frame();
    REQUIRE(rig.named() == older);

    SECTION("the plug-in cannot capture the turn before a track is deleted")
    {
        rig.probe->failSaves = true;
        REQUIRE_FALSE(command("track.delete", 0, kTrack, 1));
        rig.probe->failSaves = false;
        rig.rest(100);
        REQUIRE(host.tracks().live(0, kTrack));
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
    }
    SECTION("a failed store write leaves the track intact and deleting it can be retried")
    {
        const auto backup = rig.dir / "old-session";
        fs::rename(rig.session, backup);
        std::ofstream(rig.session) << "a file blocks the session folder";
        REQUIRE_FALSE(command("track.delete", 0, kTrack, 1));
        rig.rest(100);
        REQUIRE(host.tracks().live(0, kTrack));
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
        fs::remove(rig.session);
        fs::rename(backup, rig.session);
        REQUIRE(command("track.delete", 0, kTrack, 1));
        rig.rest(100);
        REQUIRE(rig.bus.undo());
        rig.rest(100);
        REQUIRE(host.tracks().live(0, kTrack));
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
    }
    SECTION("a track copied and pasted")
    {
        REQUIRE(command("track.copy", 0, kTrack, 1));
        REQUIRE(command("track.paste", 0, kOther, 1));
        rig.rest(100);
        CHECK(rig.heard(kOther) == last);
        CHECK(effect(kOther).value(kLevel) == 0.125);
        const double pasted = rig.turn(320, kOther);
        REQUIRE(rig.bus.undo());
        rig.rest(100);
        REQUIRE_FALSE(host.tracks().live(0, kOther));
        REQUIRE(rig.bus.redo());
        rig.rest(100);
        CHECK(rig.heard(kOther) == pasted);
    }
    SECTION("a track pasted over it, or deleted, and back")
    {
        const bool paste = GENERATE(true, false);
        if (paste)
            REQUIRE(command("track.copy", 0, kOther, 1));
        REQUIRE(command(paste ? "track.paste" : "track.delete", 0, kTrack, 1));
        rig.rest(100);
        REQUIRE_FALSE(host.tracks().live(0, kTrack));
        REQUIRE(rig.bus.undo());
        rig.rest(100);
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
    }
    SECTION("two tracks exchanged and back: the plug-ins move with them")
    {
        auto* node = host.tracks().node(0, kTrack);
        REQUIRE(command("track.exchange", 0, kTrack, kOther));
        rig.frame();
        CHECK(host.tracks().node(0, kOther) == node);
        SECTION("the turns before it are written meanwhile") { rig.rest(4000); }
        SECTION("at once") {}
        REQUIRE(rig.bus.undo());
        rig.frame();
        CHECK(host.tracks().node(0, kTrack) == node); // not mounted again with an older sound
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
        rig.rest(3000);
        CHECK(rig.level(rig.named()) == last);
    }
    SECTION("a scene copied, exchanged, deleted, imported over")
    {
        const std::string what =
            GENERATE(as<std::string> {}, "scene.copyTo", "scene.paste", "scene.swap", "scene.delete", "import");
        CAPTURE(what);
        auto& source = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
        if (what == "import")
        {
            // Prepare the file without the UI export's recovery write. The import must capture the pending turn.
            const auto folder = rig.document.dataDir() / base::stick::kScenes;
            fs::create_directories(folder);
            REQUIRE(domain::packages::exportScene(rig.bus.project(), kScene, "Other", folder, {}));
            REQUIRE(rig.named() == older);
            REQUIRE_FALSE(source.scenePacks().empty());
            bool ok = false;
            source.importScene(source.scenePacks().at(0), [&](bool k, std::string) { ok = k; }, 0);
            samples.workers().drain();
            REQUIRE(ok);
        }
        else if (what == "scene.paste")
        {
            REQUIRE(command("scene.copy", 0));
            REQUIRE(command("scene.paste", kScene));
        }
        else
            REQUIRE(command(what, 0, kScene));
        rig.rest(100);
        const auto& there = rig.bus.project().scenes[kScene].tracks[kTrack];
        if (what != "import" && what != "scene.delete")
        {
            CHECK(rig.level(there.plugin.state) == last);
            CHECK(rig.level(there.insertFx[0].plugin.state) == 0.125);
        }
        REQUIRE(rig.bus.undo());
        rig.rest(100);
        REQUIRE(host.tracks().live(0, kTrack));
        CHECK(rig.heard() == last);
        CHECK(effect(kTrack).value(kLevel) == 0.125);
    }
}

TEST_CASE("plug-in saves: retry the same undo after the plug-in recovers", "[plugin][state][undo]")
{
    constexpr int other = kTrack + 3;
    Rig rig;
    auto& host = rig.start();
    rig.follow();
    app::AppContext context;
    context.bus = &rig.bus;
    context.document = &rig.document;
    context.plugins = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    rig.turn(320);
    REQUIRE(router.command({"track.copy", 0, kTrack, 1}));
    REQUIRE(router.command({"track.paste", 0, other, 1}));
    rig.rest(100);
    const double last = rig.turn(320, other);
    rig.probe->failSaves = true;
    REQUIRE_FALSE(rig.bus.undo());
    REQUIRE(rig.bus.canUndo());
    REQUIRE_FALSE(rig.bus.canRedo());
    rig.rest(100);
    REQUIRE(rig.heard(other) == last);
    rig.probe->failSaves = false;
    REQUIRE(rig.bus.undo());
    rig.rest(100);
    CHECK_FALSE(host.tracks().live(0, other));
    REQUIRE(rig.bus.redo());
    rig.rest(100);
    REQUIRE(host.tracks().live(0, other));
    CHECK(rig.heard(other) == last);
}

TEST_CASE("plug-in saves: a failed track is only needed for an edit involving that track", "[plugin][state][undo]")
{
    constexpr int other = kTrack + 3;
    Rig rig;
    auto& host = rig.start();
    rig.follow();
    app::AppContext context;
    context.bus = &rig.bus;
    context.document = &rig.document;
    context.plugins = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto last = rig.turn(320);
    const int before = rig.probe->saves;
    rig.probe->failSaves = true;
    CHECK(router.command({"track.copy", 0, other, 1}));
    CHECK(rig.probe->saves == before);
    CHECK_FALSE(router.command({"track.copy", 0, kTrack, 1}));
    CHECK(rig.probe->saves == before + 1);
    CHECK(rig.heard() == last);
    rig.probe->failSaves = false;
    REQUIRE(router.command({"track.copy", 0, kTrack, 1}));
    REQUIRE(router.command({"track.paste", 0, other, 1}));
    rig.rest(100);
    REQUIRE(host.tracks().live(0, other));
    CHECK(rig.heard(other) == last);
}

TEST_CASE("plug-in saves: TRACK ALL leaves a scene's send effect alone", "[plugin][state][undo]")
{
    Rig rig;
    auto p = std::make_unique<model::Project>(rig.bus.project());
    auto& send = p->scenes[0].sendFx;
    send.type = model::EffectType::Plugin;
    send.plugin.id = kEffect;
    rig.bus.replaceProject(std::move(p));
    auto& host = rig.start();
    app::AppContext context;
    context.bus = &rig.bus;
    context.document = &rig.document;
    context.plugins = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    REQUIRE(host.fx().live(0, engine::fxbank::kSendSlot));
    auto& instance = host.fx().node(0, engine::fxbank::kSendSlot)->instance();
    REQUIRE(instance.setValue(kLevel, 0.125));
    rig.frame();

    const int before = rig.probe->saves;
    rig.probe->failSaves = true;
    CHECK(router.command({"track.copy", 0, -1, 1}));
    CHECK(rig.probe->saves == before);
    CHECK_FALSE(router.command({"scene.copy", 0}));
    CHECK(rig.probe->saves == before + 1);
    rig.probe->failSaves = false;
    REQUIRE(router.command({"scene.copy", 0}));
    CHECK(rig.level(rig.bus.project().scenes[0].sendFx.plugin.state) == 0.125);
}
#endif
