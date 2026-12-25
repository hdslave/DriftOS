// A sample too long to load, in the application's wiring (app/SampleHost): it plays from the drive, and the places where the
// project can start it are in memory before a note asks for them.
#include "unit/app/SliceRig.h"

#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleStream.h"

#include <cstdint>

using slice_test::Rig;
namespace fs = std::filesystem;

namespace
{
constexpr int kSeconds = 45;

struct LongRig : Rig
{
    explicit LongRig(const char* name) : Rig(name)
    {
        const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / name;
        std::vector<std::int16_t> second(44100);
        platform::shared::WavWriter wav;
        REQUIRE(wav.open((lib / "Samples" / "long.wav").string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16));
        for (int s = 0; s < kSeconds; ++s)
        {
            for (std::size_t i = 0; i < second.size(); ++i)
                second[i] = static_cast<std::int16_t>(12000.0 * std::sin(0.02 * (s + 1) * static_cast<double>(i)));
            REQUIRE(wav.write(std::span<const std::int16_t>(second)));
        }
        REQUIRE(wav.close());
    }
    const dsp::SampleBuffer* load(model::Playback playback)
    {
        auto project = std::make_unique<model::Project>(bus.project());
        project->samples.push_back({"long", "$Lib/Samples/long.wav", "Long", {}});
        playback.sample = "long";
        project->scenes[0].tracks[0].playback = playback;
        bus.replaceProject(std::move(project));
        const auto* before = current();
        for (int i = 0; i < 2000 && (current() == nullptr || current() == before); ++i)
        {
            samples.workers().drain();
            block();
        }
        return current();
    }
    const dsp::SampleBuffer* current()
    {
        return samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
    }
    bool follow(int scene = 0, int next = -1)
    {
        samples.followStarts(bus.project(), bus.generation(), scene, next);
        for (int i = 0; i < 2000 && ! samples.streamer().startsReady(); ++i)
            base::os::sleepForNs(2'000'000);
        return samples.streamer().startsReady();
    }
};
bool held(const dsp::SampleBuffer& b, std::int64_t frame)
{
    const auto at = static_cast<std::size_t>(static_cast<const std::byte*>(b.data[0]) - b.stream->data()) +
                    static_cast<std::size_t>(frame) * dsp::bytesPerSample(b.format) * b.channels;
    return b.stream->held(static_cast<std::uint32_t>(at / dsp::SampleStream::kChunkBytes));
}
} // namespace

TEST_CASE("app: a long sample plays from the drive, its slices ready before the first note", "[long]")
{
    LongRig r("long-sample");
    const auto* b = r.load(r.bus.project().scenes[0].tracks[0].playback);
    REQUIRE(b != nullptr);
    REQUIRE(b->streamed());
    CHECK(b->frames == kSeconds * 44100);
    CHECK(r.samples.pool().residentBytes() < 700000); // the one-second tone, the picture and a table
    r.blocks(4);
    REQUIRE(r.follow());
    const auto* map = r.engine.engine().sliceMap(0, 0);
    REQUIRE(map != nullptr);
    CHECK(held(*b, 0));
    CHECK(held(*b, 5 * b->frames / 16)); // the sixth of 16 slices
    CHECK_FALSE(held(*b, 5 * b->frames / 16 + 60000));

    // As on the unit's audio thread: nothing may wait, and nothing is missing.
    base::rt::setDeadline(true);
    REQUIRE(r.cmd("slice.play", 0, 5, 1));
    float peak = 0;
    for (int i = 0; i < 400; ++i)
    {
        peak = std::max(peak, r.block());
        base::os::sleepForNs(1'000'000);
    }
    base::rt::setDeadline(false);
    CHECK(peak > 0.05f);
    CHECK(r.samples.streamer().lateChunks() == 0);
    CHECK(held(*b, 5 * b->frames / 16 + 60000)); // what comes next was read meanwhile
    REQUIRE(r.cmd("slice.play", 0, 5, 0));
}

TEST_CASE("app: a long sample's start follows the edits, backwards too", "[long]")
{
    LongRig r("long-sample-start");
    auto playback = r.bus.project().scenes[0].tracks[0].playback;
    playback.start = 10 * 44100;
    playback.length = 20 * 44100;
    const auto* b = r.load(playback);
    REQUIRE((b != nullptr && b->streamed()));
    REQUIRE(r.follow());
    CHECK(held(*b, 10 * 44100));
    CHECK_FALSE(held(*b, 30 * 44100 - 1));

    // An unchanged project asks for nothing again.
    const auto bytes = r.samples.streamer().heldBytes();
    REQUIRE(r.follow());
    CHECK(r.samples.streamer().heldBytes() == bytes);

    playback.sample = "long";
    playback.reverse = true;
    auto project = std::make_unique<model::Project>(r.bus.project());
    project->scenes[0].tracks[0].playback = playback;
    r.bus.replaceProject(std::move(project));
    r.blocks(4);
    REQUIRE(r.follow());
    CHECK(held(*b, 30 * 44100 - 1));
}
