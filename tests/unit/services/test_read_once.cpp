// A sample that is loaded is read once: the content id and the waveform come from the bytes that the load reads anyway
// (services/library/DigestSource.h, Overview.h, DecodeOptions::wantFileId), and they are the ones that a reading of
// their own gives.
#include "CompressedFixtures.h"
#include "LibraryTestAudio.h"

#include "base/Sha256.h"
#include "services/library/DigestSource.h"
#include "services/library/Locations.h"
#include "services/library/LongSamples.h"
#include "services/library/Overview.h"
#include "services/library/SamplePool.h"
#include "services/library/SampleStreamer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace services::library;
using libtest::PcmEncoding;
using C = libtest::Container;
namespace fs = std::filesystem;

namespace
{
constexpr double kRate = 44100;

std::vector<unsigned char> bytesOf(std::size_t n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::vector<unsigned char> out(n);
    for (auto& b : out)
        b = static_cast<unsigned char>(rng());
    return out;
}

std::string idOf(const std::vector<unsigned char>& bytes) { return base::Sha256::contentId(std::as_bytes(std::span(bytes))); }

std::vector<std::vector<float>> noise(std::int64_t frames, int channels, unsigned seed = 5)
{
    std::mt19937 rng(seed);
    std::vector<std::vector<float>> out(static_cast<std::size_t>(channels));
    for (auto& channel : out)
        for (std::int64_t i = 0; i < frames; ++i)
            channel.push_back(static_cast<float>(static_cast<double>(rng() % 20001) / 10000.0 - 1.0));
    return out;
}

// Counts what is read of a file, and can fail from some place on, as a stick that was pulled out does.
class CountingSource final : public ByteSource
{
public:
    explicit CountingSource(const std::vector<unsigned char>& b, std::int64_t failsAt = -1)
        : mem_(b.data(), b.size()), failsAt_(failsAt)
    {
    }
    std::int64_t size() const noexcept override { return mem_.size(); }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override
    {
        if (failsAt_ >= 0 && offset + static_cast<std::int64_t>(n) > failsAt_)
        {
            broken_ = true;
            return 0;
        }
        const auto got = mem_.read(offset, dst, n);
        total += got;
        return got;
    }
    bool broken() const noexcept override { return broken_; }
    std::uint64_t total = 0;

private:
    MemorySource mem_;
    std::int64_t failsAt_;
    bool broken_ = false;
};

// The waveform as it was made before there was a builder: every value a float, the squares summed as doubles.
Overview::Level plainLevel(const dsp::SampleBuffer& b, std::int64_t framesPerBin, int only)
{
    Overview::Level level;
    level.framesPerBin = framesPerBin;
    std::array<std::vector<float>, 2> x;
    for (int c = 0; c < b.channels; ++c)
    {
        auto& channel = x[static_cast<std::size_t>(c)];
        channel.resize(static_cast<std::size_t>(b.frames));
        dsp::readFrames(b, c, 0, static_cast<int>(b.frames), channel.data());
    }
    for (std::int64_t first = 0; first < b.frames; first += framesPerBin)
    {
        const auto end = std::min(b.frames, first + framesPerBin);
        float lo = 1e9f, hi = -1e9f;
        double sum = 0, count = 0;
        for (int c = 0; c < b.channels; ++c)
            for (auto i = first; i < end && (only < 0 || only == c); ++i)
            {
                const auto v = x[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
                lo = std::min(lo, v), hi = std::max(hi, v);
                sum += static_cast<double>(v) * static_cast<double>(v), ++count;
            }
        level.min.push_back(lo), level.max.push_back(hi), level.power.push_back(static_cast<float>(sum / count));
    }
    return level;
}

void checkSame(const Overview& a, const Overview& b)
{
    REQUIRE(a.levels.size() == b.levels.size());
    for (std::size_t n = 0; n < a.levels.size(); ++n)
    {
        INFO("level " << n);
        CHECK(a.levels[n].framesPerBin == b.levels[n].framesPerBin);
        CHECK(a.levels[n].min == b.levels[n].min);
        CHECK(a.levels[n].max == b.levels[n].max);
        CHECK(a.levels[n].power == b.levels[n].power);
    }
}

void checkAsBefore(const dsp::SampleBuffer& b, int only = -1)
{
    const auto o = Overview::build(b, only);
    REQUIRE_FALSE(o.levels.empty());
    const auto& got = o.levels.front();
    const auto want = plainLevel(b, got.framesPerBin, only);
    CHECK(got.min == want.min);
    CHECK(got.max == want.max);
    REQUIRE(got.power.size() == want.power.size());
    for (std::size_t k = 0; k < got.power.size(); ++k)
        if (dsp::valueFormat(b.format) == dsp::SampleFormat::Int16)
            REQUIRE(got.power[k] == want.power[k]);
        else
            REQUIRE(std::fabs(got.power[k] - want.power[k]) <= 2e-7f * want.power[k]);
}

struct Fixture
{
    Fixture() : streamer(base::threads::ThreadMap {}, byHand()), longSamples(streamer, config())
    {
        longSamples.setOwnFolders({tmp.dir()});
    }
    static SampleStreamer::Config byHand()
    {
        SampleStreamer::Config c;
        c.thread = false;
        return c;
    }
    LongSamples::Config config() const
    {
        LongSamples::Config c;
        c.loadSeconds = 0.25;
        c.cache = tmp.dir() / "Copies";
        c.keepFree = 0;
        return c;
    }
    libtest::TempDir tmp {"once"};
    SampleStreamer streamer;
    LongSamples longSamples;
};

// What this process has read so far, from anywhere; −1 where the system does not count it.
std::int64_t readSoFar()
{
    std::ifstream io("/proc/self/io");
    std::string name;
    std::int64_t value = -1;
    return io >> name >> value && name == "rchar:" ? value : -1;
}
} // namespace

TEST_CASE("lib.digest: the id of a file that somebody else reads is the file's, however it is read", "[library][digest]")
{
    std::mt19937 rng(11);
    for (const std::size_t size : {0u, 1u, 63u, 64u, 4096u, 100001u, 3000000u})
        for (int way = 0; way < 6; ++way)
        {
            INFO(size << " bytes, way " << way);
            const auto bytes = bytesOf(size, static_cast<unsigned>(size) + 1);
            CountingSource in(bytes);
            DigestSource digest(in);
            CHECK(digest.size() == static_cast<std::int64_t>(size));
            std::vector<unsigned char> piece(70000);
            const auto at = [&](std::size_t offset, std::size_t n) {
                const auto got = digest.read(static_cast<std::int64_t>(offset), piece.data(), n);
                REQUIRE(got == (offset < size ? std::min(n, size - offset) : 0));
                CHECK(std::equal(piece.data(), piece.data() + got, bytes.data() + std::min(offset, size)));
            };
            if (way == 1) // from the start to the end
                for (std::size_t o = 0; o < size; o += 70000)
                    at(o, 70000);
            if (way == 2) // anywhere, over and over
                for (int k = 0; k < 40; ++k)
                    at(rng() % (size + 100), rng() % 70000);
            if (way == 3) // a header, its end, then the audio from an odd place on
            {
                at(0, 4096), at(size > 200 ? size - 128 : 0, 128);
                for (std::size_t o = 4097; o < size; o += 65537)
                    at(o, 65537);
            }
            if (way == 4) // leaving out something each time
                for (std::size_t o = 0; o < size; o += 90001)
                    at(o, 70000);
            if (way == 5) // only its last part, too far away to be read up to
                at(size / 2 + size / 4, 70000);
            const auto id = digest.contentId();
            REQUIRE(id.ok());
            CHECK(id.value() == idOf(bytes));
            CHECK(digest.contentId().value() == id.value()); // asking twice changes nothing
            if (way == 0 || way == 1 || way == 3)
                CHECK(in.total <= size + 8192);
        }
}

TEST_CASE("lib.digest: a file that cannot be read to its end has no id, nor one whose load was cancelled", "[library][digest]")
{
    const auto bytes = bytesOf(900000, 3);
    {
        CountingSource in(bytes, 600000);
        DigestSource digest(in);
        CHECK_FALSE(digest.contentId().ok());
        CHECK(digest.broken());
    }
    {
        CountingSource in(bytes);
        DigestSource digest(in);
        const std::atomic<bool> cancel {true};
        const auto id = digest.contentId(&cancel);
        REQUIRE_FALSE(id.ok());
        CHECK(id.error().message == Decoder::kCancelled);
        CHECK(in.total == 0);
    }
    const auto wav = libtest::encode({}, noise(100000, 1));
    DecodeOptions options;
    options.wantFileId = true;
    DecodeReport report;
    CountingSource pulledOut(wav, 100000);
    CHECK_FALSE(Decoder::decode(pulledOut, kRate, report, options).ok());
    CHECK(report.fileId.empty());
}

TEST_CASE("lib.digest: a loaded sample's id and audio come from one reading of the file", "[library][digest][decoder]")
{
    std::vector<std::pair<std::string, std::vector<unsigned char>>> files;
    for (const auto encoding : {PcmEncoding::S16, PcmEncoding::S24, PcmEncoding::F32})
        for (const int channels : {1, 2, 3})
            for (const double rate : {kRate, 48000.0})
                files.emplace_back("wav", libtest::encode({C::Wav, encoding, false, channels, rate, 10, 9000}, noise(60001, channels)));
    files.emplace_back("aiff", libtest::encode({C::Aiff, PcmEncoding::S24, false, 2, kRate, 10, 9000}, noise(60001, 2)));
    files.emplace_back("flac", std::vector<unsigned char>(std::begin(compressed_test::flac), std::end(compressed_test::flac)));
    files.emplace_back("mp3", std::vector<unsigned char>(std::begin(compressed_test::mp3), std::end(compressed_test::mp3)));
    auto cut = files.front().second;
    cut.resize(cut.size() / 2); // its header says more than there is
    files.emplace_back("cut", std::move(cut));
    auto tail = files.front().second;
    const auto more = bytesOf(5000, 9);
    tail.insert(tail.end(), more.begin(), more.end());
    files.emplace_back("tail", std::move(tail));
    // Something long before the audio, as a cover picture is.
    const std::vector<unsigned char> picture(700000, 0);
    auto front = files.front().second;
    const std::vector<unsigned char> junk {'J', 'U', 'N', 'K', 0x60, 0xae, 0x0a, 0}; // 700,000 bytes
    front.insert(front.begin() + 12, picture.begin(), picture.end());
    front.insert(front.begin() + 12, junk.begin(), junk.end());
    files.emplace_back("wav with a picture", std::move(front));
    std::vector<unsigned char> flac(std::begin(compressed_test::flac), std::end(compressed_test::flac));
    const std::vector<unsigned char> padding {static_cast<unsigned char>(0x01 | (flac[4] & 0x80)), 0x0a, 0xae, 0x60};
    flac[4] &= 0x7f; // STREAMINFO is not the last block now
    flac.insert(flac.begin() + 42, picture.begin(), picture.end());
    flac.insert(flac.begin() + 42, padding.begin(), padding.end());
    files.emplace_back("flac with a picture", std::move(flac));
    for (std::size_t k = 0; k < files.size(); ++k)
    {
        const auto& bytes = files[k].second;
        INFO(files[k].first << " " << k);
        DecodeOptions plain, with;
        with.wantFileId = true;
        DecodeReport one, two;
        CountingSource alone(bytes), both(bytes);
        const auto a = Decoder::decode(alone, kRate, one, plain), b = Decoder::decode(both, kRate, two, with);
        REQUIRE(a.ok());
        REQUIRE(b.ok());
        CHECK(one.fileId.empty());
        CHECK(two.fileId == idOf(bytes));
        CHECK(one.notes == two.notes);
        CHECK(one.truncated == two.truncated);
        const auto &x = *a.value().buffer, &y = *b.value().buffer;
        REQUIRE(x.frames == y.frames);
        REQUIRE(x.format == y.format);
        CHECK(x.contentId == y.contentId);
        for (int c = 0; c < x.channels; ++c)
            CHECK(std::memcmp(x.data[c], y.data[c], static_cast<std::size_t>(x.frames) * dsp::bytesPerSample(x.format)) == 0);
        CHECK(both.total <= std::max<std::uint64_t>(alone.total, bytes.size()) + 16384);
    }
}

TEST_CASE("lib.digest: a long sample's audio, id and waveform come from one reading of the file", "[library][digest][long]")
{
    Fixture f;
    struct Case
    {
        libtest::Spec spec;
        bool copied, elsewhere = false;
    };
    const std::vector<Case> cases {
        {{C::Wav, PcmEncoding::S16, false, 1, kRate}, false},
        {{C::Wav, PcmEncoding::S16, false, 2, kRate, 100, 9000}, false},
        {{C::Wav, PcmEncoding::S24, false, 1, kRate}, false},
        {{C::WavExtensible, PcmEncoding::S24, false, 2, kRate}, false},
        {{C::Wav, PcmEncoding::F32, false, 1, kRate}, false},
        {{C::Wav, PcmEncoding::F32, false, 2, kRate}, false},
        {{C::Wav, PcmEncoding::S16, false, 2, kRate}, true, true},
        {{C::Wav, PcmEncoding::U8, false, 2, kRate}, true},
        {{C::Wav, PcmEncoding::S16, false, 4, kRate}, true},
        {{C::Wav, PcmEncoding::S24, false, 1, 96000}, true},
        {{C::Wav, PcmEncoding::S16, false, 2, 48000}, true},
        {{C::Aiff, PcmEncoding::S24, false, 2, kRate}, true},
    };
    for (std::size_t k = 0; k < cases.size(); ++k)
    {
        INFO("case " << k);
        const auto& [spec, copied, elsewhere] = cases[k];
        f.longSamples.setOwnFolders({elsewhere ? fs::path("/proc") : f.tmp.dir()});
        const auto file = f.tmp.dir() / ("take" + std::to_string(k));
        REQUIRE(libtest::writeFile(file, libtest::encode(spec, noise(700001, spec.channels, static_cast<unsigned>(k)))));
        const auto size = static_cast<std::int64_t>(fs::file_size(file));
        DecodeOptions options;
        options.wantFileId = true;
        DecodeReport report;
        const auto before = readSoFar();
        const auto played = f.longSamples.open(file, kRate, report, options);
        const auto taken = readSoFar() - before;
        REQUIRE((played && played->ok()));
        const auto& audio = played->value();
        CHECK(audio.buffer->streamed());
        if (before >= 0)
        {
            CHECK(taken >= size);
            CHECK(taken < size + size / 20 + 65536); // the headers again, and this test's own look
        }
        CHECK(report.fileId == contentIdOfFile(file).value());
        REQUIRE(audio.overview);
        checkSame(*audio.overview, Overview::build(*audio.buffer));
        checkAsBefore(*audio.buffer);
        for (int c = 0; c < audio.buffer->channels; ++c)
            checkAsBefore(*audio.buffer, c);

        // Without being asked for it there is no id, and a copy is found again: the id is then read from the file itself.
        DecodeReport plain, second;
        CHECK(f.longSamples.open(file, kRate, plain, {})->ok());
        CHECK(plain.fileId.empty());
        const auto again = f.longSamples.open(file, kRate, second, options);
        REQUIRE((again && again->ok()));
        CHECK(second.fileId == report.fileId);
        CHECK((again->value().overview == nullptr) == copied);
        CHECK(again->value().buffer->contentId == audio.buffer->contentId);
    }
}

TEST_CASE("lib.digest: a float file that needs a copy after all still gets its id and waveform", "[library][digest][long]")
{
    Fixture f;
    auto planar = noise(300000, 2);
    planar[1][299000] = 40.0f; // found when nearly all of it has been read
    const auto file = f.tmp.dir() / "wild.wav";
    REQUIRE(libtest::writeFile(file, libtest::encode({C::Wav, PcmEncoding::F32, false, 2, kRate}, planar)));
    DecodeOptions options;
    options.wantFileId = true;
    DecodeReport report;
    const auto played = f.longSamples.open(file, kRate, report, options);
    REQUIRE((played && played->ok()));
    CHECK(report.fileId == contentIdOfFile(file).value());
    REQUIRE(played->value().overview);
    checkSame(*played->value().overview, Overview::build(*played->value().buffer));
}

TEST_CASE("lib.digest: a file replaced while it is read leaves no copy that passes for the new one", "[library][digest][long]")
{
    Fixture f;
    const auto file = f.tmp.dir() / "take.wav", other = f.tmp.dir() / "other.wav";
    const libtest::Spec spec {C::Wav, PcmEncoding::F32, false, 2, kRate};
    auto planar = noise(1500000, 2, 1);
    planar[1][1499000] = 40.0f; // so that it needs a copy, which is known only when nearly all of it has been read
    REQUIRE(libtest::writeFile(file, libtest::encode(spec, planar)));
    planar[0][5] += 0.25f; // of the same length
    REQUIRE(libtest::writeFile(other, libtest::encode(spec, planar)));
    fs::last_write_time(other, fs::last_write_time(file) + std::chrono::seconds(10));
    const auto wanted = contentIdOfFile(other).value();

    std::atomic<float> progress {0.0f};
    DecodeOptions options;
    options.wantFileId = true;
    options.progress = &progress;
    DecodeReport first, second, fresh;
    {
        const std::jthread replacing([&] {
            while (progress.load() <= 0.0f)
                std::this_thread::yield();
            fs::rename(other, file);
        });
        const auto played = f.longSamples.open(file, kRate, first, options);
        REQUIRE((played && played->ok()));
    }
    const auto again = f.longSamples.open(file, kRate, second, options);
    REQUIRE((again && again->ok()));
    CHECK(second.fileId == wanted);
    const auto loaded = Decoder::decode(file, kRate, fresh, {});
    REQUIRE(loaded.ok());
    CHECK(again->value().buffer->contentId == loaded.value().buffer->contentId);
}

TEST_CASE("lib.digest: a long file that breaks off while it is read says so", "[library][digest][long]")
{
    for (const bool copied : {false, true})
    {
        INFO((copied ? "copied" : "as it is"));
        Fixture f;
        f.longSamples.setOwnFolders({copied ? fs::path("/proc") : f.tmp.dir()});
        const auto file = f.tmp.dir() / "take.wav";
        REQUIRE(libtest::writeFile(file, libtest::encode({C::Wav, PcmEncoding::F32, false, 2, kRate}, noise(1500000, 2))));
        std::atomic<float> progress {0.0f};
        DecodeOptions options;
        options.wantFileId = true;
        options.progress = &progress;
        DecodeReport report;
        std::optional<base::Result<DecodedAudio>> played;
        {
            const std::jthread cutting([&] {
                while (progress.load() <= 0.0f)
                    std::this_thread::yield();
                fs::resize_file(file, 100000);
            });
            played = f.longSamples.open(file, kRate, report, options);
        }
        REQUIRE(played); // not left to be loaded into memory, which could call it too large
        if (played->ok()) // it was read faster than it was cut
            continue;
        CHECK(played->error().message == kCannotRead);
        CHECK(report.fileId.empty());
        std::error_code none; // the folder is made with the first copy
        for (const auto& entry : fs::directory_iterator(f.config().cache, none))
            FAIL_CHECK("a copy was left: " << entry.path().filename().string());
    }
}

TEST_CASE("lib.digest: a cancelled long sample stops, id or not", "[library][digest][long]")
{
    Fixture f;
    const auto file = f.tmp.dir() / "long.wav";
    REQUIRE(libtest::writeFile(file, libtest::encode({}, noise(400000, 1))));
    const std::atomic<bool> cancel {true};
    DecodeOptions options;
    options.cancel = &cancel;
    options.wantFileId = true;
    DecodeReport report;
    const auto played = f.longSamples.open(file, kRate, report, options);
    REQUIRE(played);
    REQUIRE_FALSE(played->ok());
    CHECK(played->error().message == Decoder::kCancelled);
}

TEST_CASE("lib.overview: the waveform does not depend on the pieces its frames come in", "[library][overview]")
{
    std::mt19937 rng(21);
    for (const auto format : {dsp::SampleFormat::FileInt16, dsp::SampleFormat::FileInt24, dsp::SampleFormat::FileFloat32})
        for (const int channels : {1, 2})
            for (const std::int64_t frames : {1, 63, 64, 65, 4096, 100003})
            {
                INFO(static_cast<int>(format) << ", " << channels << " channels, " << frames << " frames");
                const auto frameBytes = dsp::bytesPerSample(format) * static_cast<std::size_t>(channels);
                std::vector<unsigned char> bytes;
                if (format == dsp::SampleFormat::FileFloat32)
                {
                    bytes.resize(static_cast<std::size_t>(frames) * frameBytes);
                    const auto values = noise(frames * channels, 1).front();
                    std::memcpy(bytes.data(), values.data(), bytes.size());
                }
                else
                    bytes = bytesOf(static_cast<std::size_t>(frames) * frameBytes, 77);
                OverviewBuilder whole(frames, channels, format), pieces(frames, channels, format);
                whole.add(bytes.data(), frames);
                std::vector<unsigned char> piece;
                for (std::int64_t at = 0; at < frames;)
                {
                    const auto count = std::min<std::int64_t>(frames - at, 1 + rng() % 5000);
                    piece.assign(bytes.data() + static_cast<std::size_t>(at) * frameBytes,
                                 bytes.data() + static_cast<std::size_t>(at + count) * frameBytes);
                    pieces.add(piece.data(), count);
                    at += count;
                }
                pieces.add(piece.data(), 1); // more than there are: left out
                checkSame(whole.finish(), pieces.finish());
            }
    CHECK(OverviewBuilder(0, 2, dsp::SampleFormat::FileInt16).finish().levels.empty());
}

TEST_CASE("lib.overview: a loaded sample's waveform is what it was, to the last bit in 16-bit", "[library][overview]")
{
    std::mt19937 rng(22);
    for (const auto format : {dsp::SampleFormat::Float32, dsp::SampleFormat::Int16, dsp::SampleFormat::Int24})
        for (const int channels : {1, 2})
            for (const std::int64_t frames : {1, 64, 1000, 50021})
            {
                INFO(static_cast<int>(format) << ", " << channels << " channels, " << frames << " frames");
                const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(
                    dsp::allocateSampleBuffer(frames, channels, kRate, format));
                REQUIRE(b);
                for (int c = 0; c < channels; ++c)
                    for (std::int64_t i = 0; i < frames; ++i)
                    {
                        const auto value = static_cast<std::int32_t>(rng());
                        if (format == dsp::SampleFormat::Float32)
                            dsp::writableChannel(b.get(), c)[i] = static_cast<float>(value) / 2147483648.0f;
                        else if (format == dsp::SampleFormat::Int16) // both ends of the range too
                            dsp::writableInt16(b.get(), c)[i] = i % 500 == 3 ? std::int16_t {-32768} : static_cast<std::int16_t>(value);
                        else
                            for (std::size_t n = 0; n < 3; ++n)
                                dsp::writableInt24(b.get(), c)[i].b[n] =
                                    i % 500 == 3 ? (n == 2 ? 0x80 : 0) : static_cast<std::uint8_t>(value >> (8 * n));
                    }
                checkAsBefore(*b);
                for (int c = 0; c < channels; ++c)
                    checkAsBefore(*b, c);
            }
}
