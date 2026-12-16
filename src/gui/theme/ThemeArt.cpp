// The DRIFTOS artwork (gui/theme/ThemeArt.h). The backdrop is hdslave's picture, carried in the program as raw pixels
// (APP_DRIFTOS_FLARE names the file src/gui/CMakeLists.txt makes from resources/theme/driftos-flare.png); the
// selection print and the knob wash are drawn here, once, by a small anti-aliased stroker (the coverage of a line of
// width w at distance d from its centre line is about w / 2 + 0.5 − d, at most w) and colour ramps.
#include "gui/theme/ThemeArt.h"

#include "gui/theme/Theme.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <vector>

// The labels are global and hidden, so the code addresses them directly (as local labels, reached through the GOT,
// their size check failed in the arm64 headless build: no picture).
#if defined(APP_DRIFTOS_FLARE)
asm(".section .rodata\n"
    ".balign 16\n"
    ".globl freesp16_flare_begin\n"
    ".hidden freesp16_flare_begin\n"
    "freesp16_flare_begin:\n"
    ".incbin \"" APP_DRIFTOS_FLARE "\"\n"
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
constexpr int kWashW = kPanelW, kWashH = static_cast<int>(tk::sizeKnobStrip * kPanelScale);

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

// The selection print: six bands of seven contour lines on a violet paper, the lines' ink drifting from magenta to
// blue across the sheet. A selected item shows a crop of it at panel resolution, so a long row shows more of the curves
// instead of a stretched copy of a pad's.
std::vector<std::uint32_t> selectionPrint()
{
    Canvas c(kPrintW, kPrintH);
    constexpr std::array<Stop, 3> paper {{{0, 0xFF3D175Eu}, {0.56f, 0xFF2B104Bu}, {1, 0xFF481764u}}};
    const float radius = std::hypot(176.0f - 15.0f, 0.0f - 63.0f); // the paper's radial ramp from (15, 63)
    for (int y = 0; y < kPrintH; ++y)
        for (int x = 0; x < kPrintW; ++x)
            c.px[static_cast<std::size_t>(y * kPrintW + x)] =
                ramp(paper, std::hypot(static_cast<float>(x) - 15, static_cast<float>(y) - 63) / radius);
    for (int band = -1; band <= 4; ++band)
        for (int line = 0; line < 7; ++line)
        {
            const float x = static_cast<float>(band * 185), n = static_cast<float>(line);
            c.cubic(x, 52 - 2.3f * n, x + 29, 49 - 2.3f * n, x + 37 + n, 3 + 1.8f * n, x + 73 + n, 18 + 1.5f * n,
                    1.05f);
            c.cubic(x + 73 + n, 18 + 1.5f * n, x + 103 + n, 32 + 1.5f * n, x + 96 - n, 80 - 2.0f * n, x + 136,
                    67 - 2.0f * n, 1.05f);
            c.cubic(x + 136, 67 - 2.0f * n, x + 155, 61 - 2.0f * n, x + 171, 54 - 2.3f * n, x + 185, 52 - 2.3f * n,
                    1.05f);
        }
    constexpr std::array<Stop, 3> lineInk {{{0, 0xFF632585u}, {0.55f, 0xFF5B2895u}, {1, 0xFF6B33A2u}}};
    c.lay([&](int x) { return ramp(lineInk, static_cast<float>(x) / kPrintW); });
    return std::move(c.px);
}

// The knob strip's wash: the MPC encoder face's violets as one ramp behind the six readouts, ordered-dithered to the
// unit's RGB565 so the shallow ramp shows no bands, with 28 fine wire rings along the blank top edge at the right.
std::vector<std::uint32_t> knobWash()
{
    Canvas c(kWashW, kWashH);
    static constexpr int bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    constexpr std::array<Stop, 4> wash {
        {{0, 0xFF552173u}, {0.38f, 0xFF2D1150u}, {0.74f, 0xFF18092Du}, {1, 0xFF18092Du}}};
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
    const auto& p = tk::driftos;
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
        constexpr std::uint32_t kGlint = 0xFFCEF855u; // DRIFTOS's lime (once its track 2 ink; the art keeps it)
        const auto ink = mix(p.surface2, glint ? kGlint : p.mod, glint ? 0.85f : 0.46f);
        c.lay([ink](int) { return ink; });
    }
    return std::move(c.px);
}

// One crop of the selection print per size: the DrawList keeps a pointer to each image until the frame is drawn, so
// the crops live here. A size not seen before takes the next free entry (or, with every entry used, the oldest, with
// a new serial so the renderers see the change).
struct PrintCrops
{
    static constexpr std::size_t kCrops = 48;
    std::vector<std::uint32_t> print = selectionPrint();
    std::array<Image, kCrops> crops {};
    std::size_t next = 0;
    std::uint64_t serial = 0;

    const Image& crop(int w, int h)
    {
        for (const auto& c : crops)
            if (c.pixels != nullptr && c.width == w && c.height == h)
                return c;
        auto& c = crops[next];
        next = (next + 1) % kCrops;
        const int top = std::max(0, kPrintMiddle - h / 2);
        c = {print.data() + static_cast<std::ptrdiff_t>(top) * kPrintW,
             static_cast<std::uint16_t>(w),
             static_cast<std::uint16_t>(h),
             static_cast<std::uint16_t>(kPrintW),
             ++serial,
             {},
             true};
        return c;
    }
};
} // namespace

void drawFlare(DrawList& dl, RectF bounds)
{
#if defined(APP_DRIFTOS_FLARE)
    static const Image flare = [] {
        const auto words = static_cast<std::size_t>(freesp16_flare_end - freesp16_flare_begin);
        if (words != static_cast<std::size_t>(kPanelW) * kPanelH)
            return Image {};
        return Image {freesp16_flare_begin, kPanelW, kPanelH, kPanelW, 1, {}, true};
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
    // The print has square edges. Keep it inside the rounded bezel, two panel pixels from each edge.
    constexpr float inset = 3.2f;
    bounds = {bounds.x + inset, bounds.y + inset, bounds.w - 2 * inset, bounds.h - 2 * inset};
    const int w = std::clamp(static_cast<int>(std::lround(bounds.w * kPanelScale)), 1, kPrintW);
    const int h = std::clamp(static_cast<int>(std::lround(bounds.h * kPanelScale)), 1, kPrintH);
    dl.image(bounds, crops.crop(w, h), ink | 0x00FFFFFFu);
}

void drawKnobWash(DrawList& dl, RectF bounds)
{
    static const std::vector<std::uint32_t> pixels = knobWash();
    static const Image wash {pixels.data(), kWashW, kWashH, kWashW, 1, {}, true};
    dl.image(bounds, wash);
}
} // namespace gui::theme
