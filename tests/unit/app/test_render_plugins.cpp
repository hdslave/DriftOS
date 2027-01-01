// RENDER AUDIO with CLAP plug-ins (domain::render over app/PluginHost::forRender): a render of a PLUGIN track's
// instrument through a CLAP gain on its insert and on MASTER equals the live engine's output of the same blocks (the
// MIX, and the track's stem against a live engine without MASTER); it hears the plug-ins as they are live now, not as
// last saved (a state held in memory, a preset with no state included), and leaves the autosave its work; its own
// instances take clap.render's offline mode (where a plug-in may allocate in its audio calls) and get their main-thread
// work between blocks on the render's clock; a render cancelled midway releases every instance at once and in turn (the
// strict fixture's CLAP rules); a plug-in that cannot be loaded renders as missing, as live, and the render says
// which; RENDER AUDIO through the router hosts them.
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/MidiFxEdits.h"
#include "domain/Render.h"
#include "domain/SceneOps.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/plugin/PluginFreezeView.h"
#include "gui/screens/render/RenderHost.h"
#include "gui/widgets/ScaleMap.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "plugin/clap/Presets.h"
#include "plugin/host/PluginRef.h"
#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"
#include "unit/engine/VoiceHarness.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/FixtureProbe.h"

#include <clap/ext/render.h>
#include <clap/factory/preset-discovery.h>

#include "plugin/clap/StateFiles.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace rd = domain::render;
constexpr int kSynth = 2;
const int kFx1 = engine::fxbank::insertSlot(kSynth, 0);
constexpr int kMaster = engine::fxbank::kMasterSlot;
constexpr clap_id kGain = 42;     // the effect fixture's gain: 0–100 %, 25 by default
constexpr clap_id kSynthGain = 1; // the behaviour fixture's: 0–2, 1 by default

model::EffectSlot& fxOf(model::Project& p, int slot, int scene, int track)
{
    return const_cast<model::EffectSlot&>(domain::fxSlotOf(p, slot, scene, track)); // the test's own project
}

// One bar at 120 BPM: track 3 a PLUGIN track playing `synth` on every beat, effect `insert` in its FX1 and `master` on
// MASTER ("" = none), both at MIX 100 %.
std::unique_ptr<model::Project> song(const std::string& synth, const std::string& insert, const std::string& master)
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (std::size_t s = 0; s < 16; s += 4)
        pat.cells[kSynth][s].trig = model::Trig::Full;
    auto& t = p->scenes[0].tracks[kSynth];
    t.type = model::TrackType::Plugin;
    t.plugin.id = synth;
    const auto put = [&](int slot, int track, const std::string& id) {
        if (id.empty())
            return;
        auto& fx = fxOf(*p, slot, 0, track);
        fx.type = model::EffectType::Plugin;
        fx.params[5] = 1.0;
        fx.plugin.id = id;
    };
    put(0, kSynth, insert);
    put(3, 0, master);
    return p;
}

// The live side: the CLAP folder (the behaviour and effect fixtures), the live engine with the project installed by
// its EngineSync, and app/PluginHost on it.
struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("render-plugins-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    fs::path autosave;                   // the open project's autosave copy, as the document's ("" = none)
    plugin::clap::DsoRegistry libraries; // outlives the engines
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    std::unique_ptr<app::PluginHost> host;
    std::uint32_t now = 0;
    int scene = 0; // the plug-in host's current scene: only its slots (and the queued scene's) are loaded
    int queued = -1;
    float load = 0.0f, ceiling = 0.0f; // the host's DSP check (ceiling 0: off), set before the first open()
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};

    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap");
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
    }
    ~Rig()
    {
        host.reset();
        bus.setApplyHook({});
        fs::remove_all(dir);
    }
    void open(std::unique_ptr<model::Project> p)
    {
        bus.replaceProject(std::move(p));
        if (! host)
        {
            app::PluginHost::Options o;
            o.scan.probeExe = CLAP_PROBE_TOOL;
            o.scan.workDir = dir.string();
            o.searchPaths = {clapDir.string()};
            o.lv2Paths = {LV2_FIXTURE_DIR};
            o.background = false;
            o.autosaveMs = 1u << 30; // save() by hand
            o.sessionFolder = (dir / "session").string();
            o.dspCeiling = ceiling;
            o.audioLoad = [this] { return load; };
            o.autosaveCopy = [this] { return autosave; };
            host = std::make_unique<app::PluginHost>(
                libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; }, std::move(o));
        }
        frame();
    }
    void save(const fs::path& to)
    {
        REQUIRE(host->saveFor(to));
        services::store::SaveOptions options;
        options.folders.push_back(host->companions(bus.project()));
        REQUIRE(services::store::saveBundle(bus.project(), to, options));
    }
    void frame() { host->frame(now += 16, scene, queued); }
    // One live block (the test's thread as the audio thread, as a render's own), then the UI frame.
    void block()
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = engine::Engine::kInputs;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            engine.engine().process(io);
        }
        frame();
    }
    // The live engine driven as a render drives its own (domain/Render.cpp): scene 1 pattern 1 asked for, 16 stopped
    // blocks, PLAY, then `frames` of the main output.
    rd::Rendered take(std::size_t frames)
    {
        engine::bridge::SwitchMsg m;
        m.op = engine::bridge::SwitchOp::Request;
        REQUIRE(engine.bridge().post(m));
        for (int k = 0; k < 16; ++k)
            block();
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        rd::Rendered t;
        const auto port = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::Main));
        while (t.left.size() < frames)
        {
            block();
            t.left.insert(t.left.end(), bufs[port].begin(), bufs[port].end());
            t.right.insert(t.right.end(), bufs[port + 1].begin(), bufs[port + 1].end());
        }
        t.left.resize(frames);
        t.right.resize(frames);
        return t;
    }
};

rd::Rendered render(const model::Project& p, const rd::Job& job, const rd::Plugins& plugins,
                    const rd::SampleLookup& samples = {})
{
    rd::OfflineRender r(p, job, samples, plugins);
    for (int guard = 0; r.step(256) && guard < 100000; ++guard)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float peak(const std::vector<float>& v)
{
    float m = 0;
    for (float x : v)
        m = std::max(m, std::fabs(x));
    return m;
}

// Plug-ins from the build's fixture folder directly (no scan): the binary by the plug-in id's fixture, no stored
// states.
rd::Plugins fixturePlugins(plugin::clap::DsoRegistry& registry)
{
    rd::Plugins with;
    with.registry = &registry;
    with.binary = [](const plugin::host::PluginRef& ref) -> base::Result<std::string> {
        if (ref.pluginId.rfind("test.synth.", 0) == 0)
            return plugintest::behaviourFixture();
        return plugintest::effectFixture();
    };
    with.state = [](const std::string& id) {
        return base::Result<std::vector<std::byte>>::failure("The plug-in state is missing", id);
    };
    return with;
}

// A burst of `frames` at 0.5 (mono).
struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    Burst(const Burst&) = delete;
    Burst& operator= (const Burst&) = delete;
    dsp::SampleBuffer* buffer = nullptr;
};

// The strict effect fixture's probe (FixtureProbe.h), the library held open by the test: counts since construction.
class Strict
{
public:
    using Count = std::atomic<int> ClapFixtureProbe::*;
    Strict()
    {
        auto lib = base::os::DynLib::open(plugintest::effectFixture());
        REQUIRE(lib);
        lib_ = std::move(lib.value());
        const auto fn = lib_.function<ClapFixtureProbeFn>("clap_fixture_probe");
        REQUIRE(fn != nullptr);
        probe_ = fn();
        for (Count c : kCounts)
            was_.emplace_back(c, (probe_->*c).load());
    }
    const ClapFixtureProbe* operator->() const noexcept { return probe_; }
    int delta(Count c) const
    {
        for (const auto& [k, v] : was_)
            if (k == c)
                return (probe_->*c).load() - v;
        return 0;
    }

private:
    static constexpr Count kCounts[] = {&ClapFixtureProbe::inits,
                                        &ClapFixtureProbe::deinits,
                                        &ClapFixtureProbe::instances,
                                        &ClapFixtureProbe::processing,
                                        &ClapFixtureProbe::starts,
                                        &ClapFixtureProbe::stops,
                                        &ClapFixtureProbe::outOfTurn,
                                        &ClapFixtureProbe::wrongThread,
                                        &ClapFixtureProbe::heldKeys,
                                        &ClapFixtureProbe::refusedInits,
                                        &ClapFixtureProbe::strayDeinits,
                                        &ClapFixtureProbe::deinitsWithLiveInstances,
                                        &ClapFixtureProbe::activeFlushesOffAudio,
                                        &ClapFixtureProbe::processCalls};
    base::os::DynLib lib_;
    ClapFixtureProbe* probe_ = nullptr;
    std::vector<std::pair<Count, int>> was_;
};
} // namespace

TEST_CASE("Render with plug-ins: the MIX and a stem equal the live engine's output of the same blocks")
{
    Rig rig;
    auto full = song("test.synth.clap", "test.stereo", "test.stereo");
    auto live = std::make_unique<model::Project>(*full);
    rd::Job job;
    SECTION("MIX") {}
    SECTION("the track's stem")
    {
        // The stem's engine has no MASTER (domain/Render.cpp): the live one plays it the same way.
        job.source = rd::Source::Track;
        job.track = kSynth;
        fxOf(*live, 3, 0, 0).type = model::EffectType::Off;
    }
    rig.open(std::move(live));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE(rig.host->fx().live(0, kFx1));
    // A live edit of each plug-in, not saved: the render hears it too.
    REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 0.5));
    REQUIRE(rig.host->fx().node(0, kFx1)->instance().setValue(kGain, 60.0));
    if (rig.host->fx().live(0, kMaster))
        REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 50.0));
    for (int k = 0; k < 4; ++k)
        rig.block(); // stopped: the edits reach the plug-ins

    auto copy = std::make_unique<model::Project>(*full); // the whole project, MASTER too: a stem's job drops it
    const auto offline = render(*copy, job, rig.host->forRender(*copy));
    REQUIRE(offline.left.size() == 88200);
    CHECK(offline.missing.empty());
    REQUIRE(peak(offline.left) > 0.01f);

    const auto heard = rig.take(offline.left.size());
    std::size_t first = 0;
    while (first < heard.left.size() && heard.left[first] == offline.left[first] &&
           heard.right[first] == offline.right[first])
        ++first;
    INFO("first difference at frame " << first);
    CHECK(heard.left == offline.left);
    CHECK(heard.right == offline.right);
}

TEST_CASE("Render with plug-ins: a plug-in that listens to a track hears it in the MIX as live, not in its "
          "stem or its Freeze",
          "[track-input][pluginfreeze]")
{
    constexpr int kListener = 5;
    Rig rig;
    auto full = song("test.synth.clap", "", "");
    full->scenes[0].tracks[kSynth].volume = 0; // what is heard is the listener's
    auto& t = full->scenes[0].tracks[kListener];
    t.type = model::TrackType::Plugin;
    t.plugin.id = "test.tracks";
    rig.open(std::make_unique<model::Project>(*full));
    REQUIRE(rig.host->tracks().live(0, kListener));
    auto& fx = plugintest::introspect(rig.host->tracks().node(0, kListener)->instance());
    fx.reset();
    fx.wantTrack[0] = kSynth + 1;
    for (int k = 0; k < 4; ++k)
        rig.block();

    auto copy = std::make_unique<model::Project>(*full);
    const auto mix = render(*copy, rd::Job {}, rig.host->forRender(*copy));
    CHECK(mix.missing.empty());
    REQUIRE(peak(mix.left) > 0.01f);
    const auto live = rig.take(mix.left.size());
    CHECK(live.left == mix.left);
    CHECK(live.right == mix.right);

    rd::Job job;
    job.source = rd::Source::Track;
    job.track = kListener;
    for (const bool freeze : {false, true})
    {
        CAPTURE(freeze);
        job.instrumentOnly = freeze;
        auto alone = std::make_unique<model::Project>(*full);
        const auto stem = render(*alone, job, rig.host->forRender(*alone));
        CHECK(stem.missing.empty());
        REQUIRE_FALSE(stem.left.empty());
        CHECK(peak(stem.left) == 0.0f);
    }
    CHECK(fx.wantedMain == 0);
    CHECK(fx.wrongThread == 0);
    fx.reset();
}

TEST_CASE("Render with plug-ins: CLAP and LV2 instruments and effects render through the same host")
{
    Rig rig;
    const bool lv2Instrument = GENERATE(false, true);
    auto project = song(lv2Instrument ? "lv2:urn:hdslave:test:synth" : "test.synth.clap",
                        lv2Instrument ? "test.stereo" : "lv2:urn:hdslave:test:gain", {});
    auto& inserts = project->scenes[0].tracks[kSynth].insertFx;
    std::swap(inserts[0], inserts[2]);
    const int fx3 = engine::fxbank::insertSlot(kSynth, 2);
    auto copy = std::make_unique<model::Project>(*project);
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE(rig.host->fx().live(0, fx3));

    auto& lv2 = lv2Instrument ? rig.host->tracks().node(0, kSynth)->instance()
                              : rig.host->fx().node(0, fx3)->instance();
    REQUIRE(lv2.setValue(lv2Instrument ? 2u : 4u, 0.35));
    for (int k = 0; k < 4; ++k)
        rig.block();

    const auto offline = render(*copy, rd::Job {}, rig.host->forRender(*copy));
    REQUIRE(offline.left.size() == 88200);
    CHECK(offline.missing.empty());
    CHECK(peak(offline.left) > 0.01f);
    const auto live = rig.take(offline.left.size());
    CHECK(live.left == offline.left);
    CHECK(live.right == offline.right);
}

TEST_CASE("Render with plug-ins: the plug-ins as they are live now, not as last saved; the autosave keeps its work")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", "test.stereo"));
    REQUIRE(rig.host->fx().live(0, kMaster));
    rd::Job job;
    // Inside the first note (past the block in which MASTER wakes and fades from its dry path into the plug-in).
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    auto before = std::make_unique<model::Project>(rig.bus.project());
    const float saved = level(render(*before, job, rig.host->forRender(*before))); // the defaults: gain 25 %
    REQUIRE(saved > 0.01f);

    // Edited live, not saved: the project still names the default state.
    REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 60.0));
    REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 0.5));
    for (int k = 0; k < 4; ++k)
        rig.block();
    REQUIRE(rig.bus.project().scenes[0].masterFx.plugin.state.empty());
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const auto plugins = rig.host->forRender(*copy);
    const auto& master = copy->scenes[0].masterFx.plugin.state;
    CHECK(master.rfind("sha256:", 0) == 0);
    CHECK(copy->scenes[0].tracks[kSynth].plugin.state.rfind("sha256:", 0) == 0);
    CHECK(rig.bus.project().scenes[0].masterFx.plugin.state.empty()); // the copy only
    CHECK_FALSE(fs::exists(rig.bundle / "plugins"));                  // nothing written
    CHECK(plugin::clap::StateStore((rig.dir / "session").string()).ids().empty());
    const float now = level(render(*copy, job, plugins));
    CHECK(now == Catch::Approx(saved * 0.5f * 60.0f / 25.0f).epsilon(1e-4));

    // The autosave still writes what the render heard, under the same id.
    CHECK(rig.host->save() == 2);
    CHECK(rig.bus.project().scenes[0].masterFx.plugin.state == master);
    CHECK(rig.bus.project().scenes[0].tracks[kSynth].plugin.state == copy->scenes[0].tracks[kSynth].plugin.state);
}

TEST_CASE("Render with plug-ins: a slot's state held in memory (no bundle yet) and a preset with no state, as live")
{
    Rig rig;
    rd::Job job;
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    SECTION("a state held in memory, which the project names again before a UI frame mounted it")
    {
        rig.bundle.clear(); // a project never saved: the states the host keeps are in memory
        rig.open(song("test.synth.clap", "test.stereo", ""));
        REQUIRE(rig.host->fx().live(0, kFx1));
        auto before = std::make_unique<model::Project>(rig.bus.project());
        const float plain = level(render(*before, job, rig.host->forRender(*before))); // gain 25 %
        REQUIRE(rig.host->fx().node(0, kFx1)->instance().setValue(kGain, 60.0));
        for (int k = 0; k < 4; ++k)
            rig.block();
        REQUIRE(domain::selectFxType(rig.bus, 0, 0, kSynth, model::EffectType::Chorus)); // its state of now: held
        rig.frame();
        REQUIRE_FALSE(rig.bus.project().scenes[0].tracks[kSynth].insertFx[0].plugin.state.empty());
        REQUIRE(rig.bus.undo()); // PLUGIN again, rendered before the next UI frame mounts it
        auto copy = std::make_unique<model::Project>(rig.bus.project());
        const auto plugins = rig.host->forRender(*copy);
        CHECK(level(render(*copy, job, plugins)) == Catch::Approx(plain * 60.0f / 25.0f).epsilon(1e-4));
    }
    SECTION("a preset and no state (a plug-in that cannot save one): the preset, as the live host loads it")
    {
        plugin::clap::DsoRegistry libraries;
        const float plain = level(render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries)));
        fs::create_directories(rig.dir);
        std::ofstream(rig.dir / "half.tsyp") << "name=Half\ngain=0.5\n";
        auto p = song("test.synth.clap", "", "");
        p->scenes[0].tracks[kSynth].plugin.preset =
            plugin::clap::presetRef(CLAP_PRESET_DISCOVERY_LOCATION_FILE, (rig.dir / "half.tsyp").string(), "");
        CHECK(level(render(*p, job, fixturePlugins(libraries))) == Catch::Approx(plain * 0.5f).epsilon(1e-4));
    }
}

TEST_CASE("Render with plug-ins: a knob turn still queued for the audio thread is in the render")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", "test.stereo"));
    REQUIRE(rig.host->fx().live(0, kMaster));
    rd::Job job;
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    auto before = std::make_unique<model::Project>(rig.bus.project());
    const float saved = level(render(*before, job, rig.host->forRender(*before))); // gain 25 %
    REQUIRE(saved > 0.01f);
    // Turned, and RENDER AUDIO started before the audio thread ran a block: the turn is still queued.
    REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 60.0));
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const float now = level(render(*copy, job, rig.host->forRender(*copy)));
    CHECK(now == Catch::Approx(saved * 60.0f / 25.0f).epsilon(1e-4));
}

TEST_CASE("Render with plug-ins: its own instances run in offline mode, their main-thread work between blocks")
{
    plugin::clap::DsoRegistry libraries;
    // The fixture's report (one per library): through an instance of it that the render does not use.
    auto probe = plugin::clap::Instance::create(libraries, plugintest::behaviourFixture(), "test.synth.clap",
                                                plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    fx.reset();
    rd::Job job;
    const auto r = render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries));
    CHECK(r.missing.empty());
    CHECK(peak(r.left) > 0.1f);
    CHECK(fx.renderMode == CLAP_RENDER_OFFLINE);
    CHECK(fx.renderSetsOffMain == 0);
    CHECK(fx.mainThreadCallbacks == 1); // activate asked for one: answered between blocks
    // Its 10 ms timer on the render's clock: about every 10 ms of the bar (and the 16 blocks before it), however fast
    // the render ran.
    CHECK(fx.timerTicks >= 195);
    CHECK(fx.timerTicks <= 205);
    CHECK(fx.starts >= 1);
    CHECK(fx.stops == fx.starts); // released with the render
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("Render with plug-ins: a plug-in in offline mode may allocate in its audio calls; a live one may not")
{
    plugin::clap::DsoRegistry libraries;
    auto probe = plugin::clap::Instance::create(libraries, plugintest::behaviourFixture(), "test.synth.clap",
                                                plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    fx.reset();
    struct Restore
    {
        FixtureIntrospect& fx;
        ~Restore()
        {
            fx.allocateInProcess = false;
            base::rt::setAbortOnViolation(true);
        }
    } restore{fx};
    base::rt::setAbortOnViolation(false); // the live instance's allocation below is counted, not fatal
    fx.allocateInProcess = true;
    const auto before = base::rt::violationCount();
    rd::Job job;
    const auto r = render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries));
    CHECK(r.missing.empty());
    CHECK(peak(r.left) > 0.1f);
    CHECK(fx.offlineAllocations > 100); // every block of the render
    CHECK(base::rt::violationCount() == before);
#if APP_RT_CHECKS
    // The check still holds for a plug-in that is not in offline mode, on a real-time thread.
    plugintest::Hosted live(plugintest::behaviourFixture(), "test.synth.clap");
    plugintest::Block b;
    live.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    CHECK(fx.liveAllocations == 1);
    CHECK(base::rt::violationCount() > before);
#endif
}

TEST_CASE("Render with plug-ins: cancelled midway, every instance is released at once and in turn")
{
    Strict fx;
    {
        INFO("an earlier test left an instance of the strict fixture alive");
        REQUIRE(fx->instances == 0);
    }
    {
        plugin::clap::DsoRegistry libraries;
        auto p = song("test.instrument", "test.stereo", "test.mono");
        rd::Job job;
        job.repeats = 8;
        rd::OfflineRender r(*p, job, {}, fixturePlugins(libraries));
        CHECK(r.done() == false);
        CHECK(fx.delta(&ClapFixtureProbe::instances) == 3);
        for (int k = 0; k < 40; ++k)
            REQUIRE(r.step(64));
        CHECK(fx.delta(&ClapFixtureProbe::starts) >= 2); // the instrument, its insert: playing
        CHECK(fx.delta(&ClapFixtureProbe::processing) >= 1);
        r.cancel();
        CHECK_FALSE(r.step(64));
        CHECK(r.done());
        // Released with the job, not when the render object goes.
        CHECK(fx.delta(&ClapFixtureProbe::instances) == 0);
        CHECK(fx.delta(&ClapFixtureProbe::processing) == 0);
        CHECK(fx.delta(&ClapFixtureProbe::stops) == fx.delta(&ClapFixtureProbe::starts));
        CHECK(fx.delta(&ClapFixtureProbe::heldKeys) == 0);
        CHECK(r.take().cancelled);
    }
    CHECK(fx.delta(&ClapFixtureProbe::inits) == 1);
    CHECK(fx.delta(&ClapFixtureProbe::deinits) == 1);
    CHECK(fx.delta(&ClapFixtureProbe::processCalls) > 0);
    CHECK(fx.delta(&ClapFixtureProbe::outOfTurn) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::wrongThread) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::refusedInits) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::strayDeinits) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::deinitsWithLiveInstances) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::activeFlushesOffAudio) == 0);
}

TEST_CASE("Render with plug-ins: one that cannot be loaded renders as missing, as live, and the render says which")
{
    Rig rig;
    // Not installed (an instrument, MASTER), refused (an instrument in an FX slot); track 1 plays a burst.
    auto p = song("no.such.plugin", "test.instrument", "no.such.master");
    p->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    rig.open(std::move(p));
    CHECK_FALSE(rig.host->tracks().mounted(0, kSynth)); // live: none of them either
    CHECK_FALSE(rig.host->fx().mounted(0, kFx1));
    CHECK_FALSE(rig.host->fx().mounted(0, kMaster));
    Burst b(2000);
    const rd::SampleLookup samples = [&](int s, int t) { return s == 0 && t == 0 ? b.buffer : nullptr; };
    rd::Job job;
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const auto r = render(*copy, job, rig.host->forRender(*copy), samples);
    REQUIRE(r.missing.size() == 3);
    CHECK(std::find(r.missing.begin(), r.missing.end(),
                    "scene 1 track 3 no.such.plugin: The plug-in is not installed") != r.missing.end());
    CHECK(std::find(r.missing.begin(), r.missing.end(), "scene 1 track 3 FX1 test.instrument: Not an audio effect") !=
          r.missing.end());
    CHECK(std::find(r.missing.begin(), r.missing.end(),
                    "scene 1 MASTER FX no.such.master: The plug-in is not installed") != r.missing.end());
    // A missing MASTER passes its input: the burst as without the plug-in host at all.
    REQUIRE(peak(r.left) > 0.05f);
    const auto bare = render(*copy, job, {}, samples);
    CHECK(bare.missing.size() == 3);
    CHECK(bare.left == r.left);
}

TEST_CASE("Render with plug-ins: a track of a song plays its instrument and inserts through all its scenes")
{
    Rig rig;
    auto p = song("test.synth.clap", "test.stereo", "");
    p->scenes[1] = p->scenes[0];
    for (const int scene : {0, 1, 0})
        p->arrangement.sections.push_back({scene, 0, 1, {}, {}});
    const auto with = fixturePlugins(rig.libraries);
    rd::Job job;
    job.source = rd::Source::Arrangement;
    const auto mix = render(*p, job, with);
    REQUIRE(mix.missing.empty());
    REQUIRE(std::llabs(mix.nominalFrames - 3 * 88200) <= 2 * engine::kBlockFrames);
    job.source = rd::Source::SongTrack;
    job.track = kSynth;
    const auto stem = render(*p, job, with);
    CHECK(stem.missing.empty());
    REQUIRE(peak(stem.left) > 0.01f);
    CHECK(stem.left == mix.left); // the song has nothing else in it
    CHECK(stem.right == mix.right);
    // Another track's hosts none of them.
    job.track = kSynth + 1;
    rd::OfflineRender other(*p, job, {}, {});
    while (other.step(256))
    {
    }
    const auto silent = other.take();
    CHECK(silent.missing.empty());
    CHECK(silent.left.size() == mix.left.size());
    CHECK(peak(silent.left) == 0.0f);
}

TEST_CASE("Render with plug-ins: RENDER AUDIO through the router hosts the PLUGIN track's instrument")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", ""));
    app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "lib", [] { return fs::path {}; });
    app::AppContext context;
    context.bus = &rig.bus;
    context.samples = &samples;
    context.plugins = rig.host.get();
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
    gui::screens::RenderRequest req;
    req.mix = true;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
    {
        router.frame(frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // the file is completed on another thread
    }
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    CHECK(host.status().peakDb > -30.0); // the synth (a silent file: −120)
}

TEST_CASE("NOTE and SET SCALE touchscreen presses audition the selected CLAP instrument", "[note-touch]")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", ""));
    for (int i = 0; i < 24; ++i)
        rig.block();
    REQUIRE(rig.host->tracks().live(0, kSynth));
    app::AppContext context;
    context.plugins = rig.host.get();
    app::GuiHost gui(rig.bus, &rig.engine, "", {}, context);
    auto& shell = gui.shell();
    shell.selectTrack(kSynth + 1);
    const std::string_view destination = GENERATE("scale", "home", "chords");
    CAPTURE(destination);
    const bool scale = destination == "scale";
    REQUIRE(shell.open(scale ? "track.setScaleMidi" : "track.note"));
    gui::DrawList dl;
    shell.frame(dl, rig.now);
    const auto& audio = rig.bufs[2 * static_cast<int>(engine::OutPort::Main)];
    CHECK(peak(audio) == 0);
    const auto pad = gui::PadMap::cell(2);
    const auto touch = [&](hal::TouchEvent::Kind kind, float x, float y) {
        const auto point = [](float v) { return static_cast<int>(v / gui::touch::kToCanvas); };
        gui.touch({kind, point(x), point(y)}, rig.now);
        rig.block();
    };
    const auto event = [&](engine::notes::NoteKind kind) {
        for (const auto& e : rig.engine.engine().router().blockEvents())
            if (e.track == kSynth && e.kind == kind)
                return e;
        FAIL("Missing routed note event");
        return engine::notes::NoteEvent {};
    };
    touch(hal::TouchEvent::Kind::Down, scale ? pad.x + 30 : 106, scale ? pad.y + 30 : 220);
    const auto on = event(engine::notes::NoteKind::On);
    CHECK(on.absoluteNote == (scale ? 62 : 49));
    CHECK(on.gate);
    CHECK(rig.bus.project().scenes[0].tracks[kSynth].midi.notes[0] == (scale ? 60 : 49));
    CHECK(peak(audio) > 0.001f);

    if (scale)
        touch(hal::TouchEvent::Kind::Up, 100, 720); // lift outside the pads
    else if (destination == "chords")
    {
        touch(hal::TouchEvent::Kind::Down, 176, 615);
        REQUIRE(shell.current().id == "track.chords");
    }
    else
    {
        shell.home(); // leaving the screen releases its key before the next touch
        rig.block();
    }
    const auto off = event(engine::notes::NoteKind::Off);
    CHECK(off.noteId == on.noteId);
    for (int i = 0; i < 24; ++i)
        rig.block();
    CHECK(peak(audio) < 0.0001f);
}

TEST_CASE("Freeze uses the pattern transport clock in the selected scene", "[pluginfreeze][freeze-guard]")
{
    plugin::clap::DsoRegistry registry;
    auto p = song("test.synth.clap", "test.stereo", "");
    p->settings.swing = 150; // half a step
    rd::Job job;
    job.scene = base::kScenes - 1;
    job.pattern = base::kPatterns - 1;
    job.source = rd::Source::Track;
    job.track = kSynth;
    job.instrumentOnly = true;
    job.repeats = 2;
    auto& scene = p->scenes[job.scene];
    scene.tracks[kSynth] = p->scenes[0].tracks[kSynth];
    scene.tracks[kSynth].midi.length = 0.25;
    auto& pat = scene.patterns[job.pattern];
    pat.length = 4;
    pat.cells[kSynth][1].trig = model::Trig::Full;
    scene.bpm = 30.0; // the popup accepts 30, but the pattern transport plays at its minimum of 40
    CHECK(rd::printTempo(*p, job.scene) == 40.0);
    const auto slow = render(*p, job, fixturePlugins(registry));
    REQUIRE(slow.missing.empty());
    REQUIRE(slow.left.size() == 132300);
    for (const auto start : {0, 66150})
    {
        CHECK(slow.left[start + 18000] == 0.0f); // the odd step waits for swing
        CHECK(slow.left[start + 25000] > 0.1f);
        CHECK(slow.left[start + 36000] == 0.0f);
    }
    scene.bpm = 123.456; // imported tempo, rounded to tenths by the transport
    CHECK(rd::printTempo(*p, job.scene) == 123.5);
    const auto rounded = render(*p, job, fixturePlugins(registry));
    REQUIRE(rounded.missing.empty());
    CHECK(rounded.nominalFrames == 42850);

    // SCENE BPM keeps the project's 120: the note plays at it, not only the length counted.
    scene.bpm = 60.0;
    job.ignoreSceneBpm = true;
    const auto kept = render(*p, job, fixturePlugins(registry));
    REQUIRE(kept.missing.empty());
    REQUIRE(kept.left.size() == 44100);
    for (const auto start : {0, 22050})
    {
        CHECK(kept.left[start + 6000] == 0.0f);
        CHECK(kept.left[start + 8500] > 0.1f);
        CHECK(kept.left[start + 14000] == 0.0f);
    }
    CHECK(scene.bpm == 60.0);
    scene.bpm.reset();
    CHECK(rd::printTempo(*p, job.scene) == p->settings.tempo);
}

TEST_CASE("Freeze stops before rendering a missing instrument or patch", "[pluginfreeze][freeze-guard]")
{
    plugin::clap::DsoRegistry registry;
    auto p = song("test.synth.clap", "", "");
    rd::Job job;
    job.source = rd::Source::Track;
    job.track = kSynth;
    job.instrumentOnly = true;
    auto plugins = fixturePlugins(registry);
    SECTION("unavailable instrument") { plugins.binary = {}; }
    SECTION("unavailable patch") { p->scenes[0].tracks[kSynth].plugin.state = "missing"; }
    rd::OfflineRender print(*p, job, {}, plugins);
    REQUIRE(print.done());
    CHECK_FALSE(print.step(1));
    const auto failed = print.take();
    REQUIRE(failed.missing.size() == 1);
    CHECK(failed.missing.front().find("test.synth.clap") != std::string::npos);
    CHECK(failed.left.empty());
    CHECK(failed.right.empty());
    if (plugins.binary)
    {
        job.instrumentOnly = false; // a regular stem keeps the live host's fallback to defaults
        const auto stem = render(*p, job, plugins);
        REQUIRE(stem.missing.empty());
        CHECK(peak(stem.left) > 0.01f);
    }
}

TEST_CASE("Freeze rejects non-finite instrument audio before it reaches the recording", "[pluginfreeze][freeze-guard]")
{
    plugin::clap::DsoRegistry registry;
    auto p = song("test.synth.clap", "", "");
    p->scenes[0].tracks[kSynth].plugin.state = "bad-gain";
    rd::Job job;
    job.source = rd::Source::Track;
    job.track = kSynth;
    job.instrumentOnly = true;
    auto plugins = fixturePlugins(registry);
    // The fixture accepts any double for its gain. Both patches load successfully.
    const double gain = GENERATE(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity());
    plugins.state = [gain](const std::string&) -> base::Result<std::vector<std::byte>> {
        std::vector<std::byte> bytes(4 + sizeof gain);
        std::memcpy(bytes.data(), "TSY1", 4);
        std::memcpy(bytes.data() + 4, &gain, sizeof gain);
        return bytes;
    };
    rd::OfflineRender print(*p, job, {}, plugins);
    REQUIRE_FALSE(print.done());
    CHECK_FALSE(print.step(256)); // the first note occurs well inside this batch
    const auto failed = print.take();
    REQUIRE(failed.missing.size() == 1);
    CHECK(failed.left.empty());
    CHECK(failed.right.empty());
}

TEST_CASE("Freeze retains just the requested stereo pass and measures the full release", "[pluginfreeze][freeze-guard]")
{
    plugin::clap::DsoRegistry registry;
    auto p = song("test.synth.clap", "", "");
    p->settings.tempo = 130.0; // the loop and the capture boundaries fall inside engine blocks
    auto& scene = p->scenes[0];
    scene.patterns[0].length = 4;
    scene.patterns[0].cells[kSynth] = {};
    scene.patterns[0].cells[kSynth][3].trig = model::Trig::Full;
    scene.tracks[kSynth].midi.length = 2; // held when the transport pauses
    scene.tracks[kSynth].insertFx[0].type = model::EffectType::InsertDelay;
    scene.tracks[kSynth].chokeGroup = scene.tracks[1].chokeGroup = 1;
    scene.patterns[0].cells[1][0].trig = model::Trig::Full; // choke the held note at each wrap
    // The private engine loops the requested pattern even when the song would move on.
    scene.follow.action = model::FollowAction::Next;
    scene.patterns[0].follow.action = model::FollowAction::Next;
    scene.tracks[kSynth].mute = true;
    scene.tracks[1].solo = true;
    scene.patterns[0].trackMutes[kSynth] = true;
    scene.patterns[0].trackSolos[1] = true;
    p->settings.playArrangement = true;
    rd::Job job;
    job.source = rd::Source::Track;
    job.track = kSynth;
    job.instrumentOnly = true;
    job.repeats = 6;
    job.remainder = rd::Remainder::Leave;
    // A sample lookup selects the full signal path. Compare its dry tap with the source-only engine.
    const auto full = render(*p, job, fixturePlugins(registry),
                             [](int, int) -> const dsp::SampleBuffer* { return nullptr; });
    REQUIRE(full.missing.empty());
    const auto tail = static_cast<std::int64_t>(full.left.size()) - full.nominalFrames;
    REQUIRE(tail > 0);
    const double pass = 4 * 15.0 * base::kEngineRate / p->settings.tempo;
    const auto end = std::llround(5 * pass);
    const auto first = end - std::llround(pass) - 44; // include the millisecond before the downbeat
    job.printWindow = rd::PrintWindow{first, end};
    rd::OfflineRender dry(*p, job, {}, fixturePlugins(registry));
    p.reset(); // only the installed images may be used after construction
    while (dry.step(256))
    {
    }
    const auto take = dry.take();
    REQUIRE(take.missing.empty());
    CHECK(take.nominalFrames == full.nominalFrames);
    CHECK(take.tailFrames == tail);
    CHECK(take.bpm == full.bpm);
    const auto count = static_cast<std::size_t>(end - first);
    REQUIRE(take.left.size() == count);
    REQUIRE(take.right.size() == count);
    REQUIRE(peak(take.left) > 0.1f);
    REQUIRE(peak(take.right) > 0.1f);
    CHECK(std::memcmp(take.left.data(), full.left.data() + first, count * sizeof(float)) == 0);
    CHECK(std::memcmp(take.right.data(), full.right.data() + first, count * sizeof(float)) == 0);
}

TEST_CASE("Freeze prints the selected instrument and restores its live state", "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    const auto lib = fs::path(base::os::tempDirectory());
    app::SampleHost samples(threads, lib, [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};
    auto p = song("test.synth.clap", "test.stereo", "");
    p->scenes[0].patterns[1].length = 8;
    p->scenes[0].patterns[1].cells[kSynth][4].trig = model::Trig::Full;
    const auto notes = p->scenes[0].patterns;
    rig.open(std::move(p));
    auto& plugins = rig.host->tracks();
    REQUIRE(plugins.live(0, kSynth));
    REQUIRE(plugins.node(0, kSynth)->instance().setValue(kSynthGain, 0.7));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.samples = &samples;
    ctx.plugins = rig.host.get();
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
    const auto& track = rig.bus.project().scenes[0].tracks[kSynth];
    CHECK_FALSE(router.command({"plugin.freeze", 0, 0, 0}));
    const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{kSynth});
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::SeqCondition, scope, 1.0)));
    CHECK_FALSE(router.command(toggle));
    CHECK(plugins.live(0, kSynth));
    REQUIRE(rig.bus.undo());
    // A MIDI FX chain plays other notes than the steps the recording would play from: refused, nothing recorded.
    REQUIRE(rig.bus.execute(
        domain::midifx::setType(rig.bus.project(), 0, kSynth, 0, static_cast<int>(params::midifx::Type::Echo))));
    CHECK_FALSE(router.command(toggle));
    router.frame(0);
    CHECK_FALSE(track.isFrozen());
    REQUIRE(rig.bus.undo());
    REQUIRE(router.command(toggle));
    router.frame(0);
    REQUIRE(router.command(toggle));
    CHECK_FALSE(track.isFrozen());
    // An edit while the take records (here a MIDI FX chain) drops the take: nothing is frozen.
    REQUIRE(router.command(toggle));
    router.frame(0);
    REQUIRE(rig.bus.execute(
        domain::midifx::setType(rig.bus.project(), 0, kSynth, 0, static_cast<int>(params::midifx::Type::Echo))));
    for (int i = 0; i < 5000; ++i)
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    }
    CHECK_FALSE(track.isFrozen());
    CHECK(plugins.live(0, kSynth));
    REQUIRE(rig.bus.undo());
    for (int i = 0; i < 16; ++i)
        rig.block();
    REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 120; ++i)
        rig.block();
    REQUIRE(router.command(toggle));
    auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    for (int i = 0; i < 5000 && ! track.isFrozen(); ++i)
        pump();
    REQUIRE(track.isFrozen());
    const auto frozen = *track.plugin.frozen;
    REQUIRE(frozen.audio.file);
    CHECK(fs::is_regular_file(*frozen.audio.file));
    CHECK(frozen.length[0] == 88200);
    CHECK(frozen.length[1] == 44100);
    CHECK(frozen.start[0] != frozen.start[1]);
    CHECK(frozen.start[2] == frozen.start[3]);
    REQUIRE_FALSE(track.plugin.state.empty());
    const auto state = track.plugin.state;
    CHECK(rig.bus.project().scenes[0].patterns == notes);
    for (int i = 0; i < 50; ++i)
        pump();
    CHECK_FALSE(plugins.hasInstance(0, kSynth));
    const auto position = rig.engine.engine().sources().sample(kSynth).voice().position();
    const auto expected = std::llround(rig.engine.engine().context().ppqEnd * 22050.0) % frozen.length[0];
    REQUIRE(position > 1000);
    CHECK(std::abs(position - expected) <= 1);
    CHECK(rig.host->fx().live(0, kFx1));
    auto* sample = samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth});
    REQUIRE(sample);
    REQUIRE(sample->channels == 2);
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[0] + 1000) == Catch::Approx(0.35));
    CHECK(dsp::sampleAt(*sample, 1, frozen.start[0] + 1000) == Catch::Approx(0.175));
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[1] + 1000) == 0.0f);
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[1] + 23000) > 0.1f);
    const auto lookup = [&](int s, int t)
    { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{t}); };
    rd::Job job;
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    auto fx = rig.host->forRender(*copy);
    const auto played = render(*copy, job, fx, lookup);
    REQUIRE(peak(played.left) > 0.01f);
    REQUIRE(played.left[1000] > 0.01f);
    job.pattern = 1;
    const auto other = render(*copy, job, fx, lookup);
    CHECK(other.left[1000] == 0.0f);
    CHECK(other.left[23000] > 0.01f);
    REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Stop));
    for (int i = 0; i < 8; ++i)
        pump();
    CHECK_FALSE(rig.engine.engine().sources().sample(kSynth).voice().mainActive());
    engine::bridge::SwitchMsg change;
    change.op = engine::bridge::SwitchOp::Request;
    change.pattern = 1;
    REQUIRE(rig.engine.bridge().post(change));
    for (int i = 0; i < 8; ++i)
        pump();
    engine::notes::LiveNote pad;
    pad.pad = kSynth;
    pad.velocity = 127;
    REQUIRE(rig.engine.bridge().postNote(pad));
    pump();
    const auto padPosition = rig.engine.engine().sources().sample(kSynth).voice().position();
    CHECK(padPosition >= frozen.start[1]);
    CHECK(padPosition <= frozen.start[1] + engine::kBlockFrames);
    rig.save(rig.bundle);
    const auto file = rig.bundle / "frozen" / (frozen.audio.id + ".wav");
    REQUIRE(fs::is_regular_file(file));
    const auto savedCopy = rig.dir / "Copy.sixteen";
    rig.save(savedCopy);
    auto reopened = services::store::openBundle(rig.bundle);
    REQUIRE(reopened);
    REQUIRE(reopened->project->scenes[0].tracks[kSynth].plugin.frozen == track.plugin.frozen);
    rig.open(std::move(reopened->project));
    REQUIRE_FALSE(plugins.live(0, kSynth));
    fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
    rig.host->rescan();
    CHECK_FALSE(router.command(toggle));
    CHECK(rig.bus.project().scenes[0].tracks[kSynth].isFrozen());
    fs::rename(rig.dir / "synth.off", rig.clapDir / "synth.clap");
    rig.host->rescan();
    REQUIRE(router.command(toggle));
    for (int i = 0; i < 50; ++i)
        pump();
    const auto& restored = rig.bus.project().scenes[0].tracks[kSynth];
    CHECK_FALSE(restored.isFrozen());
    CHECK(restored.plugin.state == state);
    CHECK(rig.bus.project().scenes[0].patterns == notes);
    REQUIRE(plugins.live(0, kSynth));
    CHECK(plugins.node(0, kSynth)->instance().value(kSynthGain) == Catch::Approx(0.7));
    REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
    CHECK_FALSE(fs::exists(file));
    CHECK(fs::is_regular_file(savedCopy / "frozen" / file.filename()));
    REQUIRE(rig.bus.undo());
    CHECK(restored.isFrozen());
    REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
    CHECK(fs::is_regular_file(file));
    REQUIRE(rig.bus.redo());
    CHECK_FALSE(restored.isFrozen());

    // A missing recording remains relinkable across Save As. Explicit detach is undoable
    // even with the instrument offline, and preserves its state for a later reinstall.
    REQUIRE(fs::remove(savedCopy / "frozen" / file.filename()));
    auto damaged = services::store::openBundle(savedCopy);
    REQUIRE(damaged);
    REQUIRE_FALSE(damaged->report.warnings.empty());
    damaged->project->scenes[1].name = "Recovered";
    const auto recovery = rig.dir / "Recovery.sixteen";
    REQUIRE(services::store::saveBundle(*damaged->project, recovery));
    auto missing = services::store::openBundle(recovery);
    REQUIRE(missing);
    CHECK(missing->project->scenes[1].name == "Recovered");
    rig.bundle = recovery; // the open project's, as the document's is in the app
    rig.open(std::move(missing->project));
    fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
    rig.host->rescan();
    REQUIRE(router.command(toggle));
    const auto& recovered = rig.bus.project().scenes[0].tracks[kSynth];
    CHECK_FALSE(recovered.isFrozen());
    CHECK(recovered.plugin.state == state);
    REQUIRE(rig.bus.undo());
    REQUIRE(recovered.isFrozen());
    CHECK(recovered.plugin.frozen->audio.id == frozen.audio.id);
    fs::create_directories(recovery / "frozen");
    fs::copy_file(*frozen.audio.file, recovery / "frozen" / file.filename());
    REQUIRE(services::store::saveBundle(rig.bus.project(), recovery));
    auto relinked = services::store::openBundle(recovery);
    REQUIRE(relinked);
    CHECK(relinked->project->scenes[0].tracks[kSynth].plugin.frozen->audio.file);
}

TEST_CASE("Freeze records at the tempo the scene plays at", "[pluginfreeze][scene-bpm]")
{
    const int policy = GENERATE(0, 1, 2); // SCENE BPM: APPLY, ASK (answered KEEP), IGNORE
    CAPTURE(policy);
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};
    auto p = song("test.synth.clap", "test.stereo", "");
    p->settings.tempo = 120.0;
    p->scenes[0].bpm = 60.0;
    p->scenes[0].patterns[0].length = 4;
    p->scenes[0].patterns[1].length = 8;
    p->scenes[0].patterns[1].cells[kSynth][4].trig = model::Trig::Full;
    rig.open(std::move(p));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    app::SettingsValues settings;
    settings.set("scene.bpmPolicy", 0, static_cast<float>(policy));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.samples = &samples;
    ctx.plugins = rig.host.get();
    ctx.settings = &settings;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto& track = rig.bus.project().scenes[0].tracks[kSynth];
    REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
    for (int i = 0; i < 5000 && ! track.isFrozen(); ++i)
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    }
    REQUIRE(track.isFrozen());
    CHECK(track.plugin.frozen->tempo == (policy == 0 ? 60.0 : 120.0));
    const auto& frozen = *track.plugin.frozen;
    const int step = policy == 0 ? 11025 : 5512;
    CHECK(frozen.length[0] == (policy == 0 ? 44100 : 22050)); // four steps
    CHECK(frozen.length[1] == (policy == 0 ? 88200 : 44100));
    auto* sample = samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth});
    REQUIRE(sample);
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[1] + 1000) == 0.0f);
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[1] + 4 * step - 1000) == 0.0f);
    CHECK(dsp::sampleAt(*sample, 0, frozen.start[1] + 4 * step + 1000) > 0.1f);
}

TEST_CASE("Freeze and the undo history, a plug-in saving other bytes each time, a recording not opened here",
          "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    rig.ceiling = 0.9f; // the DSP check is on; the load stays 0 until a case raises it
    rig.open(song("test.synth.clap", "", ""));
    auto& plugins = rig.host->tracks();
    REQUIRE(plugins.live(0, kSynth));
    REQUIRE(plugins.node(0, kSynth)->instance().setValue(kSynthGain, 0.7));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.samples = &samples;
    ctx.plugins = rig.host.get();
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
    // The project open now (an OPEN replaces it).
    const auto track = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    // Until the take lands (or `limit` frames): the frames it took.
    const auto settle = [&](int limit = 5000)
    {
        int n = 0;
        while (n < limit && ! track().isFrozen())
        {
            pump();
            ++n;
        }
        return n;
    };
    const auto live = [&]
    {
        for (int i = 0; i < 200 && ! plugins.live(0, kSynth); ++i)
            pump();
        return plugins.live(0, kSynth);
    };
    // An edit on another track (its MIDI FX): it changes nothing the take records.
    const auto elsewhere = [&](params::midifx::Type type)
    { return rig.bus.execute(domain::midifx::setType(rig.bus.project(), 0, 0, 0, static_cast<int>(type))); };

    SECTION("an Undo during the take cancels it: landing would drop what Redo brings back")
    {
        // Undo before the take: the Freeze is the next edit, which drops the redo as any edit does.
        REQUIRE(elsewhere(params::midifx::Type::Echo));
        REQUIRE(rig.bus.undo());
        REQUIRE(router.command(toggle));
        const int took = settle();
        REQUIRE(track().isFrozen());
        CHECK_FALSE(rig.bus.canRedo());
        REQUIRE(router.command(toggle)); // Unfreeze
        REQUIRE(live());
        // Undo during the take.
        REQUIRE(elsewhere(params::midifx::Type::Echo));
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE(rig.bus.undo());
        settle(3 * took);
        CHECK_FALSE(track().isFrozen());
        CHECK(rig.bus.canRedo());
        CHECK(plugins.live(0, kSynth));
        // Undo and Redo during the take: nothing is left to redo that landing would drop, so it lands.
        REQUIRE(rig.bus.redo());
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE(rig.bus.undo());
        REQUIRE(rig.bus.redo());
        settle(3 * took);
        CHECK(track().isFrozen());
    }
    SECTION("a take needs room in the pool for its recording twice: the WAV is encoded from the buffers it holds")
    {
        REQUIRE(router.command(toggle));
        const int took = settle();
        REQUIRE(track().isFrozen());
        const auto bytes = static_cast<std::int64_t>(track().plugin.frozen->audio.bytes);
        REQUIRE(bytes > 100000);
        REQUIRE(rig.bus.undo());
        REQUIRE(live());
        auto& pool = samples.pool();
        const auto room = [&](double copies) // the pool's room: `copies` of the recording
        {
            pool.setConfig(
                {pool.residentBytes() - pool.cachedBytes() + static_cast<std::int64_t>(copies * bytes), 64ll << 20});
        };
        room(1.5);
        REQUIRE(router.command(toggle));
        settle(3 * took);
        CHECK_FALSE(track().isFrozen());
        room(2.1);
        REQUIRE(router.command(toggle));
        settle(3 * took);
        CHECK(track().isFrozen());
    }
    SECTION("Undo and Redo of an Unfreeze keep the instrument's changes; the history counts the recording it keeps")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const std::string wav = *track().plugin.frozen->audio.file;
        const auto size = fs::file_size(wav);
        REQUIRE(size > 100000);
        const auto before = rig.bus.history().bytes();
        REQUIRE(router.command(toggle)); // Unfreeze: its undo step alone keeps the recording
        CHECK(rig.bus.history().bytes() >= before + size);
        REQUIRE(live());
        CHECK(plugins.node(0, kSynth)->instance().value(kSynthGain) == Catch::Approx(0.7));
        REQUIRE(plugins.node(0, kSynth)->instance().setValue(kSynthGain, 0.3));
        REQUIRE(rig.bus.undo()); // frozen again
        for (int i = 0; i < 50; ++i)
            pump();
        REQUIRE(track().isFrozen());
        CHECK_FALSE(plugins.hasInstance(0, kSynth));
        REQUIRE(rig.bus.redo());
        REQUIRE(live());
        CHECK(plugins.node(0, kSynth)->instance().value(kSynthGain) == Catch::Approx(0.3));
    }
    SECTION("the history counts a recording once, from when nothing else holds it")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const auto size = fs::file_size(*track().plugin.frozen->audio.file);
        domain::scenes::Clipboard cb; // the frozen track, on track 1 too
        REQUIRE(cb.copyTrack(rig.bus.project(), 0, kSynth, true));
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 1, true)));
        REQUIRE(rig.bus.project().scenes[0].tracks[1].isFrozen());
        const auto before = rig.bus.history().bytes();
        REQUIRE(router.command(toggle)); // Unfreeze both: their undo steps hold the recording, and the clipboard
        REQUIRE(router.command({"plugin.freeze", 0, 1, 0}));
        REQUIRE_FALSE(rig.bus.project().scenes[0].tracks[1].isFrozen());
        CHECK(rig.bus.history().bytes() < before + size);
        cb.clear();
        CHECK(rig.bus.history().bytes() >= before + size);
        CHECK(rig.bus.history().bytes() < before + 2 * size);
        REQUIRE(rig.bus.undo()); // track 1 is frozen again: the project holds the recording, so nothing is charged
        REQUIRE(rig.bus.project().scenes[0].tracks[1].isFrozen());
        CHECK(rig.bus.history().bytes() < before + size);
    }
    SECTION("a frozen track pasted over a live one of the same plug-in keeps its own state")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const auto state = track().plugin.state;
        // A step that holds the recording while the project does too (a scene swap) is not charged for it.
        const auto size = fs::file_size(*track().plugin.frozen->audio.file);
        const auto edits = rig.bus.history().bytes();
        REQUIRE(rig.bus.execute(domain::scenes::swapScenes(rig.bus.project(), 0, 1)));
        CHECK(rig.bus.history().bytes() < edits + size);
        REQUIRE(rig.bus.undo());
        // Track 1: the same plug-in, live, at its defaults.
        auto other = std::make_unique<model::Track>(rig.bus.project().scenes[0].tracks[1]);
        other->type = model::TrackType::Plugin;
        other->plugin.id = "test.synth.clap";
        REQUIRE(rig.bus.execute(
            edit::makeExchange("TRACK", edit::trackSlot(base::SceneIndex{0}, base::TrackIndex{1}), std::move(other))));
        for (int i = 0; i < 200 && ! plugins.live(0, 1); ++i)
            pump();
        REQUIRE(plugins.live(0, 1));
        domain::scenes::Clipboard cb;
        REQUIRE(cb.copyTrack(rig.bus.project(), 0, kSynth, true));
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 1, true)));
        for (int i = 0; i < 20; ++i)
            pump();
        const auto& pasted = rig.bus.project().scenes[0].tracks[1];
        REQUIRE(pasted.isFrozen());
        CHECK(pasted.plugin.state == state);
        CHECK_FALSE(plugins.hasInstance(0, 1));
    }
    SECTION("a plug-in that saves other bytes each time freezes; an edit during the take still drops it")
    {
        auto probe = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(),
                                                    "test.synth.clap", plugin::clap::Role::Instrument);
        REQUIRE(probe);
        auto& fx = plugintest::introspect(*probe.value());
        struct Restore
        {
            FixtureIntrospect& fx;
            ~Restore() { fx.stampState = false; }
        } restore{fx};
        fx.stampState = true;
        for (int i = 0; i < 4; ++i)
            pump(); // the gain set above reaches the plug-in (the take's start saves the state with it, then clean)
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        REQUIRE(router.command(toggle)); // Unfreeze
        REQUIRE(live());
        auto& instrument = plugins.node(0, kSynth)->instance();
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE_FALSE(track().isFrozen()); // edit while the take is in progress
        REQUIRE(instrument.setValue(kSynthGain, 0.4));
        settle();
        CHECK_FALSE(track().isFrozen());
        // A save that clears the edit's dirty flag before the take lands (RENDER AUDIO's copy of the state) does not
        // hide it.
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE(instrument.setValue(kSynthGain, 0.5));
        for (int i = 0; i < 3; ++i)
            pump();
        REQUIRE(plugins.stateNow(0, kSynth));
        REQUIRE_FALSE(instrument.stateDirty());
        settle();
        CHECK_FALSE(track().isFrozen());
        // Nor for a parameter the plug-in changed itself, playing.
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play, 0.0));
        fx.selfGain = 0.25;
        for (int i = 0; i < 3; ++i)
            pump();
        REQUIRE(instrument.value(kSynthGain) == Catch::Approx(0.25));
        REQUIRE(plugins.stateNow(0, kSynth));
        REQUIRE_FALSE(instrument.stateDirty());
        settle();
        CHECK_FALSE(track().isFrozen());
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::HardStop, 0.0));
    }
    SECTION("an autosave while the take runs keeps the instrument state its start saved")
    {
        rig.host->save(); // the gain set above, stored: the state the project names
        const auto stored = track().plugin.state;
        REQUIRE_FALSE(stored.empty());
        REQUIRE(plugins.node(0, kSynth)->instance().setValue(kSynthGain, 0.5));
        for (int i = 0; i < 3; ++i)
            pump();
        REQUIRE(router.command(toggle)); // its start saves the state with the new gain
        pump();
        const auto taken = track().plugin.state;
        REQUIRE(taken != stored);
        rig.host->save();
        CHECK(track().plugin.state == taken);
        settle();
        REQUIRE(track().isFrozen());
        CHECK(track().plugin.state == taken);
        REQUIRE(router.command(toggle)); // Unfreeze
        REQUIRE(live());
        CHECK(plugins.node(0, kSynth)->instance().value(kSynthGain) == Catch::Approx(0.5));
    }
    SECTION("a recording the bundle holds that could not be opened here is opened again, not detached")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        rig.save(rig.bundle);
        const auto file = rig.bundle / "frozen" / (track().plugin.frozen->audio.id + ".wav");
        REQUIRE(fs::is_regular_file(file));
        // No room for working copies: the working folder's root is a file.
        struct Root
        {
            ~Root() { services::store::freeze::setWorkingRoot({}); }
        } root;
        const auto blocked = rig.dir / "blocked";
        std::ofstream(blocked) << "x";
        services::store::freeze::setWorkingRoot(blocked);
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        CHECK_FALSE(reopened->report.warnings.empty());
        // A paste of the frozen track in scene 2 names the same recording.
        reopened->project->scenes[1].tracks[kSynth] = reopened->project->scenes[0].tracks[kSynth];
        rig.open(std::move(reopened->project));
        const auto copy = [&]() -> const model::Track& { return rig.bus.project().scenes[1].tracks[kSynth]; };
        REQUIRE(track().isFrozen());
        REQUIRE_FALSE(track().plugin.frozen->audio.file); // MISSING WAV
        REQUIRE(copy().isFrozen());
        REQUIRE_FALSE(copy().plugin.frozen->audio.file);
        CHECK_FALSE(router.command(toggle)); // says why, keeps the reference
        CHECK(track().isFrozen());
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
        CHECK(fs::is_regular_file(file)); // and a SAVE keeps the recording
        services::store::freeze::setWorkingRoot({});
        REQUIRE(router.command(toggle)); // opened again
        REQUIRE(track().isFrozen());
        REQUIRE(track().plugin.frozen->audio.file);
        CHECK(fs::is_regular_file(*track().plugin.frozen->audio.file));
        CHECK(track().plugin.frozen->audio.bytes == fs::file_size(file)); // what an Unfreeze's undo step keeps
        CHECK(copy().plugin.frozen->audio.file == track().plugin.frozen->audio.file); // the paste too
        CHECK_FALSE(rig.bus.canUndo()); // the same recording: no undo step
        for (int i = 0; i < 20; ++i)
            pump();
        CHECK(samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth}) != nullptr);
    }
    SECTION("a recording frozen since the last SAVE reopens from the autosave copy a restore came from")
    {
        rig.save(rig.bundle); // before the Freeze
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const auto copy = rig.dir / "autosave" / "Song.sixteen";
        rig.save(copy);
        struct Root
        {
            ~Root() { services::store::freeze::setWorkingRoot({}); }
        } root;
        const auto blocked = rig.dir / "blocked";
        std::ofstream(blocked) << "x";
        services::store::freeze::setWorkingRoot(blocked);
        auto restored = services::store::openBundle(copy);
        REQUIRE(restored);
        rig.open(std::move(restored->project)); // the document's bundle stays Song.sixteen, which lacks it
        rig.autosave = copy;
        REQUIRE_FALSE(track().plugin.frozen->audio.file); // MISSING WAV
        services::store::freeze::setWorkingRoot({});
        REQUIRE(router.command(toggle));
        REQUIRE(track().isFrozen());
        CHECK(track().plugin.frozen->audio.file);
        CHECK_FALSE(rig.bus.canUndo());
    }
    SECTION("a recording the bundle holds damaged is detached; one in a bundle out of reach is not")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        rig.save(rig.bundle);
        const auto file = rig.bundle / "frozen" / (track().plugin.frozen->audio.id + ".wav");
        REQUIRE(fs::is_regular_file(file));
        struct Root
        {
            ~Root() { services::store::freeze::setWorkingRoot({}); }
        } root;
        const auto blocked = rig.dir / "blocked";
        std::ofstream(blocked) << "x";
        services::store::freeze::setWorkingRoot(blocked);
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        rig.open(std::move(reopened->project));
        REQUIRE_FALSE(track().plugin.frozen->audio.file); // MISSING WAV
        services::store::freeze::setWorkingRoot({});
        rig.autosave = rig.dir / "autosave" / "Song.sixteen"; // as the app's: where a copy would be, none there
        // The bundle out of reach (its stick pulled): the reference stays.
        const auto away = rig.dir / "away.sixteen";
        fs::rename(rig.bundle, away);
        CHECK_FALSE(router.command(toggle));
        CHECK(track().isFrozen());
        CHECK_FALSE(rig.bus.canUndo());
        fs::rename(away, rig.bundle);
        // Damaged in the bundle: detached, as one step Undo takes back.
        std::ofstream(file, std::ios::binary | std::ios::app) << "x";
        // No plug-in host: no bundle to look in, no instrument to thaw to. The reference stays.
        ctx.plugins = nullptr;
        CHECK_FALSE(router.command(toggle));
        ctx.plugins = rig.host.get();
        CHECK(track().isFrozen());
        CHECK_FALSE(rig.bus.canUndo());
        // A detach thaws the instrument: not past the DSP budget.
        rig.load = 1.0f;
        CHECK_FALSE(router.command(toggle));
        CHECK(track().isFrozen());
        CHECK_FALSE(rig.bus.canUndo());
        rig.load = 0.0f;
        REQUIRE(router.command(toggle));
        CHECK_FALSE(track().isFrozen());
        CHECK(rig.bus.canUndo());
    }
}

TEST_CASE("Freeze finishes across a scene change and a recording pass; Unfreeze without the saved state",
          "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    rig.open(song("test.synth.clap", "", ""));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 0.7));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
    const auto track = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto settle = [&]
    {
        for (int i = 0; i < 5000 && ! track().isFrozen(); ++i)
            pump();
    };
    SECTION("another scene playing while it prints: the slot is stored, and its state is still the source")
    {
        REQUIRE(router.command(toggle));
        pump();
        rig.scene = 1;
        for (int i = 0; i < 8; ++i)
            pump();
        REQUIRE_FALSE(rig.host->tracks().live(0, kSynth));
        REQUIRE(rig.host->tracks().mounted(0, kSynth));
        settle();
        CHECK(track().isFrozen());
    }
    SECTION("a recording pass open when it finishes: the freeze waits for it and stays its own undo step")
    {
        const edit::StepAt at{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{0}, 3};
        const auto cell = [&] { return rig.bus.project().scenes[0].patterns[0].cells[0][3]; };
        const auto before = cell();
        REQUIRE(router.command(toggle));
        rig.bus.beginGroup("RECORD");
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetStepCell>(at, model::StepCell{model::Trig::Full, 90, 0, 0})));
        settle();
        CHECK_FALSE(track().isFrozen()); // it would have been, but not into the pass's undo step
        rig.bus.endGroup();
        for (int i = 0; i < 8 && ! track().isFrozen(); ++i)
            pump();
        REQUIRE(track().isFrozen());
        REQUIRE(rig.bus.undo());
        CHECK_FALSE(track().isFrozen());
        CHECK(cell().velocity == 90);
        REQUIRE(rig.bus.undo());
        CHECK(cell() == before);
    }
    SECTION("its working recording gone (a temp folder cleaned): the project still saves and keeps the bundle's copy")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        rig.save(rig.bundle);
        const auto saved = rig.bundle / "frozen" / (track().plugin.frozen->audio.id + ".wav");
        REQUIRE(fs::is_regular_file(saved));
        REQUIRE(fs::remove(*track().plugin.frozen->audio.file));
        const auto again = services::store::saveBundle(rig.bus.project(), rig.bundle);
        CHECK(again);
        CHECK(fs::is_regular_file(saved));
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        CHECK(reopened->project->scenes[0].tracks[kSynth].plugin.frozen->audio.file);
    }
    SECTION("Unfreeze with the instrument's saved state gone: its defaults, said so, rather than frozen for good")
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        rig.save(rig.bundle);
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        rig.open(std::move(reopened->project));
        for (int i = 0; i < 8; ++i)
            pump();
        int removed = 0; // the session store's copy, and any the bundle holds
        for (const auto& folder : {rig.dir / "session", rig.bundle / "plugins"})
            if (fs::is_directory(folder))
                for (const auto& f : fs::recursive_directory_iterator(folder))
                    if (f.is_regular_file())
                        removed += fs::remove(f.path()) ? 1 : 0;
        REQUIRE(removed > 0);
        // The live host also adopted the bundle state into its session on open: that copy went too.
        const plugin::clap::StateStore session((rig.dir / "session").string());
        REQUIRE_FALSE(fs::exists(session.pathOf(track().plugin.state)));
        std::vector<std::string> said;
        rig.host->setNotice([&](const std::string& text) { said.push_back(text); });
        REQUIRE(router.command(toggle));
        for (int i = 0; i < 50; ++i)
            pump();
        CHECK_FALSE(track().isFrozen());
        CHECK(rig.host->thawWarning() == "Instrument state not restored: defaults");
        CHECK(said == std::vector<std::string> {"Instrument state not restored: defaults"});
        REQUIRE(rig.host->tracks().live(0, kSynth));
        CHECK(rig.host->tracks().node(0, kSynth)->instance().value(kSynthGain) == Catch::Approx(1.0));
        REQUIRE(rig.bus.undo());
        CHECK(track().isFrozen());
    }
}

TEST_CASE("Frozen pattern playback follows the grid and keeps channel events live", "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};

    auto project = song("test.synth.clap", "", "");
    auto& scene = project->scenes[0];
    bool checkSeam = false, checkChoke = false, emptyDownbeat = false, editPatterns = false;
    bool pause = false, mute = false, changeTempo = false, polyphonic = false, editSource = false;
    double playbackTempo = 0;
    SECTION("continue rejoins a held note partway through the bar")
    {
        pause = true;
    }
    SECTION("STOP STEPS suppresses a mid-bar onset")
    {
        mute = true;
    }
    SECTION("a running print follows a mid-bar tempo change")
    {
        changeTempo = true;
    }
    SECTION("slowing a print keeps its last beat")
    {
        playbackTempo = 90;
    }
    SECTION("speeding a print keeps its last beat")
    {
        playbackTempo = 150;
    }
    SECTION("a cross-scene paste uses the captured phrase after the source notes are cleared")
    {
        editSource = true;
    }
    SECTION("a choked loud voice stays silent under the next quiet note")
    {
        polyphonic = true;
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
        scene.tracks[kSynth].plugin.id = "org.freesp16.example-synth";
        scene.tracks[kSynth].midi.length = 8;
        scene.tracks[kSynth].midi.notes[0] = 60;
        scene.tracks[kSynth].chokeGroup = scene.tracks[1].chokeGroup = 1;
        scene.patterns[0].cells[kSynth][4].velocity = 4;
        scene.patterns[0].cells[1][2].trig = model::Trig::Full;
        scene.patterns[1] = scene.patterns[0];
        scene.patterns[1].cells[1][2] = {}; // same synth sequence, different choke performance
    }
    SECTION("fractional bar length rounds up")
    {
        project->settings.tempo = 123;
        checkSeam = true;
    }
    SECTION("fractional bar length rounds down")
    {
        project->settings.tempo = 130;
        checkSeam = true;
    }
    SECTION("an outside choke silences the print until its next real note")
    {
        checkChoke = true;
        scene.tracks[kSynth].chokeGroup = 1;
        scene.tracks[kSynth].midi.length = 4;
        scene.tracks[1].chokeGroup = 1;
        scene.patterns[0].cells[1][2].trig = model::Trig::Full;
    }
    SECTION("100 percent locks reopen the print after a choke when track probability is zero")
    {
        checkChoke = true;
        scene.tracks[kSynth].chokeGroup = scene.tracks[1].chokeGroup = 1;
        scene.tracks[kSynth].midi.length = 4;
        scene.patterns[0].cells[1][2].trig = model::Trig::Full;
        scene.tracks[kSynth].seq.probability = 0;
        for (std::uint8_t step = 0; step < 16; step += 4)
            scene.patterns[0].setLock({step, kSynth, model::LockSlot::Probability, 100, model::LockChange::Revert});
    }
    SECTION("100 percent locks keep the live volume events when track probability is zero")
    {
        scene.tracks[kSynth].seq.probability = 0;
        for (std::uint8_t step = 0; step < 16; step += 4)
            scene.patterns[0].setLock({step, kSynth, model::LockSlot::Probability, 100, model::LockChange::Revert});
        scene.patterns[0].setLock({0, kSynth, model::LockSlot::Volume, 0, model::LockChange::Revert});
    }
    SECTION("an empty downbeat on a frozen track leaves a sustained peer alone")
    {
        emptyDownbeat = true;
        scene.patterns[0].cells[kSynth] = {};
        scene.tracks[kSynth].chokeGroup = 1;
        scene.tracks[1] = scene.tracks[kSynth];
        scene.tracks[1].midi.length = 16;
        scene.patterns[0].cells[1][12].trig = model::Trig::Full;
        scene.patterns[0].setLock({0, kSynth, model::LockSlot::Volume, 0, model::LockChange::Hold});
    }
    SECTION("pitch is printed once")
    {
        scene.tracks[kSynth].seq.transpose = 12;
    }
    SECTION("an unlocked note ends the preceding volume lock")
    {
        scene.patterns[0].setLock({0, kSynth, model::LockSlot::Volume, 0, model::LockChange::Revert});
    }
    SECTION("pattern copy, swap, delete and undo move the audio with the notes")
    {
        editPatterns = true;
        project->scenes[1].patterns[0] = scene.patterns[0];
        project->scenes[1].patterns[1].cells[kSynth][7].trig = model::Trig::Full;
    }
    if (checkSeam)
    {
        // One note held across every bar line, its Off away from any onset, so the cold start plays from its second
        // bar as the loop does. (Gates ending on other notes' onsets meet this fixture's single voice, which any Off
        // releases, a frame apart in a pattern that changes from bar to bar, in the live engine as in the print.)
        scene.patterns[0].cells[kSynth] = {};
        scene.patterns[0].cells[kSynth][2].trig = model::Trig::Full;
        scene.tracks[kSynth].midi.length = 15;
    }
    if (playbackTempo || pause || changeTempo)
        scene.tracks[kSynth].midi.length = 64;
    if (mute)
        scene.tracks[kSynth].muteMode = model::MuteMode::Steps;
    if (editSource)
        scene.patterns[15] = scene.patterns[0];
    const double bpm = project->settings.tempo;
    rig.open(std::move(project));
    const auto hear = [&](int pattern)
    {
        auto copy = std::make_unique<model::Project>(rig.bus.project());
        if (playbackTempo)
            copy->settings.tempo = playbackTempo;
        auto plugins = rig.host->forRender(*copy);
        rd::Job job;
        job.pattern = pattern;
        job.repeats = checkSeam ? 4 : (emptyDownbeat ? 2 : 1);
        return render(*copy, job, plugins,
                      [&](int s, int t) { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{t}); });
    };
    const auto live = hear(0);
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.samples = &samples;
    ctx.plugins = rig.host.get();
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto afterTransportEdit = [&]
    {
        using engine::TransportCmd;
        const auto run = [&](int blocks)
        {
            while (blocks-- > 0)
                pump();
        };
        auto& bridge = rig.engine.bridge();
        const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{kSynth});
        REQUIRE(bridge.transport(TransportCmd::HardStop));
        run(16);
        REQUIRE(bridge.transport(TransportCmd::Play));
        run(200);
        if (pause)
        {
            REQUIRE(bridge.transport(TransportCmd::Pause));
            run(16);
            REQUIRE(bridge.transport(TransportCmd::Continue));
        }
        else if (changeTempo)
            REQUIRE(bridge.transport(TransportCmd::SetTempo, 90.0));
        else
            REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 1));
        run(changeTempo ? 1300 : 180); // past the old bar end, before the new downbeat
        const float level = rig.bufs[2 * static_cast<int>(engine::OutPort::Main)][10];
        REQUIRE(bridge.transport(TransportCmd::HardStop));
        REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 0));
        REQUIRE(bridge.transport(TransportCmd::SetTempo, 120.0));
        run(16);
        return level;
    };
    const float liveTransport = pause || mute || changeTempo ? afterTransportEdit() : 0.0f;
    REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
    const auto& track = rig.bus.project().scenes[0].tracks[kSynth];
    for (int i = 0; i < 5000 && ! track.isFrozen(); ++i)
        pump();
    REQUIRE(track.isFrozen());
    for (int i = 0; i < 40; ++i)
        pump();
    if (pause || mute || changeTempo)
    {
        REQUIRE(liveTransport == Catch::Approx(mute ? 0.0 : 0.5));
        CHECK(afterTransportEdit() == Catch::Approx(liveTransport).margin(0.001));
        return;
    }
    if (editSource)
    {
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        rig.open(std::move(reopened->project));
        REQUIRE(rig.bus.execute(domain::scenes::clearSteps(rig.bus.project(), 0, 0, kSynth, 0, 16)));
        domain::scenes::Clipboard clipboard;
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 1, 0));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 15)));
        for (int i = 0; i < 16; ++i)
            pump();
        CHECK(peak(hear(15).left) == 0.0f);
        return;
    }
    const auto frozen = hear(0);
    if (playbackTempo)
    {
        REQUIRE(frozen.left.size() == live.left.size());
        const auto nearEnd = live.left.size() - 1000;
        REQUIRE(live.left[nearEnd] > 0.4f);
        CHECK(frozen.left[nearEnd] == Catch::Approx(live.left[nearEnd]).margin(0.001));
        return;
    }
    if (polyphonic)
    {
        REQUIRE(track.plugin.frozen->start[0] != track.plugin.frozen->start[1]);
        const auto loudest = [](const auto& wave)
        { return *std::max_element(wave.left.begin() + 25000, wave.left.begin() + 29096); };
        REQUIRE(loudest(live) < 0.01f);
        CHECK(loudest(frozen) == Catch::Approx(loudest(live)).margin(0.001));
        CHECK(loudest(hear(1)) > 0.02f);
        // A live pad choke silences the whole print, the loud note's tail included, until the synth's next step
        // (step 5, frame 22,050), where it plays on from where its read head is.
        engine::bridge::SwitchMsg pattern;
        pattern.op = engine::bridge::SwitchOp::Request;
        pattern.pattern = 1;
        REQUIRE(rig.engine.bridge().post(pattern));
        for (int i = 0; i < 16; ++i)
            pump();
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play));
        const auto loudestNow = [&]
        {
            const auto& out = rig.bufs[2 * static_cast<int>(engine::OutPort::Main)];
            float m = 0.0f;
            for (const float v : out)
                m = std::max(m, std::abs(v));
            return m;
        };
        for (int i = 0; i < 170; ++i)
            pump();
        REQUIRE(loudestNow() > 0.1f);
        engine::notes::LiveNote pad;
        pad.pad = 1;
        pad.velocity = 127;
        REQUIRE(rig.engine.bridge().postNote(pad));
        for (int i = 0; i < 20; ++i)
            pump();
        CHECK(loudestNow() == 0.0f);
        for (int i = 0; i < 230; ++i) // past step 5
            pump();
        CHECK(loudestNow() > 0.02f);
        CHECK(rig.engine.engine().sources().sample(kSynth).voice().mainActive());
        return;
    }
    const auto compare = [&](std::size_t frame)
    {
        CAPTURE(bpm, frame);
        CHECK(std::abs(frozen.left.at(frame) - live.left.at(frame)) < 0.0001f);
        CHECK(std::abs(frozen.right.at(frame) - live.right.at(frame)) < 0.0001f);
    };
    if (checkSeam)
    {
        const double bar = 240.0 * base::kEngineRate / bpm;
        for (int n = 1; n < 4; ++n)
        {
            const auto boundary = static_cast<std::size_t>(std::llround(n * bar));
            REQUIRE(live.left.at(boundary) == 0.5f); // a sustained note crosses the seam
            for (auto frame = boundary - 4; frame <= boundary + 4; ++frame)
                compare(frame);
        }
    }
    else
    {
        constexpr int beat = base::kEngineRate / 2;
        for (int n = 0; n < 4; ++n)
            compare(beat * n + 1000);
        if (emptyDownbeat)
        {
            REQUIRE(live.left.at(4 * beat + 1000) > 0.1f);
            compare(4 * beat - 1);
            compare(4 * beat);
            compare(4 * beat + 1000);
        }
        if (checkChoke)
        {
            REQUIRE(live.left.at(beat / 2 - 100) > 0.1f);
            REQUIRE(live.left.at(beat / 2 + 100) == 0.0f);
            compare(beat / 2 - 100);
            compare(beat / 2 + 100);
            compare(beat - 1);
            compare(beat + 100);
        }
    }
    if (editPatterns)
    {
        domain::scenes::Clipboard clipboard;
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 0, 0));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 1)));
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
        REQUIRE(rig.bus.execute(domain::scenes::swapPatterns(rig.bus.project(), 0, 1, 0, 2)));
        CHECK(peak(hear(1).left) == 0.0f);
        CHECK(std::ranges::equal(hear(2).left, frozen.left));
        REQUIRE(rig.bus.undo());
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
        REQUIRE(rig.bus.execute(domain::scenes::resetPattern(rig.bus.project(), 0, 0)));
        CHECK(peak(hear(0).left) == 0.0f);
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
        REQUIRE(rig.bus.undo());
        CHECK(std::ranges::equal(hear(0).left, frozen.left));
        REQUIRE(rig.bus.redo());
        CHECK(peak(hear(0).left) == 0.0f);
        // A different scene supplies notes for the destination instrument: notes the print was recorded from take
        // that part of it; others leave the pattern's part as it was (a frozen track stays as it is until UNFREEZE),
        // with no instrument to bring back.
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 1, 0));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 3)));
        REQUIRE(track.isFrozen());
        CHECK(std::ranges::equal(hear(3).left, frozen.left));
        const auto before = track.plugin.frozen->start[1];
        fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
        rig.host->rescan();
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 1, 1));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 1)));
        REQUIRE(track.isFrozen());
        CHECK(track.plugin.frozen->start[1] == before);
        CHECK(rig.bus.project().scenes[0].patterns[1] == rig.bus.project().scenes[1].patterns[1]);
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
        REQUIRE(rig.bus.undo());
        REQUIRE(track.isFrozen());
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
    }
}

TEST_CASE("Frozen tracks follow live transport and note ownership", "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    enum class Scenario
    {
        StopSteps,
        LocatedStopSteps,
        DinLocate,
        Locate,
        Pitch,
        Seam,
        Paste,
        Thaw,
        CarryPitch
    };
    auto scenario = Scenario::StopSteps;
    bool velocitySensitive = true;
    SECTION("STOP STEPS silences the print until the next note (live, the preceding gate sounds on)")
    {
        scenario = Scenario::StopSteps;
    }
    SECTION("STOP STEPS after a running locate silences the print too")
    {
        scenario = Scenario::LocatedStopSteps;
    }
    SECTION("DIN song position follows the running clock")
    {
        scenario = Scenario::DinLocate;
    }
    SECTION("locating during playback seeks into the recording")
    {
        scenario = Scenario::Locate;
    }
    SECTION("changing tempo mid-note preserves pitch")
    {
        scenario = Scenario::Pitch;
    }
    SECTION("a stretched sustain crosses two loop boundaries")
    {
        scenario = Scenario::Seam;
    }
    SECTION("settings paste keeps a playable offline recording")
    {
        scenario = Scenario::Paste;
    }
    SECTION("thawing mid-gate: the print to the top, then the plug-in plays and releases the locked chord")
    {
        scenario = Scenario::Thaw;
        velocitySensitive = GENERATE(true, false);
        CAPTURE(velocitySensitive);
    }
    SECTION("UNFREEZE while playing: a tempo change before the top keeps the print's pitch")
    {
        scenario = Scenario::CarryPitch;
    }
    const bool mute = scenario == Scenario::StopSteps || scenario == Scenario::LocatedStopSteps;
    const bool locate = scenario == Scenario::Locate;
    const bool midi = scenario == Scenario::DinLocate, pitch = scenario == Scenario::Pitch;
    const bool thaw = scenario == Scenario::Thaw, carry = scenario == Scenario::CarryPitch;
    const bool tonal = pitch || carry;
    if (tonal)
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
    auto project = song(tonal ? "org.freesp16.example-synth" : "test.synth.clap", "", "");
    auto& sc = project->scenes[0];
    auto& tr = sc.tracks[kSynth];
    if (scenario == Scenario::Paste)
        sc.patterns[0].cells[1][3].trig = model::Trig::Full;
    tr.midi.length = locate || midi ? 1 : mute ? 8 : thaw ? 4 : 64;
    tr.midi.notes[0] = 60;
    if (mute)
        tr.muteMode = model::MuteMode::Steps;
    if (locate || midi || tonal || thaw)
    {
        sc.patterns[0].cells[kSynth] = {};
        sc.patterns[0].cells[kSynth][0].trig = model::Trig::Full;
    }
    if (thaw)
    {
        tr.ampEnv.velocitySensitive = velocitySensitive;
        tr.seq.transpose = -2;
        sc.patterns[0].cells[kSynth][0].velocity = 40;
        sc.patterns[0].setLock({0, kSynth, model::LockSlot::Pitch, 5, model::LockChange::Revert});
        sc.patterns[0].setLock({0, kSynth, model::LockSlot::Note2, 7, model::LockChange::Revert});
    }
    if (locate || midi)
        sc.patterns[0].cells[kSynth][8].trig = model::Trig::Full;
    rig.open(std::move(project));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto run = [&](int n)
    {
        for (int i = 0; i < n; ++i)
            pump();
    };
    auto& bridge = rig.engine.bridge();
    const auto cmd = [&](engine::TransportCmd::Kind k, double x = 0.0) { REQUIRE(bridge.transport(k, x)); };
    const auto port = 2 * static_cast<int>(engine::OutPort::Main);
    const auto sample = [&]() { return rig.bufs[port][10]; };
    const auto freeze = [&]
    {
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        for (int i = 0; i < 5000 && ! rig.bus.project().scenes[0].tracks[kSynth].isFrozen(); ++i)
            pump();
        REQUIRE(rig.bus.project().scenes[0].tracks[kSynth].isFrozen());
        run(48);
    };
    const auto audio = [&](int repeats, double bpm)
    {
        auto p = std::make_unique<model::Project>(rig.bus.project());
        p->settings.tempo = bpm;
        auto host = rig.host->forRender(*p);
        rd::Job job;
        job.repeats = repeats;
        return render(*p, job, host,
                      [&](int s, int t) { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{t}); });
    };
    const auto stop = [&]
    {
        cmd(engine::TransportCmd::HardStop);
        run(20);
    };
    const auto powerAt = [](const std::vector<float>& x, int first, double hz)
    {
        constexpr int n = 4096;
        double re = 0, im = 0;
        for (int i = 0; i < n; ++i)
        {
            double w = 0.5 - 0.5 * std::cos(2 * 3.141592653589793 * i / (n - 1));
            double a = 2 * 3.141592653589793 * hz * i / 44100;
            re += static_cast<double>(x.at(first + i)) * w * std::cos(a);
            im += static_cast<double>(x.at(first + i)) * w * std::sin(a);
        }
        return 4 * std::hypot(re, im) / n;
    };
    if (mute || locate)
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{kSynth});
        auto listen = [&]
        {
            stop();
            REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 0));
            cmd(engine::TransportCmd::Play);
            run(200);
            if (scenario == Scenario::LocatedStopSteps)
            {
                cmd(engine::TransportCmd::Locate, 0.75);
                run(1);
            }
            if (mute)
            {
                REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 1));
                run(170);
            }
            else
            {
                cmd(engine::TransportCmd::Locate, 2.0);
                run(10);
            }
            float value = sample();
            stop();
            REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 0));
            run(5);
            return value;
        };
        const float live = listen();
        freeze();
        const float fr = listen();
        REQUIRE(live > 0.4f);
        if (mute) // the print is one recording of the track: the gate cuts all of it, the held note too
            CHECK(fr == 0.0f);
        else
            CHECK(fr == Catch::Approx(live).margin(0.001));
    }
    if (midi)
    {
        const auto listen = [&]
        {
            using namespace engine::midi_rt;
            auto& e = rig.engine.engine();
            auto& m = e.midi();
            m.setSyncSource(SyncSource::DinMidi);
            m.setEnable(false, Enable::SongPosition, true);
            m.setEnable(false, Enable::Clock, true);
            m.setEnable(false, Enable::StartStop, true);
            auto frame = [&] { return static_cast<double>(e.blocks()) * engine::kBlockFrames; };
            auto inject = [&](double at, std::initializer_list<std::uint8_t> bytes)
            {
                MidiInEvent msg{};
                msg.port = 0;
                msg.size = static_cast<std::uint8_t>(bytes.size());
                std::copy(bytes.begin(), bytes.end(), msg.bytes.begin());
                m.injectAt(msg, at);
            };
            const double period = 44100.0 / 48.0, start = frame() + 24 * period + 600;
            int n = -24;
            bool started = false, seeked = false;
            while (frame() < start + 23 * period + 100)
            {
                const double end = frame() + engine::kBlockFrames;
                if (! started && start - period / 2 < end)
                {
                    inject(start - period / 2, {0xFA});
                    started = true;
                }
                if (! seeked && start + 16 * period - 100 < end)
                {
                    inject(start + 16 * period - 100, {0xF2, 7, 0});
                    seeked = true;
                }
                while (start + n * period < end)
                {
                    inject(start + n * period, {0xF8});
                    ++n;
                }
                pump();
            }
            const float amp = sample();
            CHECK(m.follower().locked());
            CHECK(e.context().ppqStart > 2.0);
            CHECK(e.context().ppqStart < 2.2);
            inject(frame(), {0xFC});
            pump();
            m.setSyncSource(SyncSource::Internal);
            run(3);
            stop();
            return amp;
        };
        const float live = listen();
        freeze();
        const float fr = listen();
        REQUIRE(live > 0.4f);
        CHECK(fr == Catch::Approx(live).margin(0.001));
    }

    if (scenario == Scenario::Paste)
    {
        freeze();
        domain::scenes::Clipboard cb;
        REQUIRE(cb.copyTrack(rig.bus.project(), 0, kSynth, false));
        fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
        rig.host->rescan();
        REQUIRE_FALSE(router.command({"plugin.freeze", 0, kSynth, 0}));
        bool changed = rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, kSynth, false));
        run(25);
        bool frozen = rig.bus.project().scenes[0].tracks[kSynth].isFrozen();
        float level = peak(audio(1, 120).left);
        CHECK_FALSE(changed);
        CHECK(frozen);
        CHECK(level > 0.4f);
        // The empty target can reuse a captured silent pattern with the binary offline.
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 0, false)));
        CHECK(rig.bus.project().scenes[0].tracks[0].isFrozen());
        REQUIRE(rig.bus.undo());
        // This target holds different notes: the pasted track stays frozen (each pattern keeps the part the copied
        // track played there), so neither the paste nor its redo needs the instrument.
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 1, false)));
        run(24);
        CHECK(rig.bus.project().scenes[0].tracks[1].isFrozen());
        CHECK_FALSE(rig.host->tracks().live(0, 1));
        REQUIRE(rig.bus.undo());
        CHECK(rig.bus.project().scenes[0].tracks[1].type == model::TrackType::Sample);
        REQUIRE(rig.bus.redo());
        CHECK(rig.bus.project().scenes[0].tracks[1].isFrozen());
    }
    if (scenario == Scenario::Seam)
    {
        const auto live = audio(3, 90);
        freeze();
        const auto fr = audio(3, 90);
        for (int boundary : {117600, 235200})
        {
            float maxDiff = 0;
            for (int i = boundary - 1024; i < boundary + 1024; ++i)
                maxDiff = std::max(maxDiff, std::abs(fr.left.at(i) - live.left.at(i)));
            CHECK(maxDiff < 0.001f);
        }
    }
    if (pitch)
    {
        auto listen = [&]
        {
            stop();
            cmd(engine::TransportCmd::SetTempo, 120);
            cmd(engine::TransportCmd::Play);
            run(200);
            cmd(engine::TransportCmd::SetTempo, 90);
            run(60);
            std::vector<float> x;
            for (int i = 0; i < 70; ++i)
            {
                pump();
                x.insert(x.end(), rig.bufs[port].begin(), rig.bufs[port].end());
            }
            stop();
            cmd(engine::TransportCmd::SetTempo, 120);
            run(12);
            int best = 0;
            double amp = -1;
            for (int hz = 175; hz < 285; ++hz)
            {
                double a = powerAt(x, 0, hz);
                if (a > amp)
                {
                    amp = a;
                    best = hz;
                }
            }
            return best;
        };
        int live = listen();
        freeze();
        int fr = listen();
        REQUIRE(live >= 260);
        CHECK(std::abs(live - fr) <= 2);
    }
    if (carry)
    {
        const auto hear = [&]
        {
            std::vector<float> x;
            for (int i = 0; i < 70; ++i)
            {
                pump();
                x.insert(x.end(), rig.bufs[port].begin(), rig.bufs[port].end());
            }
            int best = 0;
            double amp = -1;
            for (int hz = 175; hz < 285; ++hz)
                if (const double a = powerAt(x, 0, hz); a > amp)
                {
                    amp = a;
                    best = hz;
                }
            return best;
        };
        freeze();
        stop();
        cmd(engine::TransportCmd::SetTempo, 120);
        cmd(engine::TransportCmd::Play);
        run(200);
        const int recorded = hear(); // the print at its own tempo
        // UNFREEZE early in the pass: the print plays on to the top, the tempo changes meanwhile. Read raw, it would
        // follow the tempo resampled, a fourth lower at 90.
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        REQUIRE_FALSE(rig.bus.project().scenes[0].tracks[kSynth].isFrozen());
        cmd(engine::TransportCmd::SetTempo, 90);
        run(60);
        REQUIRE(rig.engine.engine().sources().carrying(kSynth));
        const int carried = hear();
        CHECK(rig.engine.engine().sources().carrying(kSynth)); // the print still: the top is further on
        REQUIRE(recorded >= 260);
        CHECK(std::abs(carried - recorded) <= 2);
        stop();
        cmd(engine::TransportCmd::SetTempo, 120);
        run(12);
    }
    if (thaw)
    {
        auto probe = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(),
                                                    "test.synth.clap", plugin::clap::Role::Instrument);
        REQUIRE(probe);
        auto& info = plugintest::introspect(*probe.value());
        stop();
        cmd(engine::TransportCmd::Play);
        run(90);
        const int liveKey = info.lastKey.load();
        REQUIRE(liveKey == 60 + 5 - 2 + 7); // root, PITCH lock, TRANSPOSE and NOTE2
        stop();
        freeze();
        info.lastKey = -1;
        stop();
        cmd(engine::TransportCmd::Play);
        run(200);
        const float before = sample();
        const float expected = velocitySensitive ? 0.5f * 40.0f / 127.0f : 0.5f;
        REQUIRE(before == Catch::Approx(expected).margin(0.001));
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        run(90);
        const auto after = sample();
        CHECK(rig.host->tracks().live(0, kSynth));
        // UNFREEZE mid-gate while playing: the print plays on to the pattern's top, the plug-in gets nothing before.
        REQUIRE(rig.engine.engine().sources().carrying(kSynth));
        CHECK(after == Catch::Approx(before).margin(0.001));
        CHECK(info.lastKey.load() == -1);
        CHECK(rig.engine.engine().sources().pluginNotesHeld() == 0);
        run(110);
        CHECK(sample() == Catch::Approx(0).margin(0.001)); // the print's gate ended
        for (int i = 0; i < 5000 && rig.engine.engine().sources().carrying(kSynth); ++i)
            pump();
        REQUIRE_FALSE(rig.engine.engine().sources().carrying(kSynth));
        run(4);
        // From the top the plug-in plays the step with its locks, TRANSPOSE and NOTE2, and releases it at its gate.
        CHECK(info.lastKey.load() == liveKey);
        CHECK(rig.engine.engine().sources().pluginNotesHeld() == 2);
        run(400); // its four steps' gate
        CHECK(rig.engine.engine().sources().pluginNotesHeld() == 0);
    }
}

TEST_CASE("A frozen print builds up, rings and stretches as the pattern does looping", "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    enum class Case
    {
        BuildUp,
        LocatedThaw,
        StopTails,
        LongRelease,
        TempoReturn
    };
    auto check = Case::BuildUp;
    SECTION("a short pattern under a long gate prints its built-up voices")
    {
        check = Case::BuildUp;
    }
    SECTION("CONTINUE inside a held note plays the loop there; after Unfreeze it plays on to the next pass, then live")
    {
        check = Case::LocatedThaw;
    }
    SECTION("STOP and PAUSE let live notes release while a frozen print fades out")
    {
        check = Case::StopTails;
    }
    SECTION("a release longer than the pattern is printed as it builds up looping")
    {
        check = Case::LongRelease;
    }
    SECTION("back at its recorded tempo, a stretched print plays exactly again from the next downbeat, without a click")
    {
        check = Case::TempoReturn;
    }
    const bool tonal = check != Case::LocatedThaw;
    if (tonal)
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
    auto project = song(tonal ? "org.freesp16.example-synth" : "test.synth.clap", "", "");
    auto& scene = project->scenes[0];
    auto& track = scene.tracks[kSynth];
    track.midi.length = check == Case::BuildUp ? 16 : check == Case::LongRelease ? 1 : 8; // 16: overlaps the next note
    track.midi.notes[0] = 60;
    if (check == Case::BuildUp || check == Case::LongRelease)
        scene.patterns[0].length = 4; // one note a pass, four sounding at once once it has built up
    else if (check == Case::LocatedThaw)
    {
        scene.patterns[0].cells[kSynth] = {};
        scene.patterns[0].cells[kSynth][0].trig = model::Trig::Full;
    }
    rig.open(std::move(project));
    if (tonal)
    {
        // One steady waveform: a triangle, not detuned (the default detune beats about once a second).
        REQUIRE(rig.host->tracks().live(0, kSynth));
        auto& synth = rig.host->tracks().node(0, kSynth)->instance();
        REQUIRE(synth.setValue(0, 2.0)); // Wave
        REQUIRE(synth.setValue(4, 0.0)); // Detune
        if (check == Case::StopTails)
            REQUIRE(synth.setValue(3, 1500.0)); // Release, ms
        else if (check == Case::LongRelease)
            REQUIRE(synth.setValue(3, 4000.0)); // eight passes of the 4-step pattern
    }
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto run = [&](int n)
    {
        for (int i = 0; i < n; ++i)
            pump();
    };
    auto& bridge = rig.engine.bridge();
    using TC = engine::TransportCmd;
    const auto transport = [&](TC::Kind k, double x = 0.0) { REQUIRE(bridge.transport(k, x)); };
    const auto port = 2 * static_cast<int>(engine::OutPort::Main);
    const auto frozenTrack = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto freeze = [&]
    {
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        for (int i = 0; i < 5000 && ! frozenTrack().isFrozen(); ++i)
            pump();
        REQUIRE(frozenTrack().isFrozen());
        run(48);
    };
    const auto rms = [](const std::vector<float>& x, std::size_t from, std::size_t n)
    {
        double sum = 0;
        for (std::size_t i = from; i < from + n; ++i)
        {
            const double v = static_cast<double>(x.at(i));
            sum += v * v;
        }
        return std::sqrt(sum / static_cast<double>(n));
    };
    const auto steepest = [](const std::vector<float>& x, std::size_t from, std::size_t to)
    {
        float most = 0;
        for (std::size_t i = from + 1; i < to; ++i)
            most = std::max(most, std::abs(x.at(i) - x.at(i - 1)));
        return most;
    };
    switch (check)
    {
    case Case::BuildUp:
    {
        const auto hear = [&]
        {
            auto doc = std::make_unique<model::Project>(rig.bus.project());
            auto inst = rig.host->forRender(*doc);
            rd::Job job;
            job.repeats = 9;
            return render(*doc, job, inst, [&](int s, int tr)
                          { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{tr}); });
        };
        const auto live = hear();
        freeze();
        const auto frozen = hear();
        const auto ninth = static_cast<std::size_t>(8 * 22050 + 2000); // four voices sound from the fourth pass
        REQUIRE(rms(live.left, ninth, 4096) > 0.001);
        CHECK(rms(frozen.left, ninth, 4096) == Catch::Approx(rms(live.left, ninth, 4096)).margin(0.001));
        break;
    }
    case Case::LocatedThaw:
    {
        // From a stop, CONTINUE inside the note held from beat 1 to beat 3: the live instrument plays nothing until
        // the next pass's beat 1 (2 s on, about 1,206 blocks from 0.5). The print is one recording of the pattern
        // looping: it plays that note where the transport is. Unfrozen there, it plays on to that beat 1, where the
        // instrument takes over.
        const auto listen = [&](bool thaw)
        {
            transport(TC::HardStop);
            run(16);
            transport(TC::Locate, 0.5);
            run(8);
            transport(TC::Continue);
            run(60);
            std::array<float, 2> at{rig.bufs[port][10], 0.0f};
            if (thaw)
            {
                REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
                run(70);
                REQUIRE(rig.host->tracks().live(0, kSynth));
                at[0] = rig.bufs[port][10];
                run(1150);
            }
            else
                run(1220);
            at[1] = rig.bufs[port][10];
            return at;
        };
        const auto live = listen(false);
        freeze();
        const auto frozen = listen(false);
        const auto thawed = listen(true);
        REQUIRE(live[0] == Catch::Approx(0.0).margin(0.001));
        REQUIRE(live[1] > 0.4f);
        CHECK(frozen[0] > 0.4f);
        CHECK(frozen[1] == Catch::Approx(live[1]).margin(0.001));
        CHECK(thawed[0] > 0.4f); // the print still
        CHECK(thawed[1] == Catch::Approx(live[1]).margin(0.001));
        break;
    }
    case Case::StopTails:
    {
        // Every beat, a 1.5 s release. Stopped mid-pattern, the live releases sound on; the print fades out over the
        // choke fade (2 ms). Then a cut: a second STOP once stopped (Transport: STOP while stopped is the hard one),
        // HARD STOP after a PAUSE. (A Stop command's value says which: 0 PAUSE, 1 STOP, 2 the hard one.)
        const auto listen = [&](TC::Kind kind)
        {
            transport(TC::HardStop);
            run(30);
            transport(TC::Play);
            run(330);
            transport(kind, kind == TC::Stop ? 1.0 : 0.0);
            std::vector<float> x;
            for (int b = 0; b < 200; ++b)
            {
                pump();
                x.insert(x.end(), rig.bufs[port].begin(), rig.bufs[port].end());
            }
            if (kind == TC::Stop)
                transport(TC::Stop, 1.0);
            else
                transport(TC::HardStop);
            run(4);
            const float cut = std::abs(rig.bufs[port][10]);
            transport(TC::HardStop);
            run(30);
            return std::pair{x, cut};
        };
        const auto liveStop = listen(TC::Stop);
        const auto livePause = listen(TC::Pause);
        freeze();
        const auto frozenStop = listen(TC::Stop);
        const auto frozenPause = listen(TC::Pause);
        for (const auto& [live, frozen] : {std::pair{&liveStop, &frozenStop}, std::pair{&livePause, &frozenPause}})
        {
            CAPTURE(live == &liveStop);
            for (const std::size_t at : {4'000u, 8'000u, 11'000u})
            {
                CAPTURE(at);
                REQUIRE(rms(live->first, at, 1000) > 0.01);
            }
            REQUIRE(rms(frozen->first, 0, 40) > 0.01); // the print, fading out over the stop's block
            CHECK(rms(frozen->first, 200, live->first.size() - 200) == 0.0);
            CHECK(live->second == Catch::Approx(0.0).margin(0.001));
            CHECK(frozen->second == Catch::Approx(0.0).margin(0.001));
        }
        break;
    }
    case Case::LongRelease:
    {
        // One short note a pass, 4 s of release: eight passes overlap once it has built up. The print is the pattern
        // built up (it plays so from the top, where live builds up one release a pass): the render's tail after one
        // more pass says how many passes that takes.
        const auto hear = [&]
        {
            auto doc = std::make_unique<model::Project>(rig.bus.project());
            auto inst = rig.host->forRender(*doc);
            rd::Job job;
            job.repeats = 12;
            return render(*doc, job, inst, [&](int s, int tr)
                          { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{tr}); });
        };
        const auto live = hear();
        freeze();
        const auto frozen = hear();
        for (const std::size_t pass : {8u, 9u, 11u})
        {
            CAPTURE(pass);
            const auto at = pass * 22'050 + 100;
            REQUIRE(rms(live.left, at, 21'000) > 0.01);
            CHECK(rms(frozen.left, at, 21'000) == Catch::Approx(rms(live.left, at, 21'000)).epsilon(0.01));
        }
        break;
    }
    case Case::TempoReturn:
    {
        // Started at 100 BPM (the print stretched), back to the recorded 120 BPM after `before` blocks: the next
        // downbeat comes (1 - before × 64 / 105,840) of a 120 BPM pass (88,200 frames) after the return. From it the
        // print plays as from the top at 120 BPM, on the grid: a stretcher kept running plays the same audio late.
        // The stretched head, somewhere inside its looped stretch there, fades out as the raw loop fades in: no step
        // steeper than the waveform's own (the raw loop's first frame is loud: started at full level, it would be).
        freeze();
        const auto from = [&](double bpm, int before, int blocks)
        {
            transport(TC::HardStop);
            run(16);
            transport(TC::SetTempo, bpm);
            transport(TC::Play);
            run(before);
            transport(TC::SetTempo, 120);
            std::vector<float> out;
            for (int b = 0; b < blocks; ++b)
            {
                pump();
                out.insert(out.end(), rig.bufs[port].begin(), rig.bufs[port].end());
            }
            transport(TC::HardStop);
            run(32);
            return out;
        };
        const auto exact = from(120, 0, 3'450);
        for (const int before : {600, 611, 640})
        {
            CAPTURE(before);
            const auto back = from(100, before, 2'950);
            const auto downbeat = // on the frame its PPQ falls in (seq::frameAt)
                static_cast<std::size_t>(std::floor((1.0 - before * 64.0 / 105'840.0) * 88'200.0 + 1e-6));
            for (const std::size_t pass : {1u, 2u})
            {
                CAPTURE(pass);
                const std::size_t n = 40'000, ref = pass * 88'200 + 2'000, at = downbeat + (pass - 1) * 88'200 + 2'000;
                double err = 0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const double e = static_cast<double>(back.at(at + i)) - static_cast<double>(exact.at(ref + i));
                    err += e * e;
                }
                const double signal = rms(exact, ref, n);
                REQUIRE(signal > 0.01);
                CHECK(std::sqrt(err / static_cast<double>(n)) < 0.001 * signal);
            }
            // The raw loop's first frame is louder than the steepest step the waveform takes: started at full level,
            // the step there would exceed the limit unless the stretched head's own slope happened to cancel it.
            REQUIRE(std::abs(exact.at(88'200)) > 1.25f * steepest(exact, 0, exact.size()));
            CHECK(steepest(back, 0, back.size()) <= 1.25f * steepest(exact, 0, exact.size()));
        }
        break;
    }
    }
}

// A PLUGIN track whose plug-in plays a sequencer of its own (the behaviour fixture's test.synth.sequencer: step k of
// its 16 sixteenths at (k + 1) / 64 on the left, no note needed), and no steps of its own.
TEST_CASE("A plug-in with its own sequencer freezes to its line, in step, while it reports values it chose",
          "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    auto probe = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(),
                                                "test.synth.sequencer", plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    struct Restore
    {
        FixtureIntrospect& fx;
        ~Restore()
        {
            fx.sequenceCount = 0;
            fx.seedEveryBar = false;
            fx.seedDerived = true;
        }
    } restore{fx};
    enum class Case
    {
        FromPlay,
        FromSong,
        TwoBars,
        SeedDerived,
        SeedEdited,
        Thaw,
        ThawFromPlay
    };
    auto check = Case::FromPlay;
    SECTION("counting from PLAY: its print is its line from the pattern's top, and sounds as it does live")
    {
        check = Case::FromPlay;
    }
    SECTION("following the song position: the same")
    {
        check = Case::FromSong;
    }
    SECTION("a pattern of two bars prints its 16-step line twice")
    {
        check = Case::TwoBars;
    }
    SECTION("frozen while playing: a new seed it reports at a bar line as derived (DONT_RECORD) leaves the take")
    {
        check = Case::SeedDerived;
    }
    SECTION("the same seed reported as an edit (as from its own screen) drops it")
    {
        check = Case::SeedEdited;
    }
    SECTION("UNFREEZE while playing: one following the song position plays on in step")
    {
        check = Case::Thaw;
    }
    SECTION("UNFREEZE while playing: one counting from PLAY too (its print to the pattern's top, it from there)")
    {
        check = Case::ThawFromPlay;
    }
    fx.sequenceCount = check == Case::FromSong || check == Case::Thaw ? 1 : 0;
    const int length = check == Case::TwoBars ? 32 : 16;
    auto project = song("test.synth.sequencer", "", "");
    auto& pattern = project->scenes[0].patterns[0];
    pattern.cells[kSynth] = {}; // no steps: it plays on its own
    pattern.length = length;
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
    const auto track = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto run = [&](int n)
    {
        for (int i = 0; i < n; ++i)
            pump();
    };
    const auto settle = [&]
    {
        int n = 0;
        while (n < 5000 && ! track().isFrozen())
        {
            pump();
            ++n;
        }
        return n;
    };
    constexpr double kStep = 44100.0 * 15.0 / 120.0; // a sixteenth, in frames
    const auto level = [](std::int64_t step) { return static_cast<float>(step % 16 + 1) / 64.0f; }; // its left
    const auto audio = [&](int repeats)
    {
        auto p = std::make_unique<model::Project>(rig.bus.project());
        auto host = rig.host->forRender(*p);
        rd::Job job;
        job.repeats = repeats;
        return render(*p, job, host,
                      [&](int s, int t) { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{t}); });
    };
    auto& bridge = rig.engine.bridge();
    switch (check)
    {
    case Case::FromPlay:
    case Case::FromSong:
    case Case::TwoBars:
    {
        const auto live = audio(2);
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const auto& clip = *track().plugin.frozen;
        CHECK(clip.length[0] == static_cast<int>(std::lround(length * kStep)));
        run(8);
        const auto* print = samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth});
        REQUIRE(print);
        for (int k = 0; k < length; ++k)
        {
            CAPTURE(k);
            const int mid = clip.start[0] + static_cast<int>((k + 0.5) * kStep);
            CHECK(dsp::sampleAt(*print, 0, mid) == Catch::Approx(level(k)));
            CHECK(dsp::sampleAt(*print, 1, mid) == Catch::Approx(level(k) / 2));
        }
        const auto frozen = audio(2);
        REQUIRE(live.left.size() == frozen.left.size());
        REQUIRE(peak(live.left) > 0.05f);
        float diff = 0;
        for (std::size_t i = 0; i < live.left.size(); ++i)
            diff = std::max(diff, std::abs(frozen.left[i] - live.left[i]));
        CHECK(diff < 1e-4f);
        break;
    }
    case Case::SeedDerived:
    case Case::SeedEdited:
    {
        fx.seedEveryBar = true;
        fx.seedDerived = check == Case::SeedDerived;
        REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
        // The take starts a block before the one holding the first bar line: the live plug-in takes its new seed while
        // the take records (the case reported as an edit shows it: dropped).
        run(static_cast<int>(16 * kStep) / engine::kBlockFrames - 1);
        const int seeds = fx.liveSeeds;
        REQUIRE(router.command(toggle));
        pump();
        const auto started = track().plugin.state; // the state its start saved
        REQUIRE_FALSE(started.empty());
        settle();
        if (check == Case::SeedDerived)
        {
            REQUIRE(track().isFrozen());
            CHECK(fx.liveSeeds > seeds); // a new seed while the take ran
            // Its line, from the pattern's top.
            const auto& clip = *track().plugin.frozen;
            run(8);
            const auto* print = samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth});
            REQUIRE(print);
            for (int k = 0; k < length; ++k)
            {
                CAPTURE(k);
                const int mid = clip.start[0] + static_cast<int>((k + 0.5) * kStep);
                CHECK(dsp::sampleAt(*print, 0, mid) == Catch::Approx(level(k)));
            }
            // The track keeps the plug-in as it was when the print went in (the seed it chose since, too):
            // UNFREEZE carries on from there.
            CHECK(track().plugin.state != started);
        }
        else
            CHECK_FALSE(track().isFrozen()); // the same seed as an edit: the control
        REQUIRE(bridge.transport(engine::TransportCmd::HardStop, 0.0));
        break;
    }
    case Case::Thaw:
    case Case::ThawFromPlay:
    {
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        run(8);
        REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
        const auto port = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::Main));
        // The step the song position puts at the last block's frame 10, and whether that frame is well inside it.
        const auto stepAt10 = [&]
        {
            const double steps = rig.engine.engine().context().ppqStart * 4.0 + 10.0 / kStep;
            const double inside = steps - std::floor(steps);
            return std::pair {static_cast<std::int64_t>(std::floor(steps)), inside > 0.1 && inside < 0.9};
        };
        run(300);
        float gain = 0.0f; // the channel strip's, the same live
        while (gain <= 0.0f)
        {
            pump();
            if (const auto [step, inside] = stepAt10(); inside)
                gain = rig.bufs[port][10] / level(step);
        }
        fx.sequenceStart = -1.0;
        const double unfrozen = rig.engine.engine().context().ppqEnd;
        REQUIRE(router.command(toggle));
        // From UNFREEZE on, a pattern and a half: the print until the top, the plug-in from there, in step and with no
        // gap.
        int checked = 0;
        for (int b = 0; b < static_cast<int>(24 * kStep) / engine::kBlockFrames; ++b)
        {
            pump();
            if (const auto [step, inside] = stepAt10(); inside)
            {
                CAPTURE(b, step);
                CHECK(rig.bufs[port][10] == Catch::Approx(gain * level(step)).epsilon(1e-4));
                ++checked;
            }
        }
        CHECK(checked > 1500);
        REQUIRE(rig.host->tracks().live(0, kSynth));
        // Its own sequence started (PLAY, as it saw it) on the first pattern top after UNFREEZE, on that very frame:
        // its first process call playing starts there.
        const double start = fx.sequenceStart;
        CAPTURE(unfrozen, start);
        CHECK(start > unfrozen);
        CHECK(start <= unfrozen + 4.0);
        CHECK(std::fmod(start, 4.0) == Catch::Approx(0.0).margin(1e-9));
        // (PLAY came at a block's start, at 0: a top's frame in its block is its frame from 0, past whole blocks.)
        const auto frame = static_cast<int>(std::llround(start * 4.0 * kStep) % engine::kBlockFrames);
        CHECK(fx.sequenceStartFrames.load() == static_cast<std::uint32_t>(engine::kBlockFrames - frame));
        REQUIRE(bridge.transport(engine::TransportCmd::HardStop, 0.0));
        break;
    }
    }
}

// The behaviour fixture's knobs, as they were once a test is over (the fixture's library may outlive its engines).
struct FixtureKnobs
{
    explicit FixtureKnobs(FixtureIntrospect& f) : fx(f) { fx.reset(); }
    ~FixtureKnobs() { fx.reset(); }
    FixtureKnobs(const FixtureKnobs&) = delete;
    FixtureKnobs& operator= (const FixtureKnobs&) = delete;
    FixtureIntrospect& fx;
};

TEST_CASE("MUTE of a PLUGIN track: STOP SOUND silences held notes, a drone and the plug-in's own sequence, sends too",
          "[plugin][mute]")
{
    enum class What
    {
        Held,
        Drone,
        Sequence
    };
    const auto what = GENERATE(What::Held, What::Drone, What::Sequence);
    const bool viaSend = GENERATE(false, true); // heard through the SEND effect alone, or on the track alone
    const bool bySolo = GENERATE(false, true);  // muted itself, or by another track's SOLO
    CAPTURE(static_cast<int>(what), viaSend, bySolo);
    Rig rig;
    auto project = song(what == What::Sequence ? "test.synth.sequencer" : "test.synth.clap", "", "");
    project->scenes[0].patterns[0].cells[kSynth] = {}; // no steps
    auto& t = project->scenes[0].tracks[kSynth];
    if (viaSend)
    {
        const int slot = static_cast<int>(base::FxSlot::Send);
        fxOf(*project, slot, 0, 0).type = model::EffectType::Plugin;
        fxOf(*project, slot, 0, 0).params[5] = 1.0;
        fxOf(*project, slot, 0, 0).plugin.id = "test.stereo";
        t.volume = 0;
        t.send.amount = 127;
    }
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE((! viaSend || rig.host->fx().live(0, engine::fxbank::kSendSlot)));
    auto& fx = plugintest::introspect(rig.host->tracks().node(0, kSynth)->instance());
    const FixtureKnobs knobs(fx);
    auto& bridge = rig.engine.bridge();
    // The peak of the main outputs over `blocks`.
    const auto heard = [&](int blocks)
    {
        float m = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            rig.block();
            for (const auto c : {0u, 1u})
                m = std::max(m, peak(rig.bufs[2 * static_cast<std::size_t>(engine::OutPort::Main) + c]));
        }
        return m;
    };
    heard(16); // the project reaches the engine: a note before that is not yet a PLUGIN track's
    if (what == What::Held)
    {
        engine::notes::LiveNote n;
        n.track = kSynth;
        n.velocity = 100;
        REQUIRE(bridge.postNote(n));
    }
    if (what == What::Drone)
    {
        fx.drone = 0.5f;
        REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 1.0)); // (an edit wakes it)
    }
    REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(heard(100) > 0.001f);

    const auto mute = [&](bool on)
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kSynth + (bySolo ? 1 : 0)});
        REQUIRE(bridge.setParam(bySolo ? params::ParamId::TrackSolo : params::ParamId::TrackMute, scope, on ? 1 : 0));
    };
    fx.sequenceStart = -1.0;
    mute(true);
    heard(3);
    const int processed = fx.processes, ended = fx.noteOffs + fx.chokes;
    CHECK(heard(700) == 0.0f); // into the second pass of its line
    CHECK(fx.processes == processed + 700); // it plays on, unheard, and is told nothing
    CHECK(fx.noteOffs + fx.chokes == ended);
    CHECK(fx.lastPlaying);
    mute(false);
    CHECK(heard(4) > 0.001f);
    CHECK(fx.sequenceStart == -1.0); // its sequence never stopped
}

TEST_CASE("MUTE MODE STOP STEPS stops a plug-in's own sequence with the steps; it comes back in time",
          "[plugin][mute]")
{
    Rig rig;
    auto project = song("test.synth.sequencer", "", "");
    project->scenes[0].patterns[0].cells[kSynth] = {};
    project->scenes[0].tracks[kSynth].muteMode = model::MuteMode::Steps;
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    auto& fx = plugintest::introspect(rig.host->tracks().node(0, kSynth)->instance());
    const FixtureKnobs knobs(fx);
    fx.sequenceCount = 1; // from the song position
    auto& bridge = rig.engine.bridge();
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kSynth});
    const auto& main = rig.bufs[2 * static_cast<std::size_t>(engine::OutPort::Main)];
    constexpr double kStep = 44100.0 * 15.0 / 120.0; // a sixteenth, in frames
    REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
    float gain = 0.0f; // the channel strip's
    // In step with the song: `blocks` blocks, each at the level of the step its frame 10 is in.
    const auto inStep = [&](int blocks)
    {
        int checked = 0;
        for (int b = 0; b < blocks; ++b)
        {
            rig.block();
            const double at = rig.engine.engine().context().ppqStart * 4.0 + 10.0 / kStep;
            if (const double inside = at - std::floor(at); inside < 0.1 || inside > 0.9)
                continue;
            const float level = static_cast<float>(static_cast<std::int64_t>(std::floor(at)) % 16 + 1) / 64.0f;
            if (gain <= 0.0f)
                gain = main[10] / level;
            CAPTURE(b, at);
            CHECK(main[10] == Catch::Approx(gain * level).epsilon(1e-4));
            ++checked;
        }
        CHECK(checked > blocks / 2);
    };
    inStep(300);
    REQUIRE(gain > 0.1f);

    REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 1));
    rig.block();
    rig.block();
    for (int b = 0; b < 100; ++b)
    {
        rig.block();
        CHECK(peak(main) == 0.0f);
    }
    CHECK_FALSE(fx.lastPlaying);
    engine::notes::LiveNote n; // played live it is still heard
    n.track = kSynth;
    n.velocity = 100;
    REQUIRE(bridge.postNote(n));
    rig.block();
    rig.block();
    CHECK(peak(main) > 0.01f);
    CHECK(fx.noteOffs + fx.chokes == 0);
    n.velocity = 0;
    REQUIRE(bridge.postNote(n));
    for (int b = 0; b < 50; ++b)
        rig.block();

    fx.sequenceStart = -1.0;
    REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 0));
    rig.block();
    CHECK(fx.lastPlaying);
    CHECK(fx.sequenceStart == Catch::Approx(rig.engine.engine().context().ppqStart).margin(1e-6));
    inStep(400);
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("A scene change away from a muted PLUGIN track chokes its plug-in unheard; back again it plays as ever",
          "[plugin][mute][scene]")
{
    Rig rig;
    auto project = song("test.synth.clap", "", "");
    project->scenes[0].patterns[0].cells[kSynth] = {};
    project->scenes[1] = project->scenes[0];
    project->scenes[0].tracks[kSynth].mute = true;
    rig.queued = 1; // both scenes' plug-ins loaded
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE(rig.host->tracks().live(1, kSynth));
    auto& fx = plugintest::introspect(rig.host->tracks().node(0, kSynth)->instance());
    const FixtureKnobs knobs(fx);
    fx.releaseFrames = 1 << 20; // a release that rings on
    auto& bridge = rig.engine.bridge();
    const auto& main = rig.bufs[2 * static_cast<std::size_t>(engine::OutPort::Main)];
    const auto note = [&](int velocity)
    {
        engine::notes::LiveNote n;
        n.track = kSynth;
        n.velocity = static_cast<std::uint8_t>(velocity);
        REQUIRE(bridge.postNote(n));
    };
    const auto go = [&](int scene)
    {
        engine::bridge::SwitchMsg m;
        m.op = engine::bridge::SwitchOp::Request;
        m.scene = static_cast<std::uint8_t>(scene);
        REQUIRE(bridge.post(m));
        float heard = 0.0f;
        for (int b = 0; b < 200; ++b)
        {
            rig.block();
            heard = std::max(heard, peak(main));
        }
        REQUIRE(rig.engine.engine().currentScene() == scene);
        return heard;
    };
    for (int b = 0; b < 16; ++b) // the project reaches the engine: a note before that is not yet a PLUGIN track's
        rig.block();
    note(100);
    for (int b = 0; b < 20; ++b)
        rig.block();
    REQUIRE(fx.noteOns == 1);
    REQUIRE(peak(main) == 0.0f);
    CHECK(go(1) == 0.0f);
    CHECK(fx.chokes == 1);
    CHECK(fx.noteOffs == 0);
    CHECK(rig.engine.engine().sources().fadingInstruments(kSynth) == 0);
    note(100); // the new scene's own
    rig.block();
    rig.block();
    CHECK(fx.noteOns == 2);
    CHECK(peak(main) > 0.01f);

    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kSynth});
    REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, 0));
    go(0);
    note(100);
    rig.block();
    rig.block();
    CHECK(fx.noteOns == 3);
    CHECK(rig.host->tracks().node(0, kSynth)->instance().sounding());
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("TRANSPOSE of a plug-in that adds it itself: its running sequence at once, a render and a Freeze as live",
          "[pluginfreeze][transpose]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    auto probe = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(),
                                                "test.synth.transpose", plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    const FixtureKnobs knobs(fx);
    fx.sequenceCount = 1; // its line follows the song position
    constexpr double kStep = 44100.0 * 15.0 / 120.0; // a sixteenth, in frames
    const auto level = [](std::int64_t step, int transpose)
    { return static_cast<float>(step % 16 + 1 + transpose) / 64.0f; };
    const auto audio = [&]
    {
        auto p = std::make_unique<model::Project>(rig.bus.project());
        auto host = rig.host->forRender(*p);
        rd::Job job;
        job.repeats = 2;
        return render(*p, job, host,
                      [&](int s, int t) { return samples.tracks().current(base::SceneIndex{s}, base::TrackIndex{t}); });
    };
    SECTION("a step's key stays as written and the plug-in adds the value; one without the extension gets their sum")
    {
        const std::string id = GENERATE("test.synth.transpose", "test.synth.clap");
        CAPTURE(id);
        auto project = song(id, "", "");
        project->scenes[0].tracks[kSynth].seq.transpose = 3;
        const bool own = id == "test.synth.transpose";
        rig.open(std::move(project));
        REQUIRE(rig.host->tracks().live(0, kSynth));
        fx.lastKey = fx.lastPitch = -1;
        const auto offline = audio();
        CHECK(peak(offline.left) > 0.01f);
        CHECK(fx.lastKey == (own ? 60 : 63));
        CHECK(fx.lastPitch == 63);
        fx.lastKey = fx.lastPitch = -1;
        rig.take(4096);
        CHECK(fx.lastKey == (own ? 60 : 63));
        CHECK(fx.lastPitch == 63);
        CHECK((fx.transposeCalls > 0) == own);
        CHECK(fx.untoldBlocks == 0);
        CHECK(fx.wrongThread == 0);
    }
    SECTION("turned while its own sequence plays, with no note to bring it")
    {
        auto project = song("test.synth.transpose", "", "");
        project->scenes[0].patterns[0].cells[kSynth] = {};
        rig.open(std::move(project));
        REQUIRE(rig.host->tracks().live(0, kSynth));
        const auto& main = rig.bufs[2 * static_cast<std::size_t>(engine::OutPort::Main)];
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play, 0.0));
        float gain = 0.0f; // the channel strip's
        const auto inStep = [&](int blocks, int transpose)
        {
            for (int b = 0; b < blocks; ++b)
            {
                rig.block();
                const double at = rig.engine.engine().context().ppqStart * 4.0 + 10.0 / kStep;
                if (const double inside = at - std::floor(at); inside < 0.1 || inside > 0.9)
                    continue;
                const float now = level(static_cast<std::int64_t>(std::floor(at)), transpose);
                if (gain <= 0.0f)
                    gain = main[10] / now;
                CAPTURE(b, at, transpose);
                CHECK(main[10] == Catch::Approx(gain * now).epsilon(1e-4));
            }
        };
        inStep(110, 0);
        REQUIRE(gain > 0.1f);
        const auto turn = [&](int semitones)
        {
            REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(
                params::ParamId::SeqTranspose, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kSynth}),
                static_cast<double>(semitones), edit::Coalesce::No)));
        };
        const int starts = fx.starts, calls = fx.transposeCalls;
        turn(5);
        inStep(110, 5); // from the very next block
        turn(12);
        inStep(110, 12);
        CHECK(fx.starts == starts);
        CHECK(fx.transposeCalls == calls + 2);
        CHECK(fx.noteOns == 0);
        CHECK(fx.untoldBlocks == 0);
        CHECK(fx.wrongThread == 0);
        CHECK_FALSE(rig.host->tracks().node(0, kSynth)->instance().stateDirty()); // no edit of the plug-in's
    }
    SECTION("a render and a print of its own sequence have it once, and the frozen track sounds the same")
    {
        auto project = song("test.synth.transpose", "", "");
        project->scenes[0].patterns[0].cells[kSynth] = {};
        project->scenes[0].tracks[kSynth].seq.transpose = 3;
        rig.open(std::move(project));
        REQUIRE(rig.host->tracks().live(0, kSynth));
        app::AppContext ctx;
        ctx.bus = &rig.bus;
        ctx.plugins = rig.host.get();
        ctx.samples = &samples;
        app::UiRouter router;
        app::registerTrackArea(router, ctx);
        const auto pump = [&]
        {
            router.frame(rig.now);
            samples.workers().drain();
            samples.frame();
            rig.block();
        };
        const auto live = audio();
        const auto& track = rig.bus.project().scenes[0].tracks[kSynth];
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        for (int i = 0; i < 5000 && ! track.isFrozen(); ++i)
            pump();
        REQUIRE(track.isFrozen());
        for (int i = 0; i < 8; ++i)
            pump();
        const auto* print = samples.tracks().current(base::SceneIndex{0}, base::TrackIndex{kSynth});
        REQUIRE(print);
        for (int k = 0; k < 16; ++k)
        {
            CAPTURE(k);
            const int mid = track.plugin.frozen->start[0] + static_cast<int>((k + 0.5) * kStep);
            CHECK(dsp::sampleAt(*print, 0, mid) == Catch::Approx(level(k, 3)));
        }
        const auto frozen = audio();
        REQUIRE(live.left.size() == frozen.left.size());
        REQUIRE(peak(live.left) > 0.05f);
        float diff = 0;
        for (std::size_t i = 0; i < live.left.size(); ++i)
            diff = std::max(diff, std::abs(frozen.left[i] - live.left[i]));
        CHECK(diff < 1e-4f);
        CHECK(fx.untoldBlocks == 0);
    }
}

TEST_CASE("Frozen tracks through shared-print switches, FOLLOW ACTIONS, live chokes and inexact pass lengths",
          "[pluginfreeze]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    rig.ceiling = 0.9f; // the DSP check is on; the load stays 0 until a case raises it
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& h;
        ~Detach() { h.detach(); }
    } detach{samples};
    enum class Case
    {
        Switch,
        Tempo,
        Choke,
        OneShot,
        Follow,
        History
    };
    auto check = Case::Switch;
    SECTION("a RESTART switch to a pattern that shares the print, mid-pass or at the pass end")
    {
        check = Case::Switch;
    }
    SECTION("held notes at a tempo whose pass is not a whole number of frames")
    {
        check = Case::Tempo;
    }
    SECTION("a live choke in a pass of short notes: silent until the synth's next step, as live")
    {
        check = Case::Choke;
    }
    SECTION("a pad one-shot of the print still sounding at its next downbeat fades out rather than stops")
    {
        check = Case::OneShot;
    }
    SECTION("a pattern's FOLLOW ACTIONS: each print is its own pattern's")
    {
        check = Case::Follow;
    }
    SECTION("undo and redo bring the instrument back past the DSP budget a new Unfreeze respects")
    {
        check = Case::History;
    }
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
    auto project = song("org.freesp16.example-synth", "", "");
    auto& scene = project->scenes[0];
    scene.tracks[kSynth].midi.length = check == Case::Tempo ? 3 : 2;
    if (check == Case::Tempo)
        project->settings.tempo = 130.0; // a pass of 81415.4 frames
    if (check == Case::Switch)
    {
        // Pattern 2 differs from pattern 1 only in another track: both play the same print.
        auto& other = scene.patterns[1];
        other.length = scene.patterns[0].length;
        other.cells[kSynth] = scene.patterns[0].cells[kSynth];
        other.cells[0][5].trig = model::Trig::Full;
    }
    if (check == Case::Follow)
    {
        // Pattern 1 goes on to pattern 2 after one play; pattern 2 plays the synth on its first step only.
        auto& rule = scene.patterns[0].follow;
        rule.action = model::FollowAction::Goto;
        rule.target = 1;
        rule.count = 1;
        scene.patterns[1].length = 16;
        scene.patterns[1].cells[kSynth][0].trig = model::Trig::Full;
    }
    if (check == Case::Choke)
    {
        scene.tracks[kSynth].chokeGroup = 1;
        scene.tracks[1].chokeGroup = 1;
    }
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    auto& synth = rig.host->tracks().node(0, kSynth)->instance();
    const bool triangle = check == Case::OneShot;
    const bool shortNotes = triangle || check == Case::Choke;
    REQUIRE(synth.setValue(3, shortNotes ? 200.0 : 1500.0)); // Release, ms (1500: tails into the next pass)
    REQUIRE(synth.setValue(4, 0.0));                         // Detune
    if (triangle)
        REQUIRE(synth.setValue(0, 2.0)); // Wave: a triangle, whose steepest step is small
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto pump = [&]
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    };
    const auto run = [&](int n)
    {
        for (int i = 0; i < n; ++i)
            pump();
    };
    const auto port = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::Main));
    const auto capture = [&](int n, std::vector<float>& out)
    {
        for (int i = 0; i < n; ++i)
        {
            pump();
            out.insert(out.end(), rig.bufs[port].begin(), rig.bufs[port].end());
        }
    };
    auto& bridge = rig.engine.bridge();
    using TC = engine::TransportCmd;
    const auto transport = [&](TC::Kind k, double x = 0.0) { REQUIRE(bridge.transport(k, x)); };
    const auto post = [&](engine::bridge::SwitchOp op, int pattern = 0, float value = 0.0f)
    {
        engine::bridge::SwitchMsg m;
        m.op = op;
        m.pattern = static_cast<std::uint8_t>(pattern);
        m.value = value;
        REQUIRE(bridge.post(m));
    };
    const auto pad = [&](int track)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(track);
        n.velocity = 127;
        REQUIRE(bridge.postNote(n));
        pump();
        n.velocity = 0;
        REQUIRE(bridge.postNote(n));
    };
    const auto frozenTrack = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto freeze = [&]
    {
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        for (int i = 0; i < 5000 && ! frozenTrack().isFrozen(); ++i)
            pump();
        REQUIRE(frozenTrack().isFrozen());
        run(48);
    };
    const auto fromStop = [&]
    {
        transport(TC::HardStop);
        run(30);
    };
    // The largest difference of two takes over [from, to).
    const auto peakDiff = [](const std::vector<float>& a, const std::vector<float>& b, std::size_t from = 0,
                             std::size_t to = SIZE_MAX)
    {
        REQUIRE(a.size() == b.size());
        float m = 0.0f;
        for (std::size_t i = from; i < std::min(to, a.size()); ++i)
            m = std::max(m, std::abs(a[i] - b[i]));
        return m;
    };
    constexpr float kSame = 1e-4f; // the same samples, but for float rounding

    if (check == Case::Switch)
    {
        // At STEP the switch lands mid-pass (the print restarts there); at PATTERN at the pass end, where the print
        // runs on into its own start. From the top the print holds the 1.5 s tails of the pass before (the beat 4
        // note's, to frame 55,125 of the first pass), which live has not played; after the mid-pass restart it holds
        // them again in place of the notes live still sounds (the one from step 9, to frame 121,275). Everywhere else
        // it is the same as live.
        const auto listen = [&](model::QuantizeUnit unit)
        {
            post(engine::bridge::SwitchOp::Unit, 0, static_cast<float>(unit));
            post(engine::bridge::SwitchOp::Continue); // off: RESTART, the new pattern from its first step
            fromStop();
            post(engine::bridge::SwitchOp::Request, 0);
            run(16);
            transport(TC::Play);
            std::vector<float> x;
            capture(700, x); // half a pass and a little more
            post(engine::bridge::SwitchOp::Request, 1);
            capture(1500, x);
            fromStop();
            return x;
        };
        const auto step = listen(model::QuantizeUnit::Step);
        const auto pass = listen(model::QuantizeUnit::Pattern);
        freeze();
        const auto& printed = *frozenTrack().plugin.frozen;
        REQUIRE(printed.start[0] == printed.start[1]);
        const auto frozenStep = listen(model::QuantizeUnit::Step);
        const auto frozenPass = listen(model::QuantizeUnit::Pattern);
        REQUIRE(peakDiff(frozenPass, pass, 0, 55'000) > 0.01f); // the tails from the top
        CHECK(peakDiff(frozenStep, step, 121'400) < kSame);
        CHECK(peakDiff(frozenPass, pass, 55'200) < kSame);
    }
    else if (check == Case::Tempo)
    {
        // The print is a whole number of frames (81,415 of 81,415.4), cut from the render's second pass 0.6 of a frame
        // after that pass began: its notes sit up to a frame early. From the top it holds the tails of the pass before
        // (the beat 4 note's, to frame 61,062); from there to its seam it is live within a frame (no sample further
        // from live's than live's own steepest step). The second downbeat falls on frame 81,415, 0.4 of a frame before
        // that pass's own start: from there the print is live exactly, one frame early, up to its seam (its last ms).
        const auto listen = [&]
        {
            fromStop();
            transport(TC::Play);
            std::vector<float> x;
            capture(2 * 81'416 / engine::kBlockFrames, x);
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        REQUIRE(frozenTrack().plugin.frozen->length[0] == 81'415);
        const auto frozen = listen();
        REQUIRE(peakDiff(frozen, live, 0, 61'000) > 0.01f);
        float steepest = 0.0f;
        for (std::size_t i = 61'201; i < 81'371; ++i)
            steepest = std::max(steepest, std::abs(live[i] - live[i - 1]));
        REQUIRE(peakDiff(frozen, live, 61'200, 81'371) > kSame); // not live exactly: within a frame
        CHECK(peakDiff(frozen, live, 61'200, 81'371) <= 1.25f * steepest);
        std::vector<float> ahead(live.begin() + 1, live.end());
        ahead.push_back(0.0f);
        CHECK(peakDiff(frozen, ahead, 81'415, 81'415 + 81'371) < kSame);
    }
    else if (check == Case::Choke)
    {
        // The peer's pad chokes the synth inside beat 2's note: live, that note ends; the print is silent until the
        // synth's next step (beat 3), where it plays on as live does (short notes: the choked note would have been
        // over by then). This instrument's choke is instant; the print fades out over the choke fade (2 ms), which
        // ends in the block after the choke's: that block is left out. A STOP then fades the print out (that fade
        // too ends in the block after the STOP's), where live the notes' releases ring (200 ms).
        const auto listen = [&]
        {
            fromStop();
            transport(TC::Play);
            std::vector<float> x;
            capture(450, x);
            pad(1); // its block is not captured
            capture(1150, x); // through beat 4 into the next pass
            transport(TC::Stop, 1.0);
            capture(100, x);
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        const auto frozen = listen();
        const std::vector<float> silence(live.size());
        const std::size_t choked = 450 * engine::kBlockFrames, stopped = 1600 * engine::kBlockFrames;
        CHECK(peakDiff(frozen, live, 0, choked) < kSame);
        REQUIRE(peakDiff(live, silence, choked + engine::kBlockFrames, 22'050) == 0.0f);
        CHECK(peakDiff(frozen, live, choked + engine::kBlockFrames, stopped) < kSame);
        REQUIRE(peakDiff(live, silence, 22'050, stopped) > 0.01f);
        REQUIRE(peakDiff(live, silence, stopped + engine::kBlockFrames) > 0.01f);
        CHECK(peakDiff(frozen, silence, stopped + 2 * engine::kBlockFrames) == 0.0f);
    }
    else if (check == Case::OneShot)
    {
        // The frozen track's own pad in the pass's last beat: the print plays from its start as a one-shot until the
        // next downbeat starts the print again, which fades the one-shot out (no step bigger than the waveform's own).
        freeze();
        fromStop();
        transport(TC::Play);
        run(1300); // the pass is 88200 frames: its end is 78 blocks on
        pad(kSynth);
        std::vector<float> x;
        capture(160, x);
        const auto steepest = [&](std::size_t from, std::size_t n)
        {
            float m = 0.0f;
            for (std::size_t i = from + 1; i < from + n && i < x.size(); ++i)
                m = std::max(m, std::abs(x[i] - x[i - 1]));
            return m;
        };
        const std::size_t downbeat = static_cast<std::size_t>(88200 - 1301 * engine::kBlockFrames);
        CHECK(steepest(downbeat - 400, 800) <= steepest(200, 4000) * 2.0f);
    }
    else if (check == Case::Follow)
    {
        // The offline print of each pattern loops that pattern (its FOLLOW rule would leave it after one play). From
        // the top, pattern 1's print holds the tails of its pass before (the beat 4 note's, to frame 55,125), and at
        // the switch pattern 2's print lacks pattern 1's own (to frame 88,200 + 55,125): live is the same elsewhere.
        const auto listen = [&]
        {
            fromStop();
            post(engine::bridge::SwitchOp::Request, 0);
            run(16);
            transport(TC::Play);
            std::vector<float> x;
            capture(88200 * 2 / engine::kBlockFrames, x); // pattern 1, then pattern 2
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        const auto& printed = *frozenTrack().plugin.frozen;
        REQUIRE(printed.start[0] != printed.start[1]);
        const auto frozen = listen();
        CHECK(peakDiff(frozen, live, 55'200, 88'200) < kSame);
        CHECK(peakDiff(frozen, live, 88'200 + 55'200) < kSame);
    }
    else
    {
        const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
        freeze();
        rig.load = 1.0f; // past the ceiling
        CHECK_FALSE(router.command(toggle));
        CHECK(rig.host->lastError() == "Audio DSP budget reached");
        CHECK(frozenTrack().isFrozen());
        // Undo brings back the state the project had, as reopening it would: only the instrument must load.
        const auto checks = rig.host->instrumentChecks();
        REQUIRE(rig.bus.undo());
        CHECK(rig.host->instrumentChecks() == checks + 1);
        CHECK_FALSE(frozenTrack().isFrozen());
        run(24);
        CHECK(rig.host->tracks().live(0, kSynth));
        REQUIRE(rig.bus.redo());
        CHECK(frozenTrack().isFrozen());
        REQUIRE(rig.bus.undo());
        CHECK_FALSE(frozenTrack().isFrozen());
    }
}

TEST_CASE("Freeze checks the source again when the scene changes during a take", "[pluginfreeze][freeze-guard]")
{
    using State = gui::screens::PluginFreezeState;
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};
    auto p = song("test.synth.clap", "", "");
    auto& scene = p->scenes[0];
    std::swap(scene.tracks[0], scene.tracks[kSynth]); // track 0 feeds the view with no panel attached
    std::swap(scene.patterns[0].cells[0], scene.patterns[0].cells[kSynth]);
    scene.tracks[0].motionRec = true;
    scene.tracks[0].chokeGroup = scene.tracks[1].chokeGroup = 1;
    rig.open(std::move(p));
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto state = [&] { return static_cast<const gui::screens::PluginFreezeView*>(router.view("plugin.freeze"))->state; };
    REQUIRE(router.command({"plugin.freeze", 0, 0, 0}));
    REQUIRE(state() == State::Printing);
    bool keep = false;
    SECTION("changing track velocity drops the outdated take")
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
        const bool wasSensitive = rig.bus.project().scenes[0].tracks[0].ampEnv.velocitySensitive;
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive, scope,
                                                                wasSensitive ? 0.0 : 1.0)));
        CHECK(rig.bus.project().scenes[0].tracks[0].ampEnv.velocitySensitive != wasSensitive);
    }
    SECTION("editing the last pattern before a flush invalidates the recording")
    {
        const edit::StepAt at{base::SceneIndex{0}, base::PatternIndex{base::kPatterns - 1}, base::TrackIndex{0}, 3};
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetStepCell>(at, model::StepCell{model::Trig::Full})));
    }
    SECTION("a new motion lane invalidates the take even when no cells change")
    {
        REQUIRE(rig.bus.execute(domain::scenes::recordMotionPoint(rig.bus.project(), 0, 0, 0, "track.pan", 1.0, 20)));
    }
    SECTION("a new note on another track in the choke group changes the recording")
    {
        const edit::StepAt at{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{1}, 3};
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetStepCell>(at, model::StepCell{model::Trig::Full})));
    }
    SECTION("a track rename changes the scene without changing the recording")
    {
        REQUIRE(rig.bus.execute(domain::scenes::renameTrack(rig.bus.project(), 0, 0, "KEYS")));
        keep = true;
    }
    for (int i = 0; i < 5000 && state() == State::Printing; ++i)
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    }
    CHECK(state() == (keep ? State::Frozen : State::Ready));
    CHECK(rig.bus.project().scenes[0].tracks[0].isFrozen() == keep);
    if (! keep)
        CHECK(rig.host->tracks().live(0, 0));
}

TEST_CASE("Freeze keeps a working instrument live on offline failure and accepts sleep", "[pluginfreeze][freeze-guard]")
{
    using State = gui::screens::PluginFreezeState;
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};
    auto p = song("test.synth.clap", "", "");
    auto& scene = p->scenes[0];
    std::swap(scene.tracks[0], scene.tracks[kSynth]); // track 0 feeds the view with no panel attached
    std::swap(scene.patterns[0].cells[0], scene.patterns[0].cells[kSynth]);
    rig.open(std::move(p));
    auto probe = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(),
                                                "test.synth.clap", plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    fx.reset();
    bool sleep = false, noRoom = false;
    SECTION("too little room for the first loop")
    {
        samples.pool().setConfig({1024, 0});
        noRoom = true;
    }
    SECTION("failed start") { fx.refuseOfflineStart = true; }
    SECTION("failed process") { fx.failOfflineProcess = true; }
    SECTION("sleep") { fx.statusMode = 3; sleep = true; }
    REQUIRE(peak(rig.take(1500).left) > 0.1f);
    REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::HardStop));
    for (int i = 0; i < 16; ++i)
        rig.block();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto state = [&] { return static_cast<const gui::screens::PluginFreezeView*>(router.view("plugin.freeze"))->state; };
    REQUIRE(router.command({"plugin.freeze", 0, 0, 0}));
    for (int i = 0; i < 5000 && state() == State::Printing; ++i)
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    }
    CHECK(state() == (sleep ? State::Frozen : State::Ready));
    CHECK(rig.bus.project().scenes[0].tracks[0].isFrozen() == sleep);
    if (! sleep)
    {
        if (noRoom)
            CHECK(fx.renderMode != CLAP_RENDER_OFFLINE);
        else
            REQUIRE(fx.offlineFailures.load() > 0);
        REQUIRE(rig.host->tracks().live(0, 0));
        CHECK(peak(rig.take(1500).left) > 0.1f);
    }
    fx.reset();
}

TEST_CASE("Freeze respects BAR MODE while keeping the original length and hidden notes", "[pluginfreeze][freeze-guard]")
{
    base::threads::ThreadMap threads;
    app::SampleHost samples(threads, fs::path(base::os::tempDirectory()), [] { return fs::path{}; });
    Rig rig;
    samples.attach(rig.engine);
    struct Detach
    {
        app::SampleHost& host;
        ~Detach() { host.detach(); }
    } detach{samples};
    auto p = song("test.synth.clap", "", "");
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 128;
    pat.cells[kSynth][72].trig = model::Trig::Full;
    pat.setLock({72, kSynth, model::LockSlot::Probability, 50, model::LockChange::Revert});
    rig.open(std::move(p));
    app::SettingsValues settings;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = rig.host.get();
    ctx.samples = &samples;
    ctx.settings = &settings;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const gui::UiCommand toggle{"plugin.freeze", 0, kSynth, 0};
    domain::scenes::Clipboard clipboard;
    REQUIRE(clipboard.copyPattern(rig.bus.project(), 0, 0));
    CHECK_FALSE(router.command(toggle)); // the eight-bar mode includes the probabilistic step
    settings.set("seq.barMode", 0, 0);
    REQUIRE(router.command(toggle));
    const auto& scene = rig.bus.project().scenes[0];
    const auto& track = scene.tracks[kSynth];
    for (int i = 0; i < 5000 && ! track.isFrozen(); ++i)
    {
        router.frame(rig.now);
        samples.workers().drain();
        samples.frame();
        rig.block();
    }
    REQUIRE(track.isFrozen());
    CHECK(track.plugin.frozen->length[0] == 8 * base::kEngineRate); // 64 sixteenths at 120 BPM
    CHECK(scene.patterns[0].length == 128);
    CHECK(scene.patterns[0].cells[kSynth][72].trig == model::Trig::Full);
    // A pattern copied before Freeze has no recording ID. Match its stored length to the four-bar take.
    REQUIRE(track.plugin.frozen->start[1] != track.plugin.frozen->start[0]);
    REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 1)));
    CHECK(scene.patterns[1].length == 128);
    CHECK(track.plugin.frozen->start[1] == track.plugin.frozen->start[0]);
    CHECK(track.plugin.frozen->length[1] == track.plugin.frozen->length[0]);
    CHECK(router.command(toggle));
    CHECK_FALSE(track.isFrozen());
}

TEST_CASE("An empty frozen pattern releases the mute on a scene switch to a sample", "[pluginfreeze][freeze-guard]")
{
    voicetest::TestBuffer print(std::vector<float>(88200, 0.25f)), regular(std::vector<float>(88200, 0.5f));
    Rig rig;
    auto p = song("test.synth.clap", "", "");
    auto& first = p->scenes[0];
    auto& clip = first.tracks[kSynth].plugin.frozen.emplace();
    clip.tempo = 120.0;
    clip.length[0] = clip.length[1] = 88200;
    auto clear = domain::scenes::resetPattern(*p, 0, 0);
    REQUIRE(clear);
    clear->apply(*p);
    REQUIRE(first.tracks[kSynth].plugin.frozen->length[0] == 0);
    auto& second = p->scenes[1];
    second.tracks[kSynth].ampEnv.bypass = true;
    second.patterns[0].cells[kSynth][0].trig = model::Trig::Full;
    rig.open(std::move(p));
    auto& bridge = rig.engine.bridge();
    REQUIRE(bridge.installSample(0, kSynth, print.get()));
    REQUIRE(bridge.installSample(1, kSynth, regular.get()));
    for (int i = 0; i < 40; ++i)
        rig.block();
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    for (int i = 0; i < 100; ++i)
        rig.block();
    engine::bridge::SwitchMsg m;
    m.op = engine::bridge::SwitchOp::RequestAtPassEnd;
    m.scene = 1;
    REQUIRE(bridge.post(m));
    auto& engine = rig.engine.engine();
    for (int i = 0; i < 2000 && engine.switcher().state().scene != 1; ++i)
        rig.block();
    REQUIRE(engine.switcher().state().scene == 1);
    for (int i = 0; i < 100; ++i)
        rig.block();
    REQUIRE(engine.sources().sample(kSynth).voice().mainActive());
    CHECK(peak(rig.bufs[2 * static_cast<int>(engine::OutPort::Main)]) == Catch::Approx(0.5f));
}
#endif
