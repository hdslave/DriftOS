// TIME STRETCH WAVE in the application's wiring (app/WaveTables.h): a WAVE track's sample region becomes a table on the
// library's workers and reaches the engine through EngineBridge, so a pad plays it; FRAME SIZE and the region rebuild
// it, tracks that play the same region share one, and a track that leaves WAVE drops its table. RENDER AUDIO plays the
// same tables, builds those that are missing, and sounds the same.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/WaveTables.h"
#include "app/views/Areas.h"

#include "base/threads/ThreadMap.h"
#include "domain/Render.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/voice/wave/WaveTable.h"
#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

// A mono 16-bit 44.1 kHz WAV: a 220 Hz sine at half scale (little-endian host).
void writeTone(const fs::path& file, int frames)
{
    std::ofstream f(file, std::ios::binary);
    f.write("RIFF", 4);
    put32(f, static_cast<std::uint32_t>(36 + frames * 2));
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, 1);
    put32(f, 44100);
    put32(f, 44100 * 2);
    put16(f, 2);
    put16(f, 16);
    f.write("data", 4);
    put32(f, static_cast<std::uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i)
        put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(
                     16000.0 * std::sin(2.0 * 3.14159265358979 * 220.0 * i / 44100.0))));
}

struct Rig
{
    explicit Rig(const fs::path& lib, std::function<fs::path()> bundle = [] { return fs::path {}; })
        : samples(base::threads::ThreadMap {}, lib, std::move(bundle)), engine(2, 0, 44100)
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    }
    ~Rig()
    {
        bus.setApplyHook({});
        samples.detach();
    }
    // Runs `periods` device periods; returns MAIN L.
    std::vector<float> record(int periods)
    {
        std::vector<float> heard, l(256), r(256);
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 256;
        for (int i = 0; i < periods; ++i)
        {
            engine.process(io);
            engine.collect();
            samples.frame();
            heard.insert(heard.end(), l.begin(), l.end());
        }
        return heard;
    }
    // The peak of the same.
    float run(int periods)
    {
        float peak = 0;
        for (float v : record(periods))
            peak = std::max(peak, std::abs(v));
        return peak;
    }
    // Pumps the sample workers until tracks 1 and 2 of scene 1 are installed (or a timeout).
    bool waitLoaded()
    {
        for (int i = 0; i < 2000; ++i)
        {
            samples.workers().drain();
            run(1);
            bool all = true;
            for (int t = 0; t < 2; ++t)
                all = all && samples.tracks().current(base::SceneIndex(0), base::TrackIndex(t)) != nullptr &&
                      ! samples.tracks().loading(base::SceneIndex(0), base::TrackIndex(t));
            if (all)
                return true;
        }
        return false;
    }
    // One UI frame starts the builds, the workers run them, the next engine block installs them.
    void settle(app::WaveTables& waves)
    {
        for (int i = 0; i < 200 && (i < 3 || waves.building() != 0); ++i)
        {
            waves.frame(bus);
            samples.workers().drain();
            run(1);
        }
    }
    void settle(app::WaveTables& waves, const model::Project& project) // after an edit of the test's own copy
    {
        bus.replaceProject(std::make_unique<model::Project>(project));
        settle(waves);
    }
    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
};
} // namespace

TEST_CASE("app: a WAVE track's table is built off the audio thread, installed, shared and dropped", "[app][wave]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "wave-tables";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);

    Rig rig(lib);
    app::WaveTables waves(rig.samples.workers(), rig.samples.tracks(), rig.engine.bridge());
    auto project = std::make_unique<model::Project>(rig.bus.project());
    model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    for (int t = 0; t < 2; ++t)
        project->scenes[0].tracks[static_cast<std::size_t>(t)].playback.sample = ref.id;
    auto& wave = project->scenes[0].tracks[0].playback;
    wave.stretch = model::StretchMode::Wave;
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.run(8);
    auto& e = rig.engine.engine();
    CHECK(e.waveTable(0, 0) == nullptr); // nothing until the host builds one
    {
        const auto applied = rig.engine.bridge().applied();
        waves.frame(rig.bus); // a project without WAVE tracks: nothing to build or send
        rig.run(2);
        CHECK(waves.building() == 0);
        CHECK(rig.engine.bridge().applied() == applied);
    }
    const auto settle = [&] { rig.settle(waves, *project); };
    settle();
    const auto* table = e.waveTable(0, 0);
    REQUIRE(table != nullptr);
    CHECK(table->frameLength == 2048); // AUTO on a 44100-frame region: 21 frames of 2048
    CHECK(table->frames == 21);
    CHECK(e.waveTable(0, 1) == nullptr); // track 2 is not WAVE
    CHECK(rig.run(4) < 1e-6f);
    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    CHECK(rig.run(16) > 0.01f);

    // Track 2 plays the same region in WAVE: the same table.
    project->scenes[0].tracks[1].playback.stretch = model::StretchMode::Wave;
    settle();
    CHECK(e.waveTable(0, 1) == e.waveTable(0, 0));
    // FRAME SIZE 256 on track 1: its own table, rebuilt; track 2 keeps the AUTO one.
    wave.wave[2] = 1;
    settle();
    REQUIRE(e.waveTable(0, 0) != nullptr);
    CHECK(e.waveTable(0, 0)->frameLength == 256);
    CHECK(e.waveTable(0, 0)->frames == engine::voice::wave::kMaxFrames);
    REQUIRE(e.waveTable(0, 1) != nullptr);
    CHECK(e.waveTable(0, 1)->frameLength == 2048);
    // A short region (START 1000, LENGTH 3000) at AUTO: one single-cycle frame of the region.
    wave.wave[2] = 0;
    wave.start = 1000;
    wave.length = 3000;
    settle();
    REQUIRE(e.waveTable(0, 0) != nullptr);
    CHECK(e.waveTable(0, 0)->frames == 1);
    CHECK(e.waveTable(0, 0)->start == 1000);
    CHECK(e.waveTable(0, 0)->frameLength == 3000);
    // Leaving WAVE drops the table.
    wave.stretch = model::StretchMode::Off;
    settle();
    CHECK(e.waveTable(0, 0) == nullptr);
    CHECK(e.waveTable(0, 1) != nullptr);
    // A step lock of TIME STRETCH = WAVE in any pattern of the scene plays WAVE: its track needs the table too.
    auto& locks = project->scenes[0].patterns[3].locks;
    locks.push_back({5, 0, model::LockSlot::Stretch, static_cast<double>(model::StretchMode::Grain)});
    settle();
    CHECK(e.waveTable(0, 0) == nullptr); // a GRAIN lock needs none
    locks.back().value = static_cast<double>(model::StretchMode::Wave);
    settle();
    CHECK(e.waveTable(0, 0) != nullptr);
    locks.clear();
    settle();
    CHECK(e.waveTable(0, 0) == nullptr);
    // So does a recorded lane of TIME STRETCH that reaches WAVE.
    model::MotionLane lane;
    lane.param = "playback.stretch";
    lane.points = {{0.0, 0.0, {}}, {8.0, static_cast<double>(model::StretchMode::Wave), {}}};
    project->scenes[0].tracks[0].motion.push_back(lane);
    settle();
    CHECK(e.waveTable(0, 0) != nullptr);
    project->scenes[0].tracks[0].motion.clear();
    settle();
    CHECK(e.waveTable(0, 0) == nullptr);
}

TEST_CASE("app: RENDER AUDIO plays WAVE tracks as the live engine does", "[app][wave][render]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "wave-render";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);

    Rig rig(lib);
    app::WaveTables waves(rig.samples.workers(), rig.samples.tracks(), rig.engine.bridge());
    auto project = std::make_unique<model::Project>(rig.bus.project());
    model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    auto& scene = project->scenes[0];
    scene.patterns[0].length = 16;
    for (std::size_t t = 0; t < 2; ++t)
        scene.tracks[t].playback.sample = ref.id;
    // Track 1 is a WAVE track with its own region and FRAME SIZE, track 2 plays WAVE on one locked step.
    auto& wave = scene.tracks[0].playback;
    wave.stretch = model::StretchMode::Wave;
    wave.start = 5000;
    wave.length = 20000;
    wave.wave = {40, 20, 2, 90, 30, 100};
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    scene.patterns[0].cells[1][6].trig = model::Trig::Full;
    scene.patterns[0].setLock({6, 1, model::LockSlot::Stretch, static_cast<double>(model::StretchMode::Wave),
                               model::LockChange::Revert});
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.settle(waves, *project);
    REQUIRE(rig.engine.engine().waveTable(0, 1) != nullptr);
    rig.engine.bridge().transport(engine::TransportCmd::Play);
    const auto live = rig.record(300); // under one pass of the pattern (344 periods)

    const auto render = [&](const domain::render::WaveLookup& tables, int missing) {
        const auto samples = [&](int s, int t) {
            const base::SceneIndex at(s);
            const base::TrackIndex track(t);
            return domain::render::RenderSample {rig.samples.tracks().current(at, track),
                                                 rig.samples.sourceBpm(at, track)};
        };
        domain::render::OfflineRender r(*project, domain::render::Job {}, samples, {}, tables);
        CHECK(r.waveTables() == missing);
        while (r.step(64))
        {
        }
        return r.take().left;
    };
    const auto file = render({}, 2);
    // The tables the pads play: nothing to build, the same samples.
    CHECK(render([&](const domain::wave::Source& source) { return waves.find(source); }, 0) == file);

    // Both from their first sound on: the two engines start at different times after PLAY.
    const auto onset = [](const std::vector<float>& v) {
        return std::find_if(v.begin(), v.end(), [](float x) { return x != 0.0f; });
    };
    const auto a = onset(live), b = onset(file);
    REQUIRE(a != live.end());
    REQUIRE(b != file.end());
    REQUIRE(file.end() - b >= live.end() - a);
    CHECK(std::equal(a, live.end(), b));
}

TEST_CASE("app: the RENDER AUDIO screen plays the tables the live engine has", "[app][wave][render]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "wave-render-screen";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);

    plugin::clap::DsoRegistry libraries; // outlives the engine
    Rig rig(lib);
    app::WaveTables waves(rig.samples.workers(), rig.samples.tracks(), rig.engine.bridge());
    auto project = model::newProject();
    const model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    auto& scene = project->scenes[0];
    scene.patterns[0].length = 16;
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    for (std::size_t t = 0; t < 2; ++t)
        scene.tracks[t].playback.sample = ref.id;
    scene.tracks[0].playback.stretch = model::StretchMode::Wave;
    rig.bus.replaceProject(std::move(project));
    REQUIRE(rig.waitLoaded());
    rig.settle(waves);

    app::AppContext context;
    context.bus = &rig.bus;
    context.samples = &rig.samples;
    context.waveTables = &waves;
    std::unique_ptr<app::PluginHost> plugins;
    SECTION("without a plug-in host") {}
    SECTION("with one")
    {
        app::PluginHost::Options o;
        o.scan.workDir = lib.string();
        o.searchPaths.clear();
        o.lv2Paths.clear();
        o.background = false;
        o.sessionFolder = (lib / "session").string();
        plugins = std::make_unique<app::PluginHost>(
            libraries, rig.engine.bridge(), 44100.0, rig.bus, [] { return fs::path {}; }, std::move(o));
        context.plugins = plugins.get();
    }
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;

    const auto table = waves.find(domain::wave::sourceOf(
        rig.bus.project().scenes[0].tracks[0].playback,
        rig.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0})));
    REQUIRE(table != nullptr);
    const auto held = table.use_count();
    gui::screens::RenderRequest req;
    req.mix = true;
    req.tracks = 1u;
    REQUIRE(host.start(req));
    // Shared by the mix and by the stem, one after the other, until its last block (the file is completed after that).
    bool one = true;
    int users = 0;
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
    {
        const auto count = table.use_count();
        one = one && (count == held + 1 || count == held);
        users = std::max(users, static_cast<int>(count - held));
        router.frame(frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(one);
    CHECK(users == 1);
    CHECK(table.use_count() == held); // each file lets go of it
    CHECK_FALSE(host.status().failed);
    CHECK(host.status().written == 2);
    CHECK(host.status().peakDb > -30.0); // a silent file: -120
}
