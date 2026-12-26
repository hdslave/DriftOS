// A long sample that plays from its file (dsp/SampleStream.h) sounds bit for bit as the same sample loaded: every
// interpolator, pitch, reverse, loops and their seams, retriggers into the tail and every TIME STRETCH mode. The voices run
// with the audio threads' deadline, the file's chunks held as the reading thread would. A chunk that is not there is
// silence, is asked for, and never stops the voice.
#include "VoiceHarness.h"

#include "base/os/File.h"
#include "base/os/Process.h"
#include "dsp/SampleStream.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

using namespace voicetest;
using engine::voice::InterpolatorKind;
using engine::voice::StretchMode;
using engine::voice::TrackVoice;
namespace fs = std::filesystem;

namespace
{
using Ptr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

// Where the file's sound starts: as in a float WAV with the longer format chunk, no multiple of a float's size.
constexpr std::size_t kOffset = 46;

struct Deadline // as on the audio device's threads
{
    Deadline() { base::rt::setDeadline(true); }
    ~Deadline() { base::rt::setDeadline(false); }
};

// One sample twice: loaded, and played from a file that starts with a few bytes of something else.
struct Twice
{
    Ptr loaded, streamed;
    std::shared_ptr<dsp::StreamFeed> feed = std::make_shared<dsp::StreamFeed>();
    std::shared_ptr<dsp::SampleStream> stream;

    Twice(int frames, int channels, dsp::SampleFormat values, std::uint32_t seed)
        : loaded(dsp::allocateSampleBuffer(frames, channels, kRate, values))
    {
        REQUIRE(loaded);
        const auto size = dsp::bytesPerSample(values);
        std::vector<std::byte> bytes(kOffset + static_cast<std::size_t>(frames * channels) * size);
        std::mt19937 rng(seed);
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < frames; ++i)
            {
                const double x = 0.6 * std::sin(0.013 * i + c) + 0.25 * (static_cast<double>(rng() % 65536) / 32768.0 - 1.0);
                auto* to = bytes.data() + kOffset + static_cast<std::size_t>(i * channels + c) * size;
                if (values == dsp::SampleFormat::Int16)
                {
                    const auto v = static_cast<std::int16_t>(std::lround(x * 32767));
                    dsp::writableInt16(loaded.get(), c)[i] = v;
                    std::memcpy(to, &v, size);
                }
                else if (values == dsp::SampleFormat::Int24)
                {
                    const auto u = static_cast<std::uint32_t>(std::lround(x * 8388607));
                    const dsp::Int24 v {{static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(u >> 8),
                                         static_cast<std::uint8_t>(u >> 16)}};
                    dsp::writableInt24(loaded.get(), c)[i] = v;
                    std::memcpy(to, &v, size);
                }
                else
                {
                    const auto v = static_cast<float>(x);
                    dsp::writableChannel(loaded.get(), c)[i] = v;
                    std::memcpy(to, &v, size);
                }
            }
        static int number = 0;
        const auto file = fs::path(APP_ARTIFACT_DIR) / ("streamed-" + std::to_string(base::os::processId()) + "-" +
                                                        std::to_string(number++) + ".raw");
        REQUIRE(base::os::writeFileSynced(file.string(), bytes).ok());
        auto paged = base::os::PagedFile::open(file.string());
        REQUIRE(paged.ok());
        std::error_code ec;
        fs::remove(file, ec); // the map keeps it
        stream = std::make_shared<dsp::SampleStream>(std::move(paged.value()), feed, 7);
        const auto format = static_cast<dsp::SampleFormat>(static_cast<int>(values) +
                                                           static_cast<int>(dsp::SampleFormat::FileFloat32));
        streamed.reset(dsp::streamedSampleBuffer(stream, kOffset, frames, channels, kRate, format));
        REQUIRE(streamed);
    }
    void holdAll()
    {
        for (std::uint32_t c = 0; c < stream->chunks(); ++c)
            stream->hold(c);
    }
};

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}
void checkSame(const Rendered& a, const Rendered& b)
{
    CHECK(std::any_of(b.mainL.begin(), b.mainL.end(), [](float x) { return std::abs(x) > 0.05f; }));
    CHECK(sameBits(a.mainL, b.mainL));
    CHECK(sameBits(a.mainR, b.mainR));
    CHECK(sameBits(a.tailL, b.tailL));
    CHECK(sameBits(a.tailR, b.tailR));
}

struct Scenario
{
    InterpolatorKind quality;
    float cents;
    bool reverse, loop;
    std::int64_t start, length, loopStart;
    bool stock = false;
    StretchMode stretch = StretchMode::Off;
};

Rendered play(const dsp::SampleBuffer* b, const Scenario& s, int blocks)
{
    engine::voice::stretch::StretcherBank bank;
    bank.prepare(kRate, kBlockFrames);
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.attachStretch(&bank, 0);
    v.setSample(b);
    v.setQuality(s.quality);
    v.setStockPlayback(s.stock);
    auto out = run(v, blocks, [&](int block) {
        bank.beginBlock({});
        v.setTempo(block < blocks / 3 ? 96.0 : 170.0, 120.0f);
        auto p = playback(s.start, s.length, s.loop, s.loopStart, s.reverse, s.cents);
        p.stretch = s.stretch;
        if (block == 0 || block == blocks / 2)
            v.start(p, 0.0f, block == 0 ? 0 : 17, 1.0f);
        if (block == blocks / 2 + 3)
            v.setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 350.0f);
    });
    v.setSample(nullptr);
    return out;
}

const std::vector<dsp::SampleFormat> kValues {dsp::SampleFormat::Float32, dsp::SampleFormat::Int16,
                                              dsp::SampleFormat::Int24};
} // namespace

TEST_CASE("voice.streamed: a sample played from its file sounds bit for bit as the loaded one", "[voice][streamed]")
{
    constexpr auto whole = engine::voice::kWholeSample;
    const std::vector<Scenario> scenarios {
        {InterpolatorKind::Hermite4, 0.0f, false, false, 0, whole, 0},
        {InterpolatorKind::Hermite4, 0.0f, true, false, 0, whole, 0},
        {InterpolatorKind::Hermite4, 300.0f, false, false, 1234, 20000, 0},
        {InterpolatorKind::Hermite4, -1900.0f, true, true, 500, 9000, 3000},
        {InterpolatorKind::Hermite4, 4800.0f, false, true, 0, whole, 7000},
        {InterpolatorKind::Hermite4, 4800.0f, true, false, 0, whole, 0},
        {InterpolatorKind::Hermite4, 37.0f, false, true, 3, 4001, 2999},
        {InterpolatorKind::Sinc16, 0.0f, false, false, 0, whole, 0},
        {InterpolatorKind::Sinc16, 700.0f, false, true, 100, 30000, 5000},
        {InterpolatorKind::Sinc16, -700.0f, true, true, 100, 30000, 5000},
        {InterpolatorKind::Linear, 450.0f, false, true, 0, 12000, 6000},
        {InterpolatorKind::Hermite4, -900.0f, false, true, 0, 40000, 0, true},
        {InterpolatorKind::Hermite4, -900.0f, true, true, 0, 40000, 0, true},
        {InterpolatorKind::Hermite4, 200.0f, false, true, 100, 30000, 4000, false, StretchMode::Resample},
        {InterpolatorKind::Hermite4, 200.0f, false, true, 100, 30000, 4000, false, StretchMode::MasterTempo},
        {InterpolatorKind::Hermite4, 0.0f, true, true, 100, 30000, 4000, false, StretchMode::MasterTempo},
        {InterpolatorKind::Hermite4, 0.0f, false, true, 100, 30000, 4000, true, StretchMode::MasterTempo},
        {InterpolatorKind::Hermite4, 0.0f, true, true, 100, 30000, 4000, true, StretchMode::MasterTempo},
        {InterpolatorKind::Hermite4, 200.0f, false, true, 100, 30000, 4000, false, StretchMode::TwoBand},
        {InterpolatorKind::Hermite4, 200.0f, false, true, 100, 30000, 4000, false, StretchMode::Grain},
    };
    for (const auto values : kValues)
        for (const int channels : {1, 2})
        {
            Twice two(40000, channels, values, static_cast<std::uint32_t>(channels));
            two.holdAll();
            const Deadline deadline;
            for (std::size_t k = 0; k < scenarios.size(); ++k)
            {
                INFO("format " << static_cast<int>(values) << ", " << channels << " channel(s), scenario " << k);
                checkSame(play(two.streamed.get(), scenarios[k], 200), play(two.loaded.get(), scenarios[k], 200));
            }
            CHECK(two.feed->lateChunks() == 0);
            CHECK(two.streamed->refs.load() == 0);
        }
}

TEST_CASE("voice.streamed: every reader gives the loaded sample's floats", "[voice][streamed]")
{
    for (const auto values : kValues)
        for (const int channels : {1, 2})
        {
            INFO("format " << static_cast<int>(values) << ", " << channels << " channel(s)");
            const Twice two(20000, channels, values, 5);
            const auto &a = *two.streamed, &b = *two.loaded;
            CHECK(a.streamed());
            CHECK(dsp::valueFormat(a.format) == b.format);
            CHECK(dsp::sampleBufferBytes(&a) < 2048);
            std::vector<float> x(700), y(700);
            for (int c = 0; c < 2; ++c)
            {
                for (const std::int64_t at : {-900LL, -5LL, 0LL, 1LL, 8191LL, 10000LL, 19500LL, 19999LL, 20000LL, 30000LL})
                {
                    dsp::readFrames(a, c, at, 700, x.data());
                    dsp::readFrames(b, c, at, 700, y.data());
                    CHECK(sameBits(x, y));
                }
                bool same = true;
                for (std::int64_t i = 0; i < b.frames; ++i)
                    same = same && dsp::sampleAt(a, c, i) == dsp::sampleAt(b, c, i);
                CHECK(same);
                CHECK(dsp::sampleAt(a, c, -1) == 0.0f);
                CHECK(dsp::sampleAt(a, c, b.frames) == 0.0f);
            }
            double sums[2] {};
            for (const auto* s : {&a, &b})
                dsp::visitChannels(*s, [&](const auto* left, const auto* right) {
                    for (std::int64_t i = 0; i < s->frames; ++i)
                        sums[s == &b] += static_cast<double>(dsp::toFloat(left[i])) - 0.5 * static_cast<double>(dsp::toFloat(right[i]));
                });
            CHECK(sums[0] == sums[1]);
        }
}

TEST_CASE("voice.streamed: a part that is not in memory yet is silent and asked for", "[voice][streamed]")
{
    Twice two(60000, 2, dsp::SampleFormat::Int16, 9); // 240 KB, 8 chunks
    REQUIRE(two.stream->chunks() == 8);
    two.stream->hold(0);
    const Scenario plain {InterpolatorKind::Hermite4, 0.0f, false, false, 0, engine::voice::kWholeSample, 0};
    const Deadline deadline;
    const auto late = play(two.streamed.get(), plain, 400);
    const auto full = play(two.loaded.get(), plain, 400);
    // The first chunk plays as it should, then nothing until the note starts again.
    const auto first = static_cast<std::size_t>((dsp::SampleStream::kChunkBytes - kOffset) / 4 - 1200);
    CHECK(std::equal(late.mainL.begin(), late.mainL.begin() + static_cast<std::ptrdiff_t>(first), full.mainL.begin()));
    CHECK(std::all_of(late.mainL.begin() + 10000, late.mainL.begin() + 12000, [](float x) { return x == 0.0f; }));
    CHECK(two.feed->lateChunks() > 0);
    std::vector<std::uint32_t> asked;
    for (dsp::StreamFeed::Touch t; two.feed->take(t);)
    {
        CHECK(t.stream == 7);
        asked.push_back(t.chunk);
    }
    CHECK(std::find(asked.begin(), asked.end(), 1u) != asked.end());
    std::sort(asked.begin(), asked.end());
    CHECK(std::adjacent_find(asked.begin(), asked.end()) == asked.end()); // each once a round
    // Any other thread waits for the file instead.
    base::rt::setDeadline(false);
    std::vector<float> x(64), y(64);
    dsp::readFrames(*two.streamed, 1, 50000, 64, x.data());
    dsp::readFrames(*two.loaded, 1, 50000, 64, y.data());
    CHECK(sameBits(x, y));
    base::rt::setDeadline(true);
}
