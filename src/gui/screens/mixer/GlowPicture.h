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
    // With a uniform beam, supply the panel and beam colours here instead of setting ink() per pixel. `plain`:
    // every pixel's ground is the face (XY), so render() needs no ground check.
    void settle(bool light, std::uint32_t face = 0, std::uint32_t beam = 0, bool plain = false);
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
    // Overlapping XY strokes keep their brightest coverage, so repeated passes do not widen the trace.
    void stroke(float x, float y) noexcept
    {
        plot(x, y, [](std::uint16_t& g, float coverage) {
            g = std::max(g, static_cast<std::uint16_t>(20000.0f * coverage));
        });
    }
    // A whole segment with the same one-pixel tent: the coverage is 1 - distance to the segment, so a
    // diagonal is as bright as a level line and no gap falls between sampled points. Joins share the
    // endpoint's column, so a continuous run of these needs no round caps.
    void strokeLine(float x0, float y0, float x1, float y1) noexcept;
    void render() noexcept;

    const Image& image() const noexcept { return image_; }
    bool glowing() const noexcept { return glowing_; }

private:
    template <class Lay> void plot(float x, float y, Lay lay) noexcept
    {
        const auto end = static_cast<float>(side_ - 1);
        if (! (x >= 0.0f && y >= 0.0f && x < end && y < end))
            return;
        const int ix = static_cast<int>(x), iy = static_cast<int>(y);
        const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
        auto* g = glow_.data() + index(ix, iy);
        lay(g[0], (1 - fx) * (1 - fy));
        lay(g[1], fx * (1 - fy));
        lay(g[side_], (1 - fx) * fy);
        lay(g[side_ + 1], fx * fy);
        const int left = ix / kTile, right = (ix + 1) / kTile, top = iy / kTile * tiles_,
                  bottom = (iy + 1) / kTile * tiles_;
        lit_[static_cast<std::size_t>(top + left)] = lit_[static_cast<std::size_t>(top + right)] = 1;
        lit_[static_cast<std::size_t>(bottom + left)] = lit_[static_cast<std::size_t>(bottom + right)] = 1;
    }
    static constexpr int kTile = 8;
    std::size_t index(int x, int y) const noexcept { return static_cast<std::size_t>(y * side_ + x); }

    int side_ = 0, tiles_ = 0; // tiles_: a row's
    bool light_ = false, glowing_ = false, plain_ = false;
    std::uint32_t face_ = 0, beam_ = 0;
    std::array<std::uint32_t, 256> palette_ {};
    std::vector<std::uint32_t> ground_, ink_, pixels_;
    std::vector<std::uint16_t> glow_;
    std::vector<std::uint8_t> lit_;
    Image image_ {};
};
} // namespace gui::screens
