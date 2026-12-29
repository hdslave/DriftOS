// The songs of the DECK tracks (services/decks): every format is read piece by piece as the whole-file decoder reads
// it, from any place; a feed keeps its window filled ahead of the playhead; and the streamer does it on its thread.
#include "services/decks/DeckStreamer.h"
#include "services/decks/SongCodec.h"
#include "services/decks/SongListener.h"
#include "services/decks/SongReader.h"
#include "services/decks/SongScan.h"

#include "CompressedFixtures.h"
#include "LibraryTestAudio.h"

#include "base/threads/ThreadMap.h"
#include "dsp/CueCache.h"
#include "services/library/Decoder.h"
#include "services/library/StreamScheduler.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

using namespace services;
using decks::SongFeed;
using decks::SongListener;
using decks::SongReader;
using decks::SongScan;

namespace
{
// A file in memory that can break off (a pulled stick).
class Bytes final : public library::ByteSource
{
public:
    explicit Bytes(std::vector<unsigned char> b, std::shared_ptr<std::int64_t> readable = {})
        : bytes_(std::move(b)), readable_(std::move(readable))
    {
    }
    std::int64_t size() const noexcept override { return static_cast<std::int64_t>(bytes_.size()); }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override
    {
        const auto end = readable_ != nullptr ? std::min(*readable_, size()) : size();
        if (offset < 0 || offset >= end)
            return 0;
        n = std::min(n, static_cast<std::size_t>(end - offset));
        std::memcpy(dst, bytes_.data() + offset, n);
        return n;
    }

private:
    std::vector<unsigned char> bytes_;
    std::shared_ptr<std::int64_t> readable_;
};

std::vector<float> slope(std::int64_t frames, float scale = 1.0f)
{
    std::vector<float> v;
    for (std::int64_t i = 0; i < frames; ++i)
        v.push_back(scale * static_cast<float>(i % 32000) / 32768.0f);
    return v;
}

std::vector<unsigned char> wav(std::int64_t frames, int channels = 2, double rate = 44100,
                               library::PcmEncoding encoding = library::PcmEncoding::S16,
                               libtest::Container container = libtest::Container::Wav)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    s.encoding = encoding;
    s.container = container;
    std::vector<std::vector<float>> planar;
    for (int c = 0; c < channels; ++c)
        planar.push_back(slope(frames, c == 0 ? 1.0f : -0.5f));
    return libtest::encode(s, planar);
}

std::unique_ptr<SongReader> reader(std::vector<unsigned char> bytes, std::shared_ptr<std::int64_t> readable = {})
{
    auto r = SongReader::open(std::unique_ptr<library::ByteSource>(new Bytes(std::move(bytes), std::move(readable))));
    REQUIRE(r.ok());
    return std::move(r).value();
}

template <std::size_t N>
std::vector<unsigned char> fixture(const unsigned char (&bytes)[N])
{
    return {bytes, bytes + N};
}

std::vector<std::int16_t> readAll(SongReader& song, std::int64_t from, std::int64_t piece)
{
    REQUIRE(song.seek(from));
    std::vector<std::int16_t> all, part(static_cast<std::size_t>(2 * piece));
    for (;;)
    {
        const auto n = song.read(piece, part.data());
        all.insert(all.end(), part.begin(), part.begin() + 2 * n);
        if (n < piece)
            return all;
    }
}
} // namespace

TEST_CASE("deck song: WAV and AIFF in every coding are 16-bit stereo at the file's rate", "[services][deck]")
{
    using library::PcmEncoding;
    using libtest::Container;
    struct Case
    {
        Container container;
        PcmEncoding encoding;
        int channels;
        double rate;
        int tolerance;
    };
    for (const auto& c : {Case {Container::Wav, PcmEncoding::S16, 2, 44100, 0},
                          Case {Container::Wav, PcmEncoding::S24, 2, 48000, 1},
                          Case {Container::Wav, PcmEncoding::F32, 1, 96000, 1},
                          Case {Container::Wav, PcmEncoding::U8, 1, 22050, 256},
                          Case {Container::Aiff, PcmEncoding::S16, 2, 44100, 0},
                          Case {Container::Aiff, PcmEncoding::S24, 1, 48000, 1}})
    {
        CAPTURE(static_cast<int>(c.container), static_cast<int>(c.encoding), c.channels);
        auto song = reader(wav(5000, c.channels, c.rate, c.encoding, c.container));
        CHECK(song->frames() == 5000);
        CHECK(song->sampleRate() == c.rate);
        const auto all = readAll(*song, 0, 777);
        REQUIRE(all.size() == 10000);
        CHECK(song->atEnd());
        int worst = 0;
        for (int i = 0; i < 5000; ++i)
        {
            const int left = i, right = c.channels == 1 ? i : static_cast<int>(std::lround(-0.5 * i));
            worst = std::max({worst, std::abs(all[static_cast<std::size_t>(2 * i)] - left),
                              std::abs(all[static_cast<std::size_t>(2 * i + 1)] - right)});
        }
        CHECK(worst <= c.tolerance + 1);
        const auto tail = readAll(*song, 4321, 100);
        CHECK(std::equal(tail.begin(), tail.end(), all.begin() + 2 * 4321, all.end()));
    }
}

TEST_CASE("deck song: FLAC and MP3 are what the sample decoder makes of them, from any place", "[services][deck]")
{
    constexpr double song44k = 44100; // the fixtures' rate: nothing is resampled
    for (const auto& bytes : {fixture(compressed_test::flac), fixture(compressed_test::mp3)})
    {
        library::MemorySource whole(bytes.data(), bytes.size());
        library::DecodeReport report;
        auto decoded = library::Decoder::decode(whole, song44k, report, {});
        auto song = reader(bytes);
        const auto all = readAll(*song, 0, 500);
        CHECK(static_cast<std::int64_t>(all.size()) == 2 * song->frames());
        CHECK(std::ranges::any_of(all, [](int v) { return std::abs(v) > 1000; }));
        REQUIRE(decoded.ok());
        const auto& buffer = *decoded.value().buffer;
        REQUIRE(buffer.frames == song->frames());
        int off = 0;
        for (int i = 0; i < static_cast<int>(song->frames()); ++i)
            off = std::max(off, std::abs(static_cast<int>(std::lround(dsp::sampleAt(buffer, 0, i) * 32768.0f)) -
                                         all[static_cast<std::size_t>(2 * i)]));
        CHECK(off <= 1);
        for (const std::int64_t from : {std::int64_t {1}, std::int64_t {1152}, std::int64_t {3000}})
        {
            CAPTURE(from);
            const auto tail = readAll(*song, from, 333);
            REQUIRE(tail.size() == all.size() - static_cast<std::size_t>(2 * from));
            int worst = 0;
            for (std::size_t i = 0; i < tail.size(); ++i)
                worst = std::max(worst, std::abs(tail[i] - all[i + static_cast<std::size_t>(2 * from)]));
            CHECK(worst <= 1);
        }
    }
}

TEST_CASE("deck song: listening to an MP3 hears the lower half of it, both channels as one", "[services][deck]")
{
    const auto bytes = fixture(compressed_test::mp3);
    auto song = reader(bytes);
    const auto all = readAll(*song, 0, 500);
    library::MemorySource source(bytes.data(), bytes.size());
    auto listener = decks::Mp3Listener::open(source, song->info());
    REQUIRE(listener != nullptr);
    std::vector<float> half(all.size() + 4096);
    std::int64_t n = 0;
    for (std::int64_t got = 1; got > 0 && n < static_cast<std::int64_t>(all.size()); n += got) // pieces of any length
        got = listener->read(std::int64_t {1} + n % 700, half.data() + n);
    CHECK(n >= (song->frames() + 1) / 2);

    // Against the whole decoder's sound without what is above a quarter of its rate.
    constexpr int kReach = 32;
    std::vector<double> low;
    for (int k = -kReach; k <= kReach; ++k)
    {
        const double x = std::numbers::pi * k;
        low.push_back((k == 0 ? 0.5 : std::sin(0.5 * x) / x) * (0.5 + 0.5 * std::cos(x / (kReach + 1))));
    }
    double off = 0, loud = 0;
    for (std::int64_t m = kReach; 2 * m + kReach < song->frames(); ++m)
    {
        double sum = 0;
        for (int k = -kReach; k <= kReach; ++k)
        {
            const auto at = static_cast<std::size_t>(2 * (2 * m - 1 + k));
            sum += low[static_cast<std::size_t>(k + kReach)] * (all[at] + all[at + 1]) / 65536.0;
        }
        const double d = sum - static_cast<double>(half[static_cast<std::size_t>(m)]);
        off += d * d, loud += sum * sum;
    }
    CHECK(loud > 1.0);
    CHECK(off < 0.003 * loud);
}

TEST_CASE("deck song: a FLAC or MP3 that does not say how long it is, or says far too much", "[services][deck]")
{
    // The length in a FLAC's first block: 36 bits, from the middle of byte 21 on.
    const auto flacOf = [](unsigned char high, unsigned char low) {
        auto b = fixture(compressed_test::flac);
        b[21] = static_cast<unsigned char>((b[21] & 0xf0) | high);
        std::fill(b.begin() + 22, b.begin() + 26, low);
        return b;
    };
    const auto good = reader(fixture(compressed_test::flac));
    const auto all = readAll(*good, 0, 500);
    for (const auto& bytes : {flacOf(0, 0), flacOf(15, 0xff)})
    {
        auto song = reader(bytes);
        CHECK(song->frames() == good->frames());
        for (const std::int64_t from : {std::int64_t {4000}, std::int64_t {1152}, std::int64_t {0}})
        {
            CAPTURE(from);
            const auto tail = readAll(*song, from, 700);
            CHECK(std::ranges::equal(tail, std::span(all).subspan(static_cast<std::size_t>(2 * from))));
        }
    }
    // An MP3 says it in a frame of its own, if at all.
    auto mp3 = fixture(compressed_test::mp3);
    const auto frames = reader(mp3)->frames();
    auto at = std::ranges::search(mp3, std::string_view("Xing")).begin();
    if (at == mp3.end())
        at = std::ranges::search(mp3, std::string_view("Info")).begin();
    REQUIRE(at != mp3.end());
    std::fill(at + 8, at + 12, static_cast<unsigned char>(0x7f));
    const auto counted = reader(mp3)->frames();
    CHECK(counted >= frames);
    CHECK(counted < frames + 5 * 1152);
}

TEST_CASE("deck song: damaged files break nothing", "[services][deck]")
{
    std::mt19937 random(5);
    int opened = 0;
    for (int round = 0; round < 400; ++round)
    {
        CAPTURE(round);
        auto b = round % 2 == 0 ? fixture(compressed_test::mp3) : fixture(compressed_test::flac);
        for (int k = 0; k < 1 + round % 40; ++k)
            b[random() % (round % 3 == 0 ? std::min<std::size_t>(b.size(), 200) : b.size())] = static_cast<unsigned char>(random());
        auto readable = std::make_shared<std::int64_t>(INT64_MAX);
        auto r = SongReader::open(std::unique_ptr<library::ByteSource>(new Bytes(b, readable)));
        if (! r)
            continue;
        ++opened;
        auto& song = *r.value();
        REQUIRE(song.frames() <= 8192 * static_cast<std::int64_t>(b.size() + 1));
        std::vector<std::int16_t> piece(2000);
        for (int k = 0; k < 4; ++k)
            if (song.seek(static_cast<std::int64_t>(random()) % song.frames()))
                (void) song.read(1000, piece.data());
        library::MemorySource source(b.data(), b.size());
        if (const auto listener = decks::Mp3Listener::open(source, song.info()))
        {
            std::vector<float> half(1000);
            for (std::int64_t n = 1, all = 0; n > 0 && all < 100'000; all += n)
            {
                n = listener->read(1000, half.data());
                for (std::int64_t i = 0; i < n; ++i)
                    REQUIRE(std::abs(half[static_cast<std::size_t>(i)]) <= 200.0f); // (so it is a number, too)
            }
        }
        *readable = static_cast<std::int64_t>(random() % b.size()); // the stick is pulled
        (void) song.seek(static_cast<std::int64_t>(random()) % song.frames());
        (void) song.read(1000, piece.data());
        auto gone = SongReader::openAgain(std::make_unique<Bytes>(b, readable), song.info());
        if (gone.ok() && gone.value()->seek(100))
            (void) gone.value()->read(1000, piece.data());
    }
    CHECK(opened > 200);
}

TEST_CASE("deck song: numbers that are none are silence in a file of floats", "[services][deck]")
{
    auto bytes = wav(100, 2, 44100, library::PcmEncoding::F32);
    const auto put = [&bytes](std::int64_t frame, float v) {
        std::memcpy(bytes.data() + bytes.size() - static_cast<std::size_t>(8 * (100 - frame)), &v, sizeof v);
    };
    put(10, std::numeric_limits<float>::quiet_NaN());
    put(11, std::numeric_limits<float>::infinity());
    put(12, -1e30f);
    const auto all = readAll(*reader(bytes), 0, 100);
    CHECK(all[20] == 0);
    CHECK(all[22] == 0);
    CHECK(all[24] == -32768);
    CHECK(all[26] == 13);
}

TEST_CASE("deck song: a file that is no song is refused with a reason", "[services][deck]")
{
    const auto open = [](std::vector<unsigned char> b) {
        return SongReader::open(std::unique_ptr<library::ByteSource>(new Bytes(std::move(b))));
    };
    CHECK_FALSE(open({}).ok());
    CHECK_FALSE(open(std::vector<unsigned char>(5000, 7)).ok());
    const auto empty = open(wav(0));
    REQUIRE_FALSE(empty.ok());
    CHECK_FALSE(empty.error().message.empty());
    CHECK_FALSE(open(wav(100, 2, 384000)).ok());
}

TEST_CASE("deck song: its id follows the content, not the name", "[services][deck]")
{
    const auto idOf = [](std::vector<unsigned char> b) {
        Bytes source(std::move(b));
        auto id = decks::songIdOf(source);
        REQUIRE(id.ok());
        return id.value();
    };
    const auto a = idOf(wav(200000));
    CHECK(a.starts_with("song:"));
    CHECK(a == idOf(wav(200000)));
    CHECK(a != idOf(wav(200001)));
    auto changed = wav(200000);
    changed[changed.size() / 2] ^= 1;
    CHECK(a != idOf(changed));
    CHECK(idOf(wav(10)) != idOf(wav(11)));
}

TEST_CASE("deck feed: it fills three quarters of the ring, then only what the playhead uses up", "[services][deck]")
{
    auto window = std::make_shared<dsp::SongWindow>(14); // 16,384 frames
    SongFeed feed(reader(wav(100000)), window);
    window->want(0);
    int serves = 0;
    while (feed.serve() != SongFeed::Need::Nothing)
        REQUIRE(++serves < 100);
    CHECK(window->ready());
    CHECK(window->end() == 12288);
    CHECK(feed.serve() == SongFeed::Need::Nothing);
    REQUIRE(window->hold(6000));
    CHECK(feed.serve() != SongFeed::Need::Nothing);
    CHECK(window->end() == 12288 + SongFeed::kChunkFrames);

    // Another place: the ring starts there; the song's end finishes it.
    window->want(95000);
    while (feed.serve() != SongFeed::Need::Nothing)
        REQUIRE(++serves < 100);
    CHECK(window->ready());
    CHECK(window->finished());
    CHECK_FALSE(feed.failed());
    CHECK(window->end() == 100000);
    float l[4], r[4];
    window->read(95000, 4, l, r);
    CHECK(l[0] == static_cast<float>(95000 % 32000) / 32768.0f);
    CHECK(l[3] == static_cast<float>(95003 % 32000) / 32768.0f);
}

TEST_CASE("deck feed: a file that breaks off ends the song there, and says so", "[services][deck]")
{
    auto readable = std::make_shared<std::int64_t>(INT64_MAX);
    auto window = std::make_shared<dsp::SongWindow>(20);
    auto bytes = wav(200000);
    const auto header = static_cast<std::int64_t>(bytes.size()) - 800000;
    SongFeed feed(reader(std::move(bytes), readable), window);
    *readable = header + 4 * 60000;
    window->want(0);
    for (int i = 0; i < 100; ++i)
        (void) feed.serve();
    CHECK(window->finished());
    CHECK(window->end() == 60000);
    CHECK(feed.failed());

    *readable = INT64_MAX; // the stick is back: a new request reads on
    window->want(59000);
    for (int i = 0; i < 100; ++i)
        (void) feed.serve();
    CHECK(window->end() == 200000);
    CHECK_FALSE(feed.failed());
}

TEST_CASE("deck streamer: songs are decoded on its thread, added and removed while it runs", "[services][deck][threads]")
{
    decks::DeckStreamer streamer(base::threads::ThreadMap {});
    const auto wait = [](auto&& done) {
        for (int i = 0; i < 1000; ++i)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    auto a = std::make_shared<SongFeed>(reader(wav(60000)), std::make_shared<dsp::SongWindow>(17));
    auto b = std::make_shared<SongFeed>(reader(wav(50000)), std::make_shared<dsp::SongWindow>(17));
    a->window().want(0);
    b->window().want(20000);
    streamer.add(a);
    REQUIRE(wait([&] { return a->window().ready() && a->window().finished(); }));
    streamer.add(b);
    REQUIRE(wait([&] { return b->window().ready() && b->window().finished(); }));
    CHECK(a->window().end() == 60000);
    CHECK(b->window().end() == 50000);

    streamer.remove(a.get());
    REQUIRE(wait([&] { return a.use_count() == 1; })); // the thread let go of it
    b->window().want(0);
    REQUIRE(wait([&] { return b->window().ready() && b->window().end() == 50000; }));
}

namespace
{
std::vector<std::int16_t> tone(double hz, std::int64_t frames, double amplitude = 0.5, double rate = 44100)
{
    std::vector<std::int16_t> out;
    for (std::int64_t i = 0; i < frames; ++i)
    {
        const auto v = static_cast<std::int16_t>(
            std::lround(32767.0 * amplitude * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / rate)));
        out.push_back(v);
        out.push_back(v);
    }
    return out;
}
dsp::SongPeaks::Bands bandsOf(std::uint32_t word)
{
    REQUIRE((word & dsp::SongPeaks::kKnown) != 0);
    return {static_cast<std::uint8_t>(word), static_cast<std::uint8_t>(word >> 8), static_cast<std::uint8_t>(word >> 16)};
}
std::uint32_t column(const dsp::SongPeaks& p, std::int64_t i) { return p.columns()[i].load(); }
} // namespace

TEST_CASE("deck picture: lows, mids and highs are told apart, and the whole song is there once more", "[services][deck]")
{
    constexpr std::int64_t kFrames = 44100;
    const auto wide = SongScan::framesPerColumn(kFrames, 44100);
    CHECK(44100.0 / static_cast<double>(wide) == Catch::Approx(120).epsilon(0.01));
    struct Case
    {
        double hz;
        int loudest; // 0 low, 1 mid, 2 high
    };
    for (const auto& c : {Case {55, 0}, Case {800, 1}, Case {8000, 2}})
    {
        CAPTURE(c.hz);
        dsp::SongPeaks peaks(kFrames, wide);
        SongScan scan(peaks, 44100);
        const auto song = tone(c.hz, kFrames);
        scan.take(0, song.data(), kFrames);
        CHECK(peaks.known() == kFrames / wide);
        scan.finish(); // the last column is shorter
        CHECK(peaks.known() == peaks.count());
        const auto check = [&](std::uint32_t word) {
            const auto b = bandsOf(word);
            const int v[] = {b.low, b.mid, b.high};
            CHECK(v[c.loudest] > 75);
            CHECK(v[c.loudest] <= 130); // half of full scale, and a little that the filters add
            for (int i = 0; i < 3; ++i)
                if (i != c.loudest)
                    CHECK(v[i] < v[c.loudest] * 2 / 3);
        };
        check(column(peaks, 60));
        check(peaks.overview()[dsp::SongPeaks::kOverview / 2].load());
        for (int i = 0; i < dsp::SongPeaks::kOverview; ++i)
            CHECK(peaks.overview()[i].load() != 0);
    }
}

TEST_CASE("deck picture: pieces of any length give the same columns, and a jump leaves its broken column out",
          "[services][deck]")
{
    constexpr std::int64_t kFrames = 100000;
    const auto wide = SongScan::framesPerColumn(kFrames, 48000);
    const auto song = tone(300, kFrames, 0.9, 48000);
    dsp::SongPeaks whole(kFrames, wide), pieces(kFrames, wide), jumped(kFrames, wide);
    SongScan(whole, 48000).take(0, song.data(), kFrames);
    SongScan scan(pieces, 48000);
    for (std::int64_t at = 0, n = 1; at < kFrames; at += n, n = std::min(n * 3 % 5003 + 1, kFrames - at))
        scan.take(at, song.data() + 2 * at, n);
    for (std::int64_t i = 0; i < whole.count(); ++i)
        REQUIRE(column(whole, i) == column(pieces, i));

    SongScan late(jumped, 48000);
    const auto from = 50 * wide + 10;
    late.take(from, song.data() + 2 * from, 10 * wide);
    CHECK(jumped.known() == 9);
    CHECK_FALSE(jumped.knows(50));
    CHECK(jumped.knows(51));
    CHECK(jumped.knows(59));
    CHECK_FALSE(jumped.knows(60));
    const auto a = bandsOf(column(jumped, 55)), b = bandsOf(column(whole, 55));
    CHECK(std::abs(a.low - b.low) <= 1);
    CHECK(std::abs(a.mid - b.mid) <= 1);
}

TEST_CASE("deck picture: samples made at half the rate give the picture of the frames they stand for", "[services][deck]")
{
    // The second one's last column has two samples, less than are worked on at a time.
    const std::int64_t kFrames = GENERATE(100001, 20 * 368 + 4);
    const auto wide = SongScan::framesPerColumn(kFrames, 44100);
    const auto song = tone(700, kFrames, 0.7, 44100);
    std::vector<float> half;
    for (std::int64_t i = 0; i < kFrames; i += 2)
    {
        const auto k = static_cast<std::size_t>(2 * i);
        const bool both = i + 1 < kFrames;
        half.push_back(static_cast<float>(song[k] + song[k + 1] + (both ? song[k + 2] + song[k + 3] : 0)) /
                       (both ? 131072.0f : 65536.0f));
    }
    dsp::SongPeaks a(kFrames, wide), b(kFrames, wide);
    SongScan frames(a, 44100), samples(b, 44100);
    frames.take(0, song.data(), kFrames);
    frames.finish();
    const auto n = static_cast<std::int64_t>(half.size());
    for (std::int64_t i = 0; i < n; i += 1024)
        samples.hear(i, half.data() + i, std::min<std::int64_t>(1024, n - i));
    samples.finish();
    CHECK(a.known() == a.count());
    REQUIRE(b.known() == b.count());
    for (std::int64_t i = 0; i + 1 < a.count(); ++i) // (the last one ends in less than a sample)
        REQUIRE(column(a, i) == column(b, i));
}

TEST_CASE("deck picture: a long song's columns are wider, so its memory stays small", "[services][deck]")
{
    const std::int64_t hours = 44100LL * 3600 * 6;
    const auto wide = SongScan::framesPerColumn(hours, 44100);
    CHECK(hours / wide < dsp::SongPeaks::kMaxColumns);
    CHECK(wide % SongScan::framesPerColumn(44100, 44100) == 0);
}

TEST_CASE("deck feed: the window's part of the picture comes first, then a second reader brings all of it",
          "[services][deck]")
{
    const auto bytes = wav(100000);
    auto window = std::make_shared<dsp::SongWindow>(14);
    auto first = reader(std::vector<unsigned char>(bytes));
    auto second = SongListener::open(std::make_unique<Bytes>(bytes), first->info());
    REQUIRE(second);
    SongFeed feed(std::move(first), window, std::move(second));
    window->want(60000);
    for (int i = 0; i < 100 && feed.serve() != SongFeed::Need::Nothing; ++i) {}
    const auto& peaks = feed.peaks();
    const auto wide = peaks.framesPerColumn();
    CHECK(peaks.knows(60000 / wide + 1));
    CHECK_FALSE(peaks.knows(0));
    CHECK(peaks.known() < peaks.count() / 4);
    int chunks = 0;
    while (feed.picture())
        REQUIRE(++chunks < 100);
    CHECK(chunks == 100000 / SongFeed::kChunkFrames);
    CHECK(peaks.known() == peaks.count());
    CHECK_FALSE(feed.picture());
}

TEST_CASE("deck feed: the picture of a file that breaks off ends there", "[services][deck]")
{
    auto readable = std::make_shared<std::int64_t>(INT64_MAX);
    auto bytes = wav(200000);
    const auto header = static_cast<std::int64_t>(bytes.size()) - 800000;
    auto first = reader(std::vector<unsigned char>(bytes));
    auto second = SongListener::open(std::make_unique<Bytes>(std::move(bytes), readable), first->info());
    REQUIRE(second);
    SongFeed feed(std::move(first), std::make_shared<dsp::SongWindow>(14), std::move(second));
    *readable = header + 4 * 60000;
    for (int i = 0; i < 100 && feed.picture(); ++i) {}
    CHECK_FALSE(feed.picture());
    CHECK(feed.peaks().knows(100));
    CHECK_FALSE(feed.peaks().knows(feed.peaks().count() - 1));
    CHECK(feed.cutOff()); // to be done again when the stick is back
    CHECK_FALSE(feed.analysed());
}

TEST_CASE("deck feed: a file shorter than it says is listened to once", "[services][deck]")
{
    // An MP3 that was not copied to its end: its first frame promises more.
    auto bytes = fixture(compressed_test::mp3);
    const auto info = reader(bytes)->info();
    bytes.resize(bytes.size() / 2);
    auto longer = info;
    longer.frames += 100000;
    auto listener = SongListener::open(std::make_unique<Bytes>(bytes), longer);
    REQUIRE(listener);
    SongFeed feed(reader(fixture(compressed_test::mp3)), std::make_shared<dsp::SongWindow>(14), std::move(listener));
    for (int i = 0; i < 100 && feed.picture(); ++i) {}
    CHECK(feed.analysed());
    CHECK_FALSE(feed.cutOff());
}

TEST_CASE("deck streamer: it brings the whole song's picture while the window stays full", "[services][deck][threads]")
{
    const auto bytes = wav(300000);
    auto first = reader(std::vector<unsigned char>(bytes));
    auto second = SongListener::open(std::make_unique<Bytes>(bytes), first->info());
    REQUIRE(second);
    auto feed = std::make_shared<SongFeed>(std::move(first), std::make_shared<dsp::SongWindow>(15), std::move(second));
    feed->window().want(0);
    decks::DeckStreamer streamer(base::threads::ThreadMap {});
    streamer.add(feed);
    for (int i = 0; i < 2000 && feed->peaks().known() < feed->peaks().count(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(feed->peaks().known() == feed->peaks().count());
    CHECK(feed->window().ready());
}

TEST_CASE("deck streamer: with the audio threads busy it goes on, only slower", "[services][deck][threads]")
{
    const auto time = [](float load) {
        const auto bytes = wav(1200000);
        auto first = reader(std::vector<unsigned char>(bytes));
        auto second = SongListener::open(std::make_unique<Bytes>(bytes), first->info());
        REQUIRE(second);
        auto feed = std::make_shared<SongFeed>(std::move(first), std::make_shared<dsp::SongWindow>(15), std::move(second));
        feed->window().want(0);
        decks::DeckStreamer streamer(base::threads::ThreadMap {});
        streamer.setAudioLoad(load);
        const auto start = std::chrono::steady_clock::now();
        streamer.add(feed);
        while (! feed->analysed() && std::chrono::steady_clock::now() - start < std::chrono::seconds(60))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(feed->analysed());
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    const double quick = time(0.2f), slow = time(0.9f);
    CAPTURE(quick, slow);
    CHECK(slow > 3 * quick);
}

TEST_CASE("deck streamer: shares StreamScheduler and urgent seeks preempt another client's prewarm",
          "[services][deck][scheduler]")
{
    struct PrewarmProbe final : library::StreamScheduler::Client
    {
        dsp::SongWindow* deckWindow = nullptr;
        bool fireUrgent = true;
        int prewarms = 0;
        bool hasUrgent() const noexcept override { return false; }
        bool serveUrgent(std::int64_t) noexcept override { return false; }
        bool serveAhead(std::int64_t) noexcept override
        {
            if (fireUrgent && deckWindow != nullptr)
            {
                fireUrgent = false;
                deckWindow->want(60000);
                return true;
            }
            return false;
        }
        bool servePrewarm(std::int64_t) noexcept override
        {
            ++prewarms;
            return false;
        }
    };

    library::StreamScheduler::Config cfg;
    cfg.thread = false;
    library::StreamScheduler scheduler(base::threads::ThreadMap {}, cfg);
    decks::DeckStreamer deckStreamer(scheduler);
    const auto bytes = wav(120000);
    auto r = reader(bytes);
    auto feed = std::make_shared<SongFeed>(std::move(r), std::make_shared<dsp::SongWindow>(15, deckStreamer.wakeWord()));
    feed->window().want(40000);
    deckStreamer.add(feed);

    PrewarmProbe probe;
    probe.deckWindow = &feed->window();
    scheduler.addClient(&probe);

    // Cycle 1: deck's initial urgent want is served in Tier 1, then probe triggers a new urgent deck seek in Tier 2,
    // which must preempt probe's Tier 3 prewarm.
    scheduler.cycle(100);
    CHECK(probe.prewarms == 0);

    // Subsequent cycles: the preempting urgent seek is answered and once the read-ahead burst settles, probe's prewarm runs.
    for (int i = 0; i < 64 && probe.prewarms == 0; ++i)
        scheduler.cycle(101 + i);
    CHECK(feed->window().ready());
    CHECK(probe.prewarms > 0);
}

TEST_CASE("song feed: prewarmCue fills CueCache via cueReader and closes reader once synced",
          "[services][deck][cuecache]")
{
    const auto bytes = wav(44100);
    auto r = reader(bytes);
    auto feed = std::make_shared<SongFeed>(std::move(r), std::make_shared<dsp::SongWindow>(14));
    std::array<std::int64_t, base::kPads> hot;
    hot.fill(-1);
    hot[0] = 20000;
    feed->setCues(1000, hot);

    int steps = 0;
    while (feed->prewarmCue())
        ++steps;
    REQUIRE(steps > 0);
    CHECK_FALSE(feed->prewarmCue()); // idempotent once all 17 slots match

    const auto& cache = *feed->sharedCueCache();
    CHECK(cache.availableFrom(1000) == dsp::CueCache::kSlotFrames - static_cast<int>(SongFeed::kCuePreTaps));
    CHECK(cache.availableFrom(20000) == dsp::CueCache::kSlotFrames - static_cast<int>(SongFeed::kCuePreTaps));

    std::array<float, 16> l {}, rv {};
    REQUIRE(cache.read(20000, 16, l.data(), rv.data()));
    // Reference slope generator in wav(): ch0 = +i/32768, ch1 = -0.5*i/32768.
    CHECK(l[0] == Catch::Approx(static_cast<float>(20000) / 32768.0f).margin(1e-4f));
    CHECK(rv[0] == Catch::Approx(-0.5f * static_cast<float>(20000) / 32768.0f).margin(1e-4f));

    // Clearing a cue empties its slot.
    hot[0] = -1;
    feed->setCues(-1, hot);
    CHECK_FALSE(feed->prewarmCue());
    CHECK(cache.availableFrom(1000) == 0);
    CHECK(cache.availableFrom(20000) == 0);
}

TEST_CASE("deck song: cueReader reuses an MP3 seek index and keeps cursors independent", "[services][deck][cuecache]")
{
    const auto bytes = fixture(compressed_test::mp3);
    auto live = reader(bytes);
    auto reference = reader(bytes);
    auto cue = live->cueReader();
    REQUIRE(cue);
    const auto liveAt = live->frames() / 4;
    const auto cueAt = live->frames() * 3 / 5;
    std::array<std::int16_t, 256> a {}, b {};
    REQUIRE(live->seek(liveAt));
    REQUIRE(cue->seek(cueAt));
    REQUIRE(live->read(128, a.data()) == 128);
    REQUIRE(reference->seek(liveAt));
    REQUIRE(reference->read(128, b.data()) == 128);
    CHECK(a == b);
    REQUIRE(cue->read(128, a.data()) == 128);
    REQUIRE(reference->seek(cueAt));
    REQUIRE(reference->read(128, b.data()) == 128);
    CHECK(a == b);

    // An unindexed reader must not build a new seek table on the refill thread.
    auto unindexed = SongReader::openAgain(std::make_unique<Bytes>(bytes), live->info());
    REQUIRE(unindexed);
    CHECK_FALSE(unindexed.value()->cueReader());
}
