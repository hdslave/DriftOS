// ScopeCurve: the way OSCILLOSCOPE's beam takes between samples, against the signals the samples were taken of.
#include "gui/screens/mixer/ScopeCurve.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <random>
#include <utility>
#include <vector>

using gui::screens::ScopeCurve;
using gui::screens::Spot;

namespace
{
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;
constexpr double kZero = 200.0, kScale = 150.0;
constexpr std::uint32_t kRing = 1024;
using Way = std::function<double(double)>; // of the time in samples

struct Rig
{
    std::vector<float> x = std::vector<float>(kRing), y = std::vector<float>(kRing);
    ScopeCurve curve;
    void load(const Way& across, const Way& up, std::uint32_t first, int count)
    {
        const auto end = first + static_cast<std::uint32_t>(count + ScopeCurve::kAfter);
        for (std::uint32_t n = first - ScopeCurve::kBefore; n != end; ++n)
        {
            x[n % kRing] = static_cast<float>(across(n));
            y[n % kRing] = static_cast<float>(up(n));
        }
        load(first, count);
    }
    void load(std::uint32_t first, int count)
    {
        constexpr auto zero = static_cast<float>(kZero), scale = static_cast<float>(kScale);
        curve.load({x.data(), zero, scale}, {y.data(), zero, -scale}, kRing - 1, first, count);
    }
};
Way sine(double hz, double amp, double degrees)
{
    return [=](double n) { return amp * std::sin(kPi2 * (hz * n / kRate + degrees / 360.0)); };
}
struct Place // in pixels
{
    double x = 0.0, y = 0.0;
};
Place placeOf(Spot s) { return {static_cast<double>(s.x) / Spot::kOne, static_cast<double>(s.y) / Spot::kOne}; }
Place middle(Place a, Place b) { return {(a.x + b.x) / 2, (a.y + b.y) / 2}; }
// How far a point is, in pixels, from where the signal was at `n`.
double apart(Place p, const Way& across, const Way& up, double n)
{
    return std::hypot(p.x - (kZero + kScale * across(n)), p.y - (kZero - kScale * up(n)));
}
} // namespace

TEST_CASE("ScopeCurve: between samples it is where the signal was, up to 16 kHz and at any phase", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    for (const double hz : {60.0, 1000.0, 5000.0, 9000.0, 12000.0, 16000.0})
        for (const double degrees : {0.0, 30.0, 90.0, 180.0})
        {
            CAPTURE(hz, degrees);
            const auto across = sine(hz, 0.9, 0.0), up = sine(hz, 0.7, degrees);
            const std::uint32_t first = kRing - 60; // over the ring's end
            rig.load(across, up, first, ScopeCurve::kBlock);
            double off = 0.0, sag = 0.0;
            int most = 0;
            for (int i = 0; i < ScopeCurve::kBlock; ++i)
            {
                const int parts = rig.curve.trace(i, ends);
                most = std::max(most, parts);
                for (int k = 0; k < parts; ++k)
                {
                    const auto a = placeOf(ends[static_cast<std::size_t>(k)]);
                    const auto b = placeOf(ends[static_cast<std::size_t>(k) + 1]);
                    const double n = static_cast<double>(first) + i;
                    off = std::max(off, apart(a, across, up, n + static_cast<double>(k) / parts));
                    sag = std::max(sag, apart(middle(a, b), across, up, n + (k + 0.5) / parts));
                }
            }
            // Pixels, of a picture 300 high: the lines' ends are as far outside as their middles are inside.
            CHECK(off < (hz > 12000.0 ? 0.35 : 0.2));
            CHECK(sag < (hz > 12000.0 ? 0.75 : 0.25));
            CHECK((most == 1) == (hz < 100.0)); // no more of them than it needs
        }
}

TEST_CASE("ScopeCurve: a step's curve is where the signal was, in pieces that are short and hardly bend", "[gui][scope]")
{
    constexpr float kSide = 401.0f; // the middle is at kZero
    Rig rig;
    for (const double hz : {60.0, 1000.0, 5000.0, 9000.0, 12000.0, 16000.0})
        for (const double degrees : {0.0, 30.0, 90.0})
        {
            CAPTURE(hz, degrees);
            const auto across = sine(hz, 0.9, 10.0), up = sine(hz, 0.7, degrees);
            const std::uint32_t first = kRing - 60;
            rig.load(across, up, first, ScopeCurve::kBlock);
            double off = 0.0, longest = 0.0, swing = 0.0;
            int curves = 0, most = 0;
            for (int i = 0; i < ScopeCurve::kBlock; ++i)
            {
                const int pieces = rig.curve.curved(i, kSide);
                if (pieces == 0)
                    continue;
                ++curves;
                most = std::max(most, pieces);
                const auto steps = rig.curve.steps();
                REQUIRE(steps.pieces[i] == pieces);
                CHECK(std::abs(steps.parts[i] * static_cast<float>(pieces) - 1.0f) < 1e-4f);
                const auto at = [&](double s) {
                    const float *low = steps.both + 4 * i, *x = steps.powersX + 4 * i, *y = steps.powersY + 4 * i;
                    const auto way = [&](const float* c, const float* d) {
                        const auto of = [](float f) { return static_cast<double>(f); };
                        return of(c[0]) + s * (of(c[1]) + s * (of(d[0]) + s * (of(d[1]) + s * (of(d[2]) + s * of(d[3])))));
                    };
                    return Place {way(low, x), way(low + 2, y)};
                };
                for (int k = 0; k < 8 * pieces; ++k)
                {
                    const double t = static_cast<double>(k) / (8 * pieces);
                    off = std::max(off, apart(at(2 * t - 1), across, up, first + static_cast<std::uint32_t>(i) + t));
                }
                for (int k = 0; k < pieces; ++k)
                {
                    const auto a = at(2.0 * k / pieces - 1), b = at(2.0 * (k + 1) / pieces - 1);
                    const auto half = at((2.0 * k + 1) / pieces - 1), straight = middle(a, b);
                    longest = std::max({longest, std::abs(a.x - b.x), std::abs(a.y - b.y)});
                    swing = std::max({swing, std::abs(half.x - straight.x), std::abs(half.y - straight.y)});
                }
            }
            CHECK(curves == (hz < 100.0 ? 0 : ScopeCurve::kBlock)); // a slow one's lines go over more steps than one
            CHECK(off < (hz > 12000.0 ? 0.2 : 0.05));
            CHECK(longest < 10.0); // eight, going by its speed at its ends and in the middle
            CHECK(swing < 0.3);
            CHECK(most < 48);
        }
}

TEST_CASE("ScopeCurve: a step that could leave the picture is no curve, and one that stays on it is", "[gui][scope]")
{
    Rig rig;
    for (const double hz : {2000.0, 7000.0, 12300.0, 15000.0, 16000.0})
        for (float side = 401.0f; side > 280.0f; side -= 7.0f)
        {
            CAPTURE(hz, side);
            // The picture's middle is not the signal's: it leaves over one side, or two.
            const auto across = sine(hz, 0.95, 0.0), up = sine(hz, 0.8, 70.0);
            rig.load(across, up, 100, ScopeCurve::kBlock);
            int curves = 0, inside = 0;
            for (int i = 0; i < ScopeCurve::kBlock; ++i)
            {
                double edge = 1e9;
                for (int k = 0; k <= 64; ++k)
                {
                    const double n = 100.0 + i + k / 64.0, x = kZero + kScale * across(n), y = kZero - kScale * up(n);
                    const double end = static_cast<double>(side) - 1.0;
                    edge = std::min({edge, x, y, end - x, end - y});
                }
                const bool curve = rig.curve.curved(i, side) != 0;
                if (curve)
                    CHECK(edge > 3.3);
                curves += curve ? 1 : 0;
                inside += edge > 3.6 ? 1 : 0;
            }
            CHECK(curves >= inside / 2); // it may be careful, not blind
        }
}

TEST_CASE("ScopeCurve: a line begins by its sample, whatever the step after it does", "[gui][scope]")
{
    // Strokes of small curls with jumps between them, as writing is: a sharp bend beside a long line.
    std::mt19937 rng(8);
    std::uniform_real_distribution<double> anywhere(-0.9, 0.9), turn(0.0, kPi2);
    std::uniform_int_distribution<int> steps(3, 14);
    Rig rig;
    ScopeCurve::Way way;
    double most = 0.0;
    for (int round = 0; round < 60; ++round)
    {
        std::vector<Place> samples;
        while (samples.size() < 400)
        {
            const double cx = anywhere(rng), cy = anywhere(rng), from = turn(rng), size = 0.05 * (1.0 + anywhere(rng));
            const int n = steps(rng);
            for (int i = 0; i < n; ++i)
                samples.push_back({cx + size * std::cos(from + 0.9 * i), cy + size * std::sin(from + 0.9 * i)});
        }
        const auto across = [&](double n) { return samples[static_cast<std::size_t>(n)].x; };
        const auto up = [&](double n) { return samples[static_cast<std::size_t>(n)].y; };
        rig.load(across, up, 100, ScopeCurve::kBlock);
        for (int i = 1; i <= ScopeCurve::kBlock; ++i)
        {
            rig.curve.begin(i, way);
            const double n = 100.0 + i;
            most = std::max(most, std::hypot(static_cast<double>(way.x[0]) - (kZero + kScale * across(n)),
                                             static_cast<double>(way.y[0]) - (kZero - kScale * up(n))));
        }
    }
    CHECK(most < 1.0);
}

TEST_CASE("ScopeCurve: a jump of one step leaves and arrives where it does, between samples too", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    for (const double late : {0.1, 0.3, 0.6, 0.8})
    {
        CAPTURE(late);
        // 39 steps along, and back to the start in one.
        const Way across = [late](double n) {
            const double t = std::fmod(n + 40.0 - late, 40.0);
            return t < 39.0 ? -0.8 + 1.6 * t / 39.0 : 0.8 - 1.6 * (t - 39.0);
        };
        const Way up = [late](double n) {
            const double t = std::fmod(n + 40.0 - late, 40.0);
            return t < 39.0 ? 0.2 + 0.3 * t / 39.0 : 0.5 - 0.3 * (t - 39.0);
        };
        rig.load(across, up, 80, ScopeCurve::kBlock);
        int leaves = 0, arrives = 0;
        for (int i = 0; i < ScopeCurve::kBlock; ++i)
        {
            const double t = std::fmod(i + 80 + 40.0 - late, 40.0); // when the step begins
            const bool from = t < 39.0 && t + 1.0 > 39.0, to = t > 39.0 && t < 40.0;
            CHECK(rig.curve.cut(i) == (from || to));
            if (! from && ! to)
                continue;
            ++(from ? leaves : arrives);
            const double n = i + 80 + (from ? 39.0 : 40.0) - t;
            REQUIRE(rig.curve.trace(i, ends) == 2);
            CHECK(apart(placeOf(ends[1]), across, up, n + (from ? -1e-9 : 1e-9)) < 0.5);
            CHECK(rig.curve.meeting(i) == Catch::Approx(n - i - 80).margin(0.05));
        }
        CHECK((leaves > 0 && arrives > 0));
    }
}

TEST_CASE("ScopeCurve: a way of long and short lines keeps as close as it is asked to", "[gui][scope]")
{
    Rig rig;
    ScopeCurve::Way way;
    // From sample `last` back to `oldest`: how far any end and any middle is from the signal, and how many lines.
    struct Found
    {
        double end = 0.0, middle = 0.0;
        int lines = 0;
    };
    const auto endOf = [&way](std::size_t k) {
        return Place {static_cast<double>(way.x[k]), static_cast<double>(way.y[k])};
    };
    const auto walked = [&](const Way& across, const Way& up, std::uint32_t first, int oldest, int last) {
        Found found;
        rig.curve.begin(last, way);
        double at = last;
        Place before = endOf(0);
        found.end = apart(before, across, up, first + at);
        while (way.at > oldest * ScopeCurve::kParts)
        {
            rig.curve.next(oldest, way);
            REQUIRE(way.lines > 0);
            REQUIRE((way.x[0] == static_cast<float>(before.x) && way.y[0] == static_cast<float>(before.y))); // no gap
            for (std::size_t k = 0; k < static_cast<std::size_t>(way.lines); ++k, ++found.lines)
            {
                const auto steps = static_cast<double>(way.steps[k]);
                REQUIRE(steps > 0.0);
                const Place end = endOf(k + 1);
                found.middle = std::max(found.middle, apart(middle(before, end), across, up, first + at - steps / 2));
                at -= steps;
                found.end = std::max(found.end, apart(end, across, up, first + at));
                before = end;
            }
            REQUIRE(at * ScopeCurve::kParts == way.at);
        }
        REQUIRE(at == oldest);
        return found;
    };
    for (const float close : {0.05f, 0.1f, 0.3f})
        for (const double hz : {30.0, 220.0, 1000.0, 3500.0, 9000.0, 12000.0})
            for (const double amp : {0.02, 0.3, 0.9})
                for (const std::uint32_t first : {40u, 977u}) // the second goes around the ring's end
                {
                    CAPTURE(close, hz, amp, first);
                    const auto across = sine(hz, amp, 0.0), up = sine(hz, amp, 90.0);
                    rig.curve.within(close);
                    rig.load(across, up, first, ScopeCurve::kBlock);
                    // A sixteenth of a step is the shortest there is.
                    const double turn = kPi2 * hz / kRate, bend = amp * kScale * turn * turn;
                    const auto asked = static_cast<double>(close);
                    const double most = std::max(asked, bend / (16 * 256)) + 0.0004 * amp * kScale + 0.002;
                    for (const auto& [oldest, last] : {std::pair {0, ScopeCurve::kBlock}, {17, 18}, {3, 90}})
                    {
                        const auto found = walked(across, up, first, oldest, last);
                        CHECK(found.end <= 1.2 * most); // (a little more: 0.3 pixels on a ring of three)
                        CHECK(found.middle <= 1.2 * most);
                        // And no more lines than that takes, but for whole sixteenths.
                        const double longest = std::clamp(std::sqrt(16 * asked / bend), 1.0 / 16, 16.0) * 16;
                        const double least = (last - oldest) * 16.0 / longest;
                        CHECK(found.lines <= 1.0 + least * (longest + 1.0) / std::max(longest - 1.0, 1.0) * 1.05);
                    }
                }
    // A bend that comes and goes within a few samples: no long line beside it reaches into it.
    for (const float close : {0.05f, 0.3f})
        for (int middle = 40; middle < 60; ++middle)
        {
            CAPTURE(close, middle);
            const Way burst = [middle](double n) {
                const double from = n - 100 - middle - 0.3;
                return 0.002 * from + 0.4 * std::exp(-from * from / 18.0) * std::cos(0.9 * from);
            };
            const Way still = [](double) { return 0.25; };
            rig.curve.within(close);
            for (const bool up : {false, true})
            {
                rig.load(up ? still : burst, up ? burst : still, 100, ScopeCurve::kBlock);
                const auto found = walked(up ? still : burst, up ? burst : still, 100, 0, ScopeCurve::kBlock);
                CHECK(found.end < 1.4 * static_cast<double>(close) + 0.03);
                CHECK(found.middle < 1.4 * static_cast<double>(close) + 0.03);
            }
        }
    // Straight on, however fast, it is a few long ones, and right to a few thousandths of a pixel.
    const Way ramp = [](double n) { return -0.9 + 0.006 * (n - 100); }, level = [](double) { return 0.25; };
    rig.curve.within(0.05f);
    rig.load(ramp, level, 100, ScopeCurve::kBlock);
    const auto straight = walked(ramp, level, 100, 0, ScopeCurve::kBlock);
    CHECK(straight.lines == ScopeCurve::kBlock / 16);
    CHECK(straight.end < 0.003);
}

TEST_CASE("ScopeCurve: a drawn figure's corners and jumps stay sharp, wherever they fall", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    // A corner of 90 degrees (level, then up), and a jump, `late` of a step after sample 50.
    // Slowly, `steps` from the edge to it, only one of the two samples beside it may bend enough by itself.
    for (const auto& [late, steps] : std::initializer_list<std::pair<double, double>> {
             {0.0, 20}, {0.25, 20}, {0.5, 20}, {0.9, 20}, {0.22, 50}, {0.5, 50}, {0.78, 50}})
        for (const bool jump : {false, true})
        {
            CAPTURE(late, steps, jump);
            const double at = 50.0 + late, speed = steps;
            const Way across = [=](double n) { return jump ? (n <= at ? -0.8 : 0.8) : std::min(n - at, 0.0) / speed; };
            const Way up = [=](double n) { return jump ? 0.0 : std::max(n - at, 0.0) / speed; };
            constexpr std::uint32_t first = 2000;
            rig.load([&](double n) { return across(n - first); }, [&](double n) { return up(n - first); }, first, 100);
            CHECK((rig.curve.corner(50) || rig.curve.corner(51)));
            // Straight in, right up to it, and straight on: nothing rings, nothing is rounded or cut off.
            const auto fromFigure = [&](Place p) {
                const double x = (p.x - kZero) / kScale, y = (kZero - p.y) / kScale;
                if (jump)
                    return kScale * std::hypot(std::max(std::abs(x) - 0.8, 0.0), y);
                return kScale * std::min(std::hypot(std::max(x, 0.0), y), std::hypot(x, std::min(y, 0.0)));
            };
            double off = 0.0, nearest = 1e9;
            for (int i = 0; i < 100; ++i)
                for (int k = 0, parts = rig.curve.trace(i, ends); k <= parts; ++k)
                {
                    const auto p = placeOf(ends[static_cast<std::size_t>(k)]);
                    off = std::max(off, fromFigure(p));
                    nearest = std::min(nearest, std::hypot(p.x - kZero, p.y - kZero));
                }
            CHECK(off < 0.4);
            CHECK((jump || nearest < 0.8)); // the corner itself
        }
}

TEST_CASE("ScopeCurve: arcs that meet at a point stay arcs right up to it", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    // Two half circles side by side, 24 samples each, there and back: they meet in a cusp.
    const auto along = [](double n) {
        const double t = std::fmod(n, 96.0);
        return t < 48.0 ? t : 96.0 - t;
    };
    const Way across = [along](double n) {
        const double t = along(n);
        return (t < 24.0 ? -0.4 : 0.4) - 0.4 * std::cos(kPi2 * std::fmod(t, 24.0) / 48.0) + (t == 48.0 ? 0.8 : 0.0);
    };
    const Way up = [along](double n) { return 0.4 * std::abs(std::sin(kPi2 * along(n) / 48.0)); };
    constexpr std::uint32_t first = 960;
    rig.load(across, up, first, ScopeCurve::kBlock);
    CHECK(rig.curve.corner(24));
    double off = 0.0;
    for (int i = 0; i < ScopeCurve::kBlock; ++i)
    {
        const int parts = rig.curve.trace(i, ends);
        for (int k = 0; k < parts; ++k)
        {
            const auto a = placeOf(ends[static_cast<std::size_t>(k)]);
            const auto b = placeOf(ends[static_cast<std::size_t>(k) + 1]);
            const double n = first + static_cast<std::uint32_t>(i) + (k + 0.5) / parts;
            off = std::max(off, apart(middle(a, b), across, up, n));
        }
    }
    CHECK(off < 0.4);
}

TEST_CASE("ScopeCurve: music and noise have next to no corners", "[gui][scope]")
{
    std::mt19937 random {7};
    std::uniform_real_distribution<double> unit {0.0, 1.0};
    const auto band = [&](double low, double high, double tilt) {
        std::vector<std::array<double, 3>> tones;
        double power = 0.0;
        for (int i = 0; i < 40; ++i)
        {
            const double hz = low * std::pow(high / low, unit(random)), amp = std::pow(hz, -tilt);
            tones.push_back({hz, amp, unit(random)});
            power += amp * amp / 2;
        }
        return Way([tones, gain = 0.25 / std::sqrt(power)](double n) {
            double sum = 0.0;
            for (const auto& t : tones)
                sum += t[1] * std::sin(kPi2 * (t[0] * n / kRate + t[2]));
            return gain * sum;
        });
    };
    Rig rig;
    for (const double low : {40.0, 2000.0})
    {
        const auto across = band(low, 16000.0, 0.5), up = band(low, 16000.0, 0.5);
        int corners = 0, steps = 0;
        for (std::uint32_t first = 128; first < 128 + 22050; first += ScopeCurve::kBlock, steps += ScopeCurve::kBlock)
        {
            rig.load(across, up, first, ScopeCurve::kBlock);
            for (int i = 0; i < ScopeCurve::kBlock; ++i)
                corners += rig.curve.corner(i) ? 1 : 0;
        }
        CAPTURE(low, steps);
        CHECK(corners <= 5);
    }
}

TEST_CASE("ScopeCurve: a sample that is no number or far off is silence", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    rig.load(sine(3000.0, 0.8, 0.0), sine(3000.0, 0.8, 90.0), 256, 64);
    rig.x[256 + 20] = std::numeric_limits<float>::quiet_NaN();
    rig.x[256 + 31] = std::numeric_limits<float>::infinity();
    rig.y[256 + 42] = -1e20f;
    rig.load(256, 64);
    const auto zero = static_cast<float>(kZero);
    CHECK(rig.curve.at(20).x == zero);
    CHECK(rig.curve.at(31).x == zero);
    CHECK(rig.curve.at(42).y == zero);
    bool finite = true;
    for (int i = 0; i < 64; ++i)
        for (int k = 0, parts = rig.curve.trace(i, ends); k <= parts; ++k)
        {
            const auto p = placeOf(ends[static_cast<std::size_t>(k)]);
            finite = finite && std::hypot(p.x, p.y) < 1e4;
        }
    CHECK(finite);
}

TEST_CASE("ScopeCurve: one trace alone is drawn as it is beside another", "[gui][scope]")
{
    Rig rig, alone;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    // A tone, then a square, whose jumps are corners.
    const Way across = [](double n) {
        return n < 300 ? 0.8 * std::sin(kPi2 * 7000.0 * n / kRate) : std::fmod(n, 40.0) < 20.0 ? 0.6 : -0.6;
    };
    constexpr std::uint32_t first = 240;
    rig.load(across, [](double) { return 0.0; }, first, ScopeCurve::kBlock);
    alone.load(across, sine(9000.0, 1.0, 0.0), first, ScopeCurve::kBlock); // something to forget
    alone.curve.load({alone.x.data(), static_cast<float>(kZero), static_cast<float>(kScale)}, kRing - 1, first,
                     ScopeCurve::kBlock);
    int corners = 0;
    for (int i = 0; i < ScopeCurve::kBlock; ++i)
    {
        const int parts = rig.curve.trace(i, ends);
        const auto both = ends;
        REQUIRE(alone.curve.trace(i, ends) == parts);
        REQUIRE(alone.curve.corner(i) == rig.curve.corner(i));
        corners += rig.curve.corner(i) ? 1 : 0;
        for (std::size_t k = 0; k <= static_cast<std::size_t>(parts); ++k)
        {
            REQUIRE(ends[k].x == both[k].x);
            REQUIRE(ends[k].y == 0);
        }
    }
    CHECK(corners > 0);
}

TEST_CASE("ScopeCurve: a beam far off the picture is where it should be, at any gain", "[gui][scope]")
{
    Rig rig;
    std::array<Spot, ScopeCurve::kParts + 1> ends;
    const auto across = sine(5000.0, 1.0, 0.0), up = sine(5000.0, 1.0, 90.0);
    rig.load(across, up, 256, 64);
    constexpr auto zero = static_cast<float>(kZero);
    constexpr double loud = 240.0 * 63.1; // full scale at +36 dB
    const auto load = [&](double scale) {
        const auto s = static_cast<float>(scale);
        rig.curve.load({rig.x.data(), zero, s}, {rig.y.data(), zero, -s}, kRing - 1, 256, 64);
    };
    load(loud);
    double off = 0.0;
    for (int i = 0; i < 64; ++i)
        for (int k = 0, parts = rig.curve.trace(i, ends); k <= parts; ++k)
        {
            const auto p = placeOf(ends[static_cast<std::size_t>(k)]);
            const double n = 256 + i + static_cast<double>(k) / parts;
            off = std::max(off, std::hypot(p.x - kZero - loud * across(n), p.y - kZero + loud * up(n)));
        }
    CHECK(off < 0.003 * loud);
    // Ten times as loud again it stays far off, and nothing overflows.
    load(10 * loud);
    double nearest = 1e9;
    for (int i = 0; i < 64; ++i)
        for (int k = 0, parts = rig.curve.trace(i, ends); k <= parts; ++k)
        {
            const auto p = placeOf(ends[static_cast<std::size_t>(k)]);
            nearest = std::min(nearest, std::hypot(p.x, p.y));
        }
    CHECK(nearest > 10000.0);
}
