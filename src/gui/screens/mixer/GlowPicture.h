// A picture that light falls on and that glows on, as a tube's screen: the vectorscope's points (StereoPainter) and the
// oscilloscope's beam (ScopeRing). Every pixel has its ground and the ink it glows in; light adds up and dies away over
// TRAIL; quick to show, slow to fill up, and the brightest go on toward white (on a light panel: toward black).
//
// Only the tiles of 8 × 8 pixels with light on them are touched: elsewhere the ground stands. resize() allocates; the
// rest does not.
#pragma once

#include "gui/render/DrawList.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gui::screens
{
// a + (b − a) · f / 256 in every channel, opaque.
inline std::uint32_t blendedPixel(std::uint32_t a, std::uint32_t b, std::uint32_t f) noexcept
{
    const std::uint32_t g = 256 - f;
    const std::uint32_t rb = ((a & 0xFF00FFu) * g + (b & 0xFF00FFu) * f) >> 8 & 0xFF00FFu;
    const std::uint32_t mid = ((a & 0x00FF00u) * g + (b & 0x00FF00u) * f) >> 8 & 0x00FF00u;
    return 0xFF000000u | rb | mid;
}
std::uint64_t nextPictureSerial() noexcept; // an Image's: never the same twice

// A place on a picture, or as far as kFar from it: pixels from the middle of the top left one, in 16,384ths. (The way
// from any one to any other fits an int, twice kFar and what a curve swings over it.)
struct Spot
{
    static constexpr int kBits = 14, kOne = 1 << kBits;
    static constexpr float kFar = 30000.0f;
    int x = 0, y = 0;
};

class GlowPicture
{
public:
    GlowPicture() = default;
    GlowPicture(const GlowPicture&) = delete; // the image points into it
    GlowPicture& operator= (const GlowPicture&) = delete;

    void resize(int side, bool uniformBeam = false); // dark
    int side() const noexcept { return side_; }
    // The parts that stay, to fill after resize() or when the colours change; then settle().
    std::uint32_t& ground(int x, int y) noexcept { return ground_[index(x, y)]; }
    std::uint32_t& ink(int x, int y) noexcept { return ink_[index(x, y)]; }
    void level(std::uint32_t ground) noexcept { std::fill(ground_.begin(), ground_.end(), ground); } // all of it
    // With a uniform beam, supply the panel and beam colours here instead of setting ink() per pixel.
    void settle(bool light, std::uint32_t face = 0, std::uint32_t beam = 0);
    void clear() noexcept;
    void mirror(bool x, bool y) noexcept; // reflect the existing light, keeping its age and intensity

    void fade(float seconds, float trailSeconds) noexcept;
    // Light at (x, y) in pixels from the top left, shared by the four it lies between; outside: nothing.
    void add(float x, float y, float light) noexcept
    {
        const auto end = static_cast<float>(side_ - 1);
        if (! (x >= 0.0f && y >= 0.0f && x < end && y < end))
            return;
        const int ix = static_cast<int>(x), iy = static_cast<int>(y);
        const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
        const float lx = light * fx, l0 = light - lx;
        auto* g = glow_.data() + index(ix, iy);
        const auto put = [](std::uint16_t& cell, float v) {
            const int sum = static_cast<int>(cell) + static_cast<int>(v);
            cell = static_cast<std::uint16_t>(sum > 65535 ? 65535 : sum);
        };
        put(g[0], l0 * (1.0f - fy));
        put(g[1], lx * (1.0f - fy));
        put(g[side_], l0 * fy);
        put(g[side_ + 1], lx * fy);
        const int top = iy / kTile, bottom = (iy + 1) / kTile, left = ix / kTile, right = (ix + 1) / kTile;
        if (top == bottom && left == right)
            lit_[static_cast<std::size_t>(top * tiles_ + left)] = 1;
        else
        {
            const int topRow = top * tiles_, bottomRow = bottom * tiles_;
            lit_[static_cast<std::size_t>(topRow + left)] = 1;
            lit_[static_cast<std::size_t>(topRow + right)] = 1;
            lit_[static_cast<std::size_t>(bottomRow + left)] = 1;
            lit_[static_cast<std::size_t>(bottomRow + right)] = 1;
        }
    }
    static constexpr int kStroke = 20000; // a stroke's light where it is brightest
    // Strokes. Where they lie over each other the brightest stays, so that a figure drawn again gets no wider.
    // A point, with that part of a stroke's light: shared by the four pixels it lies between; outside: nothing.
    void dot(float x, float y, float part = 1.0f) noexcept;
    // A line a pixel wide, bright on it and dark a pixel away, at any angle; one after the other makes a curve without
    // gaps. What lies off the picture is left out, and one that goes nowhere burns no spot.
    void strokeLine(float x0, float y0, float x1, float y1) noexcept;
    // Up to kLines of them, each from where the last one ends: from (x[0], y[0]) to (x[1], y[1]) … . Read in whole
    // vectors from the second end on, up to three more than there are. Gives the pixels they are long, and a few for
    // each.
    static constexpr int kLines = 16;
    // Steps of a way as curves, from sample n (x[n], y[n]) to the next: with s from −1 to 1, x is both[4 n] +
    // both[4 n + 1] s + powersX[4 n] s² + … + powersX[4 n + 3] s⁵, and y the same from both[4 n + 2] on. All of it
    // should be three pixels and more from the picture's edges: what is not, is drawn as lines.
    struct Steps
    {
        const float *x, *y, *both, *powersX, *powersY;
        const int* pieces;  // into how many each is cut, 1 … kMostPieces: about eight pixels or less, along its longer axis
        const float* parts; // one of that many
    };
    static constexpr int kMostSteps = 16, kMostPieces = 64;
    // Strokes `count` of them (up to kMostSteps), from the newest one back. All of a stroke's light for one that is no
    // longer than `full` pixels, and as much less for a longer one. Gives about the pixels they are long.
    int strokeSteps(const Steps& steps, int newest, int count, float full) noexcept;
    struct Beam
    {
        float light = 0.0f; // for every pixel of a line's length, when it is no longer than
        float full = 0.0f;  // so many pixels for each of its steps; for a longer one as much less
        float least = 1.0f; // … but at least this part of it
    };
    // Of a stroke `light` is always kStroke. One too faint for a screen is left out.
    int strokeWay(const float* x, const float* y, const float* steps, int lines, Beam beam) noexcept;
    // Do four places of a way have the light of a stroke already? It goes (dx, dy) there; one that goes further than
    // `fastest` has less, and is not asked about.
    bool stroked(const float* x, const float* y, const float* dx, const float* dy, float fastest) const noexcept;
    // Light that adds up on the same lines, as add() gives it.
    int addWay(const float* x, const float* y, const float* steps, int lines, Beam beam) noexcept; // gives the same
    void render() noexcept;

    const Image& image() const noexcept { return image_; }
    bool glowing() const noexcept { return glowing_; }

private:
    struct Line // along its longer axis, from pixel to pixel; places across it and slopes in 65,536ths
    {
        int from, pixels, b, slope;
        int fall, over; // a stroke's: the light it loses for a pixel across, and how much further than one it reaches
        int light;      // a stroke's on it; of one that adds: for a pixel
    };
    template <bool Down, bool Whole, bool Adds> void draw(const Line& line) noexcept;
    template <bool Down> void stroke(const Line& line) noexcept;
    template <bool Down> void strokeShort(const Line& line) noexcept;
    void dotOn(float x, float y, int light) noexcept;
    int cutSteps(const Steps& steps, int newest, int count, float full) noexcept;
    void strokeStraight(int piece) noexcept;
    template <bool Whole, bool Adds>
    int lines(const float* x0, const float* y0, const float* x1, const float* y1, const float* steps, int count,
              const Beam& beam) noexcept;
    template <bool Adds>
    int way(const float* x, const float* y, const float* steps, int count, const Beam& beam) noexcept;
    template <class Tile> void eachLit(Tile tile) const noexcept;
    std::uint32_t renderBare(std::size_t at, int rows) noexcept;
    static constexpr int kTile = 8;
    std::size_t index(int x, int y) const noexcept { return static_cast<std::size_t>(y * side_ + x); }

    int side_ = 0, tiles_ = 0; // tiles_: a row's
    bool light_ = false, glowing_ = false;
    std::uint32_t face_ = 0, beam_ = 0;
    std::array<std::uint32_t, 256> palette_ {};
    std::vector<std::uint32_t> ground_, ink_, pixels_;
    static constexpr int kPast = 8;   // light is written eight pixels at a time: there are as many past the last one
    std::vector<std::uint16_t> glow_; // the square, and those
    std::vector<std::uint8_t> lit_, bare_; // a tile each: has light; is all face, with one beam for all of it
    // What render() changed, for a screen that holds the picture before: in each row of tiles from one tile to another,
    // and of these the rectangles. A tile that shows no light and showed none has not changed.
    struct Changed
    {
        int from = 0, to = 0; // to: one past the last; none when they are equal
    };
    void changedParts() noexcept;
    bool sameFew(std::size_t count) noexcept;
    std::vector<std::uint8_t> shown_; // a tile each: its pixels show light
    std::vector<Changed> changed_;
    std::array<ImageRect, 4> parts_ {};
    // A few tiles, as the last render() left them: a beam at rest (nothing plays) is the same picture again and again.
    static constexpr std::size_t kFew = 4;
    std::array<std::size_t, kFew> tilesNow_ {}, fewTiles_ {};
    std::array<std::uint32_t, kFew * kTile * kTile> fewPixels_ {};
    std::size_t few_ = 0; // so many; 0: other pictures than these have been shown since
    // The pieces strokeSteps() is at: where each begins, the last one's end, their middles, and how long one is for all of
    // its light.
    static constexpr std::size_t kMostPoints = static_cast<std::size_t>(kMostSteps) * kMostPieces + 8;
    std::array<float, kMostPoints> pointsX_ {}, pointsY_ {}, middlesX_ {}, middlesY_ {}, limits_ {};
    Image image_ {};
};
} // namespace gui::screens
