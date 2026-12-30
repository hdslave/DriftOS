// The boot film (gui/film): the decoder against ffmpeg's, damaged files, the colours a 16-bit screen gets, HOME seen
// through the splash, and the player's clock.
#include "gui/film/Film.h"
#include "gui/film/Mixer.h"
#include "gui/film/Player.h"
#include "gui/film/VideoDecoder.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/resource.h>
#endif

using namespace gui::film;

namespace
{
const std::string kSmall = APP_SOURCE_DIR "/tests/fixtures/film/small.film";
const std::string kBoot = APP_SOURCE_DIR "/resources/film/driftos-boot.film";
constexpr int kPictures = 199, kSplash = 154; // all of it: 6.6 seconds; and the first that shows HOME

std::vector<std::uint8_t> bytesOf(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

std::string scratch(const std::string& name, const std::vector<std::uint8_t>& bytes)
{
    const auto dir = std::filesystem::path(APP_ARTIFACT_DIR) / "gui" / "film";
    std::filesystem::create_directories(dir);
    const auto path = (dir / name).string();
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path;
}

// Every picture of a film, then every view, as far as they can be read.
std::vector<Planes> decodeAll(Film& film)
{
    std::vector<Planes> out;
    std::vector<std::uint8_t> data;
    for (const bool views : {false, true})
    {
        VideoDecoder decoder(film.width(), film.height());
        std::array<Planes, 2> turn;
        for (auto& p : turn)
            p.allocate(film.width(), film.height());
        for (int i = views ? film.firstView() : 0; i < film.pictures(); ++i)
        {
            auto& now = turn[static_cast<std::size_t>(i % 2)];
            if (! (views ? film.readView(i, data) : film.readPicture(i, data)) || ! decoder.decode(data, now))
                return out;
            out.push_back(now);
        }
    }
    return out;
}

Planes flat(int width, int height, std::uint8_t y, std::uint8_t cb = 128, std::uint8_t cr = 128)
{
    Planes p;
    p.allocate(width, height);
    std::fill(p.y.begin(), p.y.end(), y);
    std::fill(p.cb.begin(), p.cb.end(), cb);
    std::fill(p.cr.begin(), p.cr.end(), cr);
    return p;
}

// A picture of the small film, or a view (number 8 on), as ffmpeg decodes it.
Planes fromFfmpeg(std::size_t number)
{
    static const auto yuv = bytesOf(APP_SOURCE_DIR "/tests/fixtures/film/small.yuv");
    Planes p;
    p.allocate(64, 48);
    const auto* at = yuv.data() + number * (64 * 48 * 3 / 2);
    std::copy_n(at, p.y.size(), p.y.begin());
    std::copy_n(at + p.y.size(), p.cb.size(), p.cb.begin());
    std::copy_n(at + p.y.size() + p.cb.size(), p.cr.size(), p.cr.begin());
    return p;
}

template <typename Range> void addTo(std::uint64_t& hash, const Range& values)
{
    for (const auto v : values)
        hash = (hash ^ v) * 1099511628211ull;
}
constexpr std::uint64_t kHashStart = 14695981039346656037ull;

std::uint32_t grey(int v)
{
    return 0xFF000000u | static_cast<std::uint32_t>(v << 16 | v << 8 | v);
}
std::uint32_t onSteps(std::uint32_t p) // as an RGB565 screen shows it
{
    const auto r = p >> 19 & 31u, g = p >> 10 & 63u, b = p >> 3 & 31u;
    return 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

// Asks for a frame until the workers have one (they run in real time; the film's clock is the test's own).
Player::Show nextFrame(Player& player, double nowMs)
{
    for (int i = 0; i < 5000; ++i)
    {
        const auto show = player.frame(nowMs);
        if (show != Player::Show::Nothing && show != Player::Show::Same)
            return show;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Player::Show::Same;
}
} // namespace

TEST_CASE("film: the decoder gives what ffmpeg gives", "[film]")
{
    auto film = Film::open(kSmall);
    REQUIRE(film);
    CHECK(film->width() == 64);
    CHECK(film->height() == 48);
    CHECK(film->pictures() == 8);
    CHECK(film->still() == 2);
    CHECK(film->firstView() == 5);
    CHECK(film->reach(5) == 6.0f);
    CHECK(film->reach(7) == 0.25f);
    const auto got = decodeAll(film.value());
    const auto want = bytesOf(APP_SOURCE_DIR "/tests/fixtures/film/small.yuv");
    constexpr std::size_t kPicture = 64 * 48 * 3 / 2;
    REQUIRE(got.size() == 11);
    REQUIRE(want.size() == 11 * kPicture);
    for (std::size_t i = 0; i < got.size(); ++i)
    {
        CAPTURE(i);
        std::vector<std::uint8_t> all = got[i].y;
        all.insert(all.end(), got[i].cb.begin(), got[i].cb.end());
        all.insert(all.end(), got[i].cr.begin(), got[i].cr.end());
        REQUIRE(all.size() == kPicture);
        int worst = 0;
        double sum = 0;
        for (std::size_t k = 0; k < kPicture; ++k)
        {
            const int d = std::abs(all[k] - want[i * kPicture + k]);
            worst = std::max(worst, d);
            sum += d;
        }
        CHECK(worst <= 4); // two inverse transforms, each within the standard's tolerance, over a few pictures
        CHECK(sum / kPicture < 0.2);
    }
    // And the same bytes on every processor.
    std::uint64_t hash = kHashStart;
    for (const auto& p : got)
        for (const auto* plane : {&p.y, &p.cb, &p.cr})
            addTo(hash, *plane);
    CHECK(hash == 1632851936507464863ull);
}

TEST_CASE("film: buffering retains both streams and closes the file before playback", "[film]")
{
    const std::atomic<bool> run{false}, cancel{true};
    auto film = Film::open(kBoot);
    auto reference = Film::open(kBoot);
    REQUIRE(film);
    REQUIRE(reference);
    CHECK_FALSE(film->preload(cancel));
    REQUIRE(film->preload(run));
    std::vector<std::uint8_t> data;
    CHECK_FALSE(film->readPicture(0, data));
    for (int i = 0; i < reference->pictures(); ++i)
    {
        CAPTURE(i);
        REQUIRE(reference->readPicture(i, data));
        const auto picture = film->pictureData(i);
        REQUIRE(std::equal(picture.begin(), picture.end(), data.begin(), data.end()));
        if (i >= reference->firstView())
        {
            REQUIRE(reference->readView(i, data));
            const auto view = film->viewData(i);
            REQUIRE(std::equal(view.begin(), view.end(), data.begin(), data.end()));
        }
    }
    auto cut = bytesOf(kSmall);
    cut.pop_back();
    auto broken = Film::open(scratch("cut-view.film", cut));
    REQUIRE(broken);
    CHECK_FALSE(broken->preload(run));
}

TEST_CASE("film: a damaged file is refused or cut short, never read past its end", "[film]")
{
    const auto whole = bytesOf(kSmall);
    CHECK_FALSE(Film::open(APP_SOURCE_DIR "/tests/fixtures/film/none.film"));
    for (const std::size_t length : {std::size_t{0}, std::size_t{27}, std::size_t{40}, std::size_t{83}})
        CHECK_FALSE(
            Film::open(scratch("short.film", {whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length)})));
    {
        auto film = Film::open(scratch("cut.film", {whole.begin(), whole.end() - 1}));
        REQUIRE(film);
        CHECK(decodeAll(film.value()).size() == 10); // only the last view is lost
    }
    // Every byte of the header and tables, and many of the pictures, replaced by others: under the sanitizers this
    // must stay silent. What still decodes may look like anything.
    std::uint32_t random = 16;
    const auto next = [&random] { return random = random * 1664525u + 1013904223u; };
    for (int round = 0; round < 400; ++round)
    {
        auto bytes = whole;
        const int changes = 1 + static_cast<int>(next() >> 30);
        for (int k = 0; k < changes; ++k)
            bytes[round < 84 && k == 0 ? static_cast<std::size_t>(round) : (next() >> 8) % bytes.size()] =
                static_cast<std::uint8_t>(next() >> 24);
        if (auto film = Film::open(scratch("bent.film", bytes)))
            if (film->width() * film->height() <= 64 * 48 * 4)
                (void)decodeAll(film.value());
    }
}

TEST_CASE("film: colours, and a grain that leaves a 16-bit screen's own colours alone", "[film]")
{
    std::vector<std::uint32_t> out(64 * 48);
    {
        Mixer exact(64, 48, false);
        exact.mix(flat(64, 48, 77), nullptr, out);
        CHECK(std::all_of(out.begin(), out.end(), [](auto p) { return p == grey(77); }));
        exact.mix(flat(64, 48, 76, 85, 255), nullptr, out); // full red in BT.601
        CHECK((out[100] >> 16 & 0xFF) >= 253);
        CHECK((out[100] >> 8 & 0xFF) <= 2);
        CHECK((out[100] & 0xFF) <= 2);
    }
    Mixer mixer(64, 48, true);
    for (int v = 0; v < 256; ++v)
    {
        mixer.mix(flat(64, 48, static_cast<std::uint8_t>(v)), nullptr, out);
        double sum = 0;
        long foreign = 0; // colours the screen does not have
        for (const auto p : out)
        {
            foreign += p != onSteps(p);
            sum += static_cast<double>(p >> 8 & 0xFF);
        }
        CAPTURE(v);
        CHECK(foreign == 0);
        // Right on the whole: what keeps the screen's own colours still costs the others up to 1/255.
        CHECK(std::abs(sum / static_cast<double>(out.size()) - v) < 1.1);
        const auto g = onSteps(grey(v)) >> 8 & 0xFF;
        if (static_cast<int>(g) == v) // one of the screen's own greens comes through as it is
            CHECK(std::all_of(out.begin(), out.end(), [v](auto p) { return static_cast<int>(p >> 8 & 0xFF) == v; }));
    }
}

TEST_CASE("film: HOME through still water is HOME, and moving water moves it", "[film]")
{
    std::vector<std::uint32_t> home(64 * 48), out(home.size());
    for (std::size_t i = 0; i < home.size(); ++i)
        home[i] = 0xFF000000u | static_cast<std::uint32_t>(i * 2654435761u) >> 8;
    const auto black = flat(64, 48, 0);
    SeenHome through;
    for (const bool sixteenBit : {false, true})
    {
        CAPTURE(sixteenBit);
        Mixer mixer(64, 48, sixteenBit);
        HomeView view(64, 48, sixteenBit);
        auto seen = home;
        view.prepareHome(seen);
        if (sixteenBit)
            CHECK(std::all_of(seen.begin(), seen.end(), [](auto p) { return p == onSteps(p); }));
        view.look(flat(64, 48, 170), seen, 0.25f, through);
        mixer.mix(black, &through, out);
        CHECK(std::equal(out.begin(), out.end(), seen.begin()));   // up to the last row and column
        view.look(flat(64, 48, 170, 255, 1), seen, 5.0f, through); // what lies five pixels to the right and five up
        mixer.mix(black, &through, out);
        CHECK(out[20 * 64 + 20] == seen[15 * 64 + 25]);
        CHECK(out[2 * 64 + 61] == seen[63]); // no further than HOME goes
        view.look(flat(64, 48, 0), seen, 5.0f, through);
        mixer.mix(black, &through, out);
        CHECK(std::all_of(out.begin(), out.end(), [](auto p) { return p == 0xFF000000u; }));
    }
    // Light adds up: bright water over a bright HOME is brighter than either, and never turns over.
    Mixer mixer(64, 48, false);
    HomeView view(64, 48, false);
    const std::vector<std::uint32_t> bright(home.size(), grey(200));
    view.look(flat(64, 48, 170), bright, 0.25f, through);
    mixer.mix(flat(64, 48, 120), &through, out);
    CHECK((out[0] & 0xFF) > 215);
    CHECK((out[0] & 0xFF) < 230);
    view.look(flat(64, 48, 255), bright, 0.25f, through);
    mixer.mix(flat(64, 48, 250), &through, out);
    CHECK(out[0] == grey(255));
}

TEST_CASE("film: the splash is what the light and the bend say, to a few of 255", "[film]")
{
    auto film = Film::open(kSmall);
    REQUIRE(film);
    // A HOME without edges: what is compared is the bend, not how a place between two pixels is rounded.
    std::vector<std::uint32_t> home(64 * 48), out(home.size()), water(home.size());
    for (std::size_t i = 0; i < home.size(); ++i)
    {
        const auto x = static_cast<std::uint32_t>(i % 64), y = static_cast<std::uint32_t>(i / 64);
        home[i] = 0xFF000000u | x * 4 << 16 | y * 5 << 8 | (x + y) * 2;
    }
    const auto light = [](double v)
    { return v <= 0.04045 * 255 ? v / 255 / 12.92 : std::pow((v / 255 + 0.055) / 1.055, 2.4); };
    const auto shown = [](double v)
    { return 255 * std::min(v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055, 1.0); };
    // Between the samples of a plane half the size, by how near they are.
    const auto between = [](const std::vector<std::uint8_t>& plane, int x, int y)
    {
        const double u = std::clamp(x / 2.0 - 0.25, 0.0, 31.0), v = std::clamp(y / 2.0 - 0.25, 0.0, 23.0);
        const int i = std::min(static_cast<int>(u), 30), j = std::min(static_cast<int>(v), 22);
        const auto at = [&](int a, int b) { return static_cast<double>(plane[static_cast<std::size_t>(b * 32 + a)]); };
        return (at(i, j) * (i + 1 - u) + at(i + 1, j) * (u - i)) * (j + 1 - v) +
               (at(i, j + 1) * (i + 1 - u) + at(i + 1, j + 1) * (u - i)) * (v - j);
    };
    Mixer mixer(64, 48, false);
    Mixer other(64, 48, false);
    HomeView look(64, 48, false);
    SeenHome through;
    std::vector<std::uint32_t> parts(64 * 48);
    int worst = 0;
    double sum = 0;
    for (std::size_t picture = 5; picture < 8; ++picture)
    {
        const auto planes = fromFfmpeg(picture), view = fromFfmpeg(picture + 3);
        const float reach = film->reach(static_cast<int>(picture));
        look.look(view, home, reach, through);
        mixer.mix(planes, &through, out);
        mixer.mixRows(planes, &through, parts, false, 20, 48); // two halves by two Mixers are the same frame
        other.mixRows(planes, &through, parts, false, 0, 20);
        CHECK(parts == out);
        mixer.mix(planes, nullptr, water);
        for (int y = 0; y < 48; ++y)
            for (int x = 0; x < 64; ++x)
            {
                const auto i = static_cast<std::size_t>(y * 64 + x);
                const double px = std::clamp(x + (between(view.cb, x, y) - 128) / 127 * static_cast<double>(reach), 0.0,
                                             63.0),
                             py = std::clamp(y + (between(view.cr, x, y) - 128) / 127 * static_cast<double>(reach), 0.0,
                                             47.0);
                const double bright = view.y[i] < 2 ? 0.0 : view.y[i] / 170.0;
                const std::array<double, 3> seen{px * 4 * bright, py * 5 * bright, (px + py) * 2 * bright};
                for (std::size_t c = 0; c < 3; ++c)
                {
                    const auto shift = 16 - 8 * static_cast<int>(c);
                    const auto of = [i, shift](const auto& from) { return static_cast<int>(from[i] >> shift & 0xFF); };
                    const double want = shown(light(of(water)) + light(std::min(seen[c], 255.0)));
                    const int off = static_cast<int>(std::lround(std::abs(of(out) - want)));
                    worst = std::max(worst, off);
                    sum += off;
                }
            }
    }
    CHECK(worst <= 6);
    CHECK(sum / (3 * 3 * 64 * 48) < 1.5);
}

TEST_CASE("film: every processor mixes the same picture", "[film]")
{
    std::vector<std::uint32_t> out(64 * 48);
    std::uint64_t hash = kHashStart;
    for (const bool sixteenBit : {false, true})
    {
        Mixer mixer(64, 48, sixteenBit);
        for (std::size_t i = 0; i < 8; ++i)
        {
            mixer.mix(fromFfmpeg(i), nullptr, out, i == 2);
            addTo(hash, out);
        }
    }
    CHECK(hash == 17104125105456219348ull);
}

TEST_CASE("film: the clock goes with the screen's refresh where it is near, else with the time", "[film]")
{
    const auto play = [](double hz, auto&& each)
    {
        PictureClock clock;
        CHECK(clock.due(12345) == 0);
        double now = 1000 - 0.8;
        int seen = 0, ticks = 0;
        clock.start(now, 1000.0 / 30);
        for (int tick = 1; seen < kPictures; ++tick)
        {
            now = 1000 + tick * 1000.0 / hz + (tick % 3 - 1) * 0.8; // a tick is never quite on time
            ++ticks;
            const int due = clock.due(now);
            if (due == seen)
                continue;
            each(due - seen, ticks);
            clock.shown(now);
            seen = due;
            ticks = 0;
        }
        return now - 1000;
    };
    for (const double hz : {59.5, 60.0, 60.5}) // 59.5: the SP-16
    {
        CAPTURE(hz);
        int uneven = 0;
        const double end = play(hz, [&](int step, int ticks) { uneven += step != 1 || ticks != 2; });
        CHECK(uneven == 0);
        CHECK(end == Catch::Approx(kPictures * 2000.0 / hz).margin(1));
    }
    for (const double hz : {50.0, 72.0, 75.0, 144.0}) // 30 pictures a second do not fit: none is left out
    {
        CAPTURE(hz);
        int skipped = 0;
        const double end = play(hz, [&](int step, int) { skipped += step != 1; });
        CHECK(skipped == 0);
        CHECK(end == Catch::Approx(kPictures * 1000.0 / 30).margin(1000.0 / 30));
    }
}

TEST_CASE("film: the player keeps its own time, shows HOME in the splash and ends", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player::Options options;
    options.sixteenBit = true;
    Player player(kBoot, map, options);
    REQUIRE(nextFrame(player, 1000.0) == Player::Show::Next); // the clock starts here
    CHECK(player.image().width == 800);
    CHECK(player.image().height == 480);
    CHECK(player.frame(1016.7) == Player::Show::Same);
    REQUIRE(player.wantsHome());
    const std::vector<std::uint32_t> home(800 * 480, 0xFF8C5AC6u);
    auto given = home;
    player.setHome(given);
    int shown = 1;
    auto show = Player::Show::Next;
    std::vector<std::uint32_t> last;
    int tick = 2;
    for (; tick < 1000 && show != Player::Show::Over; ++tick)
    {
        const double now = 1000.0 + tick * 1000.0 / 59.5 + (tick % 3 - 1) * 1.5; // a tick is never quite on time
        show = tick % 2 == 0 ? nextFrame(player, now) : player.frame(now);
        if (tick % 2 == 1)
            REQUIRE(show != Player::Show::Next); // two ticks a picture, always
        if (show == Player::Show::Next)
        {
            ++shown;
            last.assign(player.image().pixels, player.image().pixels + 800 * 480);
        }
    }
    CHECK(shown == kPictures);
    CHECK(tick == kPictures * 2 + 1);
    CHECK_FALSE(player.wantsHome());
    REQUIRE(last.size() == home.size());
    const auto same = std::count(last.begin(), last.end(), onSteps(home[0])); // the water is still by then
    CHECK(same > 800 * 480 * 9 / 10);
    CHECK(player.frame(9000.0) == Player::Show::Over);
}

#if defined(__linux__)
TEST_CASE("film: both of its threads run as the film's, not as the workers that load samples", "[film][player]")
{
    base::threads::ThreadMap map;
    map[base::threads::Role::Worker].priority = 10;
    map[base::threads::Role::Film].priority = 3;
    Player player(kBoot, map, {});
    int film = -1, view = -1;
    for (int i = 0; i < 5000 && (film != 3 || view != 3); ++i) // a thread takes its name, then its priority
    {
        for (const auto& task : std::filesystem::directory_iterator("/proc/self/task"))
        {
            std::string name;
            std::ifstream(task.path() / "comm") >> name;
            const auto id = static_cast<id_t>(std::stoul(task.path().filename().string()));
            if (name == "film")
                film = ::getpriority(PRIO_PROCESS, id);
            if (name == "film-view")
                view = ::getpriority(PRIO_PROCESS, id);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(film == 3);
    CHECK(view == 3);
}
#endif

TEST_CASE("film: the player's two threads together make each picture as one Mixer does", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player player(kBoot, map, {});
    auto film = Film::open(kBoot);
    REQUIRE(film);
    VideoDecoder decoder(800, 480);
    Mixer mixer(800, 480, false);
    std::array<Planes, 2> planes;
    for (auto& p : planes)
        p.allocate(800, 480);
    std::vector<std::uint8_t> data;
    std::vector<std::uint32_t> expected(800 * 480);
    for (int i = 0; i < 30; ++i)
    {
        CAPTURE(i);
        auto& now = planes[static_cast<std::size_t>(i % 2)];
        REQUIRE(film.value().readPicture(i, data));
        REQUIRE(decoder.decode(data, now));
        mixer.mix(now, nullptr, expected);
        REQUIRE(nextFrame(player, i * 1000.0 / 30) == Player::Show::Next);
        CHECK(std::equal(expected.begin(), expected.end(), player.image().pixels));
    }
}

TEST_CASE("film: behind the clock, pictures are left out and the film still ends on time", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player player(kBoot, map, {});
    REQUIRE(nextFrame(player, 0) == Player::Show::Next);
    std::vector<std::uint32_t> home(800 * 480, 0xFF8C5AC6u);
    player.setHome(home);
    int shown = 1;
    double now = 0;
    for (int due = 13; due < kPictures; due += 13) // further than what is ready ahead
    {
        CAPTURE(due);
        for (const double then = (due + 0.5) * 1000.0 / 30; now < then;)
            shown += player.frame(now = std::min(now + 90, then)) == Player::Show::Next; // the program makes no pause
        while (player.onScreen() < due) // the one whose time it is always comes
        {
            REQUIRE(nextFrame(player, now) == Player::Show::Next);
            ++shown;
        }
        CHECK(player.onScreen() == due);
    }
    CHECK(shown < kPictures);
    player.frame(now += 90);
    CHECK(player.frame((kPictures + 1) * 1000.0 / 30) == Player::Show::Over);
}

TEST_CASE("film: it waits out a pause of the program, but for a launcher's static", "[film][player]")
{
    const base::threads::ThreadMap map;
    const auto showUntil = [](Player& player, int number, double nowMs)
    {
        while (player.onScreen() < number)
            REQUIRE(nextFrame(player, nowMs) == Player::Show::Next);
        CHECK(player.frame(nowMs) == Player::Show::Same);
        CHECK(player.onScreen() == number);
    };
    constexpr double kPicture = 1000.0 / 30;
    SECTION("the next picture comes after it, up to two seconds in all")
    {
        Player player(kBoot, map, {});
        REQUIRE(nextFrame(player, 0) == Player::Show::Next);
        showUntil(player, 1, 400);
        showUntil(player, 2, 400 + kPicture);
        double now = 400 + kPicture;
        for (int i = 0; i < 3; ++i) // no pause: a slow machine leaves pictures out
            player.frame(now += 90);
        showUntil(player, 10, now);
        showUntil(player, 11, now += 1000);
        constexpr double kLeft = 2000 - (400 - kPicture) - (1000 - kPicture);
        showUntil(player, 20, now + kLeft + 9 * kPicture);
    }
    SECTION("the static's repeats go by")
    {
        Player::Options options;
        options.stillRepeats = 20;
        Player player(kBoot, map, options);
        REQUIRE(nextFrame(player, 0) == Player::Show::Next);
        showUntil(player, 12, 400);
        showUntil(player, 20, 1200); // the film's own first picture
        showUntil(player, 21, 1200 + kPicture);
    }
    SECTION("first render time is outside the launcher's fade")
    {
        Player player(kBoot, map, {true, 20});
        REQUIRE(nextFrame(player, 0) == Player::Show::Next);
        player.firstPresented(160);
        showUntil(player, 4, 160 + 130);
        for (int i = 5; i <= 28; ++i)
            showUntil(player, i, 160 + i * kPicture);
    }
}

TEST_CASE("film: under a launcher the static lasts, and never stands still", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player::Options options;
    options.stillRepeats = 20;
    Player player(kBoot, map, options);
    std::vector<std::uint32_t> before(800 * 480);
    for (int i = 0; i < 27; ++i)
    {
        CAPTURE(i);
        REQUIRE(nextFrame(player, i * 1000.0 / 30) == Player::Show::Next);
        const std::span<const std::uint32_t> now(player.image().pixels, before.size());
        long moved = 0, coloured = 0;
        for (std::size_t k = 0; k < before.size(); ++k)
        {
            moved += before[k] != now[k];
            const int r = static_cast<int>(now[k] >> 16 & 0xFF), g = static_cast<int>(now[k] >> 8 & 0xFF);
            coloured += std::abs(r - g) > 60;
        }
        CHECK(moved > 800 * 480 / 2);
        CHECK(coloured < 800 * 480 / 50); // static, no picture yet
        std::copy(now.begin(), now.end(), before.begin());
    }
}

TEST_CASE("film: after a launcher's static it is the same film, pixel for pixel", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player::Options options;
    Player plain(kBoot, map, options);
    options.stillRepeats = 20;
    Player repeated(kBoot, map, options);
    const auto pixels = [](Player& player, int picture)
    {
        REQUIRE(nextFrame(player, picture * 1000.0 / 30) == Player::Show::Next);
        REQUIRE(player.onScreen() == picture);
        return std::vector<std::uint32_t>(player.image().pixels, player.image().pixels + 800 * 480);
    };
    std::vector<std::vector<std::uint32_t>> film, launched;
    for (int i = 0; i < 16; ++i) // the static, the buffered opening and the switch back to the decoding pair
        film.push_back(pixels(plain, i));
    for (int i = 0; i < 36; ++i)
        launched.push_back(pixels(repeated, i));
    for (std::size_t i = 0; i < film.size(); ++i)
    {
        CAPTURE(i);
        CHECK(launched[20 + i] == film[i]);
        if (i < 5)
        {
            CHECK(launched[i] == film[i]);
            CHECK(launched[10 + i] == film[i]);
            CHECK(launched[5 + i] != film[i]); // mirrored
        }
    }
}

TEST_CASE("film: HOME stays wanted until there is one", "[film][player]")
{
    const base::threads::ThreadMap map;
    Player::Options options;
    options.sixteenBit = true;
    Player player(kBoot, map, options);
    std::vector<std::uint32_t> home(800 * 480, 0xFF8C5AC6u);
    double now = 0;
    const auto until = [&](int picture)
    {
        for (; player.onScreen() < picture; now += 1000.0 / 30)
            REQUIRE(nextFrame(player, now) == Player::Show::Next);
    };
    SECTION("late, but still in time for the splash")
    {
        until(140); // its views are made well ahead: they wait
        CHECK(player.wantsHome());
        player.setHome(home);
        CHECK_FALSE(player.wantsHome()); // too late for another
        until(kPictures - 1);
        const std::span<const std::uint32_t> last(player.image().pixels, 800 * 480);
        CHECK(std::count(last.begin(), last.end(), onSteps(0xFF8C5AC6u)) > 800 * 480 * 9 / 10);
    }
    SECTION("early: a newer one is welcome until the splash is near")
    {
        until(3);
        player.setHome(home);
        CHECK(player.wantsHome());
        until(140);
        CHECK_FALSE(player.wantsHome());
    }
}

TEST_CASE("film: whatever goes wrong, HOME comes", "[film][player]")
{
    const base::threads::ThreadMap map;
    SECTION("no film")
    {
        Player player(APP_SOURCE_DIR "/resources/film/none.film", map, {});
        CHECK(player.frame(0) == Player::Show::Over);
        CHECK_FALSE(player.wantsHome());
        CHECK(player.atRest());
    }
    SECTION("a film of another size")
    {
        Player player(kSmall, map, {});
        CHECK(player.frame(0) == Player::Show::Over);
    }
    SECTION("a file cut short")
    {
        auto bytes = bytesOf(kBoot);
        bytes.resize(bytes.size() / 10);
        Player player(scratch("half.film", bytes), map, {});
        auto show = Player::Show::Next;
        int i = 0;
        for (; i < kPictures && show == Player::Show::Next; ++i)
            show = nextFrame(player, i * 1000.0 / 30);
        CHECK(show == Player::Show::Over);
        CHECK(i < 60);
    }
    SECTION("the machine is too slow")
    {
        Player player(kBoot, map, {});
        // Without HOME the splash cannot be made: the pictures stop, and after half a second so does the film.
        double now = 0;
        for (int i = 0; i < kSplash; ++i)
            REQUIRE(nextFrame(player, now = i * 1000.0 / 30) == Player::Show::Next);
        for (int i = 0; i < 8; ++i)
            CHECK(player.frame(now += 50) == Player::Show::Same);
        for (int i = 0; i < 4; ++i)
            player.frame(now += 50);
        CHECK(player.frame(now) == Player::Show::Over);
    }
    SECTION("stopped at any moment")
    {
        for (int i = 0; i < 12; ++i)
        {
            Player player(kBoot, map, {});
            std::this_thread::sleep_for(std::chrono::milliseconds(i * 3));
            player.stop();
            CHECK(player.frame(i) == Player::Show::Over);
        }
    }
}
