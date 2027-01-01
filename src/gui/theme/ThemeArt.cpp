// Static artwork is embedded at panel resolution (src/gui/CMakeLists.txt). The DRIFTOS
// selection print and knob wash are drawn here, once, by a small anti-aliased stroker (the coverage of a line of
// width w at distance d from its centre line is about w / 2 + 0.5 − d, at most w) and colour ramps.
#include "gui/theme/ThemeArt.h"

#include "gui/core/Layout.h"
#include "gui/render/Packed.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <span>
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
extern "C" __attribute__((visibility("hidden"))) const unsigned char freesp16_flare_begin[];
extern "C" __attribute__((visibility("hidden"))) const unsigned char freesp16_flare_end[];
#endif

#if defined(APP_CLOUD_POP)
asm(".section .rodata\n"
    ".balign 16\n"
    ".globl driftos_cloud_pop\n"
    ".hidden driftos_cloud_pop\n"
    "driftos_cloud_pop:\n"
    ".incbin \"" APP_CLOUD_POP "\"\n"
    ".globl driftos_cloud_pop_end\n"
    ".hidden driftos_cloud_pop_end\n"
    "driftos_cloud_pop_end:\n"
    ".balign 16\n"
    ".globl driftos_cloud_beats\n"
    ".hidden driftos_cloud_beats\n"
    "driftos_cloud_beats:\n"
    ".incbin \"" APP_CLOUD_BEATS "\"\n"
    ".previous\n");
extern "C" __attribute__((visibility("hidden"))) const unsigned char driftos_cloud_pop[];
extern "C" __attribute__((visibility("hidden"))) const unsigned char driftos_cloud_pop_end[];
extern "C" __attribute__((visibility("hidden"))) const std::uint32_t driftos_cloud_beats[];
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

[[maybe_unused]] std::vector<std::uint32_t> backdrop(std::span<const unsigned char> packed)
{
    constexpr auto count = std::size_t {kPanelW} * kPanelH;
    auto pixels = unpackPicture(packed, count);
    pixels.resize(count, 0xff000000u); // black in place of a damaged one
    return pixels;
}

#if defined(APP_DRIFTOS_FLARE)
const std::vector<std::uint32_t>& flarePixels()
{
    static const auto pixels = backdrop({freesp16_flare_begin, freesp16_flare_end});
    return pixels;
}
#endif

#if defined(APP_CLOUD_POP)
const std::vector<std::uint32_t>& skyPixels()
{
    static const auto pixels = backdrop({driftos_cloud_pop, driftos_cloud_pop_end});
    return pixels;
}

// Diffuse the sky once on a quarter-size grid. Each cell covers a 4 × 4 patch of the
// original. The final horizontal pass lets red and blue travel half a cell apart from
// green, so the bright contours of bubbles scatter into colour inside the glass.
class FrostedSky
{
    static constexpr int scale = 4, w = kPanelW / scale, h = kPanelH / scale;
    std::vector<std::uint32_t> pixels;

public:
    const std::uint32_t* const original = skyPixels().data(); // the clear sky, kPanelW × kPanelH

    FrostedSky() : pixels(w * h)
    {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                std::uint32_t r = 0, g = 0, b = 0;
                for (int j = 0; j < scale; ++j)
                    for (int i = 0; i < scale; ++i)
                    {
                        const auto pixel = original[(y * scale + j) * kPanelW + x * scale + i];
                        r += (pixel >> 16) & 255u;
                        g += (pixel >> 8) & 255u;
                        b += pixel & 255u;
                    }
                constexpr auto count = scale * scale;
                pixels[static_cast<std::size_t>(y * w + x)] =
                    0xff000000u | ((r / count) << 16) | ((g / count) << 8) | (b / count);
            }
        // Two separable tent filters approximate a Gaussian. The grid has room for both
        // passes outside the pad area, including the displacement at the glass edges.
        auto temp = pixels;
        for (int pass = 0; pass < 2; ++pass)
        {
            for (std::size_t i = w; i < pixels.size() - w; ++i)
                temp[i] = mix(pixels[i], mix(pixels[i - w], pixels[i + w], 0.5f), 0.5f);
            for (std::size_t i = 1; i + 1 < pixels.size(); ++i)
            {
                if (i % w == 0 || i % w == w - 1)
                    continue;
                const auto left = mix(temp[i], temp[i - 1], 0.5f);
                const auto right = mix(temp[i], temp[i + 1], 0.5f);
                const auto centre = mix(left, right, 0.5f);
                pixels[i] = pass == 0 ? centre : (left & 0xffff0000u) | (centre & 0xff00u) | (right & 0xffu);
            }
        }
    }

    // Bilinear sampling keeps the lens continuous even where its slope changes quickly.
    std::uint32_t sample(float x, float y, bool clear = false) const
    {
        const int stride = clear ? kPanelW : w, rows = clear ? kPanelH : h;
        const float step = clear ? 1.0f : static_cast<float>(scale);
        x = std::clamp(x / step - 0.5f, 0.0f, static_cast<float>(stride - 1));
        y = std::clamp(y / step - 0.5f, 0.0f, static_cast<float>(rows - 1));
        const int ix = std::min(static_cast<int>(x), stride - 2);
        const int iy = std::min(static_cast<int>(y), rows - 2);
        const float fx = x - static_cast<float>(ix), fy = y - static_cast<float>(iy);
        const auto* s = (clear ? original : pixels.data()) + iy * stride + ix;
        return mix(mix(s[0], s[1], fx), mix(s[stride], s[stride + 1], fx), fy);
    }
};

// Rec. 709 luma in the same byte range as the panel's colour blending.
float panelLuma(std::uint32_t c)
{
    const auto sum = 54u * ((c >> 16) & 255u) + 183u * ((c >> 8) & 255u) + 19u * (c & 255u);
    return static_cast<float>(sum) / 256.0f;
}

float sq(float t) { return t * t; }

float smooth(float v)
{
    const float t = std::clamp(v, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// Project the wallpaper along the rounded surface normal. The transmitted and
// reflected rays always read the same unmodified sky, never the controls or text.
struct LensPoint
{
    float d, nx, ny, coverage, crest, bend, dispersion, reflection, reach;

    LensPoint(float u, float v, float w, float h, float radius)
    {
        const float dx = u - w * 0.5f, dy = v - h * 0.5f;
        const float a = std::max(0.0f, std::abs(dx) - (w * 0.5f - radius));
        const float b = std::max(0.0f, std::abs(dy) - (h * 0.5f - radius));
        const float len = std::sqrt(a * a + b * b);
        d = radius - len;
        nx = std::copysign(a / std::max(len, 1.0f), dx);
        ny = std::copysign(b / std::max(len, 1.0f), dy);
        coverage = smooth((d + 0.75f) / 1.5f);
        const float lip = sq(std::clamp(1 - d / 11, 0.0f, 1.0f));
        const float curve = smooth(1 - d / 7);
        crest = smooth(1 - std::abs(d - 3.25f) / 3.75f);
        bend = lip * (6 + 12 * smooth(d / 2.5f)) + 11 * crest;
        dispersion = lip * (2.8f - 1.5f * curve);
        const float facing = sq(0.6f * nx + 0.8f * ny);
        reflection = curve * (0.30f + 0.45f * (1 - facing));
        reach = bend + 7 + 35 * curve;
    }

    std::uint32_t sample(const FrostedSky& frost, int x, int y, float clarity, float depth = 1) const
    {
        const float sx = static_cast<float>(x) + 0.5f - nx * bend * depth;
        const float sy = static_cast<float>(y) + 0.5f - ny * bend * depth;
        auto direct = bend > 0 ? frost.sample(sx, sy, true) : frost.original[y * kPanelW + x];
        if (dispersion > 0.1f)
        {
            const auto red = frost.sample(sx - nx * dispersion, sy - ny * dispersion, true);
            const auto blue = frost.sample(sx + nx * dispersion, sy + ny * dispersion, true);
            direct = (red & 0xffff0000u) | (direct & 0xff00u) | (blue & 0xffu);
        }
        auto scene = mix(frost.sample(sx, sy), direct, clarity);
        if (reflection > 0)
            scene = mix(scene, frost.sample(sx + nx * reach * depth, sy + ny * reach * depth), reflection);
        return scene;
    }
};

// A single lens profile fits every pad. Build the bent sky once at panel size and reuse one
// transparent highlight over all the pad colours. Track text, meters and flashes stay flat.
struct CloudLenses
{
    static constexpr int width = cloud::padW;
    static constexpr int height = cloud::padH;
    FrostedSky frost;
    std::vector<std::uint32_t> sky = skyPixels();
    std::array<std::uint32_t, width * height> rim {}, focus {};
    std::array<float, base::kTracks> loadedOpacity {}, selectedOpacity {};
    static constexpr int headerW = kPanelW / 4;
    static constexpr int headerH = static_cast<int>(layout::contextH * kPanelScale / 4);
    std::array<std::uint32_t, headerW * headerH> header {};
    static constexpr int bodyH = static_cast<int>(layout::bodyH * kPanelScale / 4);
    std::array<std::uint32_t, headerW * bodyH> body {};

    CloudLenses()
    {
        const auto& p = tk::cloudPop;
        constexpr float radius = cloudPadRadius * kPanelScale;
        // Keep the shadows inside half the gutter. The lower edge casts a deeper shadow.
        constexpr int gutter = cloud::gap / 2;
        std::array<float, base::kTracks> darkest {};
        darkest.fill(255);
        // The toolbar changes shape from page to page. Diffuse the sky behind the
        // whole row, feathering back to the original at the margins.
        for (int y = 0; y < headerH; ++y)
        {
            const float v = static_cast<float>(y) + 0.5f;
            const float opacity = 0.40f * smooth(v / 4) * smooth((headerH - v) / 2);
            for (int x = 0; x < headerW; ++x)
            {
                const auto colour = frost.sample(4 * static_cast<float>(x) + 2, layout::contextY * kPanelScale + 4 * v);
                header[static_cast<std::size_t>(y * headerW + x)] = withOpacity(colour, opacity);
            }
        }

        // Behind editors the diffused wallpaper is visible through a brighter sheet.
        for (int y = 0; y < bodyH; ++y)
            for (int x = 0; x < headerW; ++x)
                body[static_cast<std::size_t>(y * headerW + x)] =
                    frost.sample(static_cast<float>(4 * x + 2), layout::bodyY * kPanelScale + static_cast<float>(4 * y + 2));

        struct Origin
        {
            int x, y;
        };
        std::array<Origin, base::kTracks> origins {};
        for (int i = 0; i < base::kTracks; ++i)
        {
            const auto b = cloud::pad(i + 1);
            origins[static_cast<std::size_t>(i)] = {static_cast<int>(b.x * kPanelScale + 0.5f),
                                                   static_cast<int>(b.y * kPanelScale + 0.5f)};
        }
        for (int y = -gutter; y < height + gutter; ++y)
            for (int x = -gutter; x < width + gutter; ++x)
            {
                const float u = static_cast<float>(x) + 0.5f, v = static_cast<float>(y) + 0.5f;
                const LensPoint lens(u, v, width, height, radius);
                const float d = lens.d, coverage = lens.coverage;
                if (d <= -gutter)
                    continue;
                const float clarity = 0.82f + 0.15f * smooth(1 - d / 6);
                const float shadow = smooth(1 + d / gutter) * (0.19f + 0.10f * lens.ny);
                for (std::size_t track = 0; track < origins.size(); ++track)
                {
                    const auto& origin = origins[track];
                    const auto i = static_cast<std::size_t>((origin.y + y) * kPanelW + origin.x + x);
                    if (coverage < 1)
                        sky[i] = mix(sky[i], p.text1, shadow);
                    if (coverage > 0)
                    {
                        const auto scene = lens.sample(frost, origin.x + x, origin.y + y, clarity);
                        sky[i] = mix(sky[i], scene, coverage);
                        // Cache the lowest brightness under the two lines, including scrolling names.
                        if (x >= 10 && x < width - 14 && y >= 10 && y < height - 10)
                            darkest[track] = std::min(darkest[track], panelLuma(sky[i]));
                    }
                }
                if (coverage <= 0 || x < 0 || x >= width || y < 0 || y >= height)
                    continue;

                // Leave the perimeter clear. A broad, low reflection falls across
                // the face and the edge rolls into the shadow underneath the glass.
                const float t = u / width, h = v / height;
                const float top = smooth(1 - h / 0.36f) * (0.10f + 0.16f * sq(1 - t));
                const float light = top * smooth(d / 7) + 0.13f * lens.crest * sq(t - h);
                const float dark = smooth(1 - d / 5) * (0.12f + 0.06f * lens.ny) * (1 - light);
                const float alpha = light + dark;
                const auto index = static_cast<std::size_t>(y * width + x);
                if (alpha > 0)
                    rim[index] = withOpacity(mix(p.text1, p.surface1, light / alpha), coverage * alpha);
                focus[index] = withOpacity(p.accent, coverage * smooth((2.8f - d) / 1.4f));
            }

        // Lift only the pads that need it. The same sky remains visible through the
        // lime selection, whose tint is darker than the white frost on a loaded pad.
        for (std::size_t i = 0; i < darkest.size(); ++i)
        {
            const auto opacity = [low = darkest[i]](std::uint32_t tint, float minimum) {
                constexpr float target = 192; // backing brightness for the smallest labels
                if (low >= target)
                    return minimum;
                return std::clamp((target - low) / (panelLuma(tint) - low), minimum, 1.0f);
            };
            loadedOpacity[i] = opacity(p.surface1, 0.23f);
            selectedOpacity[i] = opacity(p.accentWeak, 0.44f);
        }
    }
};

const CloudLenses& cloudLenses()
{
    static const CloudLenses glass;
    return glass;
}

// A complete row uses one persistent texture regardless of the number of keys.
// The static strip is painted once. A toolbar is repainted only on a layout change.
struct FrostedRow
{
    static constexpr int halo = 4;
    const int origin, top, width, height;
    std::vector<std::uint32_t> pixels;
    Image image;

    FrostedRow(int y, int h, int x = 0, int w = kPanelW)
        : origin(x), top(y), width(w), height(h), pixels(static_cast<std::size_t>(h * w)),
          image {pixels.data(), static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h),
                 static_cast<std::uint16_t>(w), 1, {}, true}
    {
    }

    static int snap(float x) { return static_cast<int>(std::lround(x * kPanelScale)); }

    explicit FrostedRow(RectF face)
        : FrostedRow(snap(face.y) - halo, snap(face.h) + 2 * halo,
                     snap(face.x) - halo, snap(face.w) + 2 * halo)
    {
        paint(face, cloudPadRadius);
    }

    FrostedRow(RectF first, float pitch, int count, cloud::Bank bank)
        : FrostedRow(snap(first.y) - halo, snap(first.h) + 2 * halo, snap(first.x) - halo,
                     snap(first.w) + (count - 1) * snap(pitch) + 2 * halo)
    {
        for (int i = 0; i < count; ++i)
        {
            paint(first, cloud::bankRadius, bank == cloud::Bank::Mixer ? Finish::Channel : Finish::Step);
            first.x += pitch;
        }
    }

    FrostedRow(const FrostedRow&) = delete;
    FrostedRow& operator=(const FrostedRow&) = delete;

    enum class Finish { Frost, Channel, Step, Panel };

    // The ink and live indicators go above this layer. Keep the centre clear
    // enough to transmit the track colour or step state painted underneath.
    static std::uint32_t column(const LensPoint& lens, const FrostedSky& frost, int x, int y,
                                float t, float v, Finish finish)
    {
        const auto& p = tk::cloudPop;
        const float edge = smooth(1 - lens.d / 7);
        const float glint = lens.crest * (0.18f + 0.42f * sq(t - v));
        const auto sky = lens.sample(frost, x, y, 0.58f + 0.35f * edge);
        const float haze = 0.43f + 0.13f * smooth(1 - v * 3) - 0.25f * edge;
        auto glass = mix(sky, p.surface1, haze);
        glass = mix(glass, p.onAccent, glint);
        glass = mix(glass, p.text1, smooth(1 - lens.d / 3) * (0.22f + 0.09f * lens.ny));
        const float centre = finish == Finish::Step ? 0.16f : 0.44f - 0.32f * smooth((v - 0.87f) / 0.06f);
        const float alpha = centre + (1 - centre) * (0.80f * edge + 0.24f * lens.crest);
        return withOpacity(glass, lens.coverage * alpha);
    }

    void paint(RectF rect, float radius, Finish finish = Finish::Frost)
    {
        const auto& p = tk::cloudPop;
        const auto& frost = cloudLenses().frost;
        const int left = snap(rect.x), right = snap(rect.right());
        const int upper = snap(rect.y), lower = snap(rect.bottom());
        for (int y = std::max(top, upper - halo); y < std::min(top + height, lower + halo); ++y)
            for (int x = std::max(origin, left - halo); x < std::min(origin + width, right + halo); ++x)
            {
                const float u = static_cast<float>(x - left) + 0.5f, v = static_cast<float>(y - upper) + 0.5f;
                const float w = static_cast<float>(right - left), h = static_cast<float>(lower - upper);
                const LensPoint lens(u, v, w, h, radius * kPanelScale);
                if (lens.d <= -halo)
                    continue;
                auto& pixel = pixels[static_cast<std::size_t>((y - top) * width + x - origin)];
                const float shadow = smooth(1 + lens.d / halo) * (0.20f + 0.12f * lens.ny);
                if (lens.coverage <= 0)
                {
                    const auto shade = withOpacity(p.text1, shadow);
                    if ((shade >> 24) > (pixel >> 24))
                        pixel = shade;
                    continue;
                }
                if (finish == Finish::Panel)
                {
                    // Keep the rim clear. Frost only as much of the interior as
                    // the local sky needs for the smaller, dark blue captions.
                    const float edge = smooth(1 - lens.d / 8);
                    // Short rows bend a shorter ray so a bubble does not repeat through adjacent labels.
                    const float depth = std::min(1.0f, h / 52);
                    const auto sky = lens.sample(frost, x, y, 0.38f + 0.52f * edge, depth);
                    const float low = panelLuma(sky);
                    const float lift = low < 185 ? (185 - low) / (panelLuma(p.surface1) - low) : 0;
                    const float sheen = smooth(1 - v / h) * (0.07f + 0.13f * (1 - u / w));
                    const float haze = std::max(0.31f + sheen, lift) * (1 - 0.60f * edge);
                    auto glass = mix(sky, p.surface1, haze);
                    glass = mix(glass, p.onAccent, lens.crest * (0.16f + 0.42f * sq(u / w - v / h)));
                    glass = mix(glass, p.text1, smooth(1 - lens.d / 4) * (0.17f + 0.08f * lens.ny));
                    // The Utility icon lenses are inset in the larger tiles.
                    pixel = (pixel >> 24) == 255 ? mix(pixel, glass, lens.coverage)
                                                 : withOpacity(glass, lens.coverage);
                    continue;
                }
                if (finish != Finish::Frost)
                {
                    pixel = column(lens, frost, x, y, u / w, v / h, finish);
                    continue;
                }
                // Let the edge transmit the fine detail. A brighter, diffuse centre
                // keeps small text independent of the blue sky and lime light trail.
                const float edge = smooth(1 - lens.d / 9);
                const auto sky = lens.sample(frost, x, y, 0.10f + 0.62f * edge);
                const float sheen = smooth(1 - v / h) * (0.08f + 0.08f * (1 - u / w));
                const float haze = 0.54f + sheen - 0.31f * edge;
                auto glass = mix(sky, p.surface1, haze);
                glass = mix(glass, p.surface1, lens.crest * (0.10f + 0.18f * sq(u / w - v / h)));
                glass = mix(glass, p.text1, smooth(1 - lens.d / 4) * (0.13f + 0.07f * lens.ny));
                pixel = withOpacity(glass, lens.coverage);
            }
    }

    void draw(DrawList& dl, std::uint32_t ink) const
    {
        dl.image({static_cast<float>(origin) * cloud::px, static_cast<float>(top) * cloud::px,
                  static_cast<float>(width) * cloud::px, static_cast<float>(height) * cloud::px},
                 image, ink, ImageFilter::Linear);
    }
};
#endif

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

void unpackBackdrops()
{
#if defined(APP_DRIFTOS_FLARE)
    (void) flarePixels();
#endif
#if defined(APP_CLOUD_POP)
    (void) skyPixels();
#endif
}

void drawFlare(DrawList& dl, RectF bounds)
{
#if defined(APP_DRIFTOS_FLARE)
    static const Image flare {flarePixels().data(), kPanelW, kPanelH, kPanelW, 1, {}, true};
    dl.image(bounds, flare);
#else
    (void) dl;
    (void) bounds;
#endif
}

void drawCloudPop(DrawList& dl, RectF bounds, bool grid)
{
#if defined(APP_CLOUD_POP)
    // gen_image checks the dimensions at build time.
    static const Image sky {skyPixels().data(), kPanelW, kPanelH, kPanelW, 1, {}, true};
    if (grid)
    {
        static const Image glass {cloudLenses().sky.data(), kPanelW, kPanelH, kPanelW, 1, {}, true};
        dl.image(bounds, glass);
    }
    else
    {
        dl.image(bounds, sky);
        static const Image body {cloudLenses().body.data(), CloudLenses::headerW, CloudLenses::bodyH,
                                 CloudLenses::headerW, 1, {}, true};
        dl.image(cloud::sheet, body, tk::cloudPop.onAccent, ImageFilter::Linear);
    }
    static const Image header {cloudLenses().header.data(), CloudLenses::headerW, CloudLenses::headerH,
                               CloudLenses::headerW, 1, {}, true};
    dl.image(layout::contextBar, header, tk::cloudPop.onAccent, ImageFilter::Linear);
#else
    (void) dl;
    (void) bounds;
    (void) grid;
#endif
}

float cloudPadOpacity(int track, bool selected)
{
#if defined(APP_CLOUD_POP)
    if (track >= 1 && track <= base::kTracks)
    {
        const auto& glass = cloudLenses();
        return (selected ? glass.selectedOpacity : glass.loadedOpacity)[static_cast<std::size_t>(track - 1)];
    }
#else
    (void) track;
#endif
    return selected ? 0.82f : 0.68f;
}

void drawCloudPadRim(DrawList& dl, RectF bounds, std::uint32_t ink, bool focus)
{
#if defined(APP_CLOUD_POP)
    static const Image rim {cloudLenses().rim.data(), CloudLenses::width, CloudLenses::height,
                            CloudLenses::width, 1, {}, true};
    static const Image ring {cloudLenses().focus.data(), CloudLenses::width, CloudLenses::height,
                             CloudLenses::width, 1, {}, true};
    dl.image(bounds, focus ? ring : rim, ink, ImageFilter::Linear);
#else
    (void) focus;
    (void) dl;
    (void) bounds;
    (void) ink;
#endif
}

void cloud::drawToolbar(DrawList& dl, const Toolbar& keys, std::uint32_t ink)
{
#if defined(APP_CLOUD_POP)
    static FrostedRow row(32, 57);
    static Toolbar previous {};
    const auto same = [](RectF a, RectF b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; };
    if (!std::equal(keys.begin(), keys.end(), previous.begin(), same))
    {
        std::fill(row.pixels.begin(), row.pixels.end(), 0u);
        for (const auto& key : keys)
            if (key.w > 0)
                row.paint(key, keyRadius(key));
        previous = keys;
        ++row.image.serial;
    }
    row.draw(dl, ink);
#else
    (void) dl;
    (void) keys;
    (void) ink;
#endif
}

void cloud::Panels::add(RectF rect, float radius)
{
    if (rect.w > 0 && rect.h > 0 && count_ < faces_.size())
        faces_[count_++] = {rect, std::min({radius, rect.w / 2, rect.h / 2})};
}

#if defined(APP_CLOUD_POP)
static FrostedRow& panelSheet()
{
    static FrostedRow sheet(91, 308, 6, 788);
    return sheet;
}
#endif

void cloud::Panels::queue(DrawList& dl, std::uint32_t ink)
{
#if defined(APP_CLOUD_POP)
    panelSheet().draw(dl, ink);
#else
    (void) dl;
    (void) ink;
#endif
}

void cloud::Panels::update() const
{
#if defined(APP_CLOUD_POP)
    auto& surface = panelSheet();
    static Panels previous;
    const auto same = [](const Face& a, const Face& b) {
        return a.radius == b.radius && a.rect.x == b.rect.x && a.rect.y == b.rect.y &&
               a.rect.w == b.rect.w && a.rect.h == b.rect.h;
    };
    if (count_ != previous.count_ ||
        ! std::equal(faces_.begin(), faces_.begin() + count_, previous.faces_.begin(), same))
    {
        std::fill(surface.pixels.begin(), surface.pixels.end(), 0u);
        for (std::size_t i = 0; i < count_; ++i)
            surface.paint(faces_[i].rect, faces_[i].radius, FrostedRow::Finish::Panel);
        previous = *this;
        ++surface.image.serial;
    }
#endif
}

void cloud::Panels::draw(DrawList& dl, std::uint32_t ink) const
{
#if defined(APP_CLOUD_POP)
    update();
    queue(dl, ink);
#else
    for (std::size_t i = 0; i < count_; ++i)
        dl.fill(faces_[i].rect, ink, faces_[i].radius);
#endif
}

const std::uint32_t* cloud::beatFrame(std::string_view position) noexcept
{
#if defined(APP_CLOUD_POP)
    constexpr int beats = 4, stepsPerBeat = base::kStepsPerBar / beats;
    static_assert(base::kStepsPerBar * beatHeight == 320); // rows in cloud-pop-beats.png
    // Read the same fixed-width :BB:SS suffix the user sees, including during
    // a negative count-in. No independent animation timer can drift from it.
    int index = 0;
    if (position.size() >= 6) // lint-ok: six characters in the :BB:SS suffix
    {
        const auto suffix = position.substr(position.size() - 6);
        const int beat = suffix[2] - '1', step = suffix[5] - '1';
        if (suffix.starts_with(":0") && suffix.substr(3, 2) == ":0" &&
            beat >= 0 && beat < beats && step >= 0 && step < stepsPerBeat)
            index = beat * stepsPerBeat + step;
    }
    return driftos_cloud_beats + index * beatWidth * beatHeight;
#else
    (void) position;
    return nullptr;
#endif
}

void cloud::drawBank(DrawList& dl, Bank bank, RectF first, float pitch, std::uint32_t ink)
{
#if defined(APP_CLOUD_POP)
    // One GPU texture per screen, independent of levels, selection and playhead.
    if (bank == Bank::Mixer)
    {
        static const FrostedRow channels(first, pitch, base::kTracks, bank);
        channels.draw(dl, ink);
    }
    else
    {
        static const FrostedRow steps(first, pitch, base::kStepsPerBar, bank);
        steps.draw(dl, ink);
    }
#else
    (void) dl;
    (void) bank;
    (void) first;
    (void) pitch;
    (void) ink;
#endif
}

void cloud::drawStrip(DrawList& dl, std::uint32_t ink, bool labelOnly)
{
#if defined(APP_CLOUD_POP)
    if (labelOnly)
    {
        static const FrostedRow label(stripLabel);
        label.draw(dl, ink);
        return;
    }
    static const FrostedRow row(stripFace);
    row.draw(dl, ink);
#else
    dl.fill(labelOnly ? stripLabel : stripFace, ink, cloudPadRadius);
#endif
}

void drawCloudGloss(DrawList& dl, RectF bounds, std::uint32_t ink)
{
    constexpr int w = 128, h = 64;
    static const auto pixels = [] {
        std::array<std::uint32_t, w * h> out {};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const float u = (static_cast<float>(x) + 0.5f) / w;
                const float v = (static_cast<float>(y) + 0.5f) / h;
                // A soft highlight falls away from the upper left, with a faint return below.
                const float sky = (0.40f - 0.28f * u) * std::max(0.0f, 1 - 2 * v);
                const float foot = std::max(0.0f, (v - 0.76f) * u);
                const float dx = std::max(0.0f, 1 - 2.5f * std::min(u, 1 - u));
                const float dy = std::max(0.0f, 1 - 2.5f * std::min(v, 1 - v));
                const float mask = std::clamp((1 - dx * dx - dy * dy) * 2, 0.0f, 1.0f);
                out[static_cast<std::size_t>(y * w + x)] = withOpacity(tk::cloudPop.onAccent, mask * (sky + foot));
            }
        return out;
    }();
    static const Image gloss {pixels.data(), w, h, w, 1, {}, true};
    dl.image(bounds, gloss, ink, ImageFilter::Linear);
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
