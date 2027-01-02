// DrawList images (DrawCmd::Op::Image, a CLAP plug-in's canvas): the soft rasteriser copies a 780 × 285 image 1:1 into
// the body at the unit's scale and samples nearest or linear when scaled, with straight alpha and the command's
// opacity; damage follows the image's serial — the next serial damages only its dirty rectangles, any other change
// the whole image — and a partial redraw stays pixel-identical to a full one.
#include "gui/render/Damage.h"
#include "gui/render/Renderer.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <tuple>
#include <vector>

namespace
{
constexpr int kW = 780, kH = 285; // the canvas, 1:1 on the 800 × 480 panel
constexpr gui::RectF kBody {16, 152, 1248, 456};
constexpr std::uint32_t kBg = 0xFF0B0D10u;

std::uint32_t pattern(int x, int y, int seed = 0) noexcept
{
    return 0xFF000000u |
           static_cast<std::uint32_t>(((x * 7 + y * 13 + seed) & 0xFF) << 16 | (x & 0xFF) << 8 | (y & 0xFF));
}

struct Canvas
{
    std::vector<std::uint32_t> px = std::vector<std::uint32_t>(static_cast<std::size_t>(kW) * kH);
    std::vector<gui::ImageRect> dirty;
    gui::Image image {};
    Canvas()
    {
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                at(x, y) = pattern(x, y);
        image = {px.data(), kW, kH, kW, 1, {}};
    }
    std::uint32_t& at(int x, int y) { return px[static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x)]; }
    // Repaints `r` and makes it the next serial's dirty rectangle.
    void paint(gui::ImageRect r, int seed)
    {
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x)
                at(x, y) = pattern(x, y, seed);
        dirty.assign(1, r);
        image.dirty = dirty;
        ++image.serial;
    }
};

void frame(gui::DrawList& dl, const gui::Image& img, std::uint32_t opacity = 0xFFFFFFFFu)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, kBg);
    dl.fill({600, 300, 200, 40}, 0xFF262B33u, 6); // something else in the frame, under the image's edge
    dl.image(kBody, img, opacity);
    dl.text(640, 700, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "UNDER THE CANVAS");
}

std::uint32_t pixel(const std::vector<std::uint32_t>& px, int w, int x, int y)
{
    return px[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] & 0xFFFFFFu;
}
} // namespace

TEST_CASE("render image: 1:1 at the unit's scale, the nearest pixel when scaled, straight alpha and opacity",
          "[render][image]")
{
    Canvas c;
    c.at(5, 5) = 0x80FF0000u; // half-transparent red over the background
    gui::DrawList dl;
    frame(dl, c.image);
    {
        auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(0.625f)),
                                      gui::makeMemoryPresenter(800, 480));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        // The body's corner {16, 152} lpx is panel pixel {10, 95}: every image pixel lands on one panel pixel.
        for (const auto& [x, y] :
             std::array<std::pair<int, int>, 6> {{{0, 0}, {1, 0}, {779, 0}, {0, 284}, {779, 284}, {400, 150}}})
            CHECK(pixel(px, 800, 10 + x, 95 + y) == (pattern(x, y) & 0xFFFFFFu));
        CHECK(pixel(px, 800, 9, 95) == (kBg & 0xFFFFFFu)); // nothing outside
        CHECK(pixel(px, 800, 790, 95) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 800, 10, 94) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 800, 10, 380) == (kBg & 0xFFFFFFu));
        const auto blended = pixel(px, 800, 15, 100);
        CHECK((blended >> 16) > 0x70);
        CHECK((blended >> 16) < 0x90);
        CHECK((blended & 0xFF) < 0x10);
    }
    {
        // Scale 1 (a 1280 × 768 window): 1.6 surface pixels per image pixel, each the image pixel under its centre.
        auto r =
            gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(1.0f)), gui::makeMemoryPresenter(1280, 768));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        for (const auto& [sx, sy] :
             std::array<std::pair<int, int>, 5> {{{0, 0}, {1, 1}, {2, 3}, {1247, 455}, {700, 200}}})
        {
            const int x = static_cast<int>((static_cast<float>(sx) + 0.5f) / 1.6f);
            const int y = static_cast<int>((static_cast<float>(sy) + 0.5f) / 1.6f);
            INFO(sx << "," << sy);
            CHECK(pixel(px, 1280, 16 + sx, 152 + sy) == (pattern(x, y) & 0xFFFFFFu));
        }
        CHECK(pixel(px, 1280, 15, 152) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 1280, 16 + 1248, 152) == (kBg & 0xFFFFFFu));
    }
    {
        // Opacity: the command's alpha scales the image's.
        frame(dl, c.image, 0x80FFFFFFu);
        auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(0.625f)),
                                      gui::makeMemoryPresenter(800, 480));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        const auto p = pixel(px, 800, 10 + 400, 95 + 150), want = pattern(400, 150) & 0xFFFFFFu;
        CHECK(p != want);
        CHECK(std::abs(static_cast<int>(p & 0xFF) - static_cast<int>(((want & 0xFF) + (kBg & 0xFF)) / 2)) <= 2);
    }
}

TEST_CASE("render image: linear sampling keeps thin strokes and changing filters repaints the same image",
          "[render][image]")
{
    // One output pixel covers four source pixels. The third column is padding, outside the image.
    const std::uint32_t px[] = {0xFFFF0000u, 0xFF00FF00u, 0u, 0xFF0000FFu, 0xFFFFFFFFu, 0u};
    const gui::Image img {px, 2, 2, 3, 1, {}};
    auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(0.625f)),
                                  gui::makeMemoryPresenter(800, 480));
    const auto draw = [&](gui::ImageFilter filter)
    {
        gui::DrawList dl;
        dl.fill({0, 0, 1280, 768}, 0xFF000000u);
        dl.image({16, 16, 1.6f, 1.6f}, img, 0xFFFFFFFFu, filter);
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> out;
        REQUIRE(r->readPixels(out));
        return pixel(out, 800, 10, 10);
    };
    CHECK(draw(gui::ImageFilter::Nearest) == 0xFFFFFFu);
    CHECK(draw(gui::ImageFilter::Linear) == 0x808080u);
    CHECK(draw(gui::ImageFilter::Nearest) == 0xFFFFFFu);
}

TEST_CASE("render image: a filtered panel's partial repaints match a full redraw", "[render][image][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    auto partial = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    auto full = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    full->setDamageTracking(false);
    Canvas c;
    gui::DrawList dl;
    dl.fill({0, 0, 1280, 768}, kBg);
    dl.image({44, 301.25f, 864, 864.0f * kH / kW}, c.image, 0xFFFFFFFFu, gui::ImageFilter::Linear);
    const auto draw = [&]
    {
        gui::FrameTiming a, b;
        REQUIRE(partial->render(dl, a));
        REQUIRE(full->render(dl, b));
        std::vector<std::uint32_t> pa, pb;
        REQUIRE(partial->readPixels(pa));
        REQUIRE(full->readPixels(pb));
        CHECK(pa == pb);
        return a.damagedPixels;
    };
    draw();
    CHECK(draw() == 0);
    c.paint({631, 23, 17, 188}, 128);
    const auto area = draw();
    CHECK(area > 0);
    CHECK(area < 20 * 140);
    c.paint({779, 284, 1, 1}, 128);
    CHECK(draw() < 36);
}

TEST_CASE("render image: the next serial damages its dirty rectangles only; partial redraws match full ones",
          "[render][image][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    auto damaged = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    auto full = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    full->setDamageTracking(false);
    Canvas c;
    gui::DrawList dl;
    const auto step = [&]
    {
        frame(dl, c.image);
        gui::FrameTiming a, b;
        REQUIRE(damaged->render(dl, a));
        REQUIRE(full->render(dl, b));
        std::vector<std::uint32_t> pa, pb;
        REQUIRE(damaged->readPixels(pa));
        REQUIRE(full->readPixels(pb));
        CHECK(rendertest::rgbOnly(pa) == rendertest::rgbOnly(pb));
        return a.damagedPixels;
    };
    step();
    CHECK(step() == 0); // the same serial: nothing to draw

    c.paint({100, 40, 20, 30}, 1); // one bar of the plug-in's picture
    const long bar = step();
    CHECK(bar > 0);
    CHECK(bar < 30L * 40); // the bar's 20 × 30 panel pixels and a margin, not the canvas

    c.paint({700, 200, 80, 85}, 2); // at the canvas' corner
    CHECK(step() < 100L * 100);

    c.paint({0, 0, 10, 10}, 3);
    c.paint({300, 100, 10, 10}, 4); // two serials at once: the first change was never shown
    CHECK(step() >= static_cast<long>(kW) * kH);

    c.paint({50, 50, 10, 10}, 5);
    c.dirty.clear(); // no rectangles: everything
    c.image.dirty = c.dirty;
    CHECK(step() >= static_cast<long>(kW) * kH);

    // The frame diff alone: the mapped rectangle, in canvas lpx.
    gui::FrameDiff diff(&atlas);
    gui::DamageTracker tracker;
    frame(dl, c.image);
    diff.diff(dl, tracker);
    (void) tracker.take(); // the first frame: everything
    c.paint({100, 40, 20, 30}, 6);
    frame(dl, c.image);
    diff.diff(dl, tracker);
    REQUIRE(tracker.rects().size() == 1);
    const auto r = tracker.rects()[0];
    CHECK(r.x == Catch::Approx(16 + 100 * 1.6));
    CHECK(r.y == Catch::Approx(152 + 40 * 1.6));
    CHECK(r.w == Catch::Approx(20 * 1.6));
    CHECK(r.h == Catch::Approx(30 * 1.6));
}

TEST_CASE("render image: a ring shows from its turn on, as the same picture unrolled does", "[render][image][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    Canvas ring, plain;
    gui::DrawList dl;
    for (const auto& [w, h, scale] : {std::tuple {800, 480, 0.625f}, std::tuple {1280, 768, 1.0f}})
    {
        const auto& glyphs = rendertest::atlas(scale);
        auto a = gui::makeCpuRenderer(gui::makeSoftRasterizer(glyphs), gui::makeMemoryPresenter(w, h));
        auto b = gui::makeCpuRenderer(gui::makeSoftRasterizer(glyphs), gui::makeMemoryPresenter(w, h));
        for (const int turn : {0, 1, 391, kW - 1})
        {
            CAPTURE(w, turn);
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                    plain.at(x, y) = ring.at((x + turn) % kW, y);
            ++plain.image.serial;
            ring.image.turn = static_cast<std::uint16_t>(turn);
            gui::FrameTiming t;
            std::vector<std::uint32_t> pa, pb;
            frame(dl, ring.image);
            REQUIRE(a->render(dl, t));
            REQUIRE(a->readPixels(pa));
            frame(dl, plain.image);
            REQUIRE(b->render(dl, t));
            REQUIRE(b->readPixels(pb));
            CHECK(pa == pb);
        }
    }

    // It moves by two columns, which are new: all of it is drawn again, and that is all it takes.
    auto damaged = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    auto full = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    full->setDamageTracking(false);
    ring.image.turn = 100;
    for (int i = 0; i < 4; ++i)
    {
        if (i > 0)
        {
            ring.paint({ring.image.turn, 0, 2, kH}, i);
            ring.image.turn = static_cast<std::uint16_t>(ring.image.turn + (i < 3 ? 2 : 0)); // the last time in place
        }
        frame(dl, ring.image);
        gui::FrameTiming t;
        std::vector<std::uint32_t> pa, pb;
        REQUIRE(damaged->render(dl, t));
        REQUIRE(full->render(dl, t));
        REQUIRE(damaged->readPixels(pa));
        REQUIRE(full->readPixels(pb));
        CHECK(rendertest::rgbOnly(pa) == rendertest::rgbOnly(pb));
    }
}

TEST_CASE("render image: a smooth ring blends across the seam even when only the fraction changes",
          "[render][image][damage][deck]")
{
    // Four visible pixels, the next sample on the right and the duplicate at the seam.
    constexpr std::uint32_t data[] = {0xFF000000u, 0xFF202020u, 0xFF404040u, 0xFF606060u, 0xFF808080u, 0xFF000000u};
    gui::Image image {data, 6, 1, 6, 1, {}, true, 3, 0};
    const auto& atlas = rendertest::atlas(0.625f);
    auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    gui::DrawList dl;
    dl.fill({0, 0, 1280, 768}, kBg);
    dl.image({16, 16, 6.4f, 1.6f}, image);
    gui::FrameTiming t;
    std::vector<std::uint32_t> out;
    for (int turn = 0; turn < 5; ++turn)
        for (int phase : {0, 64, 128, 192})
        {
            image.turn = static_cast<std::uint16_t>(turn);
            image.phase = static_cast<std::int16_t>(phase);
            REQUIRE(r->render(dl, t));
            REQUIRE(t.damagedPixels > 0);
            REQUIRE(r->readPixels(out));
            for (int x = 0; x < 4; ++x)
            {
                const int i = (x + turn) % 5;
                const auto gray = static_cast<std::uint32_t>((i * (256 - phase) + ((i + 1) % 5) * phase) / 8);
                CAPTURE(turn, phase, x);
                CHECK(pixel(out, 800, x + 10, 10) == gray * 0x010101u);
            }
            CHECK(pixel(out, 800, 14, 10) == (kBg & 0xFFFFFFu));
            REQUIRE(r->render(dl, t));
            CHECK(t.damagedPixels == 0);
        }
}
