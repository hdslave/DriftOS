// OSCILLOSCOPE's PHASE and XY pictures (ScopeRing) against the way the signals went, and the line they are drawn with
// (GlowPicture::strokeLine) against a line's exact distance from every pixel.
#include "gui/screens/mixer/GlowPicture.h"
#include "gui/screens/mixer/ScopeRing.h"
#include "gui/screens/mixer/ScopeView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

using gui::screens::GlowPicture;
using gui::screens::ScopeRing;
using gui::screens::ScopeView;
using gui::screens::Spot;

namespace
{
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;
constexpr std::uint32_t kFace = 0xFF000000u, kBeam = 0xFF0000FFu;
using Way = std::function<double(double)>; // of the time in samples

Way sine(double hz, double amp, double degrees)
{
    return [=](double n) { return amp * std::sin(kPi2 * (hz * n / kRate + degrees / 360.0)); };
}
int level(const gui::Image& im, int x, int y) { return static_cast<int>(im.pixels[y * im.stride + x] & 255u); }

// The light behind a pixel's colour, 0 … 255: what add() gives the same colour with.
int light(const gui::Image& im, int x, int y)
{
    static const auto kLights = [] {
        std::map<std::uint32_t, int> lights;
        constexpr int kSide = 20; // two pixels in from its edges
        GlowPicture p;
        p.resize(kSide, true);
        std::fill_n(&p.ground(0, 0), kSide * kSide, kFace);
        p.settle(false, kFace, kBeam);
        for (int g = 0; g < 256; ++g)
            p.add(static_cast<float>(g % 16 + 2), static_cast<float>(g / 16 + 2), static_cast<float>(g * 256 + 128));
        p.render();
        for (int g = 0; g < 256; ++g)
            lights.emplace(p.image().pixels[(g / 16 + 2) * p.image().stride + g % 16 + 2], g);
        return lights;
    }();
    const auto at = kLights.find(im.pixels[y * im.stride + x]);
    REQUIRE(at != kLights.end());
    return at->second;
}

struct Found
{
    double dark = 0.0;  // of the places the signal went through, the share without light
    double stray = 0.0; // of the light, the share more than 1.5 pixels from all of them
};
// Some pictures of a signal that repeats, and how well they show it.
Found picture(const Way& across, const Way& up, bool xy, float scale, float trail, int fine = 64)
{
    constexpr std::size_t kRing = 16384;
    std::vector<float> x(kRing), y(kRing);
    ScopeView v;
    v.capacity = kRing;
    v.rate = kRate;
    v.traces[0].samples = x.data();
    v.traces[1].samples = y.data();
    ScopeRing ring;
    ring.setup({kFace, kFace, kBeam, false, xy}, scale);
    const int frames = xy ? 3 : 12;
    for (int f = 0; f < frames; ++f)
    {
        for (int i = 0; i < 735; ++i, ++v.total)
        {
            x[v.total % kRing] = static_cast<float>(across(static_cast<double>(v.total)));
            y[v.total % kRing] = static_cast<float>(up(static_cast<double>(v.total)));
        }
        ring.take(v, trail);
        ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, trail);
    }
    const auto& im = ring.image();
    const double c = 0.5 * (im.width - 1), reach = xy ? c - 0.5 : 0.5 * im.width;
    std::vector<char> near(static_cast<std::size_t>(im.width) * static_cast<std::size_t>(im.height));
    int places = 0, dark = 0;
    for (double n = 0.0; n < 735.0; n += 1.0 / fine) // the whole figure, finer than a pixel
    {
        const double px = c + reach * across(n), py = c - reach * up(n);
        const int ix = static_cast<int>(std::lround(px)), iy = static_cast<int>(std::lround(py));
        ++places;
        dark += level(im, ix, iy) < 30 ? 1 : 0;
        for (int b = iy - 2; b <= iy + 2; ++b)
            for (int a = ix - 2; a <= ix + 2; ++a)
                if (a >= 0 && b >= 0 && a < im.width && b < im.height && std::hypot(a - px, b - py) <= 1.5)
                    near[static_cast<std::size_t>(b * im.width + a)] = 1;
    }
    double light = 0.0, stray = 0.0;
    for (int b = 0; b < im.height; ++b)
        for (int a = 0; a < im.width; ++a)
        {
            const double l = level(im, a, b);
            light += l;
            stray += near[static_cast<std::size_t>(b * im.width + a)] != 0 ? 0.0 : l;
        }
    return {static_cast<double>(dark) / places, light > 0.0 ? stray / light : 1.0};
}
} // namespace

TEST_CASE("ScopeRing: XY and PHASE show the way the signals went, from bass to 16 kHz", "[gui][scope]")
{
    struct Figure
    {
        const char* name;
        Way across, up;
    };
    const std::vector<Figure> figures {
        {"110 Hz circle", sine(110, 0.8, 0), sine(110, 0.8, 90)},
        {"1 kHz circle", sine(1000, 0.8, 0), sine(1000, 0.8, 90)},
        {"5 kHz circle", sine(5000, 0.8, 0), sine(5000, 0.8, 90)},
        {"5 kHz, 30 degrees", sine(5000, 0.8, 0), sine(5000, 0.8, 30)},
        {"9 kHz circle", sine(9000, 0.8, 0), sine(9000, 0.8, 90)},
        {"9 kHz, 30 degrees, one lower", sine(9000, 0.8, 0), sine(9000, 0.3, 30)},
        {"16 kHz circle", sine(16000, 0.8, 0), sine(16000, 0.8, 90)},
        {"2 to 3 at 1 kHz", sine(2000, 0.8, 20), sine(3000, 0.8, 0)},
    };
    for (const auto& figure : figures)
        for (const bool xy : {true, false})
            for (const float scale : {0.625f, 1.0f})
            {
                CAPTURE(figure.name, xy, scale);
                const auto found = picture(figure.across, figure.up, xy, scale, xy ? 0.08f : 0.5f);
                CHECK(found.dark < 0.001);
                CHECK(found.stray < (std::string(figure.name) == "16 kHz circle" ? 0.03 : 0.001));
            }
    // A quarter of the rate, moved on: it does not bend at every other sample, and has no corners for that.
    for (const float scale : {0.625f, 1.0f})
    {
        CAPTURE(scale);
        const auto found = picture(sine(kRate / 4, 0.7, 0), sine(kRate / 60, 0.8, 0), true, scale, 0.08f, 512);
        CHECK(found.dark < 0.001);
        CHECK(found.stray < 0.001);
    }
}

TEST_CASE("ScopeRing: XY draws a figure's corners sharp, and dots where the beam rests between jumps", "[gui][scope]")
{
    // A star of ten strokes, and a square that rests in its corners and jumps from one to the next.
    const auto star = [](bool x) {
        return Way([x](double n) {
            const double t = std::fmod(n, 105.0) / 10.5; // (most corners fall between two samples)
            const int k = static_cast<int>(t);
            const auto corner = [x](int i) {
                const double r = i % 2 == 0 ? 0.85 : 0.35, a = kPi2 * (i % 10) / 10 + kPi2 / 4;
                return r * (x ? std::cos(a) : std::sin(a));
            };
            return corner(k) + (corner(k + 1) - corner(k)) * (t - k);
        });
    };
    CHECK(picture(star(true), star(false), true, 0.625f, 0.08f).stray == 0.0);
    const auto side = [](double late) {
        return Way([late](double n) { return std::fmod(n + late, 400.0) < 200.0 ? 0.8 : -0.8; });
    };
    std::vector<float> x(8192), y(8192);
    ScopeView v;
    v.capacity = 8192;
    v.traces[0].samples = x.data();
    v.traces[1].samples = y.data();
    for (; v.total < 2000; ++v.total)
    {
        x[v.total] = static_cast<float>(side(0)(static_cast<double>(v.total)));
        y[v.total] = static_cast<float>(side(100)(static_cast<double>(v.total)));
    }
    ScopeRing ring;
    ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
    ring.take(v, 1.0f);
    ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 1.0f);
    const auto& im = ring.image();
    const double c = 0.5 * (im.width - 1), at = 0.8 * (c - 0.5);
    int wrong = 0;
    for (int b = 0; b < im.height; ++b)
        for (int a = 0; a < im.width; ++a)
        {
            // Its four corners. A jump of so many pixels in one step is too fast to see.
            const double off = std::max(std::abs(std::abs(a - c) - at), std::abs(std::abs(b - c) - at));
            wrong += (off < 0.5 && light(im, a, b) < 0.25 * GlowPicture::kStroke / 256) ||
                             (off >= 1.0 && level(im, a, b) != 0)
                         ? 1
                         : 0;
        }
    CHECK(wrong == 0);
}

namespace
{
constexpr double kFull = GlowPicture::kStroke / 256.0;
// Pictures of a figure at a gain of 1; the brightest light within a pixel of a place on it.
struct Shown
{
    ScopeRing ring;
    std::vector<float> x = std::vector<float>(8192), y = std::vector<float>(8192);
    Shown(const Way& across, const Way& up, float scale, int pictures = 8)
    {
        ScopeView v;
        v.capacity = 8192;
        v.rate = kRate;
        v.traces[0].samples = x.data();
        v.traces[1].samples = y.data();
        ring.setup({kFace, kFace, kBeam, false, true}, scale);
        for (int f = 0; f < pictures; ++f)
        {
            for (int i = 0; i < 735; ++i, ++v.total)
            {
                x[v.total % 8192] = static_cast<float>(across(static_cast<double>(v.total)));
                y[v.total % 8192] = static_cast<float>(up(static_cast<double>(v.total)));
            }
            ring.take(v, 1.0f / 60);
            ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 1.0f / 60);
        }
    }
    double at(double across, double up) const
    {
        const auto& im = ring.image();
        const double c = 0.5 * (im.width - 1), px = c + (c - 0.5) * across, py = c - (c - 0.5) * up;
        int most = 0;
        for (int b = static_cast<int>(py); b <= static_cast<int>(py) + 1; ++b)
            for (int a = static_cast<int>(px); a <= static_cast<int>(px) + 1; ++a)
                most = std::max(most, light(im, a, b));
        return most;
    }
    double side() const { return 0.5 * (ring.image().width - 1) - 0.5; }
};
} // namespace

TEST_CASE("ScopeRing: XY shows a beam that rests as a dot in every picture, however many samples it has", "[gui][scope]")
{
    constexpr std::size_t kRing = 16384;
    const auto [x, y] = GENERATE(std::pair {0.0f, 0.0f}, std::pair {0.3f, -0.2f});
    const float trail = GENERATE(1.0f / 60, 0.08f, 2.0f);
    for (const int samples : {735, 736, 741, 752, 800})
    {
        CAPTURE(x, y, trail, samples);
        const std::vector<float> across(kRing, x), up(kRing, y);
        ScopeView v;
        v.capacity = kRing;
        v.rate = 60.0 * samples;
        v.traces[0].samples = across.data();
        v.traces[1].samples = up.data();
        ScopeRing ring;
        ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
        const auto& im = ring.image();
        for (int f = 0; f < 40; ++f)
        {
            v.total += static_cast<std::uint64_t>(samples);
            ring.take(v, trail);
            ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, trail);
            const float c = 0.5f * static_cast<float>(im.width - 1), reach = c - 0.5f;
            const int px = static_cast<int>(std::lround(c + reach * x)), py = static_cast<int>(std::lround(c - reach * y));
            REQUIRE(level(im, px, py) > 100);
            REQUIRE(level(im, px + 4, py) == 0);
        }
    }
}

TEST_CASE("ScopeRing: XY's light is the time the beam spends, against the speed it has most of the time",
          "[gui][scope]")
{
    for (const float scale : {0.625f, 1.0f})
    {
        CAPTURE(scale);
        // A ring is as bright at every frequency.
        for (const double hz : {60.0, 440.0, 2000.0, 7000.0, 15000.0})
        {
            CAPTURE(hz);
            const Shown ring(sine(hz, 0.8, 90), sine(hz, 0.8, 0), scale);
            for (int k = 0; k < 16; ++k)
                CHECK(ring.at(0.8 * std::cos(kPi2 * k / 16), 0.8 * std::sin(kPi2 * k / 16)) > 0.6 * kFull);
        }
        // Two level lines, each drawn in 48 steps, and a jump of two steps to the other: 24 times as fast.
        const auto across = [](double n) {
            const double t = std::fmod(n, 50.0);
            return t < 48.0 ? -0.8 + 1.6 * t / 48.0 : 0.8 - 1.6 * (t - 48.0) / 2.0;
        };
        const auto up = [](double n) {
            const double t = std::fmod(n, 100.0);
            return t < 48.0 ? 0.6 : t < 50.0 ? 0.6 - 0.6 * (t - 48.0) : t < 98.0 ? -0.6 : -0.6 + 0.6 * (t - 98.0);
        };
        const Shown lines(across, up, scale);
        for (const double x : {-0.6, -0.1, 0.5})
            for (const double y : {-0.6, 0.6})
                CHECK(lines.at(x, y) > 0.6 * kFull);
        const double slow = 1.6 * lines.side() / 48.0, fast = std::hypot(1.6, 1.2) * lines.side() / 2.0;
        for (const double t : {0.3, 0.7}) // of the way of a jump, clear of the other
        {
            const double shown = lines.at(0.8 - 1.6 * t, 0.6 - 1.2 * t), due = 1.5 * slow / fast * kFull;
            CHECK(shown <= 1.2 * due + 1.0);
            CHECK(shown >= 0.5 * due - 1.0);
        }
        // Points where the beam rests for four steps and more, and one step to the next: each a full dot, wherever it
        // falls between the pixels, and the way from one to the next is hardly seen.
        const std::array<double, 5> px {-0.71, 0.33, 0.62, -0.2, 0.05}, py {0.4, 0.77, -0.52, -0.66, 0.1};
        const auto rest = [](const std::array<double, 5>& p) {
            return Way([p](double n) {
                const double t = std::fmod(n, 26.5) / 5.3, late = std::max((t - std::floor(t)) * 5.3 - 4.3, 0.0);
                const auto k = static_cast<std::size_t>(t);
                return p[k] + (p[(k + 1) % 5] - p[k]) * late;
            });
        };
        const Shown dots(rest(px), rest(py), scale);
        for (std::size_t k = 0; k < px.size(); ++k)
            CHECK(dots.at(px[k], py[k]) >= 0.24 * kFull);
        CHECK(dots.at(0.5 * (px[0] + px[1]), 0.5 * (py[0] + py[1])) <= 2.0);
    }
}

TEST_CASE("ScopeRing: XY's light is right soon after the figure changes, and for one that hardly moves", "[gui][scope]")
{
    // Half a second after a slow ring became a fast one of another size.
    const auto slow = sine(100, 0.3, 0), slowUp = sine(100, 0.3, 90);
    const auto fast = sine(7000, 0.8, 0), fastUp = sine(7000, 0.8, 90);
    const auto after = [](const Way& a, const Way& b) {
        return Way([=](double n) { return n < 10 * 735 ? a(n) : b(n); });
    };
    const Shown ring(after(slow, fast), after(slowUp, fastUp), 0.625f, 40);
    for (int k = 0; k < 16; ++k)
        CHECK(ring.at(0.8 * std::cos(kPi2 * k / 16), 0.8 * std::sin(kPi2 * k / 16)) > 0.6 * kFull);
    // The beam rests for most of the time, and goes a pixel or so a step for the rest of it.
    const Way creeps = [](double n) {
        const double t = std::fmod(n, 200.0);
        return t < 120.0 ? 0.0 : t < 160.0 ? 0.3 * (t - 120.0) / 40.0 : 0.3 * (200.0 - t) / 40.0;
    };
    const Shown still(creeps, [](double) { return 0.2; }, 0.625f);
    CHECK(still.at(0.15, 0.2) > 0.6 * kFull);
}

TEST_CASE("ScopeRing: a picture of dots has every one of them", "[gui][scope]")
{
    // The seeds of a sunflower. The beam jumps from one to the next in up to three steps, gets there anywhere between
    // two samples, and rests: of sixty it is at some only once a picture.
    const auto [places, rest] = GENERATE(std::pair {7, 7.29}, std::pair {11, 6.4}, std::pair {60, 4.29}, std::pair {60, 7.29});
    const double jump = GENERATE(1.0, 2.0, 3.0);
    CAPTURE(places, rest, jump);
    const int count = places;
    const auto place = [count](int k, bool x) {
        const double r = 0.85 * std::sqrt((k % count + 0.5) / count), a = 2.399963 * (k % count);
        return r * (x ? std::cos(a) : std::sin(a));
    };
    const auto way = [=, still = rest](bool x) {
        return Way([=](double n) {
            const double t = n / (jump + still);
            const int k = static_cast<int>(t);
            const double gone = std::max((t - k) * (jump + still) - still, 0.0) / jump;
            return place(k, x) + (place(k + 1, x) - place(k, x)) * gone;
        });
    };
    const Shown dots(way(true), way(false), 0.625f);
    const auto& im = dots.ring.image();
    const double c = 0.5 * (im.width - 1);
    int missing = 0; // of the four pixels a place lies between
    for (int k = 0; k < count; ++k)
    {
        const double x = c + (c - 0.5) * place(k, true), y = c - (c - 0.5) * place(k, false);
        const int left = static_cast<int>(x), top = static_cast<int>(y);
        for (int b = top; b <= top + 1; ++b)
            for (int a = left; a <= left + 1; ++a)
            {
                const double part = (1.0 - std::abs(a - x)) * (1.0 - std::abs(b - y));
                missing += light(im, a, b) < 0.9 * part * kFull - 2.0 ? 1 : 0;
            }
    }
    CHECK(missing == 0);
}

TEST_CASE("ScopeRing: the light follows a figure's speed smoothly", "[gui][scope]")
{
    // A ring that turns twenty times as fast from one picture to the next. Its light is right within half a second, and
    // no picture on the way there is much brighter or darker than the one before.
    const auto light = [](int pictures) {
        const auto turns = [](double degrees) {
            return Way([degrees](double n) {
                const double from = 6 * 735, cycles = (std::min(n, from) * 300 + std::max(n - from, 0.0) * 6000) / kRate;
                return 0.8 * std::sin(kPi2 * (cycles + degrees / 360));
            });
        };
        const Shown ring(turns(0), turns(90), 0.625f, pictures);
        double sum = 0.0;
        for (int k = 0; k < 32; ++k)
            sum += ring.at(0.8 * std::cos(kPi2 * k / 32), 0.8 * std::sin(kPi2 * k / 32)) / 32;
        return sum / kFull;
    };
    CHECK(light(6) > 0.7);
    CHECK(light(8) < 0.6); // the second fast one: not at once
    double before = light(8);
    for (int pictures = 9; pictures < 14; ++pictures)
    {
        const double now = light(pictures);
        CAPTURE(pictures, before, now);
        CHECK(now > before - 0.02);
        before = now;
    }
    CHECK(light(40) > 0.7);
}

TEST_CASE("ScopeRing: a stroke ends where the beam leaves it, as bright as it is", "[gui][scope]")
{
    // Two level lines of 48 steps and jumps of two, that begin at a sample or between two.
    for (const double late : {0.0, 0.5, 0.9})
    {
        CAPTURE(late);
        const Way across = [late](double n) {
            const double t = std::fmod(n + 100.0 - late, 50.0);
            return t < 48.0 ? -0.8 + 1.6 * t / 48.0 : 0.8 - 1.6 * (t - 48.0) / 2.0;
        };
        const Way up = [late](double n) {
            const double t = std::fmod(n + 100.0 - late, 100.0);
            return t < 48.0 ? 0.6 : t < 50.0 ? 0.6 - 0.6 * (t - 48.0) : t < 98.0 ? -0.6 : -0.6 + 0.6 * (t - 98.0);
        };
        const Shown lines(across, up, 0.625f);
        const auto& im = lines.ring.image();
        const double c = 0.5 * (im.width - 1), right = c + 0.8 * (c - 0.5);
        const int row = static_cast<int>(std::lround(c - 0.6 * (c - 0.5))), column = static_cast<int>(right) + 1;
        // The pixel its end only reaches in part has that part, and the one after it none.
        const double part = 1.0 - (column - right);
        CHECK(light(im, column, row) > 0.75 * part * kFull);
        CHECK(light(im, column, row) < 1.1 * part * kFull + 1.0);
        CHECK(light(im, column + 1, row) <= 0.12 * kFull);
        // And the jump is as faint from its first pixels on, also where the step it begins in is cut there.
        const double slow = 1.6 * lines.side() / 48.0, jump = 1.6 * lines.side() / 2.0;
        CHECK(lines.at(0.8 - 1.6 * 0.028, 0.6 - 1.2 * 0.028) <= 1.3 * 1.5 * slow / jump * kFull + 1.0);
    }
    // A corner between two fast strokes is no brighter than they are: a triangle beside a slow ring.
    const auto beside = [](bool x) {
        return Way([x](double n) {
            const double t = std::fmod(n, 70.0);
            if (t < 61.0)
                return (x ? -0.5 : 0.0) + 0.3 * (x ? std::cos(kPi2 * t / 61.0) : std::sin(kPi2 * t / 61.0));
            const std::array<double, 4> a = x ? std::array {-0.2, 0.7, 0.7, -0.2} : std::array {0.0, 0.7, -0.7, 0.0};
            const auto k = static_cast<std::size_t>((t - 61.0) / 3.0);
            return a[k] + (a[k + 1] - a[k]) * (t - 61.0 - 3.0 * static_cast<double>(k)) / 3.0;
        });
    };
    const Shown corner(beside(true), beside(false), 0.625f);
    CHECK(corner.at(-0.5, 0.3) > 0.6 * kFull);
    CHECK(corner.at(0.7, 0.7) < 0.4 * kFull);
    CHECK(corner.at(0.7, 0.7) > 0.05 * kFull);
}

TEST_CASE("ScopeRing: a long way is shown as far back at every size of the picture", "[gui][scope]")
{
    // 14 strokes up and down across the picture in one frame, some 22 of its sides long.
    const auto sweep = [](double n) { return 1.8 * (std::fmod(n, 735.0) / 735.0) - 0.9; };
    for (const float scale : {0.625f, 1.0f})
    {
        CAPTURE(scale);
        const auto found = picture(sweep, sine(840.0, 0.8, 0.0), true, scale, 0.5f);
        CHECK(found.dark < 0.002);
    }
}

TEST_CASE("ScopeRing: a dense figure is all there, and one that goes around again and again costs no more light",
          "[gui][scope]")
{
    // Turns that move on by a few pixels each: a donut of 150 in one picture, and a sphere.
    const auto turn = [](double hz, double n) { return kPi2 * hz * n / kRate; };
    const auto donut = [turn](bool x) {
        return Way([=](double n) {
            const double a = turn(60, n), b = turn(9000, n), r = 0.65 + 0.2 * std::cos(b);
            return x ? r * std::cos(a) : r * std::sin(a) + 0.1 * std::sin(b);
        });
    };
    const auto sphere = [turn](bool x) {
        return Way([=](double n) {
            const double a = turn(60, n), b = turn(2220, n), r = 0.9 * std::abs(std::sin(a));
            return x ? r * std::cos(b) : 0.8 * std::cos(a) + 0.2 * r * std::sin(b);
        });
    };
    CHECK(picture(donut(true), donut(false), true, 0.625f, 1.0f / 60).dark < 0.002);
    // As high as 11 and 12 kHz over half the panel and more, once through it in a picture: that is nearly all lit.
    CHECK(picture(sine(kRate / 4, 0.8, 0), sine(kRate / 736, 0.8, 0), true, 0.625f, 1.0f / 60, 256).dark < 0.002);
    CHECK(picture(sine(12000, 0.7, 90), sine(60, 0.8, 0), true, 0.625f, 1.0f / 60, 256).dark < 0.002);
    CHECK(picture(sphere(true), sphere(false), true, 0.625f, 1.0f / 60).dark < 0.002);
    // The same samples turn after turn, with another way between two of them only in the oldest: it is still drawn.
    std::vector<float> x(8192), y(8192);
    ScopeView v;
    v.capacity = 8192;
    v.rate = kRate;
    v.traces[0].samples = x.data();
    v.traces[1].samples = y.data();
    for (; v.total < 800; ++v.total)
    {
        const double a = kPi2 * static_cast<double>(v.total) / 40.0;
        const bool other = v.total >= 200 && v.total < 240;
        x[v.total] = static_cast<float>(0.8 * std::cos(a));
        y[v.total] = static_cast<float>(0.8 * std::sin(a) * (other ? 0.9 : 1.0));
    }
    ScopeRing ring;
    ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
    ring.take(v, 1.0f / 60);
    ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 1.0f / 60);
    const double c = 0.5 * (ring.image().width - 1);
    int least = 255, most = 0;
    for (const double up : {0.8, 0.72, 0.76}) // the turns, the other one, between them
    {
        const int row = static_cast<int>(c - (c - 0.5) * up), column = static_cast<int>(c);
        const int shown = std::max(light(ring.image(), column, row), light(ring.image(), column, row + 1));
        if (up == 0.76)
            most = shown;
        else
            least = std::min(least, shown);
    }
    CHECK(least > 0.45 * GlowPicture::kStroke / 256);
    CHECK(most == 0);

    // What is drawn first may only touch an older turn, at its samples or halfway between them. And it may be fainter.
    double wide = 0.73; // (there the pixels nearest to those places are on it)
    int early = 0;      // before the old turns end the last of them becomes smaller
    const auto after = [&](int turns, double steps, const Way& newX, const Way& newY) {
        const int old = turns * static_cast<int>(steps);
        for (v.total = 0; v.total < 800; ++v.total)
        {
            const auto n = static_cast<double>(v.total);
            // (Next to where the way changes every step is drawn.)
            const double a = kPi2 * n / steps, in = std::clamp((n - old + early) / 25.0, 0.0, 1.0);
            const double out = wide * (0.75 + 0.25 * std::cos(kPi2 / 2 * in));
            x[v.total] = static_cast<float>(n < old ? out * std::cos(a) : newX(n - old));
            y[v.total] = static_cast<float>(n < old ? out * std::sin(a) : newY(n - old));
        }
        ring.clear();
        ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
        ring.take(v, 1.0f / 60);
        ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 1.0f / 60);
    };
    struct Light
    {
        double least = 255.0, mean = 0.0;
    };
    const auto around = [&](double from, int places) { // the old turns
        Light found;
        for (int k = 0; k < places; ++k)
        {
            const double a = kPi2 * (k + from) / places;
            const double px = c + (c - 0.5) * wide * std::cos(a), py = c - (c - 0.5) * wide * std::sin(a);
            const int l = light(ring.image(), static_cast<int>(std::lround(px)), static_cast<int>(std::lround(py)));
            found.least = std::min(found.least, static_cast<double>(l));
            found.mean += static_cast<double>(l) / places;
        }
        return found;
    };
    for (const bool samples : {true, false})
    {
        CAPTURE(samples);
        // Sixteen straight sides, from one of its samples to the next or beside them.
        const double reach = samples ? wide : wide / std::cos(kPi2 / 32);
        const auto side = [=](bool across) {
            return Way([=](double n) {
                const double t = n / 8.0, k = std::floor(t);
                const auto corner = [&](double i) {
                    return reach * (across ? std::cos(kPi2 * i / 16) : std::sin(kPi2 * i / 16));
                };
                return corner(k) + (corner(k + 1) - corner(k)) * (t - k);
            });
        };
        for (const int before : {50, 54, 58, 62})
        {
            CAPTURE(before);
            early = before;
            after(36, 16, side(true), side(false));
            CHECK(around(samples ? 0.5 : 0.0, 16).least > 0.3 * kFull); // (some pass half a pixel from the nearest)
        }
    }
    wide = 0.8;
    after(30, 20, sine(kRate / 8, wide, 90), sine(kRate / 8, wide, 0));
    CHECK(around(0.0, 64).mean > 0.6 * kFull);
}

namespace
{
// Of the pixels under a line from (-0.8, 0.5) to (0.8, 0.6), the share with light.
double shownOf(const Way& across, const Way& up)
{
    std::vector<float> x(4096), y(4096);
    ScopeView v;
    v.capacity = 4096;
    v.rate = kRate;
    v.traces[0].samples = x.data();
    v.traces[1].samples = y.data();
    for (; v.total < 1500; ++v.total)
    {
        x[v.total] = static_cast<float>(across(static_cast<double>(v.total)));
        y[v.total] = static_cast<float>(up(static_cast<double>(v.total)));
    }
    ScopeRing ring;
    ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
    ring.take(v, 1.0f / 60);
    ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 1.0f / 60);
    const auto& im = ring.image();
    const double c = 0.5 * (im.width - 1), reach = c - 0.5;
    int shown = 0, all = 0;
    for (int px = static_cast<int>(c - 0.79 * reach); px < c + 0.79 * reach; ++px, ++all)
    {
        const int py = static_cast<int>(std::lround(c - reach * (0.55 + 0.05 * (px - c) / (0.8 * reach))));
        shown += light(im, px, py) > 0.4 * GlowPicture::kStroke / 256 ? 1 : 0;
    }
    return static_cast<double>(shown) / all;
}
} // namespace

TEST_CASE("ScopeRing: a jump of two or three steps, and strokes as short, are as straight as they are drawn",
          "[gui][scope]")
{
    // Two level lines and quick jumps between them, on samples and between two.
    for (const double late : {0.0, 0.37})
        for (const int quick : {1, 2, 3})
        {
            CAPTURE(late, quick);
            const double turn = 2.0 * (40 + quick);
            const auto at = [=](double n) { return std::fmod(n + late, turn); };
            const auto across = [=](double n) {
                const double t = std::fmod(at(n), turn / 2);
                return t < 40 ? -0.8 + 1.6 * t / 40 : 0.8 - 1.6 * (t - 40) / quick;
            };
            const auto up = [=](double n) {
                const double t = std::fmod(at(n), turn / 2), side = at(n) < turn / 2 ? 0.6 : -0.6;
                return t < 40 ? side : side - 2 * side * (t - 40) / quick;
            };
            CHECK(picture(across, up, true, 0.625f, 1.0f / 60, 256 / quick).stray == 0.0);
        }
    // And soft ones, that are no corners: they bend all the way, first to one side and then to the other, for some just
    // at a sample. The long line after one begins where it should.
    for (const int over : {5, 6, 7, 8, 9})
    {
        CAPTURE(over);
        const auto soft = [over](double low, double high) {
            return Way([=](double n) {
                const double t = std::fmod(n, 47.0 + over);
                return t < 47.0 ? low + (high - low) * t / 47.0
                                : high + (low - high) * (0.5 - 0.5 * std::cos(kPi2 * (t - 47.0) / (2 * over)));
            });
        };
        CHECK(picture(soft(-0.8, 0.8), soft(0.5, 0.6), true, 0.625f, 1.0f / 60).stray == 0.0);
        CHECK(shownOf(soft(-0.8, 0.8), soft(0.5, 0.6)) > 0.998);
    }
    // A small star: ten strokes of three steps each.
    const auto star = [](bool x) {
        return Way([x](double n) {
            const double t = std::fmod(n, 30.0) / 3.0;
            const int k = static_cast<int>(t);
            const auto corner = [x](int i) {
                const double r = i % 2 == 0 ? 0.4 : 0.15, a = kPi2 * (i % 10) / 10 + 0.3;
                return r * (x ? std::cos(a) : std::sin(a));
            };
            return corner(k) + (corner(k + 1) - corner(k)) * (t - k);
        });
    };
    const auto small = picture(star(true), star(false), true, 0.625f, 1.0f / 60);
    CHECK(small.stray == 0.0);
    CHECK(small.dark < 0.001);
}

TEST_CASE("ScopeRing: XY's light is a pixel's distance from the way, whatever it does between samples", "[gui][scope]")
{
    struct Figure
    {
        const char* name;
        Way across, up;
        double off; // the most a pixel's light may be from what its distance gives, of all of it
    };
    const std::vector<Figure> figures {
        {"1 kHz circle", sine(1000, 0.8, 0), sine(1000, 0.8, 90), 0.07},
        {"3 kHz circle", sine(3000, 0.8, 0), sine(3000, 0.8, 90), 0.06},
        {"5 kHz circle", sine(5000, 0.8, 0), sine(5000, 0.8, 90), 0.06},
        {"7 kHz, one lower", sine(7000, 0.8, 0), sine(7000, 0.55, 90), 0.06},
        {"9 kHz circle", sine(9000, 0.8, 0), sine(9000, 0.8, 90), 0.06},
        {"12 kHz circle", sine(12000, 0.8, 0), sine(12000, 0.8, 90), 0.12},
        {"16 kHz circle", sine(16000, 0.8, 0), sine(16000, 0.8, 90), 0.12},
    };
    constexpr std::size_t kRing = 4096;
    for (const auto& figure : figures)
        for (const float scale : {0.625f, 1.0f})
        {
            CAPTURE(figure.name, scale);
            std::vector<float> x(kRing), y(kRing);
            ScopeView v;
            v.capacity = kRing;
            v.rate = kRate;
            v.traces[0].samples = x.data();
            v.traces[1].samples = y.data();
            ScopeRing ring;
            ring.setup({kFace, kFace, kBeam, false, true}, scale);
            for (int f = 0; f < 3; ++f)
            {
                for (int i = 0; i < 735; ++i, ++v.total)
                {
                    x[v.total % kRing] = static_cast<float>(figure.across(static_cast<double>(v.total)));
                    y[v.total % kRing] = static_cast<float>(figure.up(static_cast<double>(v.total)));
                }
                ring.take(v, 10.0f); // hardly any of it dies away
                ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 10.0f);
            }
            const auto& im = ring.image();
            const int side = im.width;
            const double c = 0.5 * (side - 1), reach = c - 0.5;
            std::vector<double> least(static_cast<std::size_t>(side * side), 9.0); // each pixel's distance
            double ax = 0.0, ay = 0.0;
            constexpr int kFine = 40;
            for (int k = 0; k <= 700 * kFine; ++k) // these figures are closed well within that
            {
                const double n = 100.0 + static_cast<double>(k) / kFine;
                const double bx = c + reach * figure.across(n), by = c - reach * figure.up(n);
                const double dx = bx - ax, dy = by - ay, way = dx * dx + dy * dy;
                if (k > 0)
                    for (int py = static_cast<int>(std::min(ay, by)) - 1; py <= static_cast<int>(std::max(ay, by)) + 2; ++py)
                        for (int px = static_cast<int>(std::min(ax, bx)) - 1; px <= static_cast<int>(std::max(ax, bx)) + 2; ++px)
                        {
                            if (px < 0 || py < 0 || px >= side || py >= side)
                                continue;
                            const double t = way > 0.0 ? std::clamp(((px - ax) * dx + (py - ay) * dy) / way, 0.0, 1.0) : 0.0;
                            auto& l = least[static_cast<std::size_t>(py * side + px)];
                            l = std::min(l, std::hypot(px - ax - t * dx, py - ay - t * dy));
                        }
                ax = bx;
                ay = by;
            }
            double off = 0.0;
            for (int py = 0; py < side; ++py)
                for (int px = 0; px < side; ++px)
                {
                    const double wanted = std::max(1.0 - least[static_cast<std::size_t>(py * side + px)], 0.0);
                    off = std::max(off, std::abs(light(im, px, py) * 256.0 / GlowPicture::kStroke - wanted));
                }
            CHECK(off < figure.off);
        }
}

namespace
{
// Steps of a way given as polynomials, each of them drawn into a picture on its own or with those before it.
struct Curves
{
    std::vector<float> x, y, both, powersX, powersY, parts;
    std::vector<int> pieces;
    // From −1 to 1 over a step; where it ends is where the next one begins.
    void add(std::array<double, 6> across, std::array<double, 6> down, int cuts)
    {
        const auto at = [](const std::array<double, 6>& c, double s) {
            return static_cast<float>(c[0] + s * (c[1] + s * (c[2] + s * (c[3] + s * (c[4] + s * c[5])))));
        };
        const auto f = [](double v) { return static_cast<float>(v); };
        if (x.empty())
        {
            x.push_back(at(across, -1.0));
            y.push_back(at(down, -1.0));
        }
        x.push_back(at(across, 1.0));
        y.push_back(at(down, 1.0));
        both.insert(both.end(), {f(across[0]), f(across[1]), f(down[0]), f(down[1])});
        powersX.insert(powersX.end(), {f(across[2]), f(across[3]), f(across[4]), f(across[5])});
        powersY.insert(powersY.end(), {f(down[2]), f(down[3]), f(down[4]), f(down[5])});
        pieces.push_back(cuts);
        parts.push_back(1.0f / static_cast<float>(cuts));
    }
    std::vector<int> drawn(int side, float full) const // the light of every pixel, 0 … 255
    {
        GlowPicture p;
        p.resize(side, true);
        for (int row = 0; row < side; ++row)
            for (int column = 0; column < side; ++column)
                p.ground(column, row) = kFace;
        p.settle(false, kFace, kBeam);
        const int count = static_cast<int>(pieces.size());
        p.strokeSteps({x.data(), y.data(), both.data(), powersX.data(), powersY.data(), pieces.data(), parts.data()},
                      count - 1, count, full);
        p.render(); // only the tiles that were marked
        std::vector<int> all;
        for (int row = 0; row < side; ++row)
            for (int column = 0; column < side; ++column)
                all.push_back(light(p.image(), column, row));
        return all;
    }
};
} // namespace

TEST_CASE("GlowPicture: a curve cut into any pieces lights every pixel by its distance, wide ones and long ones too",
          "[gui][scope]")
{
    constexpr int kSide = 61; // not a whole number of tiles
    constexpr double kAll = GlowPicture::kStroke / 256.0;
    struct Case
    {
        const char* name;
        double length, bend; // of a parabola, in pixels: end to end, and its middle from the straight way
        int cuts;
        double off;
    };
    const std::vector<Case> cases {
        {"as short as a pixel", 0.7, 0.0, 1, 1.1},       // a dot is enough
        {"four pixels", 4.0, 0.0, 1, 0.04},
        {"eight, bent", 8.0, 0.25, 1, 0.09},
        {"thirteen: two blocks", 13.0, 0.25, 1, 0.09},   // eight pixels wide each
        {"thirteen, bent further", 13.0, 0.9, 1, 0.2},
        {"thirty: as lines", 30.0, 0.0, 1, 0.09},        // more than a piece can be
        {"thirty in five", 30.0, 3.0, 5, 0.17},          // where it goes on along the other axis
    };
    for (const auto& c : cases)
        for (int turn = 0; turn < 32; ++turn)
        {
            CAPTURE(c.name, turn);
            const double angle = kPi2 * (turn + 0.2) / 32, dx = std::cos(angle), dy = std::sin(angle);
            const double cx = 28.1 + 0.031 * turn, cy = 28.3 - 0.043 * turn, half = c.length / 2; // over three tiles
            // Off the straight way by bend · (1 − s²).
            Curves curves;
            curves.add({cx - c.bend * dy, half * dx, c.bend * dy, 0.0, 0.0, 0.0},
                       {cy + c.bend * dx, half * dy, -c.bend * dx, 0.0, 0.0, 0.0}, c.cuts);
            const auto lights = curves.drawn(kSide, 1000.0f);
            constexpr int kPoints = 2001;
            constexpr double kFar = 1.8; // from here on a pixel is dark
            std::array<double, kPoints> wayX {}, wayY {};
            for (int k = 0; k < kPoints; ++k)
            {
                const double s = k / 1000.0 - 1.0, b = c.bend * (1.0 - s * s);
                wayX[static_cast<std::size_t>(k)] = cx + half * dx * s - b * dy;
                wayY[static_cast<std::size_t>(k)] = cy + half * dy * s + b * dx;
            }
            const auto [left, right] = std::minmax_element(wayX.begin(), wayX.end());
            const auto [top, bottom] = std::minmax_element(wayY.begin(), wayY.end());
            double off = 0.0, stray = 0.0;
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x)
                {
                    double least = 99.0, along = 0.0;
                    // Only for pixels the way may be near: the ARM suite's emulator needs half an hour for all of them.
                    if (x > *left - kFar && x < *right + kFar && y > *top - kFar && y < *bottom + kFar)
                    {
                        std::size_t nearest = 0;
                        double square = 1e9;
                        for (std::size_t k = 0; k < wayX.size(); ++k)
                        {
                            const double ax = wayX[k] - x, ay = wayY[k] - y, d = ax * ax + ay * ay;
                            if (d < square)
                            {
                                square = d;
                                nearest = k;
                            }
                        }
                        least = std::sqrt(square);
                        along = static_cast<double>(nearest) / 1000.0 - 1.0;
                    }
                    const double found = lights[static_cast<std::size_t>(y * kSide + x)] / kAll;
                    if (std::abs(along) < 1.0 - 2.0 / c.length) // its ends are the next one's as well
                        off = std::max(off, std::abs(found - std::max(1.0 - least, 0.0)));
                    if (least > kFar)
                        stray = std::max(stray, found);
                }
            CHECK(off < c.off);
            CHECK(stray == 0.0);
        }
}

TEST_CASE("GlowPicture: a curve that comes back on its way is lit at its tip, and a bent one by its own length",
          "[gui][scope]")
{
    constexpr int kSide = 61;
    constexpr double kAll = GlowPicture::kStroke / 256.0;
    double tip = 0.0, least = 1.0, most = 0.0;
    for (int turn = 0; turn < 64; ++turn)
    {
        const double angle = kPi2 * (turn + 0.2) / 64, dx = std::cos(angle), dy = std::sin(angle);
        const double tx = 40.0 + 0.137 * turn, ty = 20.0 + 0.211 * turn; // anywhere between pixels
        // There, and at once back by the same way.
        Curves back;
        back.add({tx - 3 * dx, 3 * dx, 0.0, 0.0, 0.0, 0.0}, {ty - 3 * dy, 3 * dy, 0.0, 0.0, 0.0, 0.0}, 1);
        back.add({tx - 3 * dx, -3 * dx, 0.0, 0.0, 0.0, 0.0}, {ty - 3 * dy, -3 * dy, 0.0, 0.0, 0.0, 0.0}, 1);
        auto lights = back.drawn(kSide, 1000.0f);
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
            {
                const double s = std::clamp((x - tx) * dx + (y - ty) * dy, -6.0, 0.0);
                const double wanted = std::max(1.0 - std::hypot(tx + s * dx - x, ty + s * dy - y), 0.0);
                if (s > -4.0)
                    tip = std::max(tip, std::abs(lights[static_cast<std::size_t>(y * kSide + x)] / kAll - wanted));
            }
        // 3.6 pixels from end to end, and half a one from that in the middle: 3.78 long.
        Curves bent;
        bent.add({30.0 + 0.1 * turn - 0.5 * dy, 1.8 * dx, 0.5 * dy, 0.0, 0.0, 0.0},
                 {30.0 + 0.5 * dx, 1.8 * dy, -0.5 * dx, 0.0, 0.0, 0.0}, 1);
        lights = bent.drawn(kSide, 3.5f);
        const double found = *std::max_element(lights.begin(), lights.end()) / kAll;
        least = std::min(least, found);
        most = std::max(most, found);
    }
    CAPTURE(tip, least, most);
    CHECK(tip < 0.2);
    CHECK(most < 0.95); // 0.97 if it were as long as from end to end
    CHECK(least > 0.6);
}

TEST_CASE("GlowPicture: a mirrored picture is the same light the other way round, and twice is as before", "[gui][scope]")
{
    for (const int side : {64, 61})
    {
        GlowPicture p;
        p.resize(side, true);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                p.ground(x, y) = kFace;
        p.settle(false, kFace, kBeam);
        p.strokeLine(3.2f, 5.1f, 40.7f, 20.4f); // nowhere near the same either way
        p.strokeLine(40.7f, 20.4f, 45.0f, 59.9f);
        const auto lights = [&] {
            p.render();
            std::vector<int> all;
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                    all.push_back(light(p.image(), x, y));
            return all;
        };
        const auto before = lights();
        CHECK(*std::max_element(before.begin(), before.end()) > 60);
        for (const auto& [flipX, flipY] : {std::pair {true, false}, std::pair {false, true}, std::pair {true, true}})
        {
            CAPTURE(side, flipX, flipY);
            p.mirror(flipX, flipY);
            const auto now = lights();
            int wrong = 0;
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                {
                    const int from = (flipY ? side - 1 - y : y) * side + (flipX ? side - 1 - x : x);
                    wrong += now[static_cast<std::size_t>(y * side + x)] != before[static_cast<std::size_t>(from)] ? 1 : 0;
                }
            CHECK(wrong == 0);
            p.mirror(flipX, flipY);
            CHECK(lights() == before);
        }
    }
}

namespace
{
// What the graphics processor holds of a picture: all of it, or the parts that changed when it has the one before (as
// GlesRenderer::upload does).
struct Screen
{
    std::vector<std::uint32_t> px;
    std::uint64_t serial = 0;
    long taken = 0; // pixels, the last time
    std::size_t parts = 0;

    void show(const gui::Image& im)
    {
        taken = 0;
        parts = 0;
        if (im.serial == serial)
            return;
        const gui::ImageRect all {0, 0, im.width, im.height};
        const bool next = im.serial == serial + 1 && ! im.dirty.empty();
        px.resize(static_cast<std::size_t>(im.width) * im.height);
        for (const auto& r : next ? im.dirty : std::span<const gui::ImageRect>(&all, 1))
        {
            REQUIRE((r.w > 0 && r.h > 0 && r.x + r.w <= im.width && r.y + r.h <= im.height));
            for (int y = r.y; y < r.y + r.h; ++y)
                std::copy_n(im.pixels + y * im.stride + r.x, r.w, px.data() + y * im.width + r.x);
            taken += long {r.w} * r.h;
            ++parts;
        }
        serial = im.serial;
    }
    bool shows(const gui::Image& im) const
    {
        return px.size() == static_cast<std::size_t>(im.width) * im.height &&
               std::equal(px.begin(), px.end(), im.pixels);
    }
};
void ground(GlowPicture& p, int side, std::uint32_t face)
{
    p.level(face);
    for (int n = 0; n < side; ++n)
        p.ground(n, side / 2) = p.ground(side / 2, n) = 0xFF303030u; // a grid: not every tile is bare
}
} // namespace

TEST_CASE("GlowPicture: a screen that takes only the parts that changed shows the picture, whatever is done with it",
          "[gui][scope]")
{
    const int side = GENERATE(300, 260, 61);
    const bool uniform = GENERATE(true, false);
    CAPTURE(side, uniform);
    GlowPicture p, other; // the other one takes numbers in between now and then
    for (auto* q : {&p, &other})
    {
        q->resize(side, uniform);
        ground(*q, side, kFace);
        for (int y = 0; ! uniform && y < side; ++y)
            for (int x = 0; x < side; ++x)
                q->ink(x, y) = 0xFF4080C0u + static_cast<std::uint32_t>(x);
        q->settle(false, kFace, kBeam);
    }
    Screen screen;
    std::mt19937 rng(static_cast<std::uint32_t>(side));
    // Two random numbers never stand in one call: compilers differ in which argument comes first, and so in the run.
    const auto at = [&] { return static_cast<float>(rng() % 4096) / 4096.0f * static_cast<float>(side - 1); };
    std::size_t most = 0;
    long partly = 0;
    for (int frame = 0; frame < 700; ++frame)
    {
        CAPTURE(frame);
        const auto what = rng() % 40;
        if (what == 0)
            p.clear();
        else if (what == 1)
        {
            const bool across = rng() % 2 != 0, down = rng() % 2 != 0;
            p.mirror(across, down);
        }
        else if (what == 2) // other colours
        {
            const auto face = 0xFF000000u | (rng() % 3) * 0x080808u;
            ground(p, side, face);
            p.settle(rng() % 2 != 0, face, 0xFF00FF80u);
        }
        else if (what == 3)
            other.render();
        else if (what == 4)
        {
            other.add(5.0f, 5.0f, 9000.0f);
            other.render();
        }
        if (frame / 60 % 3 != 2) // a while without any light
        {
            const float x = at(), y = at();
            for (auto n = rng() % 4; n > 0; --n)
            {
                const float toX = at(), toY = at();
                p.strokeLine(x, y, toX, toY);
            }
            const float addX = at(), addY = at(), light = static_cast<float>(rng() % 60000);
            p.add(addX, addY, light);
            const float dotX = at(), dotY = at();
            p.dot(dotX, dotY);
        }
        p.fade(1.0f / 60, rng() % 20 == 0 ? 1e-4f : 0.05f);
        p.render();
        if (rng() % 9 == 0)
            continue; // a frame that is not shown
        screen.show(p.image());
        REQUIRE(screen.shows(p.image()));
        most = std::max(most, screen.parts);
        partly += screen.taken > 0 && screen.taken < long {side} * side ? 1 : 0;
    }
    CHECK(most <= 4);
    CHECK(partly > 100);
}

TEST_CASE("GlowPicture: a small light is a small part to take, and none when nothing changes", "[gui][scope]")
{
    constexpr int kSide = 300;
    GlowPicture p;
    p.resize(kSide, true);
    ground(p, kSide, kFace);
    p.settle(false, kFace, kBeam);
    Screen screen;
    const auto frame = [&](float seconds) {
        p.fade(seconds, 0.05f);
        p.render();
        screen.show(p.image());
        REQUIRE(screen.shows(p.image()));
    };
    frame(0.0f);
    CHECK(screen.taken == kSide * kSide); // the first
    const auto dark = p.image().serial;
    for (int n = 0; n < 5; ++n)
        frame(1.0f / 60);
    CHECK(p.image().serial == dark); // silence: the same picture, so nothing is redrawn or sent
    p.dot(20.0f, 30.0f);
    frame(0.0f);
    CHECK(screen.taken == 64);
    p.dot(280.0f, 285.0f); // the other corner: two parts, not all that is between them
    frame(0.0f);
    CHECK(screen.parts == 2);
    CHECK(screen.taken == 2 * 64);
    for (int n = 0; n < 60; ++n)
    {
        frame(1.0f / 60);
        CHECK(screen.taken <= 2 * 64); // nor when they go out
    }
    CHECK(screen.taken == 0);
    // Rows that lie over one another are one part. Of more than four, those are one that waste least.
    const auto only = [&](std::initializer_list<std::pair<int, int>> tiles) {
        for (int n = 0; n < 3; ++n) // what was there goes
        {
            p.fade(1.0f, 1e-4f);
            p.render();
            screen.show(p.image());
        }
        for (const auto& [row, column] : tiles)
            p.dot(8.0f * static_cast<float>(column) + 3.5f, 8.0f * static_cast<float>(row) + 1.5f);
        p.render();
        screen.show(p.image());
        REQUIRE(screen.shows(p.image()));
    };
    only({{3, 10}, {4, 10}, {5, 11}, {6, 11}, {7, 12}});
    CHECK(screen.parts == 1);
    CHECK(screen.taken == 5 * 3 * 64);
    only({{0, 0}, {12, 30}, {14, 0}, {26, 30}, {36, 0}});
    CHECK(screen.parts == 4);
    CHECK(screen.taken == (3 + 3 * 31) * 64);
    // Nearly whole rows are whole ones: those need no copying together.
    only({{20, 2}, {20, 35}});
    CHECK(screen.parts == 1);
    CHECK(screen.taken == 8 * kSide);
    only({{20, 3}, {20, 34}});
    CHECK(screen.taken == 32 * 64);
    // A beam at rest is the same picture again: nothing to send, until it goes elsewhere or something else happens.
    const auto rest = [&](float x) {
        p.fade(1.0f, 1e-4f);
        p.dot(x, 100.0f);
        p.render();
        screen.show(p.image());
        REQUIRE(screen.shows(p.image()));
        return screen.taken;
    };
    CHECK(rest(100.0f) > 0);
    CHECK(rest(100.0f) > 0); // (the lights before are gone from the tiles that may have changed)
    CHECK(rest(100.0f) == 0);
    CHECK(rest(100.0f) == 0);
    CHECK(rest(100.25f) > 0);
    CHECK(rest(108.25f) > 0); // the same in the next tile
    CHECK(rest(108.25f) > 0);
    CHECK(rest(108.25f) == 0);
    p.clear();
    CHECK(rest(108.25f) > 0);
    CHECK(rest(108.25f) == 0);
    p.clear();
    screen.show(p.image()); // dark, and seen so
    REQUIRE(screen.shows(p.image()));
    CHECK(rest(108.25f) > 0);
    CHECK(rest(108.25f) == 0);
    // The same again after another picture than that was shown: a stroke over many tiles, and the beam brighter.
    p.strokeLine(20.0f, 100.0f, 280.0f, 100.0f);
    p.render();
    screen.show(p.image());
    p.fade(1.0f, 1e-4f);
    p.strokeLine(107.0f, 100.0f, 110.0f, 101.0f);
    p.render(); // the others go out
    screen.show(p.image());
    REQUIRE(screen.shows(p.image()));
    CHECK(rest(108.25f) > 0);
    p.settle(false, kFace, 0xFF00FF80u);
    CHECK(rest(108.25f) > 0);
    CHECK(rest(108.25f) == 0);
    // Until the last of the light has gone the screen follows, then nothing goes to it any more.
    for (int n = 0; n < 60; ++n)
        frame(1.0f / 60);
    CHECK(std::ranges::all_of(screen.px, [](std::uint32_t c) { return c == kFace || c == 0xFF303030u; }));
    CHECK(screen.taken == 0);
}

TEST_CASE("GlowPicture: light too faint to show is no change, whether it comes or goes", "[gui][scope]")
{
    constexpr int kSide = 300;
    GlowPicture p;
    p.resize(kSide, true);
    p.level(kFace);
    p.settle(false, kFace, kBeam);
    p.render();
    const auto dark = [&p] {
        const auto& im = p.image();
        return std::all_of(im.pixels, im.pixels + kSide * kSide, [](std::uint32_t c) { return c == kFace; });
    };
    auto serial = p.image().serial;
    p.add(50.0f, 60.0f, 90.0f);
    p.render();
    CHECK(p.image().serial == serial);
    p.strokeLine(5.0f, 5.0f, 290.0f, 250.0f);
    p.render();
    CHECK(p.image().serial != serial);
    REQUIRE_FALSE(dark());
    int faint = 0;
    for (int n = 0; n < 200; ++n)
    {
        const bool gone = dark();
        serial = p.image().serial;
        p.fade(1.0f / 60, 0.05f);
        p.render();
        faint += gone ? 1 : 0;
        if (gone)
            REQUIRE(p.image().serial == serial);
    }
    CHECK(dark());
    CHECK(faint > 3);
    // After clear() too, where there had been more.
    p.strokeLine(5.0f, 5.0f, 290.0f, 250.0f);
    p.render();
    p.clear();
    serial = p.image().serial;
    p.add(50.0f, 5.0f + 45.0f * 245.0f / 285.0f, 90.0f);
    p.render();
    CHECK(p.image().serial == serial);
    CHECK(dark());
}

TEST_CASE("GlowPicture: a picture that was cleared is taken as a whole", "[gui][scope]")
{
    constexpr int kSide = 260;
    GlowPicture p;
    p.resize(kSide, true);
    ground(p, kSide, kFace);
    p.settle(false, kFace, kBeam);
    Screen screen;
    p.strokeLine(10.0f, 10.0f, 250.0f, 240.0f);
    p.render();
    screen.show(p.image());
    p.dot(200.0f, 20.0f); // the last change is a part of it all
    p.render();
    screen.show(p.image());
    p.clear();
    p.render(); // nothing to do
    screen.show(p.image());
    CHECK(screen.shows(p.image()));
    CHECK(screen.taken == kSide * kSide);
}

TEST_CASE("ScopeRing: PHASE's grid is an edge, the axes and a circle, the same on all four sides", "[gui][scope]")
{
    for (const float scale : {0.25f, 0.4f, 0.625f, 0.8125f, 1.0f, 0.3f})
    {
        CAPTURE(scale);
        ScopeRing ring;
        ring.setup({0xFF000000u, 0xFF0000FFu, 0xFFFFFFFFu, false, false}, scale);
        const auto& im = ring.image();
        const int side = im.width;
        const double c = 0.5 * side, radius = static_cast<double>(ScopeRing::kReach) * c;
        int wrong = 0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
            {
                const double dx = std::abs(x + 0.5 - c), dy = std::abs(y + 0.5 - c);
                const auto cover = [](double d) { return std::clamp(1.0 - std::abs(d), 0.0, 1.0); };
                const double grid =
                    std::max({0.55 * cover(std::max(dx, dy) - (c - 0.5)), 0.45 * cover(std::min(dx, dy)),
                              0.45 * cover(std::hypot(dx, dy) - radius)});
                wrong += std::abs(level(im, x, y) - 255.0 * grid) > 1.6 ? 1 : 0;
            }
        CHECK(wrong == 0);
    }
}

TEST_CASE("GlowPicture: a trail of one frame leaves nothing of a picture that was lit all over", "[gui][scope]")
{
    for (const int side : {64, 61})
    {
        GlowPicture p;
        p.resize(side, true);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                p.ground(x, y) = kFace;
        p.settle(false, kFace, kBeam);
        for (int y = 0; y < side; ++y)
            p.strokeLine(0.0f, static_cast<float>(y), static_cast<float>(side - 1), static_cast<float>(y));
        p.render();
        CHECK(light(p.image(), 7, 7) > 60);
        p.fade(1.0f / 60, 1e-4f);
        p.render();
        int left = 0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                left += light(p.image(), x, y) != 0 ? 1 : 0;
        CHECK(left == 0);
    }
}

TEST_CASE("GlowPicture: light fades until a screen shows none of it", "[gui][scope]")
{
    for (const int side : {64, 61})
    {
        GlowPicture p;
        p.resize(side, true);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                p.ground(x, y) = kFace;
        p.settle(false, kFace, kBeam);
        p.add(20.0f, 20.0f, 65535.0f);
        p.add(static_cast<float>(side - 2), 20.0f, 65535.0f);
        p.fade(1.0f, 1.0f / std::log(80.0f)); // an 80th of 255 levels is left
        p.render();
        CHECK(light(p.image(), 20, 20) == 3); // (which still shows)
        CHECK(light(p.image(), side - 2, 20) == 3);
        p.fade(1.0f, 1.0f / std::log(5.0f));
        p.render();
        CHECK(level(p.image(), 20, 20) == 0);
        CHECK(level(p.image(), side - 2, 20) == 0);
    }
}

TEST_CASE("GlowPicture: a curve that leaves the picture is drawn up to its edge", "[gui][scope]")
{
    constexpr int kSide = 61;
    constexpr double kAll = GlowPicture::kStroke / 256.0;
    for (const bool inwards : {false, true}) // so the first point is off it, or the last one
        for (int turn = 0; turn < 32; ++turn)
        {
            CAPTURE(inwards, turn);
            const double angle = kPi2 * (turn + 0.2) / 32, dx = std::cos(angle), dy = std::sin(angle);
            const double cx = 30.3 + 30.0 * dx, cy = 29.8 + 30.0 * dy, half = inwards ? -25.0 : 25.0;
            Curves curves;
            curves.add({cx, half * dx, 0.0, 0.0, 0.0, 0.0}, {cy, half * dy, 0.0, 0.0, 0.0, 0.0}, 7);
            const auto lights = curves.drawn(kSide, 1000.0f);
            double off = 0.0;
            for (int y = 2; y < kSide - 2; ++y)
                for (int x = 2; x < kSide - 2; ++x)
                {
                    const double s = std::clamp((x - cx) * dx + (y - cy) * dy, -25.0, 25.0);
                    const double wanted = std::max(1.0 - std::hypot(cx + s * dx - x, cy + s * dy - y), 0.0);
                    if (s > -23.0) // it ends there, where the next one would go on
                        off = std::max(off, std::abs(lights[static_cast<std::size_t>(y * kSide + x)] / kAll - wanted));
                }
            CHECK(off < 0.09);
        }
}

TEST_CASE("GlowPicture: a fast curve is dim all along, however many pieces it has", "[gui][scope]")
{
    constexpr int kSide = 200;
    constexpr double kAll = GlowPicture::kStroke / 256.0;
    for (int count = 1; count <= GlowPicture::kMostSteps; ++count) // so the last four are of one, two, three or four
        for (const bool back : {false, true})
        {
            CAPTURE(count, back);
            // Around a circle, thirty pixels to a step, its polynomials those of a sine and a cosine there.
            Curves curves;
            const double radius = 80.0, half = (back ? -15.0 : 15.0) / radius;
            for (int i = 0; i < count; ++i)
            {
                const double a = 0.4 + 2.0 * half * i, s = radius * std::sin(a), c = radius * std::cos(a);
                const double h2 = half * half, h3 = h2 * half, h4 = h2 * h2, h5 = h4 * half;
                curves.add({100.0 + c, -s * half, -c * h2 / 2, s * h3 / 6, c * h4 / 24, -s * h5 / 120},
                           {100.0 + s, c * half, -s * h2 / 2, -c * h3 / 6, s * h4 / 24, c * h5 / 120}, 5);
            }
            const auto lights = curves.drawn(kSide, 7.5f);
            const double most = *std::max_element(lights.begin(), lights.end()) / kAll;
            CHECK(most < 0.27);
            CHECK(most > 0.23);
        }
}

TEST_CASE("GlowPicture: a line lights every pixel by its distance from it, at any angle and over the edge",
          "[gui][scope]")
{
    constexpr int side = 61; // not a whole number of tiles
    const auto drawn = [](bool plain, float x0, float y0, float x1, float y1) {
        std::vector<int> levels;
        GlowPicture p;
        p.resize(side, true);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                p.ground(x, y) = ! plain && x % 8 == 3 && y % 8 == 5 ? kFace + 0x100u : kFace; // no other blue
        p.settle(false, kFace, kBeam);
        p.strokeLine(x0, y0, x1, y1);
        p.render();
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                levels.push_back(level(p.image(), x, y));
        return levels;
    };
    // The level a light of 1 − distance shows as: measured on level lines, whose distances are known.
    std::vector<int> tone;
    for (int i = 0; i <= 100; ++i)
    {
        const float y = 30.0f + static_cast<float>(100 - i) / 100.0f;
        tone.push_back(drawn(true, 10.0f, y, 50.0f, y)[static_cast<std::size_t>(30 * side + 30)]);
    }
    REQUIRE(tone.front() == 0);
    REQUIRE(tone.back() > 200);
    REQUIRE(std::is_sorted(tone.begin(), tone.end()));

    for (int turn = 0; turn < 48; ++turn)
        for (const double shift : {0.0, 0.37})
        {
            CAPTURE(turn, shift);
            // Through the middle and over the edges.
            const double angle = kPi2 * (turn + shift) / 48, dx = std::cos(angle), dy = std::sin(angle);
            const double cx = 30.0 + shift, cy = 30.0 - shift / 2;
            const auto at = [](double v) { return static_cast<float>(v); };
            const auto levels =
                drawn(turn % 2 == 0, at(cx - 90 * dx), at(cy - 90 * dy), at(cx + 90 * dx), at(cy + 90 * dy));
            int wrong = 0;
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                {
                    const double light = std::max(1.0 - std::abs((x - cx) * dy - (y - cy) * dx), 0.0) * 100;
                    const auto low = static_cast<std::size_t>(std::clamp(light - 2.0, 0.0, 100.0));
                    const auto high = static_cast<std::size_t>(std::clamp(light + 3.0, 0.0, 100.0));
                    const int l = levels[static_cast<std::size_t>(y * side + x)];
                    wrong += l < tone[low] || l > tone[high] ? 1 : 0;
                }
            CHECK(wrong == 0);
        }

    const float none = std::numeric_limits<float>::quiet_NaN(), endless = std::numeric_limits<float>::infinity();
    const auto dark = [](const std::vector<int>& levels) {
        return std::all_of(levels.begin(), levels.end(), [](int l) { return l == 0; });
    };
    CHECK(dark(drawn(true, none, 0.0f, 10.0f, 10.0f)));
    CHECK(dark(drawn(true, 5.0f, 5.0f, endless, 10.0f)));
    CHECK(dark(drawn(true, -9.0f, -5.0f, -3.0f, 90.0f)));
    CHECK(dark(drawn(true, -20.0f, 30.0f, 20.0f, 90.0f)) == false);
    CHECK_FALSE(dark(drawn(true, 20.4f, 20.4f, 20.6f, 20.5f))); // shorter than a pixel
}

TEST_CASE("GlowPicture: a line right on the edge stays in the picture", "[gui][scope]")
{
    for (const int side : {8, 61, 64, 260, 300, 416, 480}) // whole tiles and not
    {
        CAPTURE(side);
        const auto end = static_cast<float>(side), middle = 0.5f * end;
        for (const float edge : {-1.0f, 0.0f, end - 1.0f, end})
            for (const bool down : {false, true})
                for (const float turn : {0.0f, 0.4f, -0.4f})
                {
                    CAPTURE(edge, down, turn);
                    GlowPicture p;
                    p.resize(side, true);
                    std::fill_n(&p.ground(0, 0), side * side, kFace);
                    p.settle(false, kFace, kBeam);
                    const auto line = [&](float from, float to) {
                        if (down)
                            p.strokeLine(edge, from, edge + turn, to);
                        else
                            p.strokeLine(from, edge, to, edge + turn);
                    };
                    line(-20.0f, end + 20.0f); // over both ends, then short ones up to a corner
                    line(end - 3.0f, end);
                    line(end - 0.5f, end + 0.2f);
                    line(middle, middle + 6.0f);
                    p.render();
                    const int at = std::clamp(static_cast<int>(edge), 0, side - 1), half = side / 2;
                    const int lit = down ? level(p.image(), at, half) : level(p.image(), half, at);
                    CHECK((lit > 0) == (edge == 0.0f || edge == end - 1.0f || (edge < 0.0f ? turn > 0.0f : turn < 0.0f)));
                }
    }
}

TEST_CASE("GlowPicture: where the light has gone the ground is back, and faint light adds up", "[gui][scope]")
{
    const bool bare = GENERATE(false, true); // nothing on the face
    constexpr int side = 45;
    GlowPicture p;
    const auto groundOf = [bare](int x, int y) {
        return bare             ? static_cast<std::uint32_t>(kFace)
               : x % 11 == 0    ? 0xFF404040u
               : y % 3 == 0     ? kFace + 0x10u
                                : static_cast<std::uint32_t>(kFace);
    };
    p.resize(side, true);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            p.ground(x, y) = groundOf(x, y);
    p.settle(false, kFace, kBeam);
    const auto dark = [&] {
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                if (p.image().pixels[y * side + x] != groundOf(x, y))
                    return false;
        return true;
    };
    p.strokeLine(3.0f, 4.0f, 41.0f, 30.0f);
    p.render();
    CHECK(p.glowing());
    CHECK_FALSE(dark());
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            if (std::abs((x - 3) * 26 - (y - 4) * 38) > 3 * 46) // three pixels from the line, in its tiles too
                REQUIRE(p.image().pixels[y * side + x] == groundOf(x, y));
    p.fade(1.0f, 0.2f); // under one level of what a screen shows
    p.render();
    CHECK_FALSE(p.glowing());
    CHECK(dark());

    // A slow signal on a long trail: a frame of it is too faint to show, and many are not. The level is their sum's.
    const auto shine = [&p] { // how far the pixel is from the face, over its three colours
        const auto pixel = p.image().pixels[16 * side + 20];
        int far = 0;
        for (const int colour : {0, 8, 16})
            far += std::abs(static_cast<int>(pixel >> colour & 0xFFu) - static_cast<int>(kFace >> colour & 0xFFu));
        return far;
    };
    const auto shineOf = [&](float light) {
        p.clear();
        p.add(20.0f, 16.0f, light);
        p.render();
        return shine();
    };
    float sum = 0.0f;
    p.clear();
    for (int frame = 0; frame < 60; ++frame)
    {
        sum = sum * std::exp(-1.0f / 30.0f) + 120.0f;
        p.fade(1.0f / 60.0f, 0.5f);
        p.add(20.0f, 16.0f, 120.0f);
        p.render();
        if (frame == 0)
            CHECK(dark());
    }
    CHECK(p.glowing());
    const auto shown = shine();
    CHECK(shown >= shineOf(sum - 256.0f));
    CHECK(shown <= shineOf(sum + 256.0f));
    CHECK(shineOf(sum - 256.0f) > shineOf(255.0f));
    CHECK(shineOf(200.0f) == 0);
    p.fade(1.0f, 0.2f); // it fades unseen too
    p.add(20.0f, 16.0f, 200.0f);
    p.render();
    CHECK(shine() == 0);
}

TEST_CASE("ScopeRing: XY lights a sharp corner's own tip, wherever it falls", "[gui][scope]")
{
    // A needle that lies across the picture, its tips between two samples and anywhere between two pixels.
    for (int j = 0; j < 16; ++j)
    {
        const double reach = 0.7 + j * 0.0009, late = 0.23 * (j % 5); // the same between the samples each time around
        const auto way = [late](double n, std::array<double, 4> corners) {
            const double t = std::fmod(n + late, 211.0) / 52.75;
            const auto k = static_cast<std::size_t>(t);
            return corners[k] + (corners[(k + 1) % 4] - corners[k]) * (t - static_cast<double>(k));
        };
        constexpr std::size_t kRing = 4096;
        std::vector<float> x(kRing), y(kRing);
        ScopeView v;
        v.capacity = kRing;
        v.rate = kRate;
        v.traces[0].samples = x.data();
        v.traces[1].samples = y.data();
        for (; v.total < 1500; ++v.total)
        {
            x[v.total] = static_cast<float>(way(static_cast<double>(v.total), {-reach, 0.0, reach, 0.0}));
            y[v.total] = static_cast<float>(way(static_cast<double>(v.total), {0.003, 0.1, 0.003, -0.1}));
        }
        ScopeRing ring;
        ring.setup({kFace, kFace, kBeam, false, true}, 0.625f);
        ring.take(v, 0.0167f);
        ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 0.0167f);
        const double c = 0.5 * (ring.image().width - 1);
        for (const double side : {-1.0, 1.0})
        {
            const double px = c + side * (c - 0.5) * reach, py = c - (c - 0.5) * 0.003;
            const auto ix = std::lround(px), iy = std::lround(py);
            const double apart = std::hypot(px - static_cast<double>(ix), py - static_cast<double>(iy));
            CAPTURE(j, side, apart);
            CHECK(light(ring.image(), static_cast<int>(ix), static_cast<int>(iy)) >
                  0.5 * (1.0 - apart) * GlowPicture::kStroke / 256);
        }
    }
}

namespace
{
// A way as GlowPicture reads it.
struct Rows
{
    std::array<float, GlowPicture::kLines + 4> x {}, y {}, steps {};
    int lines = 0;
    void stroke(GlowPicture& p, GlowPicture::Beam beam = {}) const
    {
        p.strokeWay(x.data(), y.data(), steps.data(), lines, beam);
    }
    void add(GlowPicture& p, GlowPicture::Beam beam) const { p.addWay(x.data(), y.data(), steps.data(), lines, beam); }
};
template <std::size_t N> Rows rows(const std::array<Spot, N>& ends)
{
    static_assert(N <= GlowPicture::kLines + 1);
    Rows r;
    r.lines = static_cast<int>(N) - 1;
    for (std::size_t i = 0; i < r.x.size(); ++i)
    {
        const auto& at = ends[std::min(i, N - 1)];
        r.x[i] = static_cast<float>(at.x) / static_cast<float>(Spot::kOne);
        r.y[i] = static_cast<float>(at.y) / static_cast<float>(Spot::kOne);
        r.steps[i] = 1.0f;
    }
    return r;
}
} // namespace

TEST_CASE("GlowPicture: a way of lines is its lines, and light on it is as many dots of light", "[gui][scope]")
{
    constexpr int side = 90, lines = 16;
    const auto dark = [](GlowPicture& p) {
        p.resize(side, true);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                p.ground(x, y) = kFace;
        p.settle(false, kFace, kBeam);
    };
    const auto pixels = [](int v) { return static_cast<float>(v) / static_cast<float>(Spot::kOne); };
    // A line begins with a dot, whose light at the pixels beside it is up to an eighth more than the line's own. In a
    // way only those have one where a pixel would be nobody's.
    const auto apart = [](const GlowPicture& way, const GlowPicture& alone) {
        int wrong = 0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
            {
                // (Bright ones share a colour with the next one or two.)
                const int more = light(way.image(), x, y) - light(alone.image(), x, y);
                wrong += more > 2 || more < -GlowPicture::kStroke / 256 / 8 - 2 ? 1 : 0;
            }
        return wrong;
    };
    std::mt19937 random {11};
    for (int round = 0; round < 72; ++round)
    {
        CAPTURE(round);
        // Short ones about the picture, long ones over its edge, and some from far off.
        const int most = Spot::kOne << round % 12;
        std::uniform_int_distribution<int> step {-most, most};
        std::array<Spot, lines + 1> ends {Spot {40 * Spot::kOne, 50 * Spot::kOne}};
        for (std::size_t i = 1; i < ends.size(); ++i)
            ends[i] = {ends[i - 1].x + step(random), ends[i - 1].y + step(random)};
        GlowPicture way, alone;
        dark(way);
        dark(alone);
        rows(ends).stroke(way, {0.0f, 0.0f, 1.0f});
        for (std::size_t i = 0; i < lines; ++i)
            alone.strokeLine(pixels(ends[i].x), pixels(ends[i].y), pixels(ends[i + 1].x), pixels(ends[i + 1].y));
        way.render();
        alone.render();
        CHECK(apart(way, alone) == 0);
    }
    // A straight one in pieces of any length up to four pixels and a half is as it is in one piece, all along it.
    for (int turn = 0; turn < 96; ++turn)
        for (const double shift : {0.0, 0.41})
        {
            CAPTURE(turn, shift);
            const double angle = kPi2 * (turn + shift) / 96, dx = std::cos(angle), dy = std::sin(angle);
            std::uniform_real_distribution<double> piece {0.2, 4.5};
            std::array<double, lines + 1> to {};
            for (std::size_t i = 1; i < to.size(); ++i)
                to[i] = to[i - 1] + piece(random);
            const auto at = [&](double far) {
                const double from = far - to.back() / 2;
                return Spot {static_cast<int>((44.0 + 3 * shift + from * dx) * Spot::kOne),
                             static_cast<int>((44.0 - 7 * shift + from * dy) * Spot::kOne)};
            };
            std::array<Spot, lines + 1> ends;
            std::transform(to.begin(), to.end(), ends.begin(), at);
            GlowPicture way, whole;
            dark(way);
            dark(whole);
            rows(ends).stroke(way, {0.0f, 0.0f, 1.0f});
            rows(std::array<Spot, 2> {ends.front(), ends.back()}).stroke(whole, {0.0f, 0.0f, 1.0f});
            way.render();
            whole.render();
            int wrong = 0;
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                    wrong += std::abs(light(way.image(), x, y) - light(whole.image(), x, y)) > 2 ? 1 : 0;
            CHECK(wrong == 0);
        }
    // Close along each edge, and over it.
    for (const int off : {-Spot::kOne, 0, Spot::kOne / 3, Spot::kOne, 2 * Spot::kOne})
        for (const int edge : {0, 1, 2, 3})
        {
            CAPTURE(off, edge);
            const int across = edge < 2 ? off : (side - 1) * Spot::kOne - off;
            std::array<Spot, lines + 1> ends;
            for (std::size_t i = 0; i < ends.size(); ++i)
            {
                const int along = static_cast<int>(i) * 5 * Spot::kOne + 77;
                const int b = across + static_cast<int>(i % 2) * 4 * Spot::kOne;
                ends[i] = edge % 2 == 0 ? Spot {along, b} : Spot {b, along};
            }
            GlowPicture way, alone;
            dark(way);
            dark(alone);
            rows(ends).stroke(way, {0.0f, 0.0f, 1.0f});
            for (std::size_t i = 0; i < lines; ++i)
                alone.strokeLine(pixels(ends[i].x), pixels(ends[i].y), pixels(ends[i + 1].x), pixels(ends[i + 1].y));
            way.render();
            alone.render();
            CHECK(apart(way, alone) == 0);
        }
    // A stroke's light by its speed: all of it up to `full` pixels a step, then as much less, but not under the least.
    for (const double slope : {0.0, 0.45, 1.0})
        for (const int length : {3, 6, 12, 24, 60})
        {
            CAPTURE(slope, length);
            GlowPicture way;
            dark(way);
            const Spot from {10 * Spot::kOne, 12 * Spot::kOne};
            const Spot to {from.x + length * Spot::kOne, from.y + static_cast<int>(slope * length * Spot::kOne)};
            rows(std::array<Spot, 2> {from, to}).stroke(way, {0.0f, 6.0f, 0.2f});
            way.render();
            const double each = length * std::hypot(1.0, slope), due = std::clamp(6.0 / each, 0.2, 1.0);
            CHECK(light(way.image(), 10, 12) == Catch::Approx(due * GlowPicture::kStroke / 256).margin(1.5));
        }
    // The same where the picture's edge cuts it, and it begins where it does: the pixel before has a part.
    {
        GlowPicture way;
        dark(way);
        const auto at = [](double p) { return static_cast<int>(p * Spot::kOne); };
        rows(std::array<Spot, 2> {Spot {at(-40), at(12)}, Spot {at(60), at(12)}}).stroke(way, {0.0f, 25.0f, 0.0f});
        rows(std::array<Spot, 2> {Spot {at(10.4), at(30)}, Spot {at(40), at(30)}}).stroke(way, {0.0f, 0.0f, 1.0f});
        way.render();
        CHECK(light(way.image(), 20, 12) == Catch::Approx(0.25 * kFull).margin(1.5));
        CHECK(light(way.image(), 10, 30) == Catch::Approx(0.6 * kFull).margin(2.5));
        CHECK(light(way.image(), 11, 30) == Catch::Approx(kFull).margin(1.5));
    }
    // A dot alone, where two and where four tiles meet: each pixel has its part.
    for (const auto& [x, y] : {std::pair {23.5, 20.0}, std::pair {20.0, 23.5}, std::pair {23.5, 23.5}})
    {
        CAPTURE(x, y);
        GlowPicture dot;
        dark(dot);
        dot.dot(static_cast<float>(x), static_cast<float>(y));
        dot.render();
        const int ix = static_cast<int>(x), iy = static_cast<int>(y);
        for (const int down : {0, 1})
            for (const int right : {0, 1})
            {
                const double part = (1.0 - std::abs(x - (ix + right))) * (1.0 - std::abs(y - (iy + down)));
                CHECK(light(dot.image(), ix + right, iy + down) == Catch::Approx(part * kFull).margin(1.5));
            }
    }
    // Light that adds up: as much for a pixel of the way whatever its slope, and none twice where two lines meet.
    for (const double slope : {0.0, 0.3, 0.7, 1.0})
        for (const bool down : {false, true})
        {
            CAPTURE(slope, down);
            GlowPicture way;
            dark(way);
            std::array<Spot, lines + 1> ends;
            for (std::size_t i = 0; i < ends.size(); ++i)
            {
                const int a = (10 + 4 * static_cast<int>(i)) * Spot::kOne; // from pixel to pixel
                const int b = 12 * Spot::kOne + static_cast<int>(slope * (a - 10 * Spot::kOne));
                ends[i] = down ? Spot {b, a} : Spot {a, b};
            }
            rows(ends).add(way, {25600.0f, 1e6f, 1.0f}); // 100 levels
            way.render();
            double lit = 0.0;
            int most = 0;
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x)
                {
                    lit += light(way.image(), x, y);
                    most = std::max(most, light(way.image(), x, y));
                }
            const double reach = std::hypot(1.0, slope);
            CHECK(lit == Catch::Approx(4.0 * lines * reach * 100.0).epsilon(0.03));
            CHECK(most <= 100.0 * reach + 3.0);
        }
    // A ring in lines of many lengths, once around: every pixel of it gets the light of a pixel of the way.
    for (const int count : {9, 40, 700})
    {
        CAPTURE(count);
        GlowPicture way, dots;
        dark(way);
        dark(dots);
        const auto at = [count](int i) {
            const double turn = kPi2 * (i % count) / count;
            return Spot {static_cast<int>((44.3 + 33.0 * std::cos(turn)) * Spot::kOne),
                         static_cast<int>((45.1 + 33.0 * std::sin(turn)) * Spot::kOne)};
        };
        for (int i = 0; i < count; ++i)
        {
            const std::array<Spot, 2> ends {at(i), at(i + 1)};
            rows(ends).add(way, {9000.0f, 1e6f, 1.0f});
            const float x = pixels(ends[0].x), y = pixels(ends[0].y);
            const float dx = pixels(ends[1].x) - x, dy = pixels(ends[1].y) - y;
            const int parts = static_cast<int>(std::hypot(dx, dy) * 8.0f) + 1;
            for (int d = 0; d < parts; ++d)
                dots.add(x + dx * (static_cast<float>(d) + 0.5f) / static_cast<float>(parts),
                         y + dy * (static_cast<float>(d) + 0.5f) / static_cast<float>(parts),
                         9000.0f * std::hypot(dx, dy) / static_cast<float>(parts));
        }
        way.render();
        dots.render();
        double lit = 0.0, same = 0.0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
            {
                lit += light(dots.image(), x, y);
                same += std::min(light(dots.image(), x, y), light(way.image(), x, y));
            }
        CHECK(same > 0.9 * lit);
    }
}

TEST_CASE("ScopeRing: PHASE's ring is as bright at every frequency", "[gui][scope]")
{
    const auto brightness = [](double hz) {
        constexpr std::size_t kRing = 16384;
        std::vector<float> x(kRing), y(kRing);
        ScopeView v;
        v.capacity = kRing;
        v.rate = kRate;
        v.traces[0].samples = x.data();
        v.traces[1].samples = y.data();
        ScopeRing ring;
        ring.setup({kFace, kFace, kBeam, false, false}, 0.625f);
        for (int f = 0; f < 40; ++f)
        {
            for (int i = 0; i < 735; ++i, ++v.total)
            {
                const double turn = kPi2 * hz * static_cast<double>(v.total) / kRate;
                x[v.total % kRing] = static_cast<float>(0.85 * std::cos(turn));
                y[v.total % kRing] = static_cast<float>(0.85 * std::sin(turn));
            }
            ring.take(v, 0.08f);
            ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 0.08f);
        }
        double sum = 0.0;
        for (int i = 0; i < ring.image().width * ring.image().height; ++i)
            for (const int channel : {0, 8})
                sum += ring.image().pixels[i] >> channel & 255u;
        return sum;
    };
    // One pass of the beam, before any of it is as bright as can be: a coil gives off as much light in 300 turns a
    // second as in 900.
    const auto coil = [](double hz) {
        std::vector<float> x(2048), y(2048);
        ScopeView v;
        v.capacity = 2048;
        v.rate = kRate;
        v.traces[0].samples = x.data();
        v.traces[1].samples = y.data();
        for (; v.total < 735; ++v.total)
        {
            const double n = static_cast<double>(v.total), turn = kPi2 * hz * n / kRate;
            x[v.total] = static_cast<float>((0.5 + 0.45 * n / 735) * std::cos(turn));
            y[v.total] = static_cast<float>((0.5 + 0.45 * n / 735) * std::sin(turn));
        }
        ScopeRing ring;
        ring.setup({kFace, kFace, kBeam, false, false}, 0.625f);
        ring.take(v, 0.5f);
        ring.draw(v, {1.0f, 1.0f}, 1.0f / 60, 0.5f);
        double sum = 0.0;
        for (int py = 0; py < ring.image().height; ++py)
            for (int px = 0; px < ring.image().width; ++px)
                sum += light(ring.image(), px, py);
        return sum;
    };
    CHECK(coil(900.0) == Catch::Approx(coil(300.0)).epsilon(0.2));
    const double at300 = brightness(300.0);
    for (const double hz : {600.0, 1000.0, 2500.0, 5000.0, 9000.0, 14000.0})
    {
        CAPTURE(hz);
        CHECK(brightness(hz) == Catch::Approx(at300).epsilon(0.25));
    }
}
