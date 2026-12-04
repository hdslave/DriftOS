// The HDSLAVE artwork (gui/theme/ThemeArt.h). The backdrop is hdslave's picture, carried in the program as raw pixels
// (APP_HDSLAVE_FLARE names the file src/gui/CMakeLists.txt makes from resources/theme/hdslave-flare.png); the
// selection print and the knob wash are drawn here, once, by a small anti-aliased stroker (the coverage of a line of
// width w at distance d from its centre line is about w / 2 + 0.5 − d, at most w) and colour ramps.
#include "gui/theme/ThemeArt.h"

#include "gui/theme/Theme.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <vector>

// The labels are global and hidden, so the code addresses them directly (as local labels, reached through the GOT,
// their size check failed in the arm64 headless build: no picture).
#if defined(APP_HDSLAVE_FLARE)
asm(".section .rodata\n"
    ".balign 16\n"
    ".globl freesp16_flare_begin\n"
    ".hidden freesp16_flare_begin\n"
    "freesp16_flare_begin:\n"
    ".incbin \"" APP_HDSLAVE_FLARE "\"\n"
    ".globl freesp16_flare_end\n"
    ".hidden freesp16_flare_end\n"
    "freesp16_flare_end:\n"
    ".previous\n");
extern "C" __attribute__((visibility("hidden"))) const std::uint32_t freesp16_flare_begin[];
extern "C" __attribute__((visibility("hidden"))) const std::uint32_t freesp16_flare_end[];
#endif

namespace gui::theme
{
namespace
{
static_assert(std::endian::native == std::endian::little, "the backdrop's words are little-endian 0xAARRGGBB");

constexpr int kPanelW = 800, kPanelH = 480;     // the canvas at the unit's 0.625
constexpr float kPanelScale = 800.0f / 1280.0f; // lint-ok: canvas lpx → panel pixels
constexpr int kPrintW = 800, kPrintH = 160, kPrintMiddle = 43;
constexpr int kSwooshW = 185; // one swoosh of the print's contour lines, as drawn
constexpr int kWashW = 800, kWashH = 90;

// A colour ramp: stops at positions 0..1, straight interpolation between them.
struct Stop
{
    float at;
    std::uint32_t argb;
};
template <std::size_t N>
std::uint32_t ramp(const std::array<Stop, N>& stops, float t) noexcept
{
    t = std::clamp(t, 0.0f, 1.0f);
    for (std::size_t i = 1; i < N; ++i)
        if (t <= stops[i].at)
        {
            const float span = stops[i].at - stops[i - 1].at;
            return mix(stops[i - 1].argb, stops[i].argb, span > 0 ? (t - stops[i - 1].at) / span : 1.0f);
        }
    return stops[N - 1].argb;
}

// Pixels with an anti-aliased stroker: coverage builds up per stroke (the largest of its segments' at each pixel),
// then the stroke is laid over the pixels once, so a polyline's joints are not painted twice.
struct Canvas
{
    int w, h;
    std::vector<std::uint32_t> px;
    std::vector<float> cover;
    Canvas(int width, int height)
        : w(width), h(height), px(static_cast<std::size_t>(width * height)), cover(px.size())
    {
    }

    void segment(float x0, float y0, float x1, float y1, float width)
    {
        const float reach = width / 2 + 1;
        const int ix0 = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - reach)));
        const int ix1 = std::min(w - 1, static_cast<int>(std::ceil(std::max(x0, x1) + reach)));
        const int iy0 = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - reach)));
        const int iy1 = std::min(h - 1, static_cast<int>(std::ceil(std::max(y0, y1) + reach)));
        const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
        for (int y = iy0; y <= iy1; ++y)
            for (int x = ix0; x <= ix1; ++x)
            {
                const float px0 = static_cast<float>(x) + 0.5f - x0, py0 = static_cast<float>(y) + 0.5f - y0;
                const float t = len2 > 0 ? std::clamp((px0 * dx + py0 * dy) / len2, 0.0f, 1.0f) : 0.0f;
                const float ex = px0 - t * dx, ey = py0 - t * dy;
                const float c =
                    std::clamp(std::min(width, width / 2 + 0.5f - std::sqrt(ex * ex + ey * ey)), 0.0f, 1.0f);
                auto& cell = cover[static_cast<std::size_t>(y * w + x)];
                cell = std::max(cell, c);
            }
    }
    // A cubic Bézier from (x0, y0) through the controls to (x3, y3), as 24 segments.
    void cubic(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, float width)
    {
        constexpr int steps = 24;
        float px0 = x0, py0 = y0;
        for (int i = 1; i <= steps; ++i)
        {
            const float t = static_cast<float>(i) / steps, u = 1 - t;
            const float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
            const float px1 = a * x0 + b * x1 + c * x2 + d * x3, py1 = a * y0 + b * y1 + c * y2 + d * y3;
            segment(px0, py0, px1, py1, width);
            px0 = px1;
            py0 = py1;
        }
    }
    // Lays the stroke built since the last call over the pixels in `ink(x)` and clears the coverage.
    template <typename Ink>
    void lay(Ink ink)
    {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                auto& c = cover[static_cast<std::size_t>(y * w + x)];
                if (c > 0)
                {
                    auto& p = px[static_cast<std::size_t>(y * w + x)];
                    p = mix(p, ink(x), c);
                    c = 0;
                }
            }
    }
};

// The selection print: swooshes of seven contour lines on a violet paper, the lines' ink drifting from magenta to
// blue across the sheet. These are its pixels for the sheet's rows [top, top + h) and columns [0, w), with one swoosh
// every `period` pixels: the curves are drawn kSwooshW wide and stretched along x. `rise` scales how far a swoosh
// climbs and dips about the print's middle row (1 as drawn: 25 rows each way); the lines keep their distance from
// each other, so a low swoosh is still seven lines.
std::vector<std::uint32_t> printPixels(int w, int top, int h, float period, float rise)
{
    Canvas c(w, h);
    constexpr std::array<Stop, 3> paper {{{0, 0xFF210B38u}, {0.56f, 0xFF1D0B38u}, {1, 0xFF310E43u}}};
    const float radius = std::hypot(176.0f - 15.0f, 0.0f - 63.0f); // the paper's radial ramp from (15, 63)
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            c.px[static_cast<std::size_t>(y * w + x)] =
                ramp(paper, std::hypot(static_cast<float>(x) - 15, static_cast<float>(y + top) - 63) / radius);
    // The swoosh's first line as drawn (x, y), and how far each further line stands from it there (x, y).
    struct Point
    {
        float x, y, stepX, stepY;
    };
    static constexpr Point path[] = {{0, 52, 0, -2.3f},   {29, 49, 0, -2.3f},  {37, 3, 1, 1.8f},    {73, 18, 1, 1.5f},
                                     {103, 32, 1, 1.5f},  {96, 80, -1, -2.0f}, {136, 67, 0, -2.0f}, {155, 61, 0, -2.0f},
                                     {171, 54, 0, -2.3f}, {185, 52, 0, -2.3f}};
    const float s = period / kSwooshW;
    const int last = static_cast<int>(std::ceil(static_cast<float>(w) / period));
    for (int band = -1; band <= last; ++band)
        for (int line = 0; line < 7; ++line)
        {
            const float x0 = static_cast<float>(band) * period, n = static_cast<float>(line);
            const auto x = [&](const Point& p) { return x0 + s * (p.x + p.stepX * n); };
            const auto y = [&](const Point& p)
            { return kPrintMiddle + rise * (p.y - kPrintMiddle) + p.stepY * n - static_cast<float>(top); };
            for (int k = 0; k + 3 < static_cast<int>(std::size(path)); k += 3) // three cubics, end to end
                c.cubic(x(path[k]), y(path[k]), x(path[k + 1]), y(path[k + 1]), x(path[k + 2]), y(path[k + 2]),
                        x(path[k + 3]), y(path[k + 3]), 1.05f);
        }
    constexpr std::array<Stop, 3> lineInk {{{0, 0xFF51136Du}, {0.55f, 0xFF421C70u}, {1, 0xFF372175u}}};
    c.lay([&](int at) { return ramp(lineInk, static_cast<float>(at) / kPrintW); });
    return std::move(c.px);
}

// The sheet every item up to one swoosh wide shows a crop of.
std::vector<std::uint32_t> selectionPrint()
{
    return printPixels(kPrintW, 0, kPrintH, kSwooshW, 1);
}

// The knob strip's wash: the MPC encoder face's violets as one ramp behind the six readouts, ordered-dithered to the
// unit's RGB565 so the shallow ramp shows no bands, with 28 fine wire rings along the blank top edge at the right.
std::vector<std::uint32_t> knobWash()
{
    Canvas c(kWashW, kWashH);
    static constexpr int bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    constexpr std::array<Stop, 4> wash {
        {{0, 0xFF432054u}, {0.38f, 0xFF2A1040u}, {0.74f, 0xFF1F0B38u}, {1, 0xFF1F0B38u}}};
    for (int y = 0; y < kWashH; ++y)
    {
        const auto ink = ramp(wash, static_cast<float>(y) / (kWashH - 1));
        for (int x = 0; x < kWashW; ++x)
        {
            const float threshold = (static_cast<float>(bayer[y % 4][x % 4]) + 0.5f) / 16;
            const auto channel = [&](int shift, int bits)
            {
                const auto value = static_cast<float>((ink >> shift) & 255u);
                const int q = static_cast<int>(value * static_cast<float>((1 << bits) - 1) / 255 + threshold);
                return static_cast<std::uint32_t>((q << (8 - bits)) | (q >> (2 * bits - 8))) << shift;
            };
            c.px[static_cast<std::size_t>(y * kWashW + x)] =
                0xFF000000u | channel(16, 5) | channel(8, 6) | channel(0, 5);
        }
    }
    const auto& p = tk::hdslave;
    constexpr float twoPi = 6.28318531f;
    for (int ring = 0; ring < 28; ++ring)
    {
        const float t = static_cast<float>(ring) / 27, phase = twoPi * t;
        const float cx = 646 + 137 * t, cy = 8 + 1.5f * std::sin(phase);
        const float tilt = 6.5f * std::cos(phase), radius = 2.0f + 3.4f * std::sin(phase * 0.5f);
        // The ellipse (±1.65, ±1) sheared by `tilt` and stretched by `radius`: a ring seen at an angle.
        constexpr int steps = 48;
        auto at = [&](int i)
        {
            const float a = twoPi * static_cast<float>(i) / steps;
            return std::array<float, 2> {1.65f * std::cos(a) + tilt * std::sin(a) + cx, radius * std::sin(a) + cy};
        };
        for (int i = 0; i < steps; ++i)
        {
            const auto a = at(i), b = at(i + 1);
            c.segment(a[0], a[1], b[0], b[1], 0.85f);
        }
        const bool glint = ring >= 23 && ring <= 25;
        const auto ink = mix(p.surface2, glint ? trackColour(p, 2) : p.mod, glint ? 0.85f : 0.46f);
        c.lay([ink](int) { return ink; });
    }
    return std::move(c.px);
}

// One crop of the selection print per size: the DrawList keeps a pointer to each image until the frame is drawn, so
// the crops live here. A size not seen before takes the next free entry (or, with every entry used, the oldest, with
// a new serial so the renderers see the change). An item up to one swoosh wide shows the sheet's corner. A wider one
// (a list's row, a long key) has pixels of its own, with one swoosh across its whole width: a crop of the sheet
// showed the curves again every kSwooshW pixels, four times along a row, each leaving it at the top and the foot.
struct PrintCrops
{
    static constexpr std::size_t kCrops = 48;
    std::vector<std::uint32_t> print = selectionPrint();
    std::array<Image, kCrops> crops {};
    std::array<std::vector<std::uint32_t>, kCrops> own {}; // a wide item's pixels
    std::size_t next = 0;
    std::uint64_t serial = 0;

    const Image& crop(int w, int h)
    {
        for (const auto& c : crops)
            if (c.pixels != nullptr && c.width == w && c.height == h)
                return c;
        auto& c = crops[next];
        auto& pixels = own[next];
        next = (next + 1) % kCrops;
        const int top = std::max(0, kPrintMiddle - h / 2);
        if (w <= kSwooshW)
        {
            pixels = {};
            c = {print.data() + static_cast<std::ptrdiff_t>(top) * kPrintW,
                 static_cast<std::uint16_t>(w),
                 static_cast<std::uint16_t>(h),
                 static_cast<std::uint16_t>(kPrintW),
                 ++serial,
                 {}};
            return c;
        }
        // One swoosh from edge to edge, as high as the item: as drawn it climbs 25 rows and leaves a low row.
        const float rise = std::min(1.0f, (static_cast<float>(h) / 2 - 2) / 25);
        pixels = printPixels(w, top, h, static_cast<float>(w), std::max(0.0f, rise));
        c = {pixels.data(),
             static_cast<std::uint16_t>(w),
             static_cast<std::uint16_t>(h),
             static_cast<std::uint16_t>(w),
             ++serial,
             {}};
        return c;
    }
};
} // namespace

void drawFlare(DrawList& dl, RectF bounds)
{
#if defined(APP_HDSLAVE_FLARE)
    static const Image flare = [] {
        const auto words = static_cast<std::size_t>(freesp16_flare_end - freesp16_flare_begin);
        if (words != static_cast<std::size_t>(kPanelW) * kPanelH)
            return Image {};
        return Image {freesp16_flare_begin, kPanelW, kPanelH, kPanelW, 1, {}};
    }();
    dl.image(bounds, flare);
#else
    (void) dl;
    (void) bounds;
#endif
}

void drawSelectionInk(DrawList& dl, RectF bounds, std::uint32_t ink)
{
    static PrintCrops crops;
    const int w = std::clamp(static_cast<int>(std::lround(bounds.w * kPanelScale)), 1, kPrintW);
    const int h = std::clamp(static_cast<int>(std::lround(bounds.h * kPanelScale)), 1, kPrintH);
    dl.image(bounds, crops.crop(w, h), ink | 0x00FFFFFFu);
}

void drawKnobWash(DrawList& dl, RectF bounds)
{
    static const std::vector<std::uint32_t> pixels = knobWash();
    static const Image wash {pixels.data(), kWashW, kWashH, kWashW, 1, {}};
    dl.image(bounds, wash);
}
} // namespace gui::theme
