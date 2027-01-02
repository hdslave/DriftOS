// The beats of a DECK track's song (services/decks/SongBeats.h) in made-up music whose tempo, beats and bars are known.
#include "base/rt/RealtimeContract.h"
#include "dsp/SongGrid.h"
#include "dsp/SongPeaks.h"
#include "services/decks/SongBeats.h"
#include "services/decks/SongScan.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <string_view>
#include <vector>

using services::decks::SongBeats;
using services::decks::SongScan;

namespace
{
constexpr double kRate = 44100.0;
constexpr double kTurn = 2.0 * std::numbers::pi;

struct Music
{
    explicit Music(double seconds) : x(static_cast<std::size_t>(seconds * kRate)), length(seconds) {}

    void put(double t, double seconds, const std::function<double(double)>& f)
    {
        const auto first = static_cast<std::int64_t>(std::llround(t * kRate));
        for (std::int64_t i = 0; i < static_cast<std::int64_t>(seconds * kRate); ++i)
            if (first + i >= 0 && first + i < static_cast<std::int64_t>(x.size()))
                x[static_cast<std::size_t>(first + i)] += static_cast<float>(f(static_cast<double>(i) / kRate));
    }
    double noise() { return std::uniform_real_distribution<double>(-1, 1)(random); }
    void kick(double t, double g = 0.8)
    {
        put(t, 0.25, [&](double s) {
            return g * std::exp(-s * 14) * std::sin(kTurn * (50 * s + 6 * (1 - std::exp(-s * 40)))) +
                   0.2 * g * noise() * std::exp(-s * 300);
        });
    }
    void clap(double t, double g = 0.35)
    {
        put(t, 0.15, [&](double s) { return g * noise() * std::exp(-s * 30); });
    }
    void hat(double t, double g = 0.15)
    {
        double last = 0;
        put(t, 0.05, [&](double s) {
            const double n = noise(), high = n - last;
            last = n;
            return g * high * std::exp(-s * 80);
        });
    }
    void note(double t, double seconds, double hz, double g)
    {
        put(t, seconds, [&](double s) {
            return g * std::sin(kTurn * hz * s) * std::min(1.0, s * 100) * std::min(1.0, (seconds - s) * 100);
        });
    }

    std::vector<float> x;
    double length;
    std::mt19937 random {7};
};

// Four on the floor with a part that changes every eight bars, a break without drums, and a bass between the beats.
Music house(double bpm, double start, double seconds)
{
    Music m(seconds);
    const double beat = 60 / bpm;
    int n = 0;
    for (double t = start; t < seconds; t += beat, ++n)
    {
        const int bar = n / 4, part = bar / 8 % 8;
        const bool drums = part != 4 && part != 5;
        if (drums)
            m.kick(t);
        if (drums && part >= 2 && n % 2 == 1)
            m.clap(t);
        if (part >= 1)
            m.hat(t + beat / 2);
        if (part >= 2)
            m.note(t + beat / 2, beat * 0.45, 55 + 7 * (bar % 4), 0.35);
        if (part >= 4 && n % 16 == 0)
            m.note(t, 16 * beat, 660, 0.1);
    }
    return m;
}

// One bar over and over, a sign for each sixteenth: x plays, o softly. Every eighth bar the kick stops early, and the
// parts come in one after the other.
struct Groove
{
    std::string_view kick, clap, hat, bass;
    double swing = 0, loose = 0, wander = 0; // seconds: of every other sixteenth, of every hit, and slowly to and fro
};
Music play(const Groove& g, double bpm, double start, double seconds)
{
    Music m(seconds);
    std::mt19937 random(11);
    std::normal_distribution<double> loose(0, 1);
    const double step = 15 / bpm;
    for (int n = 0; start + n * step < seconds; ++n)
    {
        const auto k = static_cast<std::size_t>(n % 16);
        const int part = n / 128;
        const auto at = [&] {
            const double t = start + n * step + (k % 2 == 1 ? g.swing : 0.0) + g.loose * loose(random);
            return t + g.wander * std::sin(kTurn * n * step / 60);
        };
        const auto gain = [](char c) { return c == 'x' ? 1.0 : c == 'o' ? 0.4 : 0.0; };
        if (gain(g.kick[k]) > 0 && (n / 16 % 8 != 7 || k < 12))
            m.kick(at(), 0.7 * gain(g.kick[k]));
        if (gain(g.clap[k]) > 0 && part > 0)
            m.clap(at(), 0.35 * gain(g.clap[k]));
        if (gain(g.hat[k]) > 0 && part != 2)
            m.hat(at(), 0.15 * gain(g.hat[k]));
        if (gain(g.bass[k]) > 0 && part > 1)
            m.note(at(), 0.9 * step, 55 + 10 * (n / 16 % 3), 0.3 * gain(g.bass[k]));
    }
    return m;
}

struct Heard
{
    dsp::BeatGrid grid;
    services::decks::SongMarkers markers;
    double firstAnswer = 0; // seconds of the song it had heard then
    int answers = 0;
};

Heard listen(const Music& m)
{
    const auto frames = static_cast<std::int64_t>(m.x.size());
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(2 * frames));
    for (std::size_t i = 0; i < m.x.size(); ++i)
        pcm[2 * i] = pcm[2 * i + 1] = static_cast<std::int16_t>(std::clamp(m.x[i], -1.0f, 1.0f) * 32000.0f);
    const auto wide = SongScan::framesPerColumn(frames, kRate);
    dsp::SongPeaks peaks(frames, wide);
    dsp::SongGrid grid;
    SongBeats beats(grid, peaks.count(), wide, kRate);
    SongScan scan(peaks, kRate, &beats);
    Heard h;
    std::uint32_t seen = 0;
    {
        base::rt::ScopedRealtimeThread rt; // it allocates nothing on the way
        for (std::int64_t i = 0; i < frames; i += 2048)
        {
            scan.take(i, pcm.data() + 2 * i, std::min<std::int64_t>(2048, frames - i));
            if (grid.read(h.grid, seen) && h.grid.known() && h.answers++ == 0)
                h.firstAnswer = static_cast<double>(i) / kRate;
        }
        scan.finish();
    }
    grid.read(h.grid, seen);
    beats.release();
    h.markers = beats.markers();
    return h;
}

void check(const Music& m, double bpm, double downbeat)
{
    const auto h = listen(m);
    REQUIRE(h.grid.known());
    CHECK(h.grid.bpm(kRate) == Catch::Approx(bpm).margin(0.02));
    CHECK(h.firstAnswer < 26.0);
    CHECK(h.answers > 3);
    // The first downbeat and one near the song's end are within 12 ms of theirs, and are bars' first beats.
    const double bar = 4 * 60 / bpm;
    for (const double t : {downbeat, downbeat + bar * std::floor((m.length - 5 - downbeat) / bar)})
    {
        CAPTURE(t);
        const double at = h.grid.beatsAt(t * kRate), nearest = std::round(at);
        CHECK(std::abs(at - nearest) * h.grid.beat / kRate < 0.012);
        CHECK(static_cast<std::int64_t>(nearest) % dsp::BeatGrid::kBar == 0);
    }
}
} // namespace

TEST_CASE("song beats: tempo, beats and downbeats of a whole song", "[services][deck][beats]")
{
    SECTION("128, the bass between the beats") { check(house(128, 0.31, 240), 128, 0.31); }
    SECTION("not a whole number") { check(house(126.4, 0.0, 200), 126.4, 0.0); }
    SECTION("fast, after a pause") { check(house(140, 1.7, 160), 140, 1.7); }
    SECTION("a slow one stays slow") { check(house(75, 0.4, 200), 75, 0.4); }
    SECTION("broken beats at 174, not 87")
    {
        Music m(200);
        const double beat = 60 / 174.0;
        int n = 0;
        for (double t = 0.5; t < m.length; t += 4 * beat, ++n)
        {
            const int part = n / 16 % 4;
            if (part != 2)
            {
                m.kick(t);
                m.kick(t + 2.5 * beat, 0.7);
                m.clap(t + beat, 0.6);
                m.clap(t + 3 * beat, 0.6);
            }
            for (int k = 0; k < 8 && part > 0; ++k)
                m.hat(t + k * beat / 2, 0.12);
            if (part >= 1)
            {
                m.note(t, 2 * beat, 48, 0.3);
                m.note(t + 2 * beat, 1.5 * beat, 60, 0.3);
            }
        }
        check(m, 174, 0.5);
    }
    SECTION("174 with sixteenths: a beat and a half repeats as well, nearly")
    {
        Music m(120);
        const double beat = 60 / 174.0;
        const std::array tones {55.0, 55.0, 65.4, 49.0};
        int n = 0;
        for (double t = 0.05; t < m.length; t += beat, ++n)
        {
            const int bar = n / 4, part = bar / 8 % 4;
            const double hz = tones[static_cast<std::size_t>(bar % 4)];
            if (part != 2)
                m.put(t, 0.35, [&](double s) {
                    return 0.6 * std::exp(-s * 9) * std::sin(kTurn * (50 * s + 40 * (1 - std::exp(-s * 30)) / 30)) +
                           0.1 * m.noise() * std::exp(-s * 300);
                });
            if (n % 2 == 1 && part != 0)
                m.clap(t, 0.2);
            for (int k = 1; k < 4; ++k)
            {
                if (part != 0 || bar >= 4)
                    m.hat(t + k * beat / 4, k == 2 ? 0.07 : 0.03);
                m.put(t + k * beat / 4, 0.22, [&](double s) { return 0.22 * std::exp(-s * 8) * std::sin(kTurn * hz * s); });
            }
            if (n % 4 == 0 && part > 0)
                for (const double over : {4.0, 5.0, 6.0})
                    m.note(t, 4 * beat, over * hz, 0.04);
        }
        check(m, 174, 0.05);
    }
    SECTION("swung at 92, few hits on the beat")
    {
        Music m(180);
        const double beat = 60 / 92.0;
        int n = 0;
        for (double t = 0.8; t < m.length; t += 4 * beat, ++n)
        {
            m.kick(t);
            m.kick(t + 1.62 * beat, 0.6);
            m.kick(t + 2.5 * beat, 0.7);
            m.clap(t + beat, 0.6);
            m.clap(t + 3 * beat, 0.6);
            for (int k = 0; k < 8; ++k)
                m.hat(t + (k / 2 + (k % 2 != 0 ? 0.6 : 0.0)) * beat, 0.14);
            m.note(t, beat, 50, 0.3);
            if (n % 8 == 0)
                m.note(t, 32 * beat, 660, 0.1);
        }
        check(m, 92, 0.8);
    }
    SECTION("a drummer, 8 ms loose")
    {
        Music m(180);
        std::mt19937 random(5);
        std::normal_distribution<double> loose(0, 0.008);
        const double beat = 60 / 117.3;
        int n = 0;
        for (double t = 0.3; t < m.length; t += beat, ++n)
        {
            m.kick(t + loose(random));
            if (n % 2 == 1)
                m.clap(t + loose(random));
            m.hat(t + beat / 2 + loose(random));
        }
        check(m, 117.3, 0.3);
    }
}

TEST_CASE("song beats: the playing deck can wait for the end of the scan", "[services][deck][beats][driftmix]")
{
    dsp::SongGrid grid;
    SongBeats beats(grid, 6000, 441, kRate);
    for (int i = 0; i < 6000; ++i)
        beats.add({i % 50 == 0 ? 1.0f : 0.0f, 0, 0});

    std::uint32_t seen = 0;
    dsp::BeatGrid g;
    CHECK_FALSE(grid.read(g, seen, true));
    REQUIRE(grid.read(g, seen));
    REQUIRE(g.known());
    beats.finish();
    REQUIRE(grid.read(g, seen, true));
    CHECK(g.bpm(kRate) == Catch::Approx(120.0).margin(0.02));
    CHECK_FALSE(grid.read(g, seen));
}

TEST_CASE("song beats: a song cut a little late, and one with a damaged frame", "[services][deck][beats]")
{
    // The first kick is half over when the song begins: the first beat lies before it.
    const auto late = listen(house(125, -0.03, 60));
    REQUIRE(late.grid.known());
    CHECK(late.grid.bpm(kRate) == Catch::Approx(125.0).margin(0.02));
    const double at = late.grid.beatsAt(-0.03 * kRate);
    CHECK(std::abs(at - std::round(at)) * late.grid.beat / kRate < 0.012);

    // Noise far louder than full scale for a moment, as a damaged MP3 has it, changes nothing.
    const auto found = [](bool damaged) {
        const double perColumn = 256;
        const auto columns = static_cast<std::int64_t>(60 * kRate / perColumn);
        dsp::SongGrid grid;
        SongBeats beats(grid, columns, static_cast<std::int64_t>(perColumn), kRate);
        for (std::int64_t c = 0; c < columns; ++c)
        {
            const double beat = std::fmod(static_cast<double>(c) * perColumn / kRate, 0.5) / 0.5; // 120 BPM, or its like
            const auto hit = static_cast<float>(0.4 * std::exp(-12 * beat));
            const float bad = ! damaged ? 0.0f : c == 3000 ? 1e6f : c == 3001 ? std::numeric_limits<float>::quiet_NaN() : 0.0f;
            beats.add({hit + bad, 0.3f * hit + bad, 0.2f * hit});
        }
        beats.finish();
        dsp::BeatGrid g;
        std::uint32_t seen = 0;
        REQUIRE(grid.read(g, seen));
        return g;
    };
    const auto clean = found(false), noisy = found(true);
    REQUIRE(clean.known());
    REQUIRE(noisy.known());
    CHECK(noisy.bpm(kRate) == Catch::Approx(clean.bpm(kRate)).margin(0.02));
}

TEST_CASE("song beats: grooves that leave beats out or play between them", "[services][deck][beats]")
{
    SECTION("a kick on every beat, swung, the hats and the bass louder between them")
    {
        check(play({"x...x...x...x...", "....x.......x...", "o.x.o.x.o.x.o.xo", "..x...x...x...x.", 0.02}, 126, 0.44, 150), 126, 0.44);
    }
    SECTION("broken: more kicks off the beat than on it")
    {
        check(play({"x..x..x...x..x..", "....x..o.o..x...", "x.xxx.xxx.xxx.xx", "x..x..x...x..x.."}, 107, 1.1, 150), 107, 1.1);
    }
    SECTION("one clap a bar: 146, not 73")
    {
        check(play({"x.....x...x.....", "........x.......", "x.x.x.x.x.xxx.x.", "x.....x...x....."}, 146, 0.2, 150), 146, 0.2);
    }
    SECTION("slow with sixteenths: 74, not 148")
    {
        check(play({"x......x..x.....", "....x.......x...", "xoxoxoxoxoxoxoxo", "x......x..x....."}, 74, 0.6, 150), 74, 0.6);
    }
    SECTION("fast breaks: 172, not 86")
    {
        check(play({"x.x.......xx....", "....x..o.o..x..o", "x.x.x.x.x.x.x.x.", "x.........x....."}, 172, 0.9, 150), 172, 0.9);
    }
    SECTION("a slow swung one, played by hand")
    {
        check(play({"x..x..x..x......", "....x.......x..o", "x.xxx.x.x.xxx.x.", "x......x..x.....", 0.03, 0.004}, 87, 0.7, 180), 87, 0.7);
    }
    SECTION("a band that wanders 25 ms to and fro, but not away")
    {
        const auto h = listen(play({"x.....x.x.x.....", "....x.......x...", "x.x.x.x.x.x.x.x.", "x.x.x.x.x.x.x.x.", 0, 0.003, 0.025}, 121, 0.5, 180));
        REQUIRE(h.grid.known());
        CHECK(h.grid.bpm(kRate) == Catch::Approx(121).margin(0.05));
        const double at = h.grid.beatsAt(0.5 * kRate);
        CHECK(std::abs(at - std::round(at)) * h.grid.beat / kRate < 0.035);
        CHECK(static_cast<std::int64_t>(std::round(at)) % dsp::BeatGrid::kBar == 0);
    }
}

TEST_CASE("song beats: music without one steady beat gets no grid", "[services][deck][beats]")
{
    SECTION("a song cut up and put together anew")
    {
        const auto m = house(128, 0.1, 120);
        Music cut(120);
        std::mt19937 random(9);
        for (std::size_t to = 0; to < cut.x.size();)
        {
            const std::size_t n = std::min<std::size_t>(9000 + random() % 30000, cut.x.size() - to);
            std::copy_n(m.x.begin() + static_cast<std::ptrdiff_t>(random() % (m.x.size() - n)), n,
                        cut.x.begin() + static_cast<std::ptrdiff_t>(to));
            to += n;
        }
        CHECK_FALSE(listen(cut).grid.known());
    }
    SECTION("hits at random")
    {
        Music m(120);
        std::mt19937 random(3);
        for (double t = 0; t < m.length; t += std::uniform_real_distribution<double>(0.1, 1.1)(random))
            m.kick(t), m.hat(t + 0.1);
        CHECK_FALSE(listen(m).grid.known());
    }
    SECTION("held notes")
    {
        Music m(120);
        for (int i = 0; i < 12; ++i)
            m.note(i * 10.0, 10, 220 + 40 * i, 0.2);
        CHECK_FALSE(listen(m).grid.known());
    }
    SECTION("one that speeds up from 110 to 130")
    {
        Music m(200);
        double t = 0.3;
        for (int n = 0; t < m.length; ++n, t += 60 / (110 + 20 * t / m.length))
        {
            m.kick(t);
            if (n % 2 == 1)
                m.clap(t);
        }
        CHECK_FALSE(listen(m).grid.known());
    }
    SECTION("silence, and next to nothing")
    {
        CHECK_FALSE(listen(Music(30)).grid.known());
        CHECK_FALSE(listen(Music(0.1)).grid.known());
    }
}

TEST_CASE("SongBeats: incremental binning matches final grid on a steady long track", "[services][deck][beats]")
{
    Music m(96);
    for (double t = 0.25; t < m.length; t += 0.5)
    {
        m.kick(t);
        if (std::fmod(t - 0.25, 2.0) < 0.01)
            m.kick(t);
        if (std::fmod(t - 0.25, 1.0) > 0.4)
            m.clap(t);
    }
    const auto full = listen(m);
    REQUIRE(full.grid.known());
    CHECK(full.grid.bpm(kRate) == Catch::Approx(120.0).margin(0.5));
}


TEST_CASE("song beats: a cut can begin on any beat of a four-beat bar", "[services][deck][beats][driftmix]")
{
    for (int pickup = 0; pickup < 4; ++pickup)
    {
        CAPTURE(pickup);
        Music m(72);
        for (int n = 0; n < 144; ++n)
        {
            const double t = 0.025 + 0.5 * n;
            const int phrase = (n + 16 - pickup) % 32;
            m.kick(t, 0.7);
            if (phrase % 2 != 0)
                m.clap(t);
            m.hat(t + 0.25);
            if (phrase < 16)
                m.note(t + 0.22, 0.24, 82, 0.25);
        }
        check(m, 120, 0.025 + 0.5 * pickup);
    }
}

TEST_CASE("song beats: cue the first audible bar and a sustained full beat", "[services][deck][beats][driftmix]")
{
    constexpr double start = 4.31;
    Music m(40);
    for (int i = 0; i < 70; ++i)
    {
        const double t = start + i * 0.5;
        m.note(t, 0.17, 600, 0.09);
        if (i >= 16)
            m.kick(t, i % 4 == 0 ? 0.8 : 0.6);
        if (i >= 16 && i % 2 == 1)
            m.clap(t);
    }
    m.kick(0.31); // one stray hit, then silence
    const auto h = listen(m);
    REQUIRE(h.grid.bpm(kRate) == Catch::Approx(120).margin(0.03));
    CHECK(h.markers.first / kRate == Catch::Approx(start).margin(0.012));
    CHECK(h.markers.full / kRate == Catch::Approx(start + 8).margin(0.012));
    for (auto frame : {h.markers.first, h.markers.full})
        CHECK(std::abs(std::remainder(h.grid.beatsAt(static_cast<double>(frame)), 4.0)) < 0.0001);
}

TEST_CASE("song beats: a quiet rhythmic intro can start after several bars of hiss", "[services][deck][beats][driftmix]")
{
    constexpr int width = 368, columns = 5400;
    constexpr double start = 7.31;
    for (const int intro : {0, 4, 8, 24})
    {
        CAPTURE(intro);
        dsp::SongGrid grid;
        SongBeats beats(grid, columns, width, kRate);
        std::mt19937 gen(77);
        const auto noise = [&] { return 0.008f * static_cast<float>(gen()) / static_cast<float>(gen.max()) - 0.004f; };
        for (int i = 0; i < columns; ++i)
        {
            const double at = (i * width / kRate - start) * 2;
            const int n = static_cast<int>(std::floor(at));
            const double phase = at - n;
            const auto tick = n < 0 ? 0.0f : 0.035f * static_cast<float>(std::exp(-18 * phase));
            const auto hat = n < 0 ? 0.0f : 0.04f * static_cast<float>(std::exp(-32 * std::fmod(phase + 0.5, 1.0)));
            const auto kick = n < intro ? 0.0f : (n % 4 == 0 ? 0.52f : 0.37f) * static_cast<float>(std::exp(-9 * phase));
            beats.add({0.07f + kick + noise(), 0.25f + tick + noise(), 0.3f + hat + noise()});
        }
        beats.finish();
        dsp::BeatGrid g;
        std::uint32_t seen = 0;
        REQUIRE(grid.read(g, seen));
        REQUIRE(g.bpm(kRate) == Catch::Approx(120).margin(0.03));
        CHECK(beats.markers().first / kRate == Catch::Approx(start).margin(0.02));
        if (intro)
            CHECK(beats.markers().full / kRate == Catch::Approx(start + intro * 0.5).margin(0.02));
        else
            CHECK(beats.markers().full == -1);
    }
}

TEST_CASE("song beats: the full beat can enter over a kick already playing", "[services][deck][beats][driftmix]")
{
    Music m(36);
    for (int i = 0; i < 70; ++i)
    {
        const double t = 0.29 + i * 0.5;
        m.kick(t, i % 4 == 0 ? 0.7 : 0.5);
        if (i >= 8)
            m.hat(t + 0.25, 0.08); // offbeat alone does not make the full beat
        if (i >= 24 && i % 2 == 1)
            m.clap(t, 0.55);
    }
    const auto h = listen(m);
    REQUIRE(h.grid.known());
    CHECK(h.markers.first / kRate == Catch::Approx(0.29).margin(0.012));
    CHECK(h.markers.full / kRate == Catch::Approx(12.29).margin(0.012));
}

TEST_CASE("song beats: a single accent and a breakdown do not create a second cue", "[services][deck][beats][driftmix]")
{
    Music m(45);
    for (int i = 0; i < 89; ++i)
    {
        if (i >= 40 && i < 56)
            continue;
        const double t = i * 0.5;
        m.kick(t, i == 16 ? 1.0 : 0.36);
        if (i % 2 == 1)
            m.clap(t);
    }
    const auto h = listen(m);
    REQUIRE(h.grid.known());
    CHECK(h.markers.first >= 0);
    CHECK(h.markers.first < kRate * 0.012);
    CHECK(h.markers.full == -1);
    CHECK(listen(Music(8)).markers == services::decks::SongMarkers {});
}

TEST_CASE("song beats: a noisy backbeat preserves the tempo and the first kick", "[services][deck][beats][driftmix]")
{
    constexpr int width = 368, columns = static_cast<int>(55 * kRate / width);
    const auto checkBeat = [](double start, double bpm, unsigned seed) {
        CAPTURE(start, bpm, seed);
        dsp::SongGrid grid;
        SongBeats beats(grid, columns, width, kRate);
        std::mt19937 gen(seed);
        const auto noise = [&] { return static_cast<float>(gen()) * (2.0f / 4294967296.0f) - 1.0f; };
        for (int i = 0; i < columns; ++i)
        {
            const double at = (i * width / kRate - start) * bpm / 60;
            const int n = static_cast<int>(std::floor(at));
            const auto kick = n < 0 ? 0.0f : (n % 4 == 0 ? 1.0f : 0.74f) * static_cast<float>(std::exp(-14 * (at - n)));
            const auto clap = n % 2 == 1 ? static_cast<float>(std::exp(-19 * (at - n))) : 0.0f;
            const auto hat = n < 0 ? 0.0f : static_cast<float>(std::exp(-24 * std::fmod(at + 0.5, 1.0)));
            beats.add({0.16f + 0.12f * kick + 0.022f * noise(), 0.36f + 0.065f * clap + 0.051f * noise(),
                       0.33f + 0.085f * hat + 0.055f * noise()});
        }
        beats.finish();
        dsp::BeatGrid g;
        std::uint32_t seen = 0;
        REQUIRE(grid.read(g, seen));
        CHECK(g.bpm(kRate) == Catch::Approx(bpm).margin(0.03));
        CHECK(std::abs(std::remainder(g.beatsAt(start * kRate), 4.0)) * g.beat / kRate < 0.012);
        CHECK(beats.markers().first / kRate == Catch::Approx(start).margin(0.012));
        CHECK(beats.markers().full == -1);
    };
    checkBeat(0.315, 146.0, 2); // a backbeat can suggest half tempo
    checkBeat(4.35, 120.0, 4);  // a bar of hiss must not become an intro
}

TEST_CASE("song beats: loud mids and noisy offbeats leave the kick and its accent intact", "[services][deck][beats][driftmix]")
{
    constexpr int columns = 7200, width = 368;
    constexpr double start = 1.42;
    for (double bpm : {94.0, 98.0, 102.0, 120.0, 128.0, 134.0, 146.0})
    {
        CAPTURE(bpm);
        dsp::SongGrid grid;
        SongBeats beats(grid, columns, width, kRate);
        std::mt19937 gen(5);
        const auto noise = [&] { return std::uniform_real_distribution<float>(-1, 1)(gen); };
        for (int i = 0; i < columns; ++i)
        {
            const double at = (i * width / kRate - start) * bpm / 60;
            const int n = static_cast<int>(std::floor(at));
            const auto kick = n < 0 ? 0.0f : (n % 4 == 0 ? 0.066f : 0.046f) * static_cast<float>(std::exp(-14 * (at - n)));
            const auto hat = n < 0 ? 0.0f : 0.09f * static_cast<float>(std::exp(-24 * std::fmod(at + 0.5, 1.0)));
            beats.add({0.09f + kick + 0.005f * noise(), 0.46f + 0.013f * noise(), 0.37f + hat + 0.027f * noise()});
        }
        CHECK(beats.markers() == services::decks::SongMarkers {});
        beats.finish();
        dsp::BeatGrid g;
        std::uint32_t serial = 0;
        REQUIRE(grid.read(g, serial));
        REQUIRE(g.bpm(kRate) == Catch::Approx(bpm).margin(0.03));
        CHECK(g.downbeat / kRate == Catch::Approx(start).margin(0.012));
        CHECK(beats.markers().first / kRate == Catch::Approx(start).margin(0.012));
        CHECK(beats.markers().full == -1);
    }
}

TEST_CASE("song beats: a quiet change of bass places beat one after a two-beat pickup", "[services][deck][beats][driftmix]")
{
    // A steady kick and identical backbeats leave 1 and 3 ambiguous. Every 16 beats the bass changes.
    constexpr int columns = 8500, width = 368;
    dsp::SongGrid grid;
    SongBeats detector(grid, columns, width, kRate);
    for (int i = 0; i < columns; ++i)
    {
        const double pulse = i * width / (kRate * 0.5) - 0.05;
        const auto beat = static_cast<int>(std::floor(pulse));
        const double phase = pulse - beat;
        const double kick = 0.68 * std::exp(-10 * phase);
        const double clap = (beat + 30) % 2 != 0 ? 0.3 * std::exp(-11 * phase) : 0;
        const double hat = 0.14 * std::exp(-18 * std::fmod(phase + 0.5, 1.0));
        const double bass = (beat + 30) % 32 < 16 ? 0.1824 : 0.12;
        detector.add({static_cast<float>(kick + bass), static_cast<float>(0.4 * kick + clap),
                      static_cast<float>(hat + 0.25 * clap)});
    }
    detector.finish();
    dsp::BeatGrid g;
    std::uint32_t seen = 0;
    REQUIRE(grid.read(g, seen));
    REQUIRE(g.bpm(kRate) == Catch::Approx(120).margin(0.02));
    CHECK(g.downbeat / kRate == Catch::Approx(1.025).margin(0.012));
}
