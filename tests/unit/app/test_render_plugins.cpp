// RENDER AUDIO with CLAP plug-ins (domain::render over app/PluginHost::forRender): a render of a PLUGIN track's
// instrument through a CLAP gain on its insert and on MASTER equals the live engine's output of the same blocks (the
// MIX, and the track's stem against a live engine without MASTER); it hears the plug-ins as they are live now, not as
// last saved (a state held in memory, a preset with no state included), and leaves the autosave its work; its own
// instances take clap.render's offline mode (where a plug-in may allocate in its audio calls) and get their main-thread
// work between blocks on the render's clock; a render cancelled midway releases every instance at once and in turn (the
// strict fixture's CLAP rules); a plug-in that cannot be loaded renders as missing, as live, and the render says
// which; RENDER AUDIO through the router hosts them.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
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
#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "plugin/clap/Presets.h"
#include "plugin/host/PluginRef.h"
#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/FixtureProbe.h"

#include <clap/ext/render.h>
#include <clap/factory/preset-discovery.h>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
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
            plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
            o.scan.workDir = dir.string();
            o.searchPaths = {clapDir.string()};
            o.lv2Paths = {LV2_FIXTURE_DIR};
            o.background = false;
            o.autosaveMs = 1u << 30; // save() by hand
            o.dspCeiling = ceiling;
            o.audioLoad = [this] { return load; };
            o.autosaveCopy = [this] { return autosave; };
            host = std::make_unique<app::PluginHost>(
                libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; }, std::move(o));
        }
        frame();
    }
    void frame() { host->frame(now += 16, scene, -1); }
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
        router.frame(frame);
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    CHECK(host.status().peakDb > -30.0); // the synth (a silent file: −120)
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
    REQUIRE(rig.host->saveFor(rig.bundle));
    REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
    const auto file = rig.bundle / "frozen" / (frozen.audio.id + ".wav");
    REQUIRE(fs::is_regular_file(file));
    const auto savedCopy = rig.dir / "Copy.sixteen";
    REQUIRE(rig.host->saveFor(savedCopy));
    REQUIRE(services::store::saveBundle(rig.bus.project(), savedCopy));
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
        const int took = settle();
        CHECK(track().isFrozen());
        REQUIRE(took > 8);               // the takes below change the instrument while they run
        REQUIRE(router.command(toggle)); // Unfreeze
        REQUIRE(live());
        auto& instrument = plugins.node(0, kSynth)->instance();
        REQUIRE(router.command(toggle));
        pump();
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
        // Nor does a parameter the plug-in changed itself, playing (one with its own state marks nothing dirty for it).
        REQUIRE(router.command(toggle));
        pump();
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play, 0.0));
        fx.selfGain = 0.25;
        for (int i = 0; i < 3; ++i)
            pump();
        REQUIRE(instrument.value(kSynthGain) == Catch::Approx(0.25));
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
        REQUIRE(rig.host->saveFor(rig.bundle));
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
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
        REQUIRE(rig.host->saveFor(rig.bundle));
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle)); // before the Freeze
        REQUIRE(router.command(toggle));
        settle();
        REQUIRE(track().isFrozen());
        const auto copy = rig.dir / "autosave" / "Song.sixteen";
        REQUIRE(rig.host->saveFor(copy));
        REQUIRE(services::store::saveBundle(rig.bus.project(), copy));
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
        REQUIRE(rig.host->saveFor(rig.bundle));
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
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
        REQUIRE(rig.host->saveFor(rig.bundle));
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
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
        REQUIRE(rig.host->saveFor(rig.bundle));
        REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle));
        auto reopened = services::store::openBundle(rig.bundle);
        REQUIRE(reopened);
        rig.open(std::move(reopened->project));
        for (int i = 0; i < 8; ++i)
            pump();
        int removed = 0;
        for (const auto& f : fs::recursive_directory_iterator(rig.bundle / "plugins"))
            if (f.is_regular_file())
                removed += fs::remove(f.path()) ? 1 : 0;
        REQUIRE(removed > 0);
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
        // A live pad choke ends the sounding WAV. It starts again at its next phrase trigger.
        engine::bridge::SwitchMsg pattern;
        pattern.op = engine::bridge::SwitchOp::Request;
        pattern.pattern = 1;
        REQUIRE(rig.engine.bridge().post(pattern));
        for (int i = 0; i < 16; ++i)
            pump();
        REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play));
        for (int i = 0; i < 170; ++i)
            pump();
        REQUIRE(rig.engine.engine().sources().sample(kSynth).voice().mainActive());
        engine::notes::LiveNote pad;
        pad.pad = 1;
        pad.velocity = 127;
        REQUIRE(rig.engine.bridge().postNote(pad));
        for (int i = 0; i < 250; ++i)
            pump();
        CHECK_FALSE(rig.engine.engine().sources().sample(kSynth).voice().mainActive());
        for (int i = 0; i < 1000; ++i)
            pump();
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
        // A different scene supplies notes for the destination instrument. Its old print
        // cannot play that performance. The paste and its undo also restore the freeze state.
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 1, 0));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 3)));
        REQUIRE(track.isFrozen());
        CHECK(std::ranges::equal(hear(3).left, frozen.left));
        REQUIRE(clipboard.copyPattern(rig.bus.project(), 1, 1));
        REQUIRE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 1)));
        CHECK_FALSE(track.isFrozen());
        REQUIRE(rig.bus.undo());
        REQUIRE(track.isFrozen());
        samples.workers().drain();
        samples.frame();
        CHECK(std::ranges::equal(hear(1).left, frozen.left));
        fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
        rig.host->rescan();
        CHECK_FALSE(rig.bus.redo());
        REQUIRE(rig.bus.canRedo());
        edit::CommandBus noHost(std::make_unique<model::Project>(rig.bus.project()));
        CHECK_FALSE(noHost.execute(clipboard.pastePattern(noHost.project(), 0, 1)));
        CHECK(noHost.project().scenes[0].tracks[kSynth].isFrozen());
        CHECK_FALSE(rig.bus.execute(clipboard.pastePattern(rig.bus.project(), 0, 1)));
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
        Choke,
        RemoveChoke
    };
    auto scenario = Scenario::StopSteps;
    SECTION("STOP STEPS leaves the preceding gate sounding")
    {
        scenario = Scenario::StopSteps;
    }
    SECTION("STOP STEPS preserves the held note after a running locate")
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
    SECTION("thawing mid-gate restores the sounding note")
    {
        scenario = Scenario::Thaw;
    }
    SECTION("enabling a choke peer after Freeze clears old voices")
    {
        scenario = Scenario::Choke;
    }
    SECTION("muting a captured choke peer lets the earlier note ring")
    {
        scenario = Scenario::RemoveChoke;
    }
    const bool mute = scenario == Scenario::StopSteps || scenario == Scenario::LocatedStopSteps;
    const bool locate = scenario == Scenario::Locate;
    const bool midi = scenario == Scenario::DinLocate, pitch = scenario == Scenario::Pitch;
    const bool thaw = scenario == Scenario::Thaw,
               choke = scenario == Scenario::Choke || scenario == Scenario::RemoveChoke;
    const bool tonal = pitch || choke;
    if (tonal)
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
    auto project = song(tonal ? "org.freesp16.example-synth" : "test.synth.clap", "", "");
    auto& sc = project->scenes[0];
    auto& tr = sc.tracks[kSynth];
    if (scenario == Scenario::Paste)
        sc.patterns[0].cells[1][3].trig = model::Trig::Full;
    tr.midi.length = locate || midi ? 1 : mute || choke ? 8 : thaw ? 4 : 64;
    tr.midi.notes[0] = 60;
    if (mute)
        tr.muteMode = model::MuteMode::Steps;
    if (locate || midi || tonal || thaw)
    {
        sc.patterns[0].cells[kSynth] = {};
        sc.patterns[0].cells[kSynth][0].trig = model::Trig::Full;
    }
    if (locate || midi)
        sc.patterns[0].cells[kSynth][8].trig = model::Trig::Full;
    if (choke)
    {
        tr.chokeGroup = 1;
        sc.tracks[1].chokeGroup = 1;
        sc.tracks[1].mute = scenario == Scenario::Choke;
        sc.patterns[0].cells[kSynth][4].trig = model::Trig::Full;
        sc.patterns[0].cells[kSynth][4].velocity = 4;
        sc.patterns[0].cells[1][2].trig = model::Trig::Full;
    }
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
    const auto audio = [&](int repeats, double bpm, bool peerMuted)
    {
        auto p = std::make_unique<model::Project>(rig.bus.project());
        p->settings.tempo = bpm;
        p->scenes[0].tracks[1].mute = peerMuted;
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
        float level = peak(audio(1, 120, false).left);
        CHECK_FALSE(changed);
        CHECK(frozen);
        CHECK(level > 0.4f);
        // The empty target can reuse a captured silent pattern with the binary offline.
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 0, false)));
        CHECK(rig.bus.project().scenes[0].tracks[0].isFrozen());
        REQUIRE(rig.bus.undo());
        // This target contains different notes. Its incoming instrument has to be available.
        REQUIRE_FALSE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 1, false)));
        CHECK(rig.bus.project().scenes[0].tracks[1].type == model::TrackType::Sample);
        fs::rename(rig.dir / "synth.off", rig.clapDir / "synth.clap");
        rig.host->rescan();
        REQUIRE(rig.bus.execute(cb.pasteTrack(rig.bus.project(), 0, 1, false)));
        run(24);
        CHECK_FALSE(rig.bus.project().scenes[0].tracks[1].isFrozen());
        CHECK(rig.host->tracks().live(0, 1));
        REQUIRE(rig.bus.undo());
        fs::rename(rig.clapDir / "synth.clap", rig.dir / "synth.off");
        rig.host->rescan();
        CHECK_FALSE(rig.bus.redo());
        CHECK(rig.bus.canRedo());
    }
    if (scenario == Scenario::Seam)
    {
        const auto live = audio(3, 90, false);
        freeze();
        const auto fr = audio(3, 90, false);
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
    if (thaw)
    {
        freeze();
        stop();
        cmd(engine::TransportCmd::Play);
        run(200);
        float before = sample();
        REQUIRE(before > 0.4f);
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        run(90);
        const auto after = sample();
        CHECK(rig.host->tracks().live(0, kSynth));
        CHECK(after == Catch::Approx(before).margin(0.001));
        run(110);
        CHECK(sample() == Catch::Approx(0).margin(0.001));
    }
    if (choke)
    {
        const bool peerMuted = scenario == Scenario::RemoveChoke;
        const auto live = audio(1, 120, peerMuted);
        freeze();
        const auto fr = audio(1, 120, peerMuted);
        double a = powerAt(live.left, 25000, 261.626), b = powerAt(fr.left, 25000, 261.626);
        CHECK(b == Catch::Approx(a).margin(0.001));
    }
}

TEST_CASE("Frozen notes hold, release and replace voices as the live instrument does", "[pluginfreeze]")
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
        Slower,
        Mono,
        BuildUp,
        LocatedThaw,
        TonalSlower,
        TonalFaster,
        StopTails,
        FromTop,
        LongRelease,
        TempoReturn
    };
    auto check = Case::Slower;
    SECTION("a slower tempo holds a gate past its recorded Off")
    {
        check = Case::Slower;
    }
    SECTION("a monophonic instrument's next note replaces the held one")
    {
        check = Case::Mono;
    }
    SECTION("a short pattern under a long gate prints its built-up voices")
    {
        check = Case::BuildUp;
    }
    SECTION("CONTINUE inside a held note is silent until the next one, as live, and stays so after Unfreeze")
    {
        check = Case::LocatedThaw;
    }
    SECTION("a tonal sustain loops at a slower tempo without a click")
    {
        check = Case::TonalSlower;
    }
    SECTION("a tonal gate releases on time at a faster tempo without a click")
    {
        check = Case::TonalFaster;
    }
    SECTION("the first STOP and PAUSE let the notes ring out as live; the second STOP cuts them")
    {
        check = Case::StopTails;
    }
    SECTION("from the top, a long gate's notes of passes that never played are not heard")
    {
        check = Case::FromTop;
    }
    SECTION("a release longer than the pattern is printed as it builds up looping")
    {
        check = Case::LongRelease;
    }
    SECTION("back at its recorded tempo, a stretched print plays exactly again from the next downbeat, without a click")
    {
        check = Case::TempoReturn;
    }
    const bool tonal = check == Case::BuildUp || check == Case::TonalSlower || check == Case::TonalFaster ||
                       check == Case::StopTails || check == Case::FromTop || check == Case::LongRelease ||
                       check == Case::TempoReturn;
    if (tonal)
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", rig.clapDir / "example.clap");
    auto project = song(tonal ? "org.freesp16.example-synth" : "test.synth.clap", "", "");
    auto& scene = project->scenes[0];
    auto& track = scene.tracks[kSynth];
    track.midi.length = check == Case::BuildUp || check == Case::FromTop ? 16 // every gate overlaps the next note
                        : check == Case::LongRelease                     ? 1
                                                                         : 8;
    track.midi.notes[0] = 60;
    if (check == Case::BuildUp || check == Case::FromTop || check == Case::LongRelease)
        scene.patterns[0].length = 4; // one note a pass, four sounding at once once it has built up
    else if (check == Case::LocatedThaw)
    {
        scene.patterns[0].cells[kSynth] = {};
        scene.patterns[0].cells[kSynth][0].trig = model::Trig::Full;
    }
    else
        track.muteMode = model::MuteMode::Steps;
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
    const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{kSynth});
    const auto muteSteps = [&](bool on) { REQUIRE(bridge.setParam(params::ParamId::TrackMute, scope, on ? 1 : 0)); };
    const auto frozenTrack = [&]() -> const model::Track& { return rig.bus.project().scenes[0].tracks[kSynth]; };
    const auto freeze = [&]
    {
        REQUIRE(router.command({"plugin.freeze", 0, kSynth, 0}));
        for (int i = 0; i < 5000 && ! frozenTrack().isFrozen(); ++i)
            pump();
        REQUIRE(frozenTrack().isFrozen());
        run(48);
    };
    const auto hits = [&]
    {
        std::vector<model::FrozenHit> all;
        for (const auto& phrase : frozenTrack().plugin.frozen->phrases)
            all.insert(all.end(), phrase.hits.begin(), phrase.hits.end());
        REQUIRE_FALSE(all.empty());
        return all;
    };
    // From the top at `bpm`: STOP STEPS from block 200 suppresses beat 2's note while beat 1's is held. Returns the
    // main output's left channel for `blocks` blocks; `unmuteAt` lifts the mute before that block.
    const auto play = [&](double bpm, int blocks, int unmuteAt = -1)
    {
        transport(TC::HardStop);
        muteSteps(false);
        run(16);
        transport(TC::SetTempo, bpm);
        transport(TC::Play);
        std::vector<float> out;
        for (int b = 0; b < blocks; ++b)
        {
            if (b == 200)
                muteSteps(true);
            if (b == unmuteAt)
                muteSteps(false);
            pump();
            out.insert(out.end(), rig.bufs[port].begin(), rig.bufs[port].end());
        }
        transport(TC::HardStop);
        muteSteps(false);
        transport(TC::SetTempo, 120);
        run(32);
        return out;
    };
    const auto rms = [](const std::vector<float>& x, std::size_t from, std::size_t n)
    {
        double sum = 0;
        for (std::size_t i = from; i < from + n; ++i)
        {
            const double v = x.at(i);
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
    const auto pitch = [](const std::vector<float>& x, std::size_t first)
    {
        int best = 0;
        double most = -1;
        for (int hz = 200; hz < 330; ++hz)
        {
            double re = 0, im = 0;
            for (int i = 0; i < 4096; ++i)
            {
                const double w = 0.5 - 0.5 * std::cos(2 * 3.141592653589793 * i / 4095);
                const double a = 2 * 3.141592653589793 * hz * i / base::kEngineRate;
                re += static_cast<double>(x.at(first + static_cast<std::size_t>(i))) * w * std::cos(a);
                im += static_cast<double>(x.at(first + static_cast<std::size_t>(i))) * w * std::sin(a);
            }
            if (std::hypot(re, im) > most)
            {
                most = std::hypot(re, im);
                best = hz;
            }
        }
        return best;
    };
    switch (check)
    {
    case Case::Slower:
    {
        // At 90 BPM beat 1's gate ends at frame 58,800, after its 120 BPM recording's Off at 44,100.
        const auto live = play(90, 785);
        freeze();
        const auto frozen = play(90, 785);
        const auto at = static_cast<std::size_t>(784 * engine::kBlockFrames + 10); // frame 50,186
        REQUIRE(live.at(at) > 0.4f);
        CHECK(frozen.at(at) == Catch::Approx(live.at(at)).margin(0.001));
        for (const auto& hit : hits())
            CHECK(hit.loop >= model::kFrozenFadeFrames);
        break;
    }
    case Case::Mono:
    {
        // The mute lifts during beat 2. In beat 4 the fixture's single voice plays one note, not two.
        const auto live = play(120, 1075, 470);
        freeze();
        const auto frozen = play(120, 1075, 470);
        const auto at = static_cast<std::size_t>(1074 * engine::kBlockFrames + 10);
        REQUIRE(live.at(at) > 0.4f);
        CHECK(frozen.at(at) == Catch::Approx(live.at(at)).margin(0.001));
        CHECK(peak(frozen) <= peak(live) + 0.01f); // the replacing note crossfades: never both at full level
        for (const auto& hit : hits())
            CHECK(hit.cuts);
        break;
    }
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
        for (const auto& hit : hits())
            CHECK_FALSE(hit.cuts); // eight voices
        break;
    }
    case Case::LocatedThaw:
    {
        // From a stop, CONTINUE inside the note held from beat 1 to beat 3: the live instrument plays nothing until
        // the next pass's beat 1 (2 s on, about 1,206 blocks from 0.5).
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
                at[0] = std::max(at[0], rig.bufs[port][10]);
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
        CHECK(frozen[0] == Catch::Approx(live[0]).margin(0.001));
        CHECK(frozen[1] == Catch::Approx(live[1]).margin(0.001));
        CHECK(thawed[0] == Catch::Approx(0.0).margin(0.001));
        CHECK(thawed[1] == Catch::Approx(live[1]).margin(0.001));
        break;
    }
    case Case::TonalSlower:
    {
        // Beat 1's gate is held from its recording's Off (44,100) to 58,800: two loop jumps.
        const auto live = play(90, 925);
        freeze();
        const auto frozen = play(90, 925);
        for (const auto& hit : hits())
        {
            CHECK_FALSE(hit.cuts);
            CHECK(hit.loop >= model::kFrozenFadeFrames);
        }
        for (const std::size_t at : {44'500u, 48'500u, 52'500u})
        {
            CAPTURE(at);
            REQUIRE(pitch(live, at) >= 255);
            CHECK(std::abs(pitch(frozen, at) - pitch(live, at)) <= 1);
            CHECK(rms(frozen, at, 4096) == Catch::Approx(rms(live, at, 4096)).epsilon(0.05));
        }
        CHECK(steepest(frozen, 43'000, 58'600) <= 1.25f * steepest(live, 43'000, 58'600));
        break;
    }
    case Case::TonalFaster:
    {
        // At 150 BPM beat 1's gate ends at 35,280, before its recording's Off: the voice moves to its release.
        const auto live = play(150, 700);
        freeze();
        const auto frozen = play(150, 700);
        CHECK(rms(frozen, 31'000, 4096) == Catch::Approx(rms(live, 31'000, 4096)).epsilon(0.05));
        CHECK(rms(frozen, 35'400, 4096) == Catch::Approx(rms(live, 35'400, 4096)).epsilon(0.1));
        CHECK(steepest(frozen, 34'000, 37'000) <= 1.25f * steepest(live, 34'000, 37'000));
        break;
    }
    case Case::StopTails:
    {
        // Every beat, a 1.5 s release. Stopped mid-pattern, the releases sound on; then a cut: a second STOP once
        // stopped (Transport: STOP while stopped is the hard one), HARD STOP after a PAUSE. (A Stop command's value
        // says which: 0 PAUSE, 1 STOP, 2 the hard one.)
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
            // The first window holds each held note's jump to its recorded release: a 128-frame crossfade between
            // two phases of the waveform, where the live one turns to its release in phase.
            for (const std::size_t at : {0u, 4'000u, 8'000u, 11'000u})
            {
                CAPTURE(at);
                REQUIRE(rms(live->first, at, 1000) > 0.01);
                CHECK(rms(frozen->first, at, 1000) ==
                      Catch::Approx(rms(live->first, at, 1000)).epsilon(at == 0 ? 0.05 : 0.02));
            }
            CHECK(steepest(frozen->first, 0, 2000) <= 1.25f * steepest(live->first, 0, 2000));
            CHECK(live->second == Catch::Approx(0.0).margin(0.001));
            CHECK(frozen->second == Catch::Approx(0.0).margin(0.001));
        }
        break;
    }
    case Case::FromTop:
    {
        // A 16-step gate on a 4-step pattern: from the top the live instrument builds up one voice a pass. The
        // print loops the fourth pass's four.
        const auto listen = [&]
        {
            transport(TC::HardStop);
            run(30);
            transport(TC::Play);
            std::vector<float> x;
            for (int b = 0; b < 1400; ++b)
            {
                pump();
                x.insert(x.end(), rig.bufs[port].begin(), rig.bufs[port].end());
            }
            transport(TC::HardStop);
            run(30);
            return x;
        };
        const auto live = listen();
        freeze();
        const auto frozen = listen();
        for (std::size_t pass = 0; pass < 4; ++pass)
        {
            CAPTURE(pass);
            const auto at = pass * 22'050 + 2'000;
            REQUIRE(rms(live, at, 16'000) > 0.01);
            CHECK(rms(frozen, at, 16'000) == Catch::Approx(rms(live, at, 16'000)).epsilon(0.01));
        }
        CHECK(steepest(frozen, 0, 88'000) <= 1.25f * steepest(live, 0, 88'000));
        break;
    }
    case Case::LongRelease:
    {
        // One short note a pass, 4 s of release: eight passes overlap once it has built up.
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
        for (const std::size_t pass : {0u, 1u, 4u, 8u, 11u})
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

#endif

TEST_CASE("Frozen tracks sound as live through shared-print switches and live chokes and at inexact pass lengths",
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
        ShortChoke,
        OneShot,
        PadFade,
        SceneFade,
        Follow,
        Repeat,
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
    SECTION("a live choke: the notes until the next downbeat, then their tails at a soft STOP")
    {
        check = Case::Choke;
    }
    SECTION("a live choke early in a pass of short notes: the recordings play on until the print starts again")
    {
        check = Case::ShortChoke;
    }
    SECTION("a pad one-shot of the print still sounding at its next downbeat fades out rather than stops")
    {
        check = Case::OneShot;
    }
    SECTION("after a soft STOP, the track's own pad fades out the release playing from its recording")
    {
        check = Case::PadFade;
    }
    SECTION("after a soft STOP, a switch to another scene fades out the release playing from its recording")
    {
        check = Case::SceneFade;
    }
    SECTION("a pattern's FOLLOW ACTIONS: each print is its own pattern's, and plays on into the next as live")
    {
        check = Case::Follow;
    }
    int repeat = 0; // Case::Repeat: which repeat set-up (see below)
    SECTION("a RESTART switch to another print a frame after a repeat of the outgoing pattern: the note plays on")
    {
        check = Case::Repeat;
    }
    SECTION("a RESTART switch to another print a frame before a repeat of the outgoing pattern: the repeat sounds")
    {
        check = Case::Repeat;
        repeat = 1;
    }
    SECTION("a RESTART switch to another print in a run of repeats: the rest sound until the track's next step")
    {
        check = Case::Repeat;
        repeat = 2;
    }
    SECTION("a switch at the pass end on the frame of the last step's repeat: the repeat sounds")
    {
        check = Case::Repeat;
        repeat = 3;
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
    if (check == Case::Repeat)
    {
        // At 130 BPM a step is 5088.46 frames and a repeat one step on is 5088 frames after its step: step 5 starts
        // at frame 25442 and step 4's repeat sounds at 25441, in the block of a STEP switch to step 5. At 120 BPM a
        // step is 5512.5 frames: step 5 starts at 27562 and step 4's repeats one step on at 27563 (rounded up), so
        // they sound after the switch; at half a step, three of them at 24806, 27563 and 30319, the first before
        // it. Live, a repeat stops only at its track's next step, which the new pattern has on step 2. With repeat
        // 3 pattern 1 also plays step 15, whose repeat lands at 88200, on the switch at the pass end.
        project->settings.tempo = repeat == 0 ? 130.0 : 120.0;
        scene.tracks[kSynth].seq.retriggerCount = repeat == 2 ? 4 : 2;
        scene.tracks[kSynth].seq.retriggerSpeed = repeat == 2 ? 4 : 5; // 1/2 step, 1 step
        if (repeat == 3)
            scene.patterns[0].cells[kSynth][15].trig = model::Trig::Full;
        auto& other = scene.patterns[1];
        other.length = 16;
        other.cells[kSynth][2].trig = model::Trig::Full; // another print
    }
    if (check == Case::Choke || check == Case::ShortChoke)
    {
        scene.tracks[kSynth].chokeGroup = 1;
        scene.tracks[1].chokeGroup = 1;
    }
    rig.open(std::move(project));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    auto& synth = rig.host->tracks().node(0, kSynth)->instance();
    const bool triangle = check == Case::OneShot || check == Case::PadFade || check == Case::SceneFade;
    const bool shortNotes = triangle || check == Case::ShortChoke;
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
        // runs on into its own start.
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
        CHECK(peakDiff(listen(model::QuantizeUnit::Step), step) < kSame);
        CHECK(peakDiff(listen(model::QuantizeUnit::Pattern), pass) < kSame);
    }
    else if (check == Case::Tempo)
    {
        // The print is a whole number of frames, so it plays a fraction of a frame faster than recorded: still its
        // recorded tempo, at which a held note plays its recording through, not its sustain loop. From the top the
        // recordings play until beat 4 (the mix holds the tails of a pass that never played). The mix after that
        // may sound a note a frame off live: each pass of a fractional number of frames rounds its onsets apart.
        const auto listen = [&]
        {
            fromStop();
            transport(TC::Play);
            std::vector<float> x;
            capture(61000 / engine::kBlockFrames, x);
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        CHECK(peakDiff(listen(), live) < kSame);
    }
    else if (check == Case::Choke || check == Case::ShortChoke)
    {
        // The peer's pad chokes the synth on beat 2: the print stops until the next downbeat; its notes on beats 3
        // and 4 play from their recordings (short notes: long after the notes the choke ended are over); a soft STOP
        // lets those ring out. This instrument's choke is instant; the recordings fade out over the cut fade
        // (kFrozenFadeFrames), which ends in the block after the choke's: that block is left out.
        const auto listen = [&]
        {
            fromStop();
            transport(TC::Play);
            std::vector<float> x;
            capture(450, x);
            pad(1); // its block is not captured
            // Short notes: on through beat 4 into the next pass, past its first gate (a STOP inside a gate releases from
            // the recorded Off: the same release, not the same samples).
            capture(check == Case::ShortChoke ? 1150 : 500, x);
            transport(TC::Stop, 1.0);
            capture(1400, x);
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        const auto frozen = listen();
        const std::size_t choked = 450 * engine::kBlockFrames;
        CHECK(peakDiff(frozen, live, 0, choked) < kSame);
        CHECK(peakDiff(frozen, live, choked + engine::kBlockFrames) < kSame);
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
        // The offline print of each pattern loops that pattern (its FOLLOW rule would leave it after one play).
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
        const auto hits = [&](int p)
        {
            for (const auto& phrase : printed.phrases)
                if (phrase.start == printed.start[static_cast<std::size_t>(p)] &&
                    phrase.length == printed.length[static_cast<std::size_t>(p)])
                    return phrase.hits.size();
            return std::size_t{0};
        };
        CHECK(hits(0) == 4);
        CHECK(hits(1) == 1);
        CHECK(peakDiff(listen(), live) < kSame);
    }
    else if (check == Case::Repeat)
    {
        // The repeat is the outgoing pattern's note: the new print does not hold it, so it plays from its recording.
        const auto unit = repeat == 3 ? model::QuantizeUnit::Pattern : model::QuantizeUnit::Step;
        const int before = repeat == 0 ? 340 : (repeat == 3 ? 100 : 350); // past step 4 (20353 / 22050), before 5
        const int after = repeat == 3 ? 1980 : 700;
        const auto listen = [&]
        {
            post(engine::bridge::SwitchOp::Unit, 0, static_cast<float>(unit));
            post(engine::bridge::SwitchOp::Continue); // off: RESTART, the new pattern from its first step
            fromStop();
            post(engine::bridge::SwitchOp::Request, 0);
            run(16);
            transport(TC::Play);
            std::vector<float> x;
            capture(before, x);
            post(engine::bridge::SwitchOp::Request, 1);
            capture(after, x);
            fromStop();
            return x;
        };
        const auto live = listen();
        freeze();
        const auto& printed = *frozenTrack().plugin.frozen;
        REQUIRE(printed.start[0] != printed.start[1]);
        const auto frozen = listen();
        if (repeat == 0)
            CHECK(peakDiff(frozen, live) < kSame);
        // A repeat after the switch plays the recording of its run's last note (the same note: no recording of the
        // repeat itself need exist), exactly until that recording's Off. The run's last repeat holds for the whole
        // gate (two steps, 11025 frames) where the borrowed note held for one interval: it releases that much early,
        // and its 1500 ms release (66150 frames) is lower by that share of its level from then on.
        const std::size_t last = repeat == 1 ? 27563 : (repeat == 2 ? 30319 : 88200); // the run's last repeat
        const int interval = repeat == 2 ? 2756 : 5513;                               // the borrowed note's gate
        if (repeat != 0)
            CHECK(peakDiff(frozen, live, 0, last + static_cast<std::size_t>(interval)) < kSame);
        const double early = (11025.0 - interval) / 66150.0;
        for (std::size_t from = last; repeat != 0 && from + 1024 <= live.size(); from += 512)
        {
            double a = 0, b = 0;
            for (std::size_t i = from; i < from + 1024; ++i)
            {
                a += static_cast<double>(live[i]) * static_cast<double>(live[i]);
                b += static_cast<double>(frozen[i]) * static_cast<double>(frozen[i]);
            }
            a = std::sqrt(a / 1024);
            b = std::sqrt(b / 1024);
            CAPTURE(from, a, b);
            if (a > 0.003)
                CHECK(std::abs(a - b) <= (early + 0.02) * a);
        }
    }
    else if (check == Case::PadFade || check == Case::SceneFade)
    {
        // A soft STOP inside beat 1's note: its release plays from the recording (the print stops at once). The
        // frozen track's own pad (a one-shot of the print), or a switch to an empty scene, then ends the recording:
        // it fades out over the cut fade, as the live instrument's notes fade, rather than stopping at once.
        freeze();
        fromStop();
        transport(TC::Play);
        run(100); // 6400 frames into the note (its gate: two steps, 11025 frames)
        transport(TC::Stop, 1.0);
        std::vector<float> x;
        capture(40, x); // the release, from its recording
        if (check == Case::PadFade)
        {
            engine::notes::LiveNote n;
            n.pad = static_cast<std::int8_t>(kSynth);
            n.velocity = 127;
            REQUIRE(bridge.postNote(n));
            capture(1, x);
            n.velocity = 0;
            REQUIRE(bridge.postNote(n));
        }
        else
        {
            engine::bridge::SwitchMsg m;
            m.op = engine::bridge::SwitchOp::Request;
            m.scene = 1; // stopped: at once, from the next block
            REQUIRE(bridge.post(m));
            capture(1, x);
        }
        capture(40, x);
        const auto steepest = [&](std::size_t from, std::size_t to)
        {
            float m = 0.0f;
            for (std::size_t i = from + 1; i < to; ++i)
                m = std::max(m, std::abs(x[i] - x[i - 1]));
            return m;
        };
        const auto peak = [&](std::size_t from, std::size_t to)
        {
            float m = 0.0f;
            for (std::size_t i = from; i < to; ++i)
                m = std::max(m, std::abs(x[i]));
            return m;
        };
        const std::size_t at = 40 * engine::kBlockFrames; // the block the pad or the switch lands in
        CAPTURE(peak(at - 64, at), steepest(0, at - 64), steepest(at - 64, at + 256));
        REQUIRE(peak(at - 64, at) > 0.05f); // the release is sounding
        CHECK(steepest(at - 64, at + 256) <= 2.0f * steepest(0, at - 64));
        if (check == Case::SceneFade)
            CHECK(peak(at + 256, x.size()) == 0.0f); // and is over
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
