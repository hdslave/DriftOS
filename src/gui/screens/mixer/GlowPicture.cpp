#include "gui/screens/mixer/GlowPicture.h"

#include "base/simd/U16x8.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <tuple>

namespace gui::screens
{
using base::simd::anyBits;
using base::simd::before;
using base::simd::eightTimesFloored;
using base::simd::equal;
using base::simd::F32x4;
using base::simd::floored;
using base::simd::fourTimesFloored;
using base::simd::greaterThan;
using base::simd::highOf;
using base::simd::I16x4;
using base::simd::I16x8;
using base::simd::I32x4;
using base::simd::inverse;
using base::simd::lessOf;
using base::simd::oneOverRoot;
using base::simd::partOf;
using base::simd::plusLane;
using base::simd::shiftedDown;
using base::simd::shiftedUp;
using base::simd::signedOf;
using base::simd::sizeOf;
using base::simd::splatLane;
using base::simd::storeInTurn;
using base::simd::storeLowInTurn;
using base::simd::timesSmall;
using base::simd::truncToFixed;
using base::simd::U16x4;
using base::simd::U16x8;
using base::simd::unsignedOf;
using base::simd::withSign;

std::uint64_t nextPictureSerial() noexcept
{
    static std::uint64_t serials = 0;
    return ++serials;
}

namespace
{
// How much of its ink a pixel shows for its light.
const std::array<std::uint16_t, 256> kTone = [] {
    std::array<std::uint16_t, 256> t {};
    for (std::size_t i = 0; i < t.size(); ++i)
        t[i] = static_cast<std::uint16_t>(256.0f * (1.0f - std::exp(-static_cast<float>(i) / 22.0f)) + 0.5f);
    return t;
}();
std::uint32_t shade(std::uint32_t ground, std::uint32_t ink, std::uint32_t core, std::uint32_t g) noexcept
{
    if (g > 40)
        ink = blendedPixel(ink, core, std::min((g - 40) * 2 / 3, 110u));
    return blendedPixel(ground, ink, kTone[g]);
}
} // namespace

void GlowPicture::resize(int side, bool uniformBeam)
{
    side_ = std::max(side, 2);
    tiles_ = (side_ + kTile - 1) / kTile;
    const auto square = static_cast<std::size_t>(side_) * static_cast<std::size_t>(side_);
    ground_.assign(square, 0);
    ink_.assign(uniformBeam ? 0 : square, 0);
    glow_.assign(square + kPast, 0);
    lit_.assign(static_cast<std::size_t>(tiles_) * static_cast<std::size_t>(tiles_), 0);
    bare_.assign(lit_.size(), 0);
    shown_.assign(lit_.size(), 0);
    changed_.assign(static_cast<std::size_t>(tiles_), {});
    few_ = 0;
    glowing_ = false;
}

void GlowPicture::settle(bool light, std::uint32_t face, std::uint32_t beam)
{
    light_ = light;
    few_ = 0;
    pixels_ = ground_;
    if (ink_.empty())
    {
        face_ = face;
        beam_ = beam;
        palette_[0] = face_;
        for (std::uint32_t g = 1; g < palette_.size(); ++g)
            palette_[g] = shade(face_, beam_, light ? 0xFF000000u : 0xFFFFFFFFu, g);
        std::fill(bare_.begin(), bare_.end(), std::uint8_t {1});
        for (int y = 0; y < side_; ++y)
        {
            auto* bare = bare_.data() + y / kTile * tiles_;
            const auto* ground = ground_.data() + index(0, y);
            for (int x = 0; x < side_; x += kTile, ++bare)
                if (std::any_of(ground + x, ground + std::min(x + kTile, side_), [this](auto g) { return g != face_; }))
                    *bare = 0;
        }
    }
    const auto side = static_cast<std::uint16_t>(side_);
    image_ = {pixels_.data(), side, side, side, nextPictureSerial(), {}};
}

void GlowPicture::clear() noexcept
{
    std::fill(glow_.begin(), glow_.end(), std::uint16_t {0});
    std::fill(lit_.begin(), lit_.end(), std::uint8_t {0});
    std::fill(shown_.begin(), shown_.end(), std::uint8_t {0});
    few_ = 0;
    glowing_ = false;
    pixels_ = ground_;
    image_.serial = nextPictureSerial();
    image_.dirty = {}; // all of it
}

void GlowPicture::mirror(bool x, bool y) noexcept
{
    if (! x && ! y)
        return;
    // Reversing the whole square flips both axes. Reversing each row flips only X.
    if (y)
        std::reverse(glow_.begin(), glow_.end() - kPast);
    if (x != y)
        for (int row = 0; row < side_; ++row)
            std::reverse(glow_.data() + index(0, row), glow_.data() + index(side_, row));
    // A partial edge tile can land across two tiles. Rebuild the mask once when the orientation changes.
    std::fill(lit_.begin(), lit_.end(), 1);
    render();
}

namespace
{
// The part of a line that can light a pixel of a square of `side`: within one pixel of it. False: none, or no numbers.
bool clipLine(float side, float& x0, float& y0, float& x1, float& y1) noexcept
{
    const float dx = x1 - x0, dy = y1 - y0;
    float from = 0.0f, to = 1.0f;
    const auto within = [&](float speed, float room) { // speed · t ≤ room
        if (speed == 0.0f)
            return room >= 0.0f;
        const float t = room / speed;
        if (speed < 0.0f)
            from = std::max(from, t);
        else
            to = std::min(to, t);
        return from <= to;
    };
    if (! std::isfinite(dx) || ! std::isfinite(dy) || ! within(-dx, x0 + 1.0f) || ! within(dx, side - x0) ||
        ! within(-dy, y0 + 1.0f) || ! within(dy, side - y0))
        return false;
    x1 = x0 + dx * to;
    y1 = y0 + dy * to;
    x0 += dx * from;
    y0 += dy * from;
    return true;
}
} // namespace

namespace
{
constexpr int kOne = 1 << 16; // of a line's own places and slopes: a pixel
constexpr int kFaint = 256;   // light under one of the levels a screen shows
template <bool Adds> constexpr int kLineCosts = Adds ? 3 : 8; // to work one out and begin it, in pixels of one
void brighten(std::uint16_t& cell, int light) noexcept
{
    if (light > cell)
        cell = static_cast<std::uint16_t>(light);
}
void put(std::uint16_t& cell, int light) noexcept
{
    const int sum = cell + light;
    cell = static_cast<std::uint16_t>(sum > 65535 ? 65535 : sum);
}
// Eight pixels in a row.
APP_ALWAYS_INLINE void brighten(std::uint16_t* cells, U16x8 light) noexcept
{
    max(U16x8::load(cells), light).store(cells);
}
// 1 / x, for x > 0: within a few millionths.
F32x4 oneOver(F32x4 x) noexcept
{
    const auto two = F32x4::splat(2.0f), guess = fromBits(I32x4::splat(0x7EF311C7) - bitsOf(x));
    const auto near = guess * (two - x * guess);
    return near * (two - x * near);
}
} // namespace

// One that is all on the picture.
APP_ALWAYS_INLINE void GlowPicture::dotOn(float px, float py, int light) noexcept
{
    const int x = static_cast<int>(px * 256.0f), y = static_cast<int>(py * 256.0f);
    const int right = light * (x & 255) >> 8, left = light - right;
    const int belowRight = right * (y & 255) >> 8, below = left * (y & 255) >> 8;
    const std::ptrdiff_t side = side_, tiles = tiles_;
    auto* g = glow_.data() + (y >> 8) * side + (x >> 8);
    brighten(g[0], left - below);
    brighten(g[1], right - belowRight);
    g += side;
    brighten(g[0], below);
    brighten(g[1], belowRight);
    auto* lit = lit_.data() + (x >> 11);
    const int next = (x + 256) >> 11, here = x >> 11;
    auto *row = lit + (y >> 11) * tiles, *under = lit + ((y + 256) >> 11) * tiles;
    row[0] = row[next - here] = under[0] = under[next - here] = 1;
}

void GlowPicture::dot(float px, float py, float part) noexcept
{
    const auto end = static_cast<float>(side_ - 1);
    if (px >= 0.0f && py >= 0.0f && px < end && py < end)
        dotOn(px, py, static_cast<int>(static_cast<float>(kStroke) * std::clamp(part, 0.0f, 1.0f)));
}

// What a row of a stroke that goes down has more for all of a pixel further, by what it loses for that.
alignas(8) constexpr std::array<std::int16_t, 4> kMore {-1, -1, 1, 1};

// A stroke that is all on the picture. `Down`: four pixels across it, two rows at a time. Else eight columns at a time,
// row by row, from the first one that it lights in any of them: there the light rises to the line, and falls again past
// it.
template <bool Down> void GlowPicture::stroke(const Line& line) noexcept
{
    // The tiles: as far as one goes along the line, those from the first pixel across it to the last. That is two or
    // three, or one.
    const std::ptrdiff_t tilesAcross = Down ? 1 : tiles_, tilesAlong = Down ? tiles_ : 1;
    const int slope = line.slope, over = line.over, to = line.from + line.pixels;
    auto* lit = lit_.data() + (line.from >> 3) * tilesAlong;
    for (int from = line.from, b = line.b; from < to; lit += tilesAlong)
    {
        const int count = std::min(to, (from | (kTile - 1)) + 1) - from, next = b + slope * count, end = next - slope;
        const int first = (std::min(b, end) - over) >> 19, last = (std::max(b, end) + over + kOne) >> 19;
        lit[first * tilesAcross] = lit[((first + last) >> 1) * tilesAcross] = lit[last * tilesAcross] = 1;
        from += count;
        b = next;
    }
    const std::ptrdiff_t side = side_; // (the light could be anything of this picture's, for all the compiler knows)
    int b = line.b, left = line.pixels;
    if constexpr (Down)
    {
        // Two rows at a time: when the line is right on the second pixel, and what more each has for all of one further.
        const int light = line.light, fall = line.fall;
        const auto whole = [](int l) { return static_cast<std::int16_t>(l); };
        const std::int16_t near = whole(light - fall), far = whole(light - 2 * fall), on = whole(light);
        const std::int16_t less = whole(-fall), more = whole(fall);
        const std::array<std::int16_t, 8> lights {near, on, near, far, near, on, near, far};
        const std::array<std::int16_t, 8> changes {less, less, more, more, less, less, more, more};
        const auto at = [](int place) { return static_cast<std::uint16_t>(place); }; // past the pixel it is on
        const std::uint16_t b0 = at(b), b1 = at(b + slope);
        const std::array<std::uint16_t, 8> places {b0, b0, b0, b0, b1, b1, b1, b1};
        const auto here = I16x8::load(lights.data()), change = I16x8::load(changes.data());
        const auto two = U16x8::splat(at(2 * slope));
        auto past = U16x8::load(places.data());
        auto* column = glow_.data() + line.from * side - 1;
        for (; left > 1; left -= 2)
        {
            auto* first = column + (b >> 16);
            b += slope;
            column += side;
            auto* second = column + (b >> 16);
            b += slope;
            column += side;
            const auto cells = floored(here + partOf(signedOf(shiftedDown<1>(past)), change));
            max(U16x8::load(first, second), cells).store(first, second);
            past = past + two;
        }
        if (left > 0)
        {
            auto* cells = column + (b >> 16);
            const int lost = (b & (kOne - 1)) * fall >> 16;
            const auto last = I16x4::load(lights.data()) + scaled(I16x4::load(kMore.data()), lost);
            max(U16x4::load(cells), floored(last)).store(cells);
        }
        return;
    }
    // Light in eighths, so that it can go below zero by ten times all of it: eight columns are up to eight rows apart.
    alignas(16) static constexpr std::array<std::int16_t, 8> kEach {0, 4096, 8192, 12288, 16384, 20480, 24576, 28672};
    alignas(16) static constexpr std::array<std::int16_t, 15> kOnly {32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
                                                                     -1,    -1,    -1,    -1,    -1,    -1,    -1};
    const int light = (line.light + 4) >> 3, fall = (line.fall + 4) >> 3;
    const auto step = I16x8::splat(fall);
    const auto more = partOf(I16x8::load(kEach.data()), I16x8::splat((slope * fall + 4096) >> 13)); // further from a row
    const int low = std::min(7 * slope, 0) - over, high = std::max(7 * slope, 0) + over;
    for (auto* column = glow_.data() + line.from; left > 0; left -= 8, column += 8, b += 8 * slope)
    {
        int first = (b + low) >> 16, rows = ((b + high) >> 16) + 2 - first;
        if (left < 8)
        {
            const int end = b + slope * (left - 1);
            first = (std::min(b, end) - over) >> 16;
            rows = ((std::max(b, end) + over) >> 16) + 2 - first;
        }
        const int far = (((b - first * kOne) >> 4) * fall + 2048) >> 12;
        auto rises = I16x8::splat(light - far) - more, falls = I16x8::splat(light + far) + more;
        if (left < 8) // the others stay as they are
            falls = min(falls, I16x8::load(kOnly.data() + 8 - left));
        auto* cells = column + first * side;
        do
        {
            brighten(cells, eightTimesFloored(min(rises, falls)));
            cells += side;
            rises = rises + step;
            falls = falls - step;
        } while (--rows > 0);
    }
}

// The same for one of up to four pixels, as nearly all of a wiggling signal's are: without a long one's way of getting
// ready.
template <bool Down> APP_ALWAYS_INLINE void GlowPicture::strokeShort(const Line& line) noexcept
{
    const int slope = line.slope, fall = line.fall, light = line.light, left = line.pixels;
    int b = line.b;
    const int end = b + slope * (left - 1);
    const int first = (std::min(b, end) - line.over) >> 16, last = ((std::max(b, end) + line.over) >> 16) + 1;
    // It is on no more than two tiles either way.
    const std::ptrdiff_t across = Down ? 1 : tiles_, along = Down ? tiles_ : 1;
    auto* lit = lit_.data() + (line.from >> 3) * along;
    auto* litEnd = lit_.data() + ((line.from + left - 1) >> 3) * along;
    lit[(first >> 3) * across] = lit[(last >> 3) * across] = 1;
    litEnd[(first >> 3) * across] = litEnd[(last >> 3) * across] = 1;
    const std::ptrdiff_t side = side_;
    if constexpr (Down)
    {
        alignas(8) static constexpr std::array<std::int16_t, 4> kNearer {0, 1, 0, -1};
        // light − fall, light, light − fall and light − 2 · fall, without the 2 · fall that is too much for 16 bits.
        const auto lights = I16x4::splat(light - fall) + scaled(I16x4::load(kNearer.data()), fall);
        const auto more = I16x4::load(kMore.data());
        auto* column = glow_.data() + line.from * side - 1;
        for (int n = left; n > 0; --n, b += slope, column += side)
        {
            auto* cells = column + (b >> 16);
            max(U16x4::load(cells), floored(lights + scaled(more, (b & (kOne - 1)) * fall >> 16))).store(cells);
        }
        return;
    }
    alignas(8) static constexpr std::array<std::int16_t, 4> kEach {0, 1, 2, 3};
    alignas(8) static constexpr std::array<std::int16_t, 7> kOnly {32767, 32767, 32767, 32767, -1, -1, -1};
    const int less = fall >> 2, whole = light >> 2, far = ((b - first * kOne) >> 2) * less >> 14;
    const auto step = I16x4::splat(less);
    const auto more = scaled(I16x4::load(kEach.data()), slope * (less >> 2) >> 14);
    auto rises = I16x4::splat(whole - far) - more;
    auto falls = min(I16x4::splat(whole + far) + more, I16x4::load(kOnly.data() + 4 - left));
    auto* cells = glow_.data() + line.from + first * side;
    for (int rows = last + 1 - first; rows > 0; --rows, cells += side)
    {
        max(U16x4::load(cells), fourTimesFloored(min(rises, falls))).store(cells);
        rises = rises + step;
        falls = falls - step;
    }
}

// A line's pixels along the longer axis (a), one at a time. Across it (b) a stroke lights the pixels nearer than one to
// the line; one that adds shares its light between the two it lies between. Whole: all of them are on the picture.
template <bool Down, bool Whole, bool Adds> void GlowPicture::draw(const Line& line) noexcept
{
    const std::ptrdiff_t along = Down ? side_ : 1, across = Down ? 1 : side_;
    const std::ptrdiff_t tilesAcross = Down ? 1 : tiles_;
    const int slope = line.slope, fall = line.fall;
    // Of a stroke, across it from the pixel before the one it is on: when it is right on that one, and what more it is
    // with every part of a pixel further. Below zero, no light, where it does not reach.
    const auto give = [&line](int far) { return static_cast<std::int16_t>(line.light - far * line.fall); };
    alignas(8) const std::array<std::int16_t, 4> on {give(1), give(0), give(1), give(2)};
    auto* column = glow_.data() + line.from * along; // where b is 0
    int b = line.b;
    for (int from = line.from, left = line.pixels; left > 0;)
    {
        // As far as one tile goes: it lights those from the first pixel across it to the last.
        const int count = std::min(left, kTile - (from & (kTile - 1))), end = b + slope * (count - 1);
        int first = (std::min(b, end) - line.over) >> 16, last = ((std::max(b, end) + line.over) >> 16) + 1;
        if constexpr (! Whole)
        {
            first = std::clamp(first, 0, side_ - 1); // a line may lie right on the edge, one past the last
            last = std::min(last, side_ - 1);
        }
        // That is two or three tiles, or one.
        first >>= 3;
        last >>= 3;
        auto* lit = lit_.data() + (Down ? (from >> 3) * tiles_ : from >> 3);
        lit[first * tilesAcross] = lit[((first + last) >> 1) * tilesAcross] = lit[last * tilesAcross] = 1;
        from += count;
        left -= count;
        for (int n = 0; n < count; ++n, b += slope, column += along)
        {
            const int row = b >> 16, f = b & (kOne - 1);
            if constexpr (Adds)
            {
                const auto light = static_cast<unsigned>(line.light);
                const int next = static_cast<int>(static_cast<unsigned>(f >> 4) * light >> 12);
                if (Whole || (row >= 0 && row < side_))
                    put(column[row * across], line.light - next);
                if (Whole || (row >= -1 && row + 1 < side_))
                    put(column[(row + 1) * across], next);
            }
            else
            {
                const int lost = f * fall >> 16;
                auto* cell = column + (row - 1) * across;
                const auto light = [&](int at, int l) {
                    if (Whole || (at >= 0 && at < side_))
                        brighten(*cell, l);
                    cell += across;
                };
                light(row - 1, on[0] - lost);
                light(row, on[1] - lost);
                light(row + 1, on[2] + lost);
                light(row + 2, on[3] + lost);
            }
        }
    }
}

// Four lines at a time are worked out, all of them before the first is drawn: a vector's lanes are slow to read back at
// once.
template <bool Whole, bool Adds>
int GlowPicture::lines(const float* x0, const float* y0, const float* x1, const float* y1, const float* steps,
                       int count, const Beam& beam) noexcept
{
    static_assert(kTile == 8); // the shifts by 3
    // Whole numbers from places between −1 and the side: the next one up, or one more than the next one down, both with
    // 2 more for those below 0.
    constexpr float kUp = 3.0f - 1.0f / 16384.0f, kNext = 3.0f;
    using Four = std::array<int, kLines>;
    alignas(16) Four from, pixels, b, slopes, falls, overs, lights, downs, ways;
    const auto one = F32x4::splat(static_cast<float>(kOne));
    for (int i = 0; i < count; i += 4)
    {
        const auto k = static_cast<std::size_t>(i);
        const auto xa = F32x4::load(x0 + i), xb = F32x4::load(x1 + i);
        const auto ya = F32x4::load(y0 + i), yb = F32x4::load(y1 + i);
        const auto dx = abs(xb - xa), dy = abs(yb - ya);
        const auto down = lessThan(bitsOf(dx), bitsOf(dy));
        const auto p = select(down, ya, xa), q = select(down, yb, xb); // along the longer axis
        const auto r = select(down, xa, ya), s = select(down, xb, yb);
        const auto back = lessThan(bitsOf(q - p), I32x4::splat(0));
        const auto a0 = min(p, q), a1 = max(p, q), b0 = select(back, s, r), b1 = select(back, r, s);
        const auto each = oneOver(max(a1 - a0, F32x4::splat(1e-3f))); // of the line, for a pixel along a
        const auto slope = (b1 - b0) * each;
        // Lines that add leave out the pixel they end at: the next one has it.
        const auto two = I32x4::splat(2);
        auto first = truncToInt(a0 + F32x4::splat(kUp)) - two;
        auto end = truncToInt(a1 + F32x4::splat(Adds ? kUp : kNext)) - two;
        if constexpr (! Whole)
        {
            const auto zero = I32x4::splat(0), side = I32x4::splat(side_);
            first = select(lessThan(first, zero), zero, first);
            end = select(lessThan(side, end), side, end);
        }
        (end - first).store(pixels.data() + k);
        first.store(from.data() + k);
        truncToInt((b0 + slope * (toFloat(first) - a0)) * one).store(b.data() + k);
        truncToInt(slope * one).store(slopes.data() + k);
        const auto axis = select(down, I32x4::splat(1), I32x4::splat(0));
        axis.store(downs.data() + k);
        if constexpr (! Adds)
            (axis + select(back, I32x4::splat(2), I32x4::splat(0))).store(ways.data() + k);
        // 1 / √(1 + slope²), within 0.05 %: what a stroke loses for a pixel across, as a part of its light.
        const auto u = slope * slope;
        const auto part = mulAdd(mulAdd(mulAdd(F32x4::splat(-0.0867978f), u, F32x4::splat(0.278348f)), u,
                                        F32x4::splat(-0.4844434f)), u, F32x4::splat(0.9995924f));
        if constexpr (Adds)
        {
            const auto reach = (F32x4::splat(1.0f) + u) * part; // so far it goes for a pixel along a
            const auto full = F32x4::splat(beam.full) * F32x4::load(steps + i) * each;
            truncToInt(F32x4::splat(beam.light) * min(max(full, F32x4::splat(beam.least) * reach), reach))
                .store(lights.data() + k);
        }
        else
        {
            constexpr auto kMost = static_cast<float>(kStroke);
            const auto light = F32x4::splat(beam.full * kMost) * F32x4::load(steps + i) * each * part;
            const auto bright = min(max(light, F32x4::splat(beam.least * kMost)), F32x4::splat(kMost));
            truncToInt(bright).store(lights.data() + k);
            truncToInt(part * bright).store(falls.data() + k);
            truncToInt(u * F32x4::splat(0.5f * static_cast<float>(kOne))).store(overs.data() + k); // or a little less
        }
    }
    const auto lineOf = [&](std::size_t k) {
        return Line {from[k], pixels[k], b[k], slopes[k], Adds ? 0 : falls[k], Adds ? 0 : overs[k], lights[k]};
    };
    int all = kLineCosts<Adds> * count;
    for (int i = 0; i < count; ++i)
    {
        const auto k = static_cast<std::size_t>(i);
        if constexpr (! Adds)
        {
            if (lights[k] < kFaint)
                continue;
            // Where a line along x meets one along y, or one that comes back, a pixel at the ends of both is neither's.
            if (i == 0 || ways[k] != ways[k - 1])
                Whole ? dotOn(x0[i], y0[i], lights[k])
                      : dot(x0[i], y0[i], static_cast<float>(lights[k]) * (1.0f / static_cast<float>(kStroke)));
        }
        if (pixels[k] <= 0) // between two pixels: the next line has them, or the dot it began with
            continue;
        const auto line = lineOf(k);
        all += line.pixels;
        if constexpr (Whole && ! Adds)
        {
            if (line.pixels <= 4)
                downs[k] != 0 ? strokeShort<true>(line) : strokeShort<false>(line);
            else
                downs[k] != 0 ? stroke<true>(line) : stroke<false>(line);
        }
        else
            downs[k] != 0 ? draw<true, Whole, Adds>(line) : draw<false, Whole, Adds>(line);
    }
    return all;
}

template <bool Adds>
int GlowPicture::way(const float* x, const float* y, const float* steps, int count, const Beam& beam) noexcept
{
    // Are all pixels that they light on the picture?
    auto least = F32x4::splat(std::min(x[0], y[0])), most = F32x4::splat(std::max(x[0], y[0]));
    for (int i = 1; i <= count; i += 4)
    {
        const auto a = F32x4::load(x + i), b = F32x4::load(y + i);
        least = min(least, min(a, b));
        most = max(most, max(a, b));
    }
    const auto room = F32x4::splat(static_cast<float>(side_ - 4));
    if (! any(lessThan(bitsOf(min(least - F32x4::splat(2.0f), room - most)), I32x4::splat(0))))
        return lines<true, Adds>(x, y, x + 1, y + 1, steps, count, beam);
    int all = 0;
    for (int i = 0; i < count; ++i)
    {
        alignas(16) std::array<float, 4> x0 {x[i]}, y0 {y[i]}, x1 {x[i + 1]}, y1 {y[i + 1]}, part {};
        const auto longer = [&] { return std::max(std::abs(x1[0] - x0[0]), std::abs(y1[0] - y0[0])); };
        const float before = longer();
        if (! clipLine(static_cast<float>(side_), x0[0], y0[0], x1[0], y1[0]))
        {
            all += kLineCosts<Adds>;
            continue;
        }
        // As fast as all of it.
        part[0] = before > 0.0f ? steps[i] * longer() / before : steps[i];
        all += lines<false, Adds>(x0.data(), y0.data(), x1.data(), y1.data(), part.data(), 1, beam);
    }
    return all;
}

// ---- pieces of a curve ----
namespace
{
constexpr std::size_t kWide = 8; // pixels that are lit at a time
template <class T> constexpr std::array<T, kWide> upFrom(T (*of)(int)) noexcept
{
    std::array<T, kWide> all {};
    for (std::size_t i = 0; i < kWide; ++i)
        all[i] = of(static_cast<int>(i));
    return all;
}
constexpr int kFine = 11; // the bits of a pixel's 2,048ths: sixteen pixels either way fit 16 bits
alignas(16) constexpr auto kColumns = upFrom<std::int16_t>([](int i) { return static_cast<std::int16_t>(i); });
alignas(16) constexpr auto kColumnsBack = upFrom<std::int16_t>([](int i) { return static_cast<std::int16_t>(-i); });
alignas(16) constexpr auto kSquaresBack = upFrom<std::int16_t>([](int i) { return static_cast<std::int16_t>(-i * i); });
alignas(16) constexpr auto kPlaces = upFrom<std::int16_t>([](int i) { return static_cast<std::int16_t>(i << kFine); });
alignas(16) constexpr auto kFirst = [] { // the first n of eight
    std::array<std::array<std::uint16_t, kWide>, kWide + 1> all {};
    for (std::size_t n = 0; n <= kWide; ++n)
        std::fill_n(all[n].begin(), n, std::uint16_t {0xFFFF});
    return all;
}();

// A piece, from the first pixel along it, and from the first one across it that it could light. Along: in 2,048ths of a
// pixel across it, how far that one is past the piece, how far the piece goes there for a pixel along it, and a half of
// how much more for every further one; and in 16ths, the light on the piece. Loss: the light that it loses for a pixel
// across it, and how much more for every one along it (and both again).
struct Piece
{
    I16x4 along, loss;
};
APP_ALWAYS_INLINE U16x8 lightAt(U16x8 light, I16x8 past, I16x8 loses) noexcept
{
    return shiftedUp<4>(lessOf(light, unsignedOf(partOf(signedOf(sizeOf(past)), loses))));
}
// One that goes down: across it, a row at a time.
APP_ALWAYS_INLINE void brightenDown(std::uint16_t* cells, std::ptrdiff_t side, Piece p, int rows) noexcept
{
    const auto light = unsignedOf(splatLane<3>(p.along));
    const auto bends = splatLane<2>(p.along), twice = bends + bends, more = splatLane<1>(p.loss);
    auto past = splatLane<0>(p.along) + I16x8::load(kPlaces.data());
    auto goes = splatLane<1>(p.along) + bends, loses = splatLane<0>(p.loss);
    do
    {
        brighten(cells, lightAt(light, past, loses));
        past = past - goes;
        goes = goes + twice;
        loses = loses + more;
        cells += side;
    } while (--rows > 0);
}
// One that goes along: its first `columns` at once, row after row across it.
APP_ALWAYS_INLINE void brightenAlong(std::uint16_t* cells, std::ptrdiff_t side, Piece p, int rows, int columns) noexcept
{
    const auto light =
        unsignedOf(splatLane<3>(p.along)) & U16x8::load(kFirst[static_cast<std::size_t>(columns)].data());
    const auto loses = plusLane<1>(splatLane<0>(p.loss), I16x8::load(kColumns.data()), p.loss);
    const auto row = I16x8::splat(1 << kFine);
    auto past = plusLane<2>(plusLane<1>(splatLane<0>(p.along), I16x8::load(kColumnsBack.data()), p.along),
                            I16x8::load(kSquaresBack.data()), p.along);
    do
    {
        brighten(cells, lightAt(light, past, loses));
        past = past + row;
        cells += side;
    } while (--rows > 0);
}
} // namespace

// The points of the steps: where each piece ends, and its middle, one step's after the other's. Gives how many pieces.
int GlowPicture::cutSteps(const Steps& steps, int newest, int count, float full) noexcept
{
    alignas(16) static constexpr std::array<float, 4> kTurns {2.0f, 4.0f, 6.0f, 8.0f};
    const auto turns = F32x4::load(kTurns.data()), one = F32x4::splat(1.0f), eight = F32x4::splat(8.0f);
    auto *endsX = pointsX_.data(), *endsY = pointsY_.data(), *halfX = middlesX_.data(), *halfY = middlesY_.data();
    endsX[0] = steps.x[newest + 1];
    endsY[0] = steps.y[newest + 1];
    int pieces = 0;
    for (int step = newest; step > newest - count; --step)
    {
        const auto both = F32x4::load(steps.both + 4 * step);
        const auto powersX = F32x4::load(steps.powersX + 4 * step), powersY = F32x4::load(steps.powersY + 4 * step);
        const auto x0 = splatLane<0>(both), y0 = splatLane<2>(both);
        const auto place = [&](F32x4 s, float* x, float* y) {
            const auto s2 = s * s, s3 = s2 * s, s4 = s2 * s2, s5 = s4 * s;
            const auto way = [&](F32x4 low, F32x4 powers) {
                return plusLane<3>(plusLane<2>(plusLane<1>(plusLane<0>(low, s2, powers), s3, powers), s4, powers), s5, powers);
            };
            way(plusLane<1>(x0, s, both), powersX).store(x);
            way(plusLane<3>(y0, s, both), powersY).store(y);
        };
        const int cuts = steps.pieces[step];
        const auto part = F32x4::splat(steps.parts[step]), limit = part * F32x4::splat(full);
        auto end = one - part * turns; // back from 1, by two of these parts for each piece
        for (int i = pieces; i < pieces + cuts; i += 4) // (what is too many of the four, the next step writes over)
        {
            place(end, endsX + i + 1, endsY + i + 1);
            place(end + part, halfX + i, halfY + i);
            limit.store(limits_.data() + i);
            end = end - part * eight;
        }
        pieces += cuts;
    }
    // Then to a whole four, with some that have no light. They go somewhere: there is no 1 / √0 to work out.
    for (int i = pieces; i < pieces + 3; ++i)
    {
        endsX[i + 1] = endsX[i] + 0.001f;
        endsY[i + 1] = endsY[i];
        halfX[i] = endsX[i];
        halfY[i] = endsY[i];
        limits_[static_cast<std::size_t>(i)] = 0.0f;
    }
    return pieces;
}

// A piece as two lines.
void GlowPicture::strokeStraight(int piece) noexcept
{
    const auto n = static_cast<std::size_t>(piece);
    alignas(16) const std::array<float, 5> x {pointsX_[n], middlesX_[n], pointsX_[n + 1], pointsX_[n + 1], pointsX_[n + 1]};
    alignas(16) const std::array<float, 5> y {pointsY_[n], middlesY_[n], pointsY_[n + 1], pointsY_[n + 1], pointsY_[n + 1]};
    alignas(16) constexpr std::array<float, 4> kHalves {0.5f, 0.5f, 0.5f, 0.5f};
    way<false>(x.data(), y.data(), kHalves.data(), 2, {0.0f, limits_[n], 0.0f});
}

// Each piece is a parabola along its longer axis, a stroke's light falls off across it as at its two ends, and from one to
// the other evenly. Four of them at a time are worked out, whichever steps they are from, then drawn one by one.
int GlowPicture::strokeSteps(const Steps& steps, int newest, int count, float full) noexcept
{
    static_assert(kTile == 8 && kWide == 8); // the shifts by 3
    const int pieces = cutSteps(steps, newest, count, full);
    const auto splat = [](float f) { return F32x4::splat(f); };
    const auto up = splat(1.0f - 1.0f / 16384.0f); // to the next whole number
    const auto zero = F32x4::zero(), half = splat(0.5f), one = splat(1.0f), steepest = splat(1.3f);
    const auto none = I32x4::splat(0), one4 = I32x4::splat(1), side4 = I32x4::splat(side_), most = I32x4::splat(16);
    const std::ptrdiff_t side = side_, tiles = tiles_;
    const auto edge = splat(static_cast<float>(side_) - 1.01f);
    auto* glow = glow_.data();
    auto* lit = lit_.data();
    alignas(16) static constexpr std::array<int, 4> kLanes {0, 1, 2, 3};
    // Of four pieces, one's after the other's: its first cell, its rows, how wide it is and whether it goes down; its first
    // tile and how many further it goes to the right and down; and a Piece's numbers.
    alignas(16) std::array<int, 16> cellsOf, tilesOf;
    alignas(16) std::array<std::int16_t, 16> alongOf, lossOf;
    auto last = I32x4::splat(1); // no heading at all
    int all = pieces;
    for (int i = 0; i < pieces; i += 4)
    {
        const auto x0 = F32x4::load(pointsX_.data() + i), y0 = F32x4::load(pointsY_.data() + i);
        const auto dx = F32x4::load(pointsX_.data() + i + 1) - x0, dy = F32x4::load(pointsY_.data() + i + 1) - y0;
        const auto hx = F32x4::load(middlesX_.data() + i) - x0, hy = F32x4::load(middlesY_.data() + i) - y0;
        // Along the longer axis (a), and across it (b).
        const auto sizeX = abs(dx), sizeY = abs(dy), length = max(sizeX, sizeY);
        const auto down = lessThan(bitsOf(sizeX), bitsOf(sizeY));
        const auto a0 = select(down, y0, x0), b0 = select(down, x0, y0);
        const auto da = select(down, dy, dx), db = select(down, dx, dy);
        const auto ha = select(down, hy, hx), hb = select(down, hx, hy);
        const auto each = withSign(inverse(max(length, splat(1.0f / 256.0f))), da);
        // b0 + slope · (a − a0) + bend · (a − a0) (a − a1), through both ends and the middle. One whose middle is not
        // near halfway along, as where it turns back, is as good as straight.
        const auto slope = db * each, off = ha * each - half, off2 = off * off;
        const auto through = (slope * ha - hb) * each * each * mulAdd(splat(16.0f), off2, splat(4.0f));
        const auto bend = select(lessThan(bitsOf(off2), bitsOf(splat(0.02f))), through, zero);
        const auto steeper = bend * da; // it is, at its end, than on the whole; at its beginning as much less
        // Of the time it takes, by its whole way: the straight one, and what the bend adds to that.
        const auto longer = steeper * da;
        const auto way2 = mulAdd(longer * longer, splat(0.25f), mulAdd(dx, dx, mulAdd(dy, dy, splat(1e-6f))));
        const auto light = min(F32x4::load(limits_.data() + i) * oneOverRoot(way2), one) * splat(static_cast<float>(kStroke));

        // Where a piece along one axis begins after one along the other, a pixel at the ends of both is neither's: it
        // begins a pixel earlier. A dot does it where one comes back on its way, or is too short or too steep there, or
        // is the first.
        auto from = a0;
        const auto heading = withSign(down, da); // the sign: back; the bit after it: down
        const auto turned = heading ^ before(last, heading);
        last = heading;
        if (anyBits(turned))
        {
            const auto other = lessThan(shiftedUp<1>(turned), none); // it goes along the other axis now
            const auto short4 = lessThan(bitsOf(length), bitsOf(splat(1.5f)));
            const auto steep = greaterThan(bitsOf(abs(slope - steeper)), bitsOf(splat(1.1f)));
            const auto newest4 = equal(I32x4::load(kLanes.data()), I32x4::splat(-i));
            const auto dots = select(short4 | steep | newest4, turned, select(other, none, turned));
            if (anyBits(dots))
            {
                alignas(16) std::array<float, 4> x, y, lights;
                alignas(16) std::array<int, 4> dotted;
                const auto outside = lessThan(bitsOf(min(min(x0, y0), edge - max(x0, y0))), none);
                x0.store(x.data());
                y0.store(y.data());
                light.store(lights.data());
                select(outside, none, dots).store(dotted.data());
                for (std::size_t k = 0; k < 4; ++k)
                    if (dotted[k] != 0)
                        dotOn(x[k], y[k], static_cast<int>(lights[k]));
            }
            from = select(equal(dots, none) & other, a0 - withSign(one, da), a0);
        }

        // The whole pixels along it, from `first` to before its end, and those across it that have light somewhere.
        const auto a1 = a0 + da;
        const auto first = truncToInt(min(from, a1) + up), pixels = truncToInt(max(from, a1) + up) - first;
        const auto z = toFloat(first) - a0;
        const auto at = b0 + z * (slope + bend * (z - da)), goes = slope + bend * (z + z - da); // there
        const auto on = toFloat(pixels) - one;
        const auto swing = on * (goes + bend * on), more = bend * on * on * splat(-0.25f); // further on than there
        const auto slope0 = max(min(slope - steeper, steepest), zero - steepest);
        const auto slope1 = max(min(slope + steeper, steepest), zero - steepest);
        const auto long0 = mulAdd(slope0, slope0, one), long1 = mulAdd(slope1, slope1, one);
        const auto part0 = oneOverRoot(long0), part1 = oneOverRoot(long1); // of the light that is lost for a pixel across
        const auto reach = max(part0 * long0, part1 * long1);
        const auto least = truncToInt(at + min(swing, zero) + min(more, zero) - reach + up);
        const auto across = truncToInt(at + max(swing, zero) + max(more, zero) + reach + one) - least;

        const auto change = light * (part1 - part0) * each, loses = light * part0 + change * z;
        storeLowInTurn(alongOf.data(), truncToFixed<kFine>(toFloat(least) - at), truncToFixed<kFine>(goes),
                       truncToFixed<kFine>(bend), shiftedDown<4>(truncToInt(light)));
        storeLowInTurn(lossOf.data(), truncToInt(loses), truncToInt(change), truncToInt(loses), truncToInt(change));

        const auto column = select(down, least, first), row = select(down, first, least);
        const auto wide = select(down, across, pixels), high = select(down, pixels, across);
        const auto right = column + wide, bottom = row + high;
        const auto some = greaterThan(pixels, none);
        storeInTurn(cellsOf.data(), column + timesSmall(row, side4), select(some, high, none), wide,
                    select(down, one4, none));
        const auto tileX = shiftedDown<3>(column), tileY = shiftedDown<3>(row);
        storeInTurn(tilesOf.data(), tileX + timesSmall(tileY, I32x4::splat(tiles_)), shiftedDown<3>(right - one4) - tileX,
                    shiftedDown<3>(bottom - one4) - tileY, none);
        // One that a curve's end should not have led to: off the picture, or more than sixteen pixels either way.
        const auto room = min(min(column, row), min(side4 - max(right, bottom), most - max(wide, high)));
        if (const auto odd = lessThan(room, none) & some; any(odd))
        {
            alignas(16) std::array<int, 4> which;
            select(odd, one4, none).store(which.data());
            for (std::size_t k = 0; k < 4; ++k)
                if (which[k] != 0)
                {
                    strokeStraight(i + static_cast<int>(k));
                    cellsOf[4 * k + 1] = 0;
                }
        }

        for (std::size_t k = 0; k < cellsOf.size(); k += 4)
        {
            const int high1 = cellsOf[k + 1];
            if (high1 <= 0)
                continue;
            all += high1;
            auto* mark = lit + tilesOf[k];
            const std::ptrdiff_t toRight = tilesOf[k + 1];
            mark[0] = mark[toRight] = 1;
            for (int n = tilesOf[k + 2]; n > 0; --n)
            {
                mark += tiles;
                mark[0] = mark[toRight] = 1;
            }
            auto* cells = glow + cellsOf[k];
            int columns = cellsOf[k + 2];
            const bool goesDown = cellsOf[k + 3] != 0;
            if (columns > 8)
            {
                // Its first eight, then the others; and the tile between the first and the last.
                for (int n = 0; n <= tilesOf[k + 2]; ++n)
                    mark[1 - n * tiles] = 1;
                const Piece begins {I16x4::load(alongOf.data() + k), I16x4::load(lossOf.data() + k)};
                const auto move = [](std::int16_t& a, int by) { a = static_cast<std::int16_t>(a + by); };
                const int goes1 = alongOf[k + 1], bends1 = alongOf[k + 2];
                if (goesDown)
                {
                    brightenDown(cells, side, begins, high1);
                    move(alongOf[k], 8 << kFine);
                }
                else
                {
                    brightenAlong(cells, side, begins, high1, 8);
                    move(alongOf[k], -8 * (goes1 + 8 * bends1));
                    move(alongOf[k + 1], 16 * bends1);
                    move(lossOf[k], 8 * lossOf[k + 1]);
                }
                cells += 8;
                columns -= 8;
            }
            const Piece piece {I16x4::load(alongOf.data() + k), I16x4::load(lossOf.data() + k)};
            if (goesDown)
                brightenDown(cells, side, piece, high1);
            else
                brightenAlong(cells, side, piece, high1, columns);
        }
    }
    return all;
}

bool GlowPicture::stroked(const float* x, const float* y, const float* dx, const float* dy,
                          float fastest) const noexcept
{
    const auto px = F32x4::load(x), py = F32x4::load(y), wx = F32x4::load(dx), wy = F32x4::load(dy);
    const auto half = F32x4::splat(0.5f), room = F32x4::splat(static_cast<float>(side_ - 1));
    const auto most = F32x4::splat(fastest * fastest), length = wx * wx + wy * wy;
    if (any(lessThan(bitsOf(min(min(px, py), min(min(room - px, room - py), most - length))), I32x4::splat(0))))
        return false;
    const auto column = truncToInt(px + half), row = truncToInt(py + half);
    alignas(16) std::array<int, 4> columns, rows, lights;
    column.store(columns.data());
    row.store(rows.data());
    for (std::size_t k = 0; k < 4; ++k)
        lights[k] = glow_[index(columns[k], rows[k])];
    // Each lacks no more light than its distance from the way takes, and a sixteenth: cross / √length. One that rests
    // has no way to be far from.
    const auto cross = (px - toFloat(column)) * wy - (py - toFloat(row)) * wx;
    const auto full = F32x4::splat(16.0f / (15.0f * static_cast<float>(kStroke)));
    const auto lacks = max(F32x4::splat(1.0f) - toFloat(I32x4::load(lights.data())) * full, F32x4::zero());
    return ! any(lessThan(bitsOf(cross * cross), bitsOf(lacks * lacks * max(length, F32x4::splat(1e-12f)))));
}

int GlowPicture::strokeWay(const float* x, const float* y, const float* steps, int lines, Beam beam) noexcept
{
    return way<false>(x, y, steps, lines, beam);
}

int GlowPicture::addWay(const float* x, const float* y, const float* steps, int lines, Beam beam) noexcept
{
    beam.light = std::clamp(beam.light, 0.0f, 40000.0f);
    return way<true>(x, y, steps, lines, beam);
}

void GlowPicture::strokeLine(float x0, float y0, float x1, float y1) noexcept
{
    alignas(16) const std::array<float, 8> x {x0, x1, x1, x1}, y {y0, y1, y1, y1};
    alignas(16) constexpr std::array<float, 4> kSteps {};
    way<false>(x.data(), y.data(), kSteps.data(), 1, {}); // at its least: all of its light
}

// Calls `tile` with the number, column and row of each tile that has light.
template <class Tile> void GlowPicture::eachLit(Tile tile) const noexcept
{
    for (int ty = 0, n = 0; ty < tiles_; ++ty)
        for (int tx = 0; tx < tiles_; ++tx, ++n)
        {
            const auto* lit = lit_.data() + n;
            std::uint32_t four = 1;
            if (tx + 4 <= tiles_)
                std::memcpy(&four, lit, sizeof four);
            if (four == 0) // most are dark
            {
                tx += 3;
                n += 3;
            }
            else if (*lit != 0)
                tile(static_cast<std::size_t>(n), tx, ty);
        }
}

void GlowPicture::fade(float seconds, float trailSeconds) noexcept
{
    // A trail can be one display frame: 8.3 ms at 120 Hz. The floor only guards a division by zero.
    const auto keep = static_cast<std::uint16_t>(
        std::clamp(std::exp(-seconds / std::max(trailSeconds, 1e-4f)), 0.0f, 1.0f) * 65535.0f);
    const bool gone = keep <= 256; // a trail of one frame: all of it goes under what a screen shows
    const std::ptrdiff_t side = side_;
    const auto kept = U16x8::splat(keep), dark = U16x8::splat(0);
    eachLit([&](std::size_t, int tx, int ty) {
        const int from = tx * kTile, top = ty * kTile;
        const int wide = std::min(kTile, side_ - from), high = std::min(kTile, side_ - top);
        auto* g = glow_.data() + index(from, top);
        if (wide == kTile && high == kTile)
        {
            if (gone)
                for (int y = 0; y < kTile; ++y)
                    dark.store(g + y * side);
            else
                for (int y = 0; y < kTile; ++y, g += side)
                    highOf(U16x8::load(g), kept).store(g);
        }
        else
            for (int y = 0; y < high; ++y, g += side)
                for (int x = 0; x < wide; ++x)
                    g[x] = gone ? std::uint16_t {0}
                                : static_cast<std::uint16_t>(static_cast<std::uint32_t>(g[x]) * keep >> 16);
    });
}

namespace
{
constexpr std::uint32_t kShown = 0xFF00FF00u; // of two pixels' light: what a screen can show
constexpr int kPartTiles = 64;                // as many as a rectangle more is worth: 16 KB
} // namespace

// The rows of a tile that is all face, with one beam for all of it. Gives its light or-ed, two pixels to a word.
std::uint32_t GlowPicture::renderBare(std::size_t at, int rows) noexcept
{
    static_assert(kTile == 8);
    const std::ptrdiff_t side = side_;
    const std::uint32_t face = face_, *palette = palette_.data();
    const auto* glow = glow_.data() + at;
    auto* pixels = pixels_.data() + at;
    std::uint32_t most = 0;
    for (; rows > 0; --rows, glow += side, pixels += side)
    {
        const auto two = [glow](int k) {
            std::uint32_t light;
            std::memcpy(&light, glow + 2 * k, sizeof light);
            return light;
        };
        const auto pair = [pixels, palette](int k, std::uint32_t light) {
            const std::uint32_t low = light >> 8 & 255u, high = light >> 24;
            pixels[2 * k] = palette[std::endian::native == std::endian::little ? low : high];
            pixels[2 * k + 1] = palette[std::endian::native == std::endian::little ? high : low];
        };
        const auto half = [&](int k) {
            const std::uint32_t first = two(k), second = two(k + 1);
            most |= first | second;
            if (((first | second) & kShown) == 0)
                std::fill_n(pixels + 2 * k, 4, face);
            else
            {
                pair(k, first);
                pair(k + 1, second);
            }
        };
        half(0);
        half(2);
    }
    return most;
}

// Few rectangles over the changed tiles: rows of them are put together while that takes in fewer pixels than another
// rectangle costs, which goes to the graphics processor by itself.
void GlowPicture::changedParts() noexcept
{
    struct Part
    {
        int top, bottom, from, to; // in tiles
        int area() const noexcept { return (bottom - top) * (to - from); }
    };
    const auto both = [](const Part& a, const Part& b)
    { return Part {a.top, b.bottom, std::min(a.from, b.from), std::max(a.to, b.to)}; };
    std::array<Part, std::tuple_size_v<decltype(parts_)> + 1> parts {};
    std::size_t count = 0;
    for (int row = 0; row < tiles_; ++row)
    {
        const auto& c = changed_[static_cast<std::size_t>(row)];
        if (c.from == c.to)
            continue;
        parts[count++] = {row, row + 1, c.from, c.to};
        // The two that waste least together, when it is little or there are too many.
        while (count > 1)
        {
            std::size_t best = 0;
            int least = std::numeric_limits<int>::max();
            for (std::size_t i = 0; i + 1 < count; ++i)
                if (const int waste = both(parts[i], parts[i + 1]).area() - parts[i].area() - parts[i + 1].area();
                    waste < least)
                {
                    least = waste;
                    best = i;
                }
            if (least > kPartTiles && count < parts.size())
                break;
            parts[best] = both(parts[best], parts[best + 1]);
            --count;
            for (std::size_t i = best + 1; i < count; ++i)
                parts[i] = parts[i + 1];
        }
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        auto& p = parts[i];
        if (8 * (p.to - p.from) >= 7 * tiles_) // whole rows go as they lie, others are copied together first
            p = {p.top, p.bottom, 0, tiles_};
        const int x = p.from * kTile, y = p.top * kTile;
        parts_[i] = {static_cast<std::uint16_t>(x), static_cast<std::uint16_t>(y),
                     static_cast<std::uint16_t>(std::min(p.to * kTile, side_) - x),
                     static_cast<std::uint16_t>(std::min(p.bottom * kTile, side_) - y)};
    }
    if (count == 0)
        return; // the picture is as it was
    image_.serial = nextPictureSerial();
    image_.dirty = {parts_.data(), count};
}

// Are the only tiles that may have changed, `count` of them in tilesNow_, the last time's with the same pixels?
bool GlowPicture::sameFew(std::size_t count) noexcept
{
    if (count > kFew)
    {
        few_ = 0;
        return false;
    }
    bool same = count == few_;
    for (std::size_t n = 0; n < count; ++n)
    {
        const int tile = static_cast<int>(tilesNow_[n]), x = tile % tiles_ * kTile, y = tile / tiles_ * kTile;
        same = same && fewTiles_[n] == tilesNow_[n];
        auto* held = fewPixels_.data() + n * kTile * kTile;
        for (int row = y; row < std::min(y + kTile, side_); ++row, held += kTile)
        {
            const auto* now = pixels_.data() + index(x, row);
            const auto* end = now + std::min(kTile, side_ - x);
            same = same && std::equal(now, end, held);
            std::copy(now, end, held);
        }
    }
    fewTiles_ = tilesNow_;
    few_ = count;
    return same;
}

void GlowPicture::render() noexcept
{
    const std::uint32_t core = light_ ? 0xFF000000u : 0xFFFFFFFFu;
    const bool uniform = ink_.empty();
    glowing_ = false;
    std::fill(changed_.begin(), changed_.end(), Changed {});
    std::size_t count = 0; // of tiles that may have changed
    eachLit([&](std::size_t tile, int tx, int ty) {
        const int from = tx * kTile, wide = std::min(kTile, side_ - from);
        const int top = ty * kTile, bottom = std::min(top + kTile, side_);
        std::uint32_t most = 0; // its light, or-ed
        if (wide == kTile && bare_[tile] != 0)
            most = renderBare(index(from, top), bottom - top);
        else
            for (int y = top; y < bottom; ++y)
            {
                const auto at = index(from, y);
                const auto* glow = glow_.data() + at;
                auto* pixels = pixels_.data() + at;
                const auto* ground = ground_.data() + at;
                std::uint32_t any = 0;
                for (int x = 0; x < wide; ++x)
                    any |= glow[x];
                most |= any;
                if (any < 256)
                    std::copy_n(ground, wide, pixels);
                else if (uniform)
                    for (int x = 0; x < wide; ++x)
                    {
                        const std::uint32_t g = glow[x] >> 8;
                        pixels[x] = ground[x] == face_ ? palette_[g]
                                    : g == 0           ? ground[x]
                                                       : shade(ground[x], beam_, core, g);
                    }
                else
                    for (int x = 0; x < wide; ++x)
                    {
                        const std::uint32_t g = glow[x] >> 8;
                        const auto ink = ink_[at + static_cast<std::size_t>(x)];
                        pixels[x] = g == 0 ? ground[x] : shade(ground[x], ink, core, g);
                    }
            }
        const bool shows = (most & kShown) != 0;
        glowing_ = glowing_ || shows;
        lit_[tile] = most != 0 ? 1 : 0; // light too faint to show stays: on a long trail more of it adds up
        if (shows || shown_[tile] != 0)
        {
            auto& row = changed_[static_cast<std::size_t>(ty)];
            if (row.from == row.to)
                row.from = tx;
            row.to = tx + 1; // they come from left to right
            if (count < kFew)
                tilesNow_[count] = tile;
            ++count;
        }
        shown_[tile] = shows ? 1 : 0;
    });
    if (! sameFew(count))
        changedParts();
}
} // namespace gui::screens
