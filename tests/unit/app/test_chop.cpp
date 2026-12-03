#include "app/views/system/Chop.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"
#include "services/library/Workers.h"

#include <optional>
#include "services/store/AtomicWriter.h"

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

TEST_CASE("FILES normalizes a stereo copy to minus 0.1 dB and preserves neighbors", "[chop]")
{
    Recording recording;
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 44100, 2, platform::shared::WavSampleFormat::Pcm24));
    constexpr std::array<float, 6> audio {0.125f, -0.5f, 0.0f, 0.0f, 0.25f, -0.125f};
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    const auto neighbor = recording.directory / "Take NORM.wav";
    std::ofstream(neighbor) << "keep";
    app::chop::Progress progress;
    const auto copy = app::chop::normalizeCopy(recording.input, progress);
    REQUIRE(copy);
    CHECK(copy.value() != neighbor);
    CHECK(fs::file_size(neighbor) == 4);
    CHECK(progress.fraction.load() == 1.0f);
    services::library::DecodeReport report;
    const auto decoded = services::library::Decoder::decode(copy.value(), 44100, report);
    REQUIRE(decoded);
    CHECK(report.source.bitsPerSample == 24);
    CHECK(report.source.frames == 3);
    CHECK(report.source.channels == 2);
    const auto& result = *decoded->buffer;
    CHECK(result.ch[1][0] == Catch::Approx(-0.988553).margin(1e-6));
    CHECK(result.ch[0][2] == Catch::Approx(0.494277).margin(1e-6));
    const auto original = services::library::Decoder::decode(recording.input, 44100, report);
    REQUIRE(original);
    CHECK(original->buffer->ch[1][0] == -0.5f);
    progress.cancelled = true;
    CHECK_FALSE(app::chop::normalizeCopy(recording.input, progress));
    CHECK_FALSE(fs::exists(recording.directory / "Take NORM 3.wav"));
}

TEST_CASE("CHOP keeps 16 and 24 bit PCM and pads odd sized WAV data", "[chop]")
{
    using Format = platform::shared::WavSampleFormat;
    Recording recording;
    const auto format = GENERATE(Format::Pcm16, Format::Pcm24);
    platform::shared::WavWriter wav;
    REQUIRE(wav.open(recording.input.string(), 8000, 1, format));
    constexpr std::array<float, 3> audio {-1.0f, 0.25f, 0.0f};
    REQUIRE(wav.write(audio));
    REQUIRE(wav.close());
    app::chop::Options options;
    options.parts = 1;
    app::chop::Progress progress;
    const auto output = app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress);
    REQUIRE(output);
    const auto path = output->folder / "Take 001.wav";
    services::library::DecodeReport report;
    auto copy = services::library::Decoder::decode(path, 8000, report);
    REQUIRE(copy);
    CHECK(report.source.bitsPerSample == (format == Format::Pcm24 ? 24 : 16));
    CHECK(report.source.frames == 3);
    CHECK(copy->buffer->ch[0][0] == -1.0f);
    CHECK(copy->buffer->ch[0][1] == 0.25f);
    CHECK(fs::file_size(path) == (format == Format::Pcm24 ? 54 : 50));
}

TEST_CASE("New audio file publication preserves a destination created during the job", "[chop]")
{
    Recording recording;
    const auto destination = recording.directory / "result.wav";
    services::store::AtomicWriter writer(destination);
    REQUIRE(writer.writeFile("staged.wav", "new audio"));
    std::ofstream(destination) << "existing";
    CHECK_FALSE(writer.commitNewFile("staged.wav"));
    std::string content;
    std::ifstream(destination) >> content;
    CHECK(content == "existing");
}

TEST_CASE("FILES normalizes beyond the former 64 MiB decoded limit through the last frame", "[chop]")
{
    Recording recording;
    // A sparse float WAV: just the final sample is the loudest, beyond the former decode limit.
    constexpr std::uint32_t frames = (64u << 20) / sizeof(float) + 1;
    constexpr std::uint32_t dataBytes = frames * sizeof(float);
    std::fstream source(recording.input, std::ios::in | std::ios::out | std::ios::binary);
    const auto u32 = [&](std::streamoff offset, std::uint32_t value) {
        source.seekp(offset);
        for (int i = 0; i < 4; ++i)
            source.put(static_cast<char>(value >> (i * 8)));
    };
    u32(4, 38u + dataBytes);
    u32(42, dataBytes);
    u32(46 + dataBytes - 4, 0xbf000000u); // -0.5f
    source.close();
    REQUIRE(source);
    app::chop::Progress progress;
    const auto copy = app::chop::normalizeCopy(recording.input, progress);
    REQUIRE(copy);
    auto file = services::library::FileSource::open(copy.value());
    REQUIRE(file);
    const auto info = services::library::probeAudio(*file.value());
    REQUIRE(info);
    REQUIRE(info->frames == frames);
    std::array<unsigned char, 3> pcm;
    REQUIRE(file.value()->read(info->dataOffset + info->dataBytes - 3, pcm.data(), pcm.size()) == pcm.size());
    float last = 0;
    float* channels[] = {&last};
    services::library::convertPcm(pcm.data(), info->encoding, false, 1, 1, channels, 1);
    CHECK(last == Catch::Approx(-0.988553).margin(1e-6));
}


TEST_CASE("CHOP exports transient cuts with zero snap and normalization on the library worker", "[chop]")
{
    Recording recording;
    services::library::Workers workers(1);
    REQUIRE(workers.threads() == 1);
    app::chop::Options options;
    options.mode = app::chop::Mode::Transient;
    options.zeroSnap = true;
    options.normalize = true;
    app::chop::Progress progress;
    std::optional<base::Result<app::chop::Output>> output;
    workers.run([&] {
        output.emplace(app::chop::exportSlices(recording.input, recording.directory / "Samples", options, progress));
    });
    workers.drain();
    REQUIRE(output.has_value());
    REQUIRE(output->ok());
    CHECK(output->value().files >= 1);
    CHECK(fs::is_regular_file(output->value().folder / "Take 001.wav"));
}
