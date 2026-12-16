// End to end in the application's wiring: a WAV in the library, a project whose track 1 plays it, the project
// installed through domain::EngineSync, the sample loaded by SampleHost (workers → pool → slot → EngineBridge), then a
// pad hit on the engine host's device callback must sound; clearing the model's sample silences the next hit.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SampleHost.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Bundle.h"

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
    // Pumps the sample workers until track 1 of scene 1 is installed (or a timeout).
    bool waitLoaded()
    {
        for (int i = 0; i < 2000; ++i)
        {
            samples.workers().drain();
            run(1);
            if (samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0)) != nullptr &&
                ! samples.tracks().loading(base::SceneIndex(0), base::TrackIndex(0)))
                return true;
        }
        return false;
    }
    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
};
} // namespace

TEST_CASE("app: a project's sample loads, reaches the engine and sounds on a pad")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "samples-e2e";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);

    Rig rig(lib);
    auto project = std::make_unique<model::Project>(rig.bus.project());
    model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    project->scenes[0].tracks[0].playback.sample = ref.id;
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.run(8); // the install message drains
    CHECK(rig.run(4) < 1e-6f); // nothing plays before the pad

    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    CHECK(rig.run(16) > 0.01f);
    CHECK(rig.engine.sync().stats().failed == 0);
}


TEST_CASE("app: a saved copy plays its bundled sample after OPEN or resume", "[app][bundle-samples]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "save-as-audio";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto original = dir / "Original.sixteen", copy = dir / "Copy.sixteen";
    auto project = model::newProject();
    project->samples.push_back({"tone", "$Bundle/Tones/tone.wav", "tone", {}});
    project->scenes[0].tracks[0].playback.sample = "tone";
    REQUIRE(services::store::saveBundle(*project, original));
    fs::create_directories(original / "samples/Tones");
    writeTone(original / "samples/Tones/tone.wav", 44100);

    app::Document::Config cfg;
    cfg.dataDir = dir;
    {
        app::Document doc(cfg);
        REQUIRE(doc.open(original));
        REQUIRE(doc.saveAs(copy));
        doc.shutdown();
    }

    app::Document doc(cfg);
    Rig rig(dir, [&doc] { return doc.bundle(); });
    doc.bus().setApplyHook([&rig](const edit::ChangeSet& change, const model::Project& p) {
        rig.engine.sync().apply(change, p);
    });
    if (GENERATE(false, true))
        doc.start(0);
    else
        REQUIRE(doc.open(copy));
    REQUIRE(doc.bundle() == copy);
    REQUIRE(rig.waitLoaded());
    rig.run(8);
    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    CHECK(rig.run(12) > 0.01f);
}

TEST_CASE("app: switching bundles reloads identical sample aliases at their new paths", "[app][bundle-samples]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "bundle-sample-alias";
    fs::remove_all(dir);
    fs::create_directories(dir / "First.sixteen/samples");
    fs::create_directories(dir / "Second.sixteen/samples");
    writeTone(dir / "First.sixteen/samples/tone.wav", 44100);
    writeTone(dir / "Second.sixteen/samples/tone.wav", 22050);

    auto p = model::newProject();
    p->samples.push_back({"first", "$Bundle/tone.wav", "tone", {}});
    p->scenes[0].tracks[0].playback.sample = "first";
    auto bundle = dir / "First.sixteen";
    Rig rig(dir, [&bundle] { return bundle; });
    rig.engine.sync().installProject(*p);
    if (GENERATE(false, true)) // switch during a pending load, and after it completed
    {
        REQUIRE(rig.waitLoaded());
        CHECK(rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0))->frames == 44100);
    }

    bundle = dir / "Second.sixteen";
    p->samples[0].id = "second";
    p->scenes[0].tracks[0].playback.sample = "second";
    rig.engine.sync().installProject(*p);
    REQUIRE(rig.waitLoaded());
    CHECK(rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0))->frames == 22050);
}

TEST_CASE("app: TIME STRETCH follows each file's tempo even when decoded audio is shared", "[app][stretch]")
{
    using namespace services::interop::sp16;
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "stretch-samples";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    for (const char* name : {"tagged.wav", "bars.wav", "plain.wav"})
        writeTone(lib / "Samples" / name, 88200);
    auto tag = [&](const char* name, double bpm) {
        Node n;
        n.type = "SampleAdjunctData";
        n.props = {{"bar", Var::ofDouble(1.0)}, {"bpm", Var::ofDouble(bpm)}};
        const auto bytes = encodeTree(n);
        std::ofstream file(lib / "Samples" / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(file.good());
    };
    tag("tagged.wav.dat", 96.5); // explicit BPM takes precedence over the bar count
    tag("bars.wav.dat", 0.0);    // one bar in two seconds = 120 BPM
    Rig rig(lib);
    const base::SceneIndex scene {0};
    const base::TrackIndex track {0};
    auto& tracks = rig.samples.tracks();
    auto& bank = rig.engine.engine().stretchBank();
    auto load = [&](const char* name, float expected) {
        tracks.loadFile(scene, track, lib / "Samples" / name, 44100, {});
        REQUIRE(rig.waitLoaded());
        rig.run(4);
        CHECK(bank.sampleTempo(0, 0) == expected);
    };
    load("tagged.wav", 96.5f);
    const auto* shared = tracks.current(scene, track);
    load("bars.wav", 120.0f);
    CHECK(tracks.current(scene, track) == shared);
    load("plain.wav", 0.0f);
    CHECK(tracks.current(scene, track) == shared);
    load("tagged.wav", 96.5f); // pool cache hit
    tracks.clear(scene, track);
    rig.run(4);
    CHECK(bank.sampleTempo(0, 0) == 0.0f);
}
