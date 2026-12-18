// BROWSE previews end to end in the application's wiring (bug report "previews not playing intermittently"): a
// selection settles in the PreviewService (120 ms), which decodes the file or takes the pool's buffer and posts it
// through EngineBridge to the engine's preview voice, heard on MAIN. Every settled selection of a file must sound,
// whatever was heard before it: the same pool-resident file again, or a new decode that the allocator placed at the
// address of the preview that just finished and was freed.
#include "app/EngineHost.h"
#include "app/SampleHost.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "services/library/PreviewService.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

// A mono 16-bit 44.1 kHz WAV: a 220 Hz sine at half scale.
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
    explicit Rig(const fs::path& lib) : samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; }), engine(2, 0, 44100)
    {
        samples.attach(engine);
    }
    ~Rig()
    {
        samples.workers().drain();
        samples.preview().stop();
        run(4);
        samples.detach();
    }
    // Runs `periods` device periods of 256 frames; returns the peak of MAIN L.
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
    // The browser's focus settles on `file`: past the debounce, decoded (or taken from the pool) and posted.
    void select(const fs::path& file)
    {
        samples.preview().focus(file);
        std::this_thread::sleep_for(std::chrono::milliseconds(
            static_cast<int>(services::library::PreviewService::kDebounceMs) + 15));
        samples.frame(); // the debounce has passed: start (pool) or queue the decode
        samples.workers().drain(); // the decode, and its completion that posts the buffer
        samples.frame();
    }
    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
};

fs::path freshLibrary(const std::string& name)
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / name;
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    return lib;
}
} // namespace

TEST_CASE("app: a pool-resident file previews again when it is selected again", "[app][preview]")
{
    const auto lib = freshLibrary("browse-preview-resident");
    const auto kick = lib / "Samples" / "Drums" / "kick.wav";
    const auto snare = lib / "Samples" / "Drums" / "snare.wav";
    writeTone(kick, 4410);
    writeTone(snare, 2205);
    Rig rig(lib);

    // kick is loaded on a track (resident in the pool): its preview is the pool's buffer, no decode.
    services::library::SampleHandle pooled;
    rig.samples.pool().request({kick, 44100}, [&](base::Result<services::library::SampleHandle> r,
                                                   const services::library::LoadInfo&) {
        if (r)
            pooled = std::move(r.value());
    });
    rig.samples.workers().drain();
    REQUIRE(pooled);

    rig.select(kick);
    CHECK(rig.run(4) > 0.1f);
    rig.run(40); // the 0.1 s kick has played out
    CHECK(rig.run(4) < 1e-6f);

    SECTION("away and back before the selection settles")
    {
        rig.samples.preview().focus(snare); // a quick turn down and up again: the snare never settles
        rig.select(kick);
    }
    SECTION("the same file selected again")
    {
        rig.select(kick);
    }
    CHECK(rig.run(4) > 0.1f);
}

TEST_CASE("app: one-shots selected one after another each preview", "[app][preview]")
{
    const auto lib = freshLibrary("browse-preview-sequence");
    std::vector<fs::path> files;
    // Similar sizes, so the allocator readily hands a new decode the freed block of the preview before it. Which
    // block it gets depends on which of the two library workers decodes (each has its own malloc arena), so before the
    // fix this failed only on some runs; with one worker every file after the first was silent.
    for (int i = 0; i < 12; ++i)
    {
        files.push_back(lib / "Samples" / "Drums" / ("hit" + std::to_string(i) + ".wav"));
        writeTone(files.back(), 4410 + 64 * (i % 3));
    }
    Rig rig(lib);
    int heard = 0;
    for (const auto& f : files)
    {
        INFO(f.filename().string());
        rig.select(f);
        const bool loud = rig.run(4) > 0.1f;
        CHECK(loud);
        heard += loud ? 1 : 0;
        rig.run(40); // played out before the next selection, as when auditioning drum hits
        rig.samples.frame(); // the finished preview's buffer is freed (PreviewService::tick)
    }
    CHECK(heard == static_cast<int>(files.size()));
    CHECK(rig.samples.preview().ownedBuffers() <= 1);
}
