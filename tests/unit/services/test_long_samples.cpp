// Samples too long to load (services/library/LongSamples.h, SampleStreamer.h): which files play as they are and which from
// a copy, that both give the loaded sample's floats and content id, the copies' folder, and the thread that reads ahead.
#include "LibraryTestAudio.h"

#include "base/os/PagedFile.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "services/library/LongSamples.h"
#include "services/library/Resampler.h"
#include "services/library/SamplePool.h"
#include "services/library/SampleStreamer.h"
#include "services/library/Workers.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace services::library;
using libtest::PcmEncoding;
namespace fs = std::filesystem;

namespace
{
constexpr double kRate = 44100;
constexpr auto kChunk = dsp::SampleStream::kChunkBytes;

std::vector<std::vector<float>> noise(std::int64_t frames, int channels, unsigned seed = 3)
{
    std::mt19937 rng(seed);
    std::vector<std::vector<float>> out(static_cast<std::size_t>(channels));
    for (std::size_t c = 0; c < out.size(); ++c)
        for (std::int64_t i = 0; i < frames; ++i)
            out[c].push_back(static_cast<float>(0.5 * std::sin(0.021 * static_cast<double>(i) + static_cast<double>(c)) +
                                                0.3 * (static_cast<double>(rng() % 20001) / 10000.0 - 1.0)));
    return out;
}

fs::path write(const fs::path& file, const libtest::Spec& spec, const std::vector<std::vector<float>>& planar)
{
    REQUIRE(libtest::writeFile(file, libtest::encode(spec, planar)));
    return file;
}

SampleStreamer::Config byHand(std::uint64_t mostOpen = SampleStreamer::defaultMostOpen())
{
    SampleStreamer::Config c;
    c.thread = false;
    c.mostOpen = mostOpen;
    return c;
}

struct Fixture
{
    explicit Fixture(std::function<void(LongSamples::Config&)> change = {},
                     std::uint64_t mostOpen = SampleStreamer::defaultMostOpen())
        : streamer(base::threads::ThreadMap {}, byHand(mostOpen)), longSamples(streamer, config(change))
    {
        longSamples.setOwnFolders({tmp.dir()});
    }
    LongSamples::Config config(const std::function<void(LongSamples::Config&)>& change) const
    {
        LongSamples::Config c;
        c.loadSeconds = 0.25;
        c.cache = tmp.dir() / "Copies";
        c.keepFree = 0;
        if (change)
            change(c);
        return c;
    }
    std::vector<fs::path> copies() const
    {
        std::vector<fs::path> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(tmp.dir() / "Copies", ec))
            out.push_back(e.path());
        return out;
    }
    libtest::TempDir tmp {"long"};
    SampleStreamer streamer;
    LongSamples longSamples;
};

// The sample as it is loaded and as it plays from the drive: the same floats, length, loop and id.
void checkAsLoaded(const fs::path& file, const DecodedAudio& streamed)
{
    DecodeReport report;
    auto loaded = Decoder::decode(file, kRate, report);
    REQUIRE(loaded.ok());
    const auto &a = *streamed.buffer, &b = *loaded.value().buffer;
    CHECK(a.streamed());
    REQUIRE(a.frames == b.frames);
    REQUIRE(a.channels == b.channels);
    CHECK(a.sampleRate == b.sampleRate);
    CHECK(a.contentId == b.contentId);
    CHECK(streamed.loopStart == loaded.value().loopStart);
    CHECK(streamed.loopEnd == loaded.value().loopEnd);
    std::vector<float> x(static_cast<std::size_t>(a.frames)), y(x.size());
    for (int c = 0; c < a.channels; ++c)
    {
        dsp::readFrames(a, c, 0, static_cast<int>(a.frames), x.data());
        dsp::readFrames(b, c, 0, static_cast<int>(b.frames), y.data());
        CHECK(std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
    }
}
} // namespace

TEST_CASE("lib.long: a WAV at the engine's rate plays as it is, any other file from a copy", "[library][long]")
{
    struct Case
    {
        libtest::Spec spec;
        bool copied;
    };
    using C = libtest::Container;
    const std::vector<Case> cases {
        {{C::Wav, PcmEncoding::S16, false, 1, kRate}, false},
        {{C::Wav, PcmEncoding::S16, false, 2, kRate, 100, 9000}, false},
        {{C::Wav, PcmEncoding::S24, false, 1, kRate}, false},
        {{C::WavExtensible, PcmEncoding::S24, false, 2, kRate}, false},
        {{C::Wav, PcmEncoding::F32, false, 2, kRate}, false},
        {{C::Wav, PcmEncoding::U8, false, 2, kRate}, true},
        {{C::Wav, PcmEncoding::S32, false, 1, kRate}, true},
        {{C::Wav, PcmEncoding::S16, false, 4, kRate}, true},
        {{C::Wav, PcmEncoding::S16, false, 2, 48000, 100, 9000}, true},
        {{C::Wav, PcmEncoding::S24, false, 1, 96000}, true},
        {{C::Wav, PcmEncoding::F32, false, 2, 22050}, true},
        {{C::Wav, PcmEncoding::S16, false, 1, 44101.5}, true},
        {{C::Aiff, PcmEncoding::S16, false, 2, kRate}, true},
        {{C::Aiff, PcmEncoding::S24, false, 1, kRate}, true},
    };
    Fixture f;
    for (std::size_t k = 0; k < cases.size(); ++k)
    {
        INFO("case " << k);
        const auto& spec = cases[k].spec;
        const auto before = f.copies().size();
        const auto file = write(f.tmp.dir() / ("take" + std::to_string(k)), spec, noise(41003, spec.channels));
        DecodeReport report;
        std::atomic<float> progress {0};
        DecodeOptions options;
        options.progress = &progress;
        const auto played = f.longSamples.open(file, kRate, report, options);
        REQUIRE(played);
        REQUIRE(played->ok());
        checkAsLoaded(file, played->value());
        CHECK(f.copies().size() == before + (cases[k].copied ? 1 : 0));
        CHECK(progress.load() == 1.0f);
        CHECK(report.resampled == (std::abs(spec.rate - kRate) > 0.001));
        CHECK(report.mixedDown == (spec.channels > 2));
    }
}

TEST_CASE("lib.long: what does not need it is loaded as before", "[library][long]")
{
    Fixture f;
    DecodeReport report;
    const auto shortOne = write(f.tmp.dir() / "short.wav", {}, noise(11025, 1)); // exactly the limit
    CHECK_FALSE(f.longSamples.open(shortOne, kRate, report, {}));
    const auto longOne = write(f.tmp.dir() / "long.wav", {}, noise(11026, 1));
    CHECK(f.longSamples.open(longOne, kRate, report, {}));
    DecodeOptions preview;
    preview.maxSeconds = 30;
    CHECK_FALSE(f.longSamples.open(longOne, kRate, report, preview));
    CHECK_FALSE(f.longSamples.open(f.tmp.dir() / "missing.wav", kRate, report, {}));
    REQUIRE(libtest::writeFile(f.tmp.dir() / "text.wav", std::vector<unsigned char>(100000, 'x')));
    CHECK_FALSE(f.longSamples.open(f.tmp.dir() / "text.wav", kRate, report, {}));
}

TEST_CASE("lib.long: a float file with values that loading changes plays from a copy", "[library][long]")
{
    Fixture f;
    auto planar = noise(30000, 2);
    planar[0][20000] = std::numeric_limits<float>::quiet_NaN();
    planar[1][123] = 40.0f;
    libtest::Spec spec;
    spec.encoding = PcmEncoding::F32;
    spec.channels = 2;
    const auto file = write(f.tmp.dir() / "wild.wav", spec, planar);
    DecodeReport report;
    const auto played = f.longSamples.open(file, kRate, report, {});
    REQUIRE((played && played->ok()));
    checkAsLoaded(file, played->value());
    CHECK(f.copies().size() == 1);
}

TEST_CASE("lib.long: a file on a stick that can be taken out plays from a copy, found again the next time", "[library][long]")
{
    Fixture f;
    f.longSamples.setOwnFolders({"/proc"}); // another drive
    const auto file = write(f.tmp.dir() / "stick.wav", {}, noise(30000, 1));
    DecodeReport report;
    std::uint64_t id = 0;
    {
        const auto played = f.longSamples.open(file, kRate, report, {});
        REQUIRE((played && played->ok()));
        checkAsLoaded(file, played->value());
        id = played->value().buffer->contentId;
    }
    REQUIRE(f.copies().size() == 1);
    const auto copy = f.copies().front();
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(48);
    fs::last_write_time(copy, old);
    {
        const auto again = f.longSamples.open(file, kRate, report, {});
        REQUIRE((again && again->ok()));
        CHECK(again->value().buffer->contentId == id);
        checkAsLoaded(file, again->value());
    }
    CHECK(f.copies() == std::vector {copy});
    CHECK((fs::last_write_time(copy) > old)); // used now
    // Another recording under the same name is another copy.
    write(file, {}, noise(30000, 1, 77));
    fs::last_write_time(file, fs::file_time_type::clock::now() + std::chrono::seconds(10));
    const auto changed = f.longSamples.open(file, kRate, report, {});
    REQUIRE((changed && changed->ok()));
    checkAsLoaded(file, changed->value());
    CHECK(f.copies().size() == 2);
}

TEST_CASE("lib.long: a stick pulled out while a sample is copied leaves no copy with its end silent", "[library][long]")
{
    Fixture f;
    f.longSamples.setOwnFolders({"/proc"}); // another drive
    libtest::Spec spec;
    spec.rate = GENERATE(44100.0, 48000.0);
    const std::vector<std::vector<float>> planar {libtest::sine(3000000, 100, 44100)};
    DecodeReport report;
    std::uint64_t whole = 0;
    {
        const auto played = f.longSamples.open(write(f.tmp.dir() / "stays.wav", spec, planar), kRate, report, {});
        REQUIRE((played && played->ok()));
        whole = played->value().buffer->contentId;
    }
    REQUIRE(f.copies().size() == 1);
    const auto file = write(f.tmp.dir() / "pulled.wav", spec, planar);
    std::atomic<float> progress {0};
    DecodeOptions options;
    options.progress = &progress;
    std::thread pull([&] {
        while (progress.load() == 0)
            std::this_thread::yield();
        fs::resize_file(file, 1000000);
    });
    const auto played = f.longSamples.open(file, kRate, report, options);
    pull.join();
    CAPTURE(progress.load(), report.truncated);
    if (played) // it was read whole before the pull
    {
        REQUIRE(played->ok());
        CHECK(played->value().buffer->contentId == whole);
    }
    CHECK(f.copies().size() == (played ? 2u : 1u));
}

TEST_CASE("lib.long: the copies stay within their budget; one that plays is never removed", "[library][long]")
{
    // Room for two copies of 60,000 bytes and their headers.
    Fixture f([](LongSamples::Config& c) { c.cacheBytes = 130000; });
    f.longSamples.setOwnFolders({"/proc"});
    DecodeReport report;
    std::vector<fs::path> files;
    for (int i = 0; i < 4; ++i)
        files.push_back(write(f.tmp.dir() / ("s" + std::to_string(i) + ".wav"), {}, noise(30000, 1, static_cast<unsigned>(i))));
    const auto open = [&](int i) { return f.longSamples.open(files[static_cast<std::size_t>(i)], kRate, report, {}); };
    const auto age = [&](int hours) { // every copy so far, so that the next one is the newest
        for (const auto& c : f.copies())
            fs::last_write_time(c, fs::last_write_time(c) - std::chrono::hours(hours));
    };
    auto first = open(0);
    REQUIRE((first && first->ok()));
    age(1);
    REQUIRE(open(1)); // not kept: its copy is free at once
    age(1);
    REQUIRE(f.copies().size() == 2);
    auto third = open(2); // takes the second one's place, although the first is older
    REQUIRE((third && third->ok()));
    CHECK(f.copies().size() == 2);
    checkAsLoaded(files[0], first->value());
    checkAsLoaded(files[2], third->value());
    CHECK_FALSE(open(3)); // both play: this one is loaded
    CHECK(f.copies().size() == 2);
    first.reset();
    CHECK(open(3));
    checkAsLoaded(files[2], third->value());

    Fixture full([](LongSamples::Config& c) { c.keepFree = std::numeric_limits<std::uint64_t>::max() / 2; });
    full.longSamples.setOwnFolders({"/proc"});
    CHECK_FALSE(full.longSamples.open(files[0], kRate, report, {})); // the drive keeps its reserve
    CHECK(full.copies().empty());
    Fixture none([](LongSamples::Config& c) { c.cache.clear(); });
    none.longSamples.setOwnFolders({"/proc"});
    CHECK_FALSE(none.longSamples.open(files[0], kRate, report, {}));
}

TEST_CASE("lib.long: a cancelled load stops and leaves no copy", "[library][long]")
{
    Fixture f;
    libtest::Spec spec;
    spec.rate = 48000;
    DecodeReport report;
    const std::atomic<bool> cancel {true};
    DecodeOptions options;
    options.cancel = &cancel;
    for (const double rate : {48000.0, kRate})
    {
        spec.rate = rate;
        const auto file = write(f.tmp.dir() / "x.wav", spec, noise(30000, 1));
        const auto played = f.longSamples.open(file, kRate, report, options);
        REQUIRE(played);
        CHECK_FALSE(played->ok());
        CHECK(played->error().message == Decoder::kCancelled);
        CHECK(f.copies().empty());
    }
}

namespace
{
// Long samples of 100000 frames, 200058 bytes each, and a pool that takes them: at most `open` bytes of them together.
struct PoolOfLong
{
    explicit PoolOfLong(std::uint64_t open, std::int64_t cacheOpen = 1 << 30)
        : fixture([](LongSamples::Config& c) { c.loadSeconds = 1; }, open), pool(workers, config(cacheOpen))
    {
    }
    SamplePool::Config config(std::int64_t cacheOpen)
    {
        SamplePool::Config c;
        c.longSamples = &fixture.longSamples;
        c.cacheOpenBytes = cacheOpen;
        return c;
    }
    fs::path file(int n, double rate = kRate)
    {
        libtest::Spec spec;
        spec.rate = rate;
        return write(fixture.tmp.dir() / (std::to_string(n) + ".wav"), spec, noise(100000, 1, static_cast<unsigned>(n)));
    }
    struct Load
    {
        SampleHandle sample;
        bool done = false;
        std::string error;
    };
    std::shared_ptr<Load> load(const fs::path& path)
    {
        auto got = std::make_shared<Load>();
        ids.push_back(pool.request({path, kRate}, [got](base::Result<SampleHandle> r, const LoadInfo&) {
            got->done = true;
            if (r.ok())
                got->sample = r.value();
            else
                got->error = r.error().message;
        }));
        return got;
    }
    void frames(int n = 1)
    {
        for (int i = 0; i < n; ++i)
        {
            workers.drain();
            (void) pool.collect();
        }
        workers.drain();
    }
    static std::uint64_t open() { return base::os::PagedFile::openBytes(); }

    Fixture fixture;
    Workers workers {1};
    SamplePool pool;
    std::vector<SamplePool::RequestId> ids;
};
constexpr std::uint64_t kLongFile = 200058;
} // namespace

TEST_CASE("lib.long: an unused long sample is closed when another one needs its room", "[library][long][pool][open]")
{
    PoolOfLong f(2 * kLongFile + 1000);
    auto a = f.load(f.file(1)), b = f.load(f.file(2));
    f.frames();
    REQUIRE((a->sample && b->sample));
    CHECK(PoolOfLong::open() == 2 * kLongFile);
    a->sample.reset(); // kept for a while, like any sample
    f.frames();
    CHECK(f.pool.bufferCount() == 2);
    auto c = f.load(f.file(3));
    f.frames(3);
    REQUIRE(c->sample);
    CHECK(c->sample->streamed());
    CHECK(f.pool.bufferCount() == 2);
    CHECK(PoolOfLong::open() == 2 * kLongFile);
}

TEST_CASE("lib.long: past the most that may be open a long sample waits for one to close, then loads into memory",
          "[library][long][pool][open]")
{
    constexpr auto kMost = 3 * kLongFile - 1000; // room for two, or for one and a copy, which has finer values
    PoolOfLong f(kMost);
    auto a = f.load(f.file(1)), b = f.load(f.file(2));
    f.frames();
    REQUIRE((a->sample && b->sample));
    const bool copied = GENERATE(false, true); // one that needs a copy: none is made for nothing
    auto c = f.load(f.file(3, copied ? 48000 : kRate));
    f.frames(10);
    CHECK_FALSE(c->done);
    CHECK(f.pool.pendingCount() == 1);
    CHECK(f.fixture.copies().empty());
    SECTION("one closes: it plays from the drive")
    {
        b->sample.reset(); // as when a project replaces another one
        f.frames(3);
        REQUIRE(c->sample);
        CHECK(c->sample->streamed());
        CHECK(PoolOfLong::open() <= kMost);
    }
    SECTION("none does: into memory")
    {
        f.frames(100);
        REQUIRE(c->sample);
        CHECK_FALSE(c->sample->streamed());
        CHECK(c->sample->frames > 90000);
        CHECK(f.fixture.copies().empty());
        CHECK(PoolOfLong::open() == 2 * kLongFile);
    }
    SECTION("nobody waits for it any more")
    {
        f.pool.cancel(f.ids.back());
        CHECK(c->error == Decoder::kCancelled);
        f.frames(100);
        CHECK(f.pool.pendingCount() == 0);
        CHECK(f.pool.bufferCount() == 2); // nor is it loaded for nobody
    }
    SECTION("cancelled, then asked for again")
    {
        f.pool.cancel(f.ids.back());
        auto again = f.load(f.fixture.tmp.dir() / "3.wav");
        f.frames(100);
        REQUIRE(again->sample);
        CHECK_FALSE(again->sample->streamed());
        CHECK(f.pool.pendingCount() == 0);
    }
    CHECK(f.pool.pendingCount() == 0);
}

TEST_CASE("lib.long: any number of long samples one after another keeps few of them open", "[library][long][pool][open]")
{
    PoolOfLong f(1ull << 40, 3 * static_cast<std::int64_t>(kLongFile));
    std::uint64_t most = 0;
    for (int i = 0; i < 12; ++i)
    {
        auto one = f.load(f.file(i));
        f.frames();
        REQUIRE(one->sample);
        CHECK(one->sample->streamed());
        most = std::max(most, PoolOfLong::open());
        one->sample.reset();
        f.frames();
    }
    CHECK(most == 4 * kLongFile); // three unused ones and the new one
    CHECK(PoolOfLong::open() == 3 * kLongFile);
    // Those are the last ones used, and they come back without being read again.
    auto last = f.load(f.fixture.tmp.dir() / "11.wav");
    f.frames();
    CHECK(last->sample);
    CHECK(f.pool.bufferCount() == 3);
}

TEST_CASE("lib.long: the picture of a sample that plays from the drive has a largest size", "[library][long][pool]")
{
    // Ten minutes in mono, nearly all of it a hole in the file.
    constexpr std::int64_t kFrames = 600 * 44100;
    libtest::TempDir tmp {"picture"};
    const auto file = tmp.dir() / "long.raw";
    std::ofstream(file, std::ios::binary) << '\0';
    fs::resize_file(file, static_cast<std::uintmax_t>(kFrames) * 2);
    const auto put = [&](std::int64_t frame, std::int16_t value) {
        std::fstream out(file, std::ios::binary | std::ios::in | std::ios::out);
        out.seekp(frame * 2);
        out.write(reinterpret_cast<const char*>(&value), 2);
    };
    put(5000000, 16384);
    put(kFrames - 1, -32768);
    SampleStreamer streamer(base::threads::ThreadMap {}, byHand());
    auto stream = streamer.open(file, kRate * 2);
    REQUIRE(stream.ok());
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer(
        dsp::streamedSampleBuffer(stream.value(), 0, kFrames, 1, kRate, dsp::SampleFormat::FileInt16));
    REQUIRE(buffer);
    const auto picture = Overview::build(*buffer);
    REQUIRE_FALSE(picture.levels.empty());
    const auto& finest = picture.levels.front();
    CHECK(finest.framesPerBin == 4 * Overview::kFinestBin); // 413438 bins of 64 frames would be too many
    CHECK(finest.min.size() == static_cast<std::size_t>((kFrames + 255) / 256));
    CHECK(static_cast<std::int64_t>(finest.min.size()) <= Overview::kMostBins);
    CHECK(finest.max[5000000 / 256] == 0.5f);
    CHECK(finest.max[5000000 / 256 + 1] == 0.0f);
    CHECK(finest.power[5000000 / 256] == Catch::Approx(0.25 / 256));
    CHECK(finest.min.back() == -1.0f);
    CHECK(picture.levels.back().min.size() == 1);
    CHECK(picture.levels.back().max.front() == 0.5f);
    CHECK(picture.levels.back().min.front() == -1.0f);
}

TEST_CASE("lib.long: the pool takes a long sample for its tables' memory only and says so", "[library][long][pool]")
{
    Fixture f([](LongSamples::Config& c) { c.loadSeconds = 1; });
    Workers workers {1};
    SamplePool::Config config;
    config.limitBytes = 250000; // less than the long sample
    config.longSamples = &f.longSamples;
    SamplePool pool(workers, config);
    const auto load = [&](const fs::path& file) {
        SampleHandle got;
        (void) pool.request({file, kRate}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
            REQUIRE(r.ok());
            got = r.value();
        });
        workers.drain();
        return got;
    };
    const auto shortOne = load(write(f.tmp.dir() / "short.wav", {}, noise(20000, 1)));
    REQUIRE(shortOne);
    CHECK_FALSE(shortOne->streamed());
    const auto loadedBytes = pool.residentBytes();
    const auto longOne = load(write(f.tmp.dir() / "long.wav", {}, noise(400000, 1)));
    REQUIRE(longOne);
    CHECK(longOne->streamed());
    const auto picture = static_cast<std::int64_t>(pool.overview(longOne.get()).bytes());
    CHECK(picture == Catch::Approx(400000 / 4.0).epsilon(0.01)); // a quarter of a byte a frame
    CHECK(pool.residentBytes() - loadedBytes >= picture);
    CHECK(pool.residentBytes() - loadedBytes < picture + 4096);
    const auto& overview = pool.overview(longOne.get());
    REQUIRE_FALSE(overview.levels.empty());
    CHECK(overview.levels.front().min.size() == (400000 + Overview::kFinestBin - 1) / Overview::kFinestBin);

    // The pictures of the two channels, made when a screen asks for them, count as well.
    libtest::Spec spec;
    spec.channels = 2;
    const auto wide = load(write(f.tmp.dir() / "wide.wav", spec, noise(100000, 2)));
    REQUIRE((wide && wide->streamed()));
    const auto before = pool.residentBytes();
    CHECK(pool.channelOverview(wide.get(), 0) == nullptr);
    workers.drain();
    const auto *left = pool.channelOverview(wide.get(), 0), *right = pool.channelOverview(wide.get(), 1);
    REQUIRE((left != nullptr && right != nullptr));
    CHECK(pool.residentBytes() - before == static_cast<std::int64_t>(left->bytes() + right->bytes()));
}

TEST_CASE("lib.long: the reader holds what comes next, keeps the starts and lets go of the rest", "[library][long][stream]")
{
    libtest::TempDir tmp {"stream"};
    auto config = byHand();
    config.aheadSeconds = 1.0;
    config.startSeconds = 0.25;
    SampleStreamer streamer(base::threads::ThreadMap {}, config);
    libtest::Spec spec;
    spec.channels = 2;
    const auto file = write(tmp.dir() / "a.wav", spec, noise(1000000, 2)); // 4 MB, 123 chunks, 5.4 a second
    auto opened = streamer.open(file, kRate * 4);
    REQUIRE(opened.ok());
    auto stream = opened.value();
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer(
        dsp::streamedSampleBuffer(stream, 44, 1000000, 2, kRate, dsp::SampleFormat::FileInt16));
    REQUIRE(buffer);
    const auto held = [&] {
        std::vector<std::uint32_t> out;
        for (std::uint32_t c = 0; c < stream->chunks(); ++c)
            if (stream->held(c))
                out.push_back(c);
        return out;
    };
    const auto touch = [&](std::uint32_t chunk) { // as an audio thread
        base::rt::setDeadline(true);
        const bool there = stream->ready(chunk * kChunk, chunk * kChunk + 100);
        base::rt::setDeadline(false);
        return there;
    };
    CHECK_FALSE(streamer.cycle(10000)); // nothing plays: it may sleep
    CHECK(held().empty());

    // The starts: frame 0 forwards, and one played backwards from the middle.
    streamer.setStarts({{buffer.get(), 0}, {buffer.get(), 500000, true}});
    CHECK_FALSE(streamer.startsReady());
    CHECK_FALSE(streamer.cycle(10020));
    CHECK(streamer.startsReady());
    CHECK(held() == std::vector<std::uint32_t> {0, 1, 59, 60, 61});
    CHECK(streamer.heldBytes() == 5 * kChunk);

    // A note at 30: late at first, then six chunks both ways, nearest first.
    CHECK_FALSE(touch(30));
    CHECK(streamer.lateChunks() == 1);
    CHECK(streamer.cycle(10040));
    CHECK(touch(30));
    for (std::uint32_t c = 24; c <= 36; ++c)
        CHECK(stream->held(c));
    CHECK_FALSE(stream->held(23));
    CHECK_FALSE(stream->held(37));
    // It moves on; what was left behind goes after a while, the starts stay.
    for (int i = 1; i <= 100; ++i)
    {
        CHECK(touch(30 + static_cast<std::uint32_t>(i) / 10));
        CHECK(streamer.cycle(10040 + i * 185 / 10 * 10));
    }
    CHECK(streamer.lateChunks() == 1);
    CHECK_FALSE(stream->held(24));
    CHECK(stream->held(45));
    CHECK(stream->held(0));
    // Fast (three chunks a round): more ahead.
    CHECK(touch(80) == false);
    (void) touch(81), (void) touch(82), (void) touch(83);
    CHECK(streamer.cycle(30000));
    CHECK(stream->held(83 + 18));
    // Quiet again: only the starts, then it sleeps.
    std::int64_t now = 30000;
    int rounds = 0;
    while (streamer.cycle(now += 50) && ++rounds < 1000)
        ;
    CHECK(rounds < 100);
    CHECK(held() == std::vector<std::uint32_t> {0, 1, 59, 60, 61});
    // Other starts.
    streamer.setStarts({{buffer.get(), 999999}});
    while (streamer.cycle(now += 3000) && ++rounds < 2000)
        ;
    CHECK(held() == std::vector<std::uint32_t> {122});
    // The sample goes: nothing is held for it any more.
    buffer.reset();
    stream.reset();
    opened = base::Error {"gone"};
    (void) streamer.cycle(now += 50);
    CHECK(streamer.heldBytes() == 0);
}

TEST_CASE("lib.long: the starts stay within their budget, the first ones first", "[library][long][stream]")
{
    libtest::TempDir tmp {"budget"};
    auto config = byHand();
    config.startBytes = 3 * kChunk;
    SampleStreamer streamer(base::threads::ThreadMap {}, config);
    const auto file = write(tmp.dir() / "a.wav", {}, noise(500000, 1)); // 1 MB, 31 chunks
    auto stream = streamer.open(file, kRate * 2).value();
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer(
        dsp::streamedSampleBuffer(stream, 44, 500000, 1, kRate, dsp::SampleFormat::FileInt16));
    std::vector<SampleStreamer::Start> starts;
    for (std::int64_t at = 0; at < 500000; at += 100000)
        starts.push_back({buffer.get(), at + 1000});
    streamer.setStarts(starts);
    while (streamer.cycle(5000))
        ;
    CHECK(streamer.heldBytes() == 3 * kChunk);
    CHECK(stream->held(0));
    CHECK(streamer.startsReady());
}

TEST_CASE("lib.long: the reading thread keeps up with a note and stops with its owner", "[library][long][stream]")
{
    libtest::TempDir tmp {"thread"};
    const auto file = write(tmp.dir() / "a.wav", {}, noise(2000000, 1)); // 4 MB
    std::shared_ptr<dsp::SampleStream> stream;
    {
        SampleStreamer streamer {base::threads::ThreadMap {}};
        stream = streamer.open(file, kRate * 2).value();
        std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer(
            dsp::streamedSampleBuffer(stream, 44, 2000000, 1, kRate, dsp::SampleFormat::FileInt16));
        streamer.setStarts({{buffer.get(), 0}});
        const auto until = [](const std::function<bool()>& done) {
            for (int i = 0; i < 1000 && ! done(); ++i)
                base::os::sleepForNs(5'000'000);
            return done();
        };
        REQUIRE(until([&] { return streamer.startsReady(); }));
        // Eight times as fast as a note plays: a chunk each 46 ms.
        base::rt::setDeadline(true);
        for (std::uint32_t c = 0; c < 40; ++c)
        {
            const bool there = until([&] { return stream->ready(c * kChunk, (c + 1) * kChunk); });
            CHECK(there);
            base::os::sleepForNs(46'000'000);
        }
        base::rt::setDeadline(false);
        CHECK(streamer.lateChunks() <= 2); // a busy machine may hold the thread up; a note at its own speed has 8 times as long
    }
    CHECK(stream->size() > 0); // still readable without its reader
    CHECK(stream->data()[0] == std::byte {'R'});
}

TEST_CASE("lib.resampler: parts of any size give the whole output's bits", "[library][long][resampler]")
{
    const auto input = noise(20011, 1).front();
    const auto inFrames = static_cast<std::int64_t>(input.size());
    std::mt19937 rng(4);
    for (const double rate : {48000.0, 96000.0, 22050.0, 32000.0, 44101.5, 8000.0})
    {
        INFO("from " << rate);
        const Resampler r(rate, kRate);
        const auto outFrames = r.outputFrames(inFrames);
        std::vector<float> whole(static_cast<std::size_t>(outFrames)), parts(whole.size());
        r.process(input.data(), inFrames, whole.data(), outFrames);
        for (std::int64_t at = 0; at < outFrames;)
        {
            const auto count = std::min<std::int64_t>(outFrames - at, 1 + rng() % 3000);
            const auto needs = r.partNeeds(at, count, inFrames);
            const std::vector<float> piece(input.begin() + needs.first, input.begin() + needs.end); // nothing more
            r.processPart(piece.data(), needs.first, inFrames, parts.data() + at, at, count);
            at += count;
        }
        CHECK(std::memcmp(whole.data(), parts.data(), whole.size() * sizeof(float)) == 0);
    }
}
