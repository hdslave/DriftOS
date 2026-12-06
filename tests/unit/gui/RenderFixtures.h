// Shared fixtures of the render tests: the reference DrawList (every op, radius, stroke, alpha and text style,
// fractional edges), image comparison helpers and the offline atlases. Header-only. Ported from v1
// tests/unit/render/RenderFixtures.h (referenceList unchanged: v1's pixels of it are the parity reference).
#pragma once

#include "gui/render/Damage.h"
#include "gui/render/DrawList.h"
#include "gui/render/GlyphAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include <catch_amalgamated.hpp>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace rendertest
{
inline std::string atlasDir()
{
    return std::string(APP_SOURCE_DIR) + "/resources/atlas";
}
// v1's atlases (tests/fixtures/atlas-v1): the text the renderer parity hashes were captured with.
inline std::string v1AtlasDir()
{
    return std::string(APP_SOURCE_DIR) + "/tests/fixtures/atlas-v1";
}

// The reference frame of the renderer contract: background, rounded fills and outlines of
// every radius class, translucent overlays, hairlines on fractional positions, every text style and alignment, the
// UI's symbols, and shapes clipped by the canvas edge.
inline void referenceList(gui::DrawList& dl, int variant = 0)
{
    using gui::Align;
    using gui::TextStyleId;
    dl.fill({0, 0, 1280, 768}, 0xFF0B0D10u);
    dl.fill({0, 40, 1280, 96}, 0xFF13161Bu);
    dl.fill({0, 136, 1280, 1}, 0xFF262B33u);
    for (int i = 0; i < 8; ++i)
    {
        const float x = 16.0f + 156.5f * i, r = static_cast<float>(i * 3);
        dl.fill({x, 160.25f, 140, 90}, 0xFF1A1E25u, r);
        dl.stroke({x + 1, 161.25f, 138, 88}, 0xFFFF7E72u + static_cast<std::uint32_t>(i * 0x1020), 1.0f + 0.5f * i, r);
        dl.fill({x + 10, 200.6f, 60.3f + variant, 12.7f}, 0x80FFFFFFu, 2);
    }
    const TextStyleId styles[] = {TextStyleId::Caption,    TextStyleId::Label,  TextStyleId::Body,
                                  TextStyleId::BodyStrong, TextStyleId::Title,  TextStyleId::ValueS,
                                  TextStyleId::Value,      TextStyleId::ValueL, TextStyleId::Display};
    float y = 290;
    for (int i = 0; i < 9; ++i)
    {
        const auto s = styles[i];
        dl.text(24, y, Align::Left, s, 0xFFE8ECF2u,
                i < 5 ? "TRACKS \xE2\x80\xBA Kick 909 \xC3\xA9\xC3\xB1" : "-12.5 dB 0123456789");
        dl.text(1256, y, Align::Right, s, 0xCC9AA3B0u,
                "\xE2\x80\x9CQ\xE2\x80\x9D \xE2\x9C\x95 \xE2\x9C\x93 \xE2\x96\xB6");
        y += i < 6 ? 34.0f : 52.0f;
    }
    dl.text(640, 740, Align::Centre, TextStyleId::Label, 0xFFFFD166u,
            "\xE2\x80\xB9 SWING 54 % \xE2\x80\xBA \xE2\x9F\xB2 \xE2\x88\x9E");
    dl.fill({1176, 184, 8, 416}, 0xFF262B33u, 2);
    dl.fill({1176, 300.4f + 3.0f * variant, 8, 299.6f - 3.0f * variant}, 0xFF3DDC84u, 2);
    dl.fill({1200, 400, 120, 80}, 0x6000A0FFu, 12); // crosses the canvas edge
    dl.stroke({-10, 700, 60, 40}, 0xFFFFFFFFu, 2, 8);
}

struct Compare
{
    double match = 0; // share of pixels within tolerance after the blur
    int maxDiff = 0;  // largest raw per-channel difference
    long exactDiffs = 0;
};

// The snapshot metric: both images blurred with a 5 x 5 box filter, a pixel matches when its
// maximum channel difference is <= tolerance.
inline Compare compare(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b, int w, int h,
                       int tolerance = 24)
{
    Compare c;
    auto ch = [&](const std::vector<std::uint32_t>& img, int x, int y, int shift)
    { return static_cast<int>((img[static_cast<std::size_t>(y * w + x)] >> shift) & 255u); };
    long within = 0, total = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            int worst = 0;
            for (int shift : {16, 8, 0})
            {
                const int raw = std::abs(ch(a, x, y, shift) - ch(b, x, y, shift));
                c.maxDiff = std::max(c.maxDiff, raw);
                int sa = 0, sb = 0;
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dx = -2; dx <= 2; ++dx)
                    {
                        const int xx = std::clamp(x + dx, 0, w - 1), yy = std::clamp(y + dy, 0, h - 1);
                        sa += ch(a, xx, yy, shift);
                        sb += ch(b, xx, yy, shift);
                    }
                worst = std::max(worst, std::abs(sa - sb) / 25);
            }
            c.exactDiffs += (a[static_cast<std::size_t>(y * w + x)] & 0xFFFFFFu) !=
                            (b[static_cast<std::size_t>(y * w + x)] & 0xFFFFFFu);
            within += worst <= tolerance;
            ++total;
        }
    c.match = static_cast<double>(within) / static_cast<double>(total);
    return c;
}

// The offline atlas of `dir` at `scale` (loaded once per directory and scale; REQUIREs that it loads).
inline const gui::GlyphAtlas& atlas(float scale, const std::string& dir)
{
    static std::map<std::pair<std::string, float>, std::unique_ptr<gui::GlyphAtlas>> cache;
    auto& a = cache[{dir, scale}];
    if (! a)
    {
        a = std::make_unique<gui::GlyphAtlas>();
        std::string error;
        INFO(error);
        REQUIRE(a->loadFrom(dir, scale, error));
    }
    return *a;
}
// The same from resources/atlas.
inline const gui::GlyphAtlas& atlas(float scale)
{
    static const std::string dir = atlasDir();
    return atlas(scale, dir);
}

// An outline set close around a scrolling name's room (case `n`: its sides 0 … 26 lpx outside the room, every width
// and corner radius), for the claim behind gui::marqueesOnTop: an outline it leaves a name on top of paints no pixel
// in the name's room. `ground` is the background alone, `alone` the outline over it, `scene` the name and then the
// outline; the room is [x0, x1) × [y0, y1) surface pixels.
struct OutlinedName
{
    gui::DrawList ground, alone, scene;
    bool onTop = false;
    bool pill = false; // the corner radius is over half the outline's smaller side (the GPU's shader clamps it)
    float gap = 0;     // the nearest side's distance from the room, lpx
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
inline OutlinedName outlinedName(const gui::GlyphAtlas& atlas, float scale, int n)
{
    constexpr gui::TextClip viewport{300, 520};
    constexpr float widths[] = {1, 1.6f, 2, 3, 5, 8};
    constexpr float radii[] = {0, 2, 4, 8, 14, 24, 60};
    std::mt19937 rng(static_cast<std::uint32_t>(20261204 + n));
    // The four sides about as far out as each other, so that many cases sit at the edge of what is let pass. In one
    // case of three the top and bottom stand further out, so that the left and right sides decide; in another the
    // left and right do.
    const float about = static_cast<float>(rng() % 129) * 0.125f;
    const auto gap = [&] { return about + static_cast<float>(rng() % 17) * 0.125f; };
    const float sides = n % 3 == 2 ? 8.0f : 0.0f, ends = n % 3 == 1 ? 8.0f : 0.0f;
    OutlinedName o;
    for (auto* dl : {&o.ground, &o.alone, &o.scene})
        dl->fill({0, 0, 1280, 768}, 0xff182327u);
    o.scene.text(300, 300, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffe8edf7u,
                 "An Analog Percussion rehearsal take.wav", 0, viewport, n % 9, true);
    gui::FrameDiff diff(&atlas);
    gui::DamageTracker damage;
    diff.diff(o.scene, damage);
    const auto ink = diff.commandBounds()[1];
    const float left = gap() + sides, top = gap() + ends, right = gap() + sides, bottom = gap() + ends;
    const gui::RectF ring{viewport.left - left, ink.y - top, viewport.right - viewport.left + left + right,
                          ink.h + top + bottom};
    const float width = widths[rng() % std::size(widths)], radius = radii[rng() % std::size(radii)];
    o.alone.stroke(ring, 0xffff7e72u, width, radius);
    o.scene.stroke(ring, 0xffff7e72u, width, radius);
    diff.reset();
    diff.diff(o.scene, damage);
    std::size_t index = 0;
    long pixels = 0;
    o.onTop = gui::marqueesOnTop(o.scene, diff.commandBounds(), scale, {&index, 1}, pixels) == 1;
    o.gap = std::min({left, top, right, bottom});
    o.pill = 2 * radius > std::min(ring.w, ring.h);
    o.x0 = static_cast<int>(std::round(viewport.left * scale));
    o.x1 = static_cast<int>(std::round(viewport.right * scale));
    o.y0 = static_cast<int>(std::floor(ink.y * scale));
    o.y1 = static_cast<int>(std::ceil(ink.bottom() * scale));
    return o;
}
// How many of the room's pixels differ between two frames of `width` pixels a row.
inline long differInRoom(const OutlinedName& o, const std::vector<std::uint32_t>& a,
                         const std::vector<std::uint32_t>& b, int width)
{
    long n = 0;
    for (int y = o.y0; y < o.y1; ++y)
        for (int x = o.x0; x < o.x1; ++x)
        {
            const auto at = static_cast<std::size_t>(y * width + x);
            n += ((a[at] ^ b[at]) & 0x00FFFFFFu) != 0;
        }
    return n;
}

inline std::vector<std::uint32_t> rgbOnly(std::vector<std::uint32_t> px)
{
    for (auto& p : px)
        p &= 0x00FFFFFFu;
    return px;
}
} // namespace rendertest
