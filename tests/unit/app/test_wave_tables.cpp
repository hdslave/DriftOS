// TIME STRETCH WAVE in the application's wiring (app/WaveTables.h): a WAVE track's sample region becomes a table on the
// library's workers and reaches the engine through EngineBridge, so a pad plays it; FRAME SIZE and the region rebuild
// it, tracks that play the same region share one, and a track that leaves WAVE drops its table.
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/WaveTables.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/voice/wave/WaveTable.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
    // Runs `periods` device periods; returns the peak of MAIN L.
    float run(int periods)
    {
        float peak = 0;
        std::vector<float> l(256), r(256);
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 256;
        for (int i = 0; i < periods; ++i)
        {
            engine.process(io);
            engine.collect();
            samples.frame();
            for (float v : l)
                peak = std::max(peak, std::abs(v));
        }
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
        waves.frame(rig.bus.project()); // a project without WAVE tracks: nothing to build or send
        rig.run(2);
        CHECK(waves.building() == 0);
        CHECK(rig.engine.bridge().applied() == applied);
    }
    // One UI frame starts the builds, the workers run them, the next engine block installs them.
    const auto settle = [&] {
        for (int i = 0; i < 200; ++i)
        {
            waves.frame(*project);
            rig.samples.workers().drain();
            rig.run(1);
            if (waves.building() == 0 && i > 2)
                break;
        }
    };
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
