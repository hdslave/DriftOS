#include "app/views/system/Chop.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/AudioFile.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace
{
struct Recording
{
    fs::path directory = fs::path(APP_ARTIFACT_DIR) / "chop-fixture";
    fs::path input = directory / "Take.wav";
    Recording()
    {
        fs::remove_all(directory);
        fs::create_directories(directory);
        platform::shared::WavWriter wav;
        REQUIRE(wav.open(input.string(), 8000, 1, platform::shared::WavSampleFormat::Float32));
        std::array<float, 8000> samples;
        samples.fill(0.25f);
        REQUIRE(wav.write(samples));
        REQUIRE(wav.close());
    }
    ~Recording() { fs::remove_all(directory); }
};
} // namespace

TEST_CASE("CHOP exports bounded file ranges and reserves a fresh destination", "[chop]")
{
    Recording recording;
    const auto samples = recording.directory / "Samples";
    app::chop::Options options;
    options.firstSeconds = 0.25;
    options.parts = 3;
    options.normalize = true;
    app::chop::Progress progress;
    auto result = app::chop::exportSlices(recording.input, samples, options, progress);
    REQUIRE(result);
    CHECK(result->files == 3);
    CHECK(progress.fraction.load() == 1.0f);
    for (int i = 1; i <= 3; ++i)
    {
        const auto path = result->folder / ("Take 00" + std::to_string(i) + ".wav");
        const auto info = services::library::probeAudioFile(path);
        REQUIRE(info);
        CHECK(info->frames == 2000);
        CHECK(info->channels == 1);
        CHECK(info->sampleRate == 8000);
    }
    const auto source = services::library::probeAudioFile(recording.input);
    REQUIRE(source);
    CHECK(source->frames == 8000);
    options.mode = app::chop::Mode::Manual;
    options.firstSeconds = 0.0;
    const auto times = app::chop::parseCuts("0.75, 0.25, 0.25");
    REQUIRE(times);
    options.cutsSeconds = times.value();
    const auto manual = app::chop::exportSlices(recording.input, samples, options, progress);
    REQUIRE(manual);
    CHECK(manual->files == 3);
    CHECK(manual->folder != result->folder);
    CHECK_FALSE(app::chop::parseCuts("0.5,"));
    CHECK_FALSE(app::chop::parseCuts("1,no"));
    options.cutsSeconds.clear();
    CHECK_FALSE(app::chop::exportSlices(recording.input, samples, options, progress));
    options.mode = app::chop::Mode::Equal;
    options.firstSeconds = 1.1;
    CHECK_FALSE(app::chop::exportSlices(recording.input, samples, options, progress));
}

TEST_CASE("CHOP cancellation publishes no output folder", "[chop]")
{
    Recording recording;
    app::chop::Progress progress;
    progress.cancelled.store(true);
    const auto directory = recording.directory / "Samples";
    const auto result = app::chop::exportSlices(recording.input, directory, {}, progress);
    CHECK_FALSE(result);
    if (fs::exists(directory))
        CHECK(fs::is_empty(directory));
}


TEST_CASE("CHOP publishes alongside user folders with recovery-like names", "[chop]")
{
    Recording recording;
    const auto samples = recording.directory / "Samples";
    const auto backup = samples / "Take chops.bak";
    fs::create_directories(backup);
    std::ofstream(backup / "original.txt") << "keep";
    app::chop::Progress progress;
    REQUIRE(app::chop::exportSlices(recording.input, samples, {}, progress));
    CHECK(fs::is_regular_file(backup / "original.txt"));
}
