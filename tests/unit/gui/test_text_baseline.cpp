// Text placement (DrawList.h, the mockups' dominant-baseline="middle"): a text command's y is the centre of the
// x-height — the alphabetic baseline sits half the x-height below it. Checked on the pixels of the soft backend for
// every style: the ink of "x" is centred on y within a pixel. Ported from v1 tests/unit/render/test_text_baseline.cpp.
// A text placed by CapMid has the middle of its capitals on y instead: the ink of "H" is centred on it, at both
// atlas scales.
#include "unit/gui/RenderFixtures.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"
#include "gui/widgets/TextField.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

TEST_CASE("render text: the soft backend centres the x-height on the command's y", "[render][text]")
{
    const auto& atlas = rendertest::atlas(1.0f); // 1280 x 768: canvas lpx = pixels
    {
        for (int s = 0; s < static_cast<int>(gui::TextStyleId::Count); ++s)
        {
            const auto style = static_cast<gui::TextStyleId>(s);
            INFO("style " << s);
            const auto& m = atlas.metrics(style);
            CHECK(m.xHeight > m.sizePx * 0.4f); // Inter's x-height is ~0.55 em
            CHECK(m.xHeight < m.sizePx * 0.7f);
            gui::DrawList dl;
            dl.fill({0, 0, 1280, 768}, 0xFF000000u);
            dl.text(640, 300.0f, gui::Align::Centre, style, 0xFFFFFFFFu, "xxxx");
            auto raster = gui::makeSoftRasterizer(atlas);
            auto r = gui::makeCpuRenderer(std::move(raster), gui::makeMemoryPresenter(1280, 768), &atlas);
            gui::FrameTiming t;
            REQUIRE(r->render(dl, t));
            std::vector<std::uint32_t> px;
            REQUIRE(r->readPixels(px));
            // Coverage-weighted vertical extent of the ink: first and last rows with any coverage, refined by the
            // partial coverage of those edge rows.
            double top = -1, bottom = -1;
            for (int y = 200; y < 400; ++y)
            {
                int peak = 0;
                for (int x = 560; x < 720; ++x)
                    peak = std::max(peak, static_cast<int>((px[static_cast<std::size_t>(y * 1280 + x)] >> 8) & 255u));
                if (peak > 0)
                {
                    if (top < 0)
                        top = y + 1.0 - peak / 255.0;
                    bottom = y + peak / 255.0;
                }
            }
            REQUIRE(top >= 0);
            const double centre = (top + bottom) * 0.5;
            CHECK(std::abs(centre - 300.0) <= 1.0);
            CHECK(std::abs((bottom - top) - static_cast<double>(m.xHeight)) <= 1.5);
        }
    }
}

TEST_CASE("render text: a letter keeps the atlas's own pixels wherever its pen falls", "[render][text]")
{
    // Crisp: the letter's pixels are its bitmap's, moved a whole pixel at a time; drawn between pixels, every column of
    // a stem would be shared between two (blurred). At 800 x 480 a canvas step of 0.4 lpx is a quarter pixel.
    const auto& atlas = rendertest::atlas(0.625f);
    auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    gui::FrameTiming t;
    struct Ink
    {
        int left = -1;
        std::vector<std::uint32_t> rows; // the columns from `left`, row by row
    };
    const auto draw = [&](float x)
    {
        gui::DrawList dl;
        dl.fill({0, 0, 1280, 768}, 0xFF000000u);
        dl.text(x, 100.0f, gui::Align::Left, gui::TextStyleId::ClassicCaption, 0xFFFFFFFFu, "H");
        std::vector<std::uint32_t> px;
        REQUIRE(r->render(dl, t));
        REQUIRE(r->readPixels(px));
        Ink ink;
        for (int col = 40; col < 100 && ink.left < 0; ++col)
            for (int y = 40; y < 90; ++y)
                if ((px[static_cast<std::size_t>(y * 800 + col)] & 0xFFFFFFu) != 0)
                    ink.left = col;
        REQUIRE(ink.left >= 0);
        for (int y = 40; y < 90; ++y)
            for (int col = ink.left; col < ink.left + 16; ++col)
                ink.rows.push_back(px[static_cast<std::size_t>(y * 800 + col)] & 0xFFFFFFu);
        return ink;
    };
    const auto first = draw(100.0f);
    int moved = 0;
    for (int q = 1; q <= 8; ++q)
    {
        CAPTURE(q);
        const auto ink = draw(100.0f + 0.4f * static_cast<float>(q));
        CHECK(ink.rows == first.rows);
        CHECK(ink.left - first.left >= moved); // it follows the pen, a whole pixel at a time
        moved = ink.left - first.left;
    }
    CHECK(moved == 2);
}

TEST_CASE("render text: CapMid centres the capitals on the command's y", "[render][text]")
{
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        const auto& atlas = rendertest::atlas(scale);
        const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
        for (int s = 0; s < static_cast<int>(gui::TextStyleId::Count); ++s)
        {
            const auto style = static_cast<gui::TextStyleId>(s);
            CAPTURE(scale, s);
            gui::DrawList dl;
            dl.fill({0, 0, 1280, 768}, 0xFF000000u);
            dl.text(640, gui::CapMid{300.0f}, gui::Align::Centre, style, 0xFFFFFFFFu, "HHHH");
            auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
            gui::FrameTiming t;
            REQUIRE(r->render(dl, t));
            std::vector<std::uint32_t> px;
            REQUIRE(r->readPixels(px));
            double top = -1, bottom = -1;
            for (int y = 0; y < h; ++y)
            {
                int peak = 0;
                for (int x = 0; x < w; ++x)
                    peak = std::max(peak, static_cast<int>((px[static_cast<std::size_t>(y * w + x)] >> 8) & 255u));
                if (peak > 0)
                {
                    if (top < 0)
                        top = y + 1.0 - peak / 255.0;
                    bottom = y + peak / 255.0;
                }
            }
            REQUIRE(top >= 0);
            // Glyphs snap to whole pixels: within one of them.
            CHECK(std::abs((top + bottom) * 0.5 - 300.0 * static_cast<double>(scale)) <= 1.0);
            // The plain y of the same style puts the same ink higher, by the offset CapMid adds.
            CHECK(gui::capMidAboveCentre(style) > 0.08f * atlas.metrics(style).sizePx / scale);
            CHECK(gui::capMidAboveCentre(style) < 0.10f * atlas.metrics(style).sizePx / scale);
        }
    }
}

TEST_CASE("render text: a scrolling name stays inside its viewport during damage redraw", "[render][text]")
{
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        const auto& atlas = rendertest::atlas(scale);
        const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
        auto renderer = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
        for (const float x : {100.0f, 45.0f, -20.0f})
        {
            gui::DrawList dl;
            dl.fill({0, 0, 1280, 768}, 0xff000000u);
            dl.text(x, 120, gui::Align::Left, gui::TextStyleId::ClassicValue, 0xffffffffu,
                    "A very long sample title with successive words", 0, {100, 220});
            gui::FrameTiming timing;
            REQUIRE(renderer->render(dl, timing));
            std::vector<std::uint32_t> pixels;
            REQUIRE(renderer->readPixels(pixels));
            const int left = static_cast<int>(std::lround(100 * scale)),
                      right = static_cast<int>(std::lround(220 * scale));
            bool hasInk = false, outside = false;
            for (int y = 0; y < h; ++y)
                for (int px = 0; px < w; ++px)
                    if ((pixels[static_cast<std::size_t>(y * w + px)] & 0x00ffffffu) != 0)
                    {
                        hasInk = true;
                        outside |= px < left || px >= right;
                    }
            CHECK(hasInk);
            CHECK_FALSE(outside);
        }
    }
}

TEST_CASE("render text: a scrolling glyph run translates without re-rasterising its letters", "[render][text]")
{
    constexpr float y = 120;
    constexpr auto style = gui::TextStyleId::ClassicValue;
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        // Origins near the point where a glyph rounds to the next pixel.
        const bool panel = scale == 0.625f;
        const float x = panel ? 31.701f : 38.37f;
        const gui::TextClip viewport{x, 260.8f};
        const std::string_view name = panel ? "WAV_047_Funk_Take_RX09_1.wav" : "take_00… Nº09 WIDE jazz aÉﬀ —_RX09_1.wav";
        const auto& atlas = rendertest::atlas(scale);
        const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
        auto renderer = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
        gui::FrameTiming timing;
        gui::DrawList dl;
        const auto draw = [&](gui::TextClip clip, int shift)
        {
            dl.clear();
            dl.fill({0, 0, 1280, 768}, 0xff000000u);
            dl.text(x, y, gui::Align::Left, style, 0xffffffffu, name, 0, clip, shift);
            REQUIRE(renderer->render(dl, timing));
        };
        draw({}, 0);
        std::vector<std::uint32_t> reference, scrolled;
        REQUIRE(renderer->readPixels(reference));
        // The columns the edge fade leaves alone (render text: a name cut by its room fades out).
        const int fade = static_cast<int>(std::ceil(gui::kClipFadeLpx * scale)) + 1;
        const int left = static_cast<int>(std::lround(viewport.left * scale)) + fade;
        const int right = static_cast<int>(std::lround(viewport.right * scale)) - fade;
        const int firstRow = static_cast<int>((y - 28) * scale);
        const int lastRow = static_cast<int>((y + 28) * scale);
        for (int shift = 0; shift <= 119; ++shift)
        {
            CAPTURE(scale, shift);
            draw(viewport, shift);
            REQUIRE(renderer->readPixels(scrolled));
            bool identical = true;
            for (int row = firstRow; row < lastRow; ++row)
                for (int px = left; px < right; ++px)
                {
                    const auto idx = static_cast<std::size_t>(row * w + px);
                    identical &= scrolled[idx] == reference[idx + static_cast<std::size_t>(shift)];
                }
            CHECK(identical);
            CHECK(timing.damagedPixels < w * h);
        }
    }
}

// A clipped name that runs past its room (SCROLL NAMES at rest and while it scrolls) fades out over the last 12 lpx
// before each edge it runs past, so it ends in a fade, not in half a letter: each column is the unclipped column
// weighed by its distance from that edge. A name that fits is drawn as it would be unclipped, and v1's atlases, which
// the parity hashes were captured with, keep the hard cut.
TEST_CASE("render text: a name cut by its room fades out over its last 12 lpx", "[render][text]")
{
    constexpr float y = 300, x = 96;
    constexpr gui::TextClip room{96, 216};
    constexpr std::string_view name = "Bass_Long_Name_Take_07.wav";
    for (const float scale : gui::GlyphAtlas::kScales)
        for (const auto style : {gui::TextStyleId::Caption, gui::TextStyleId::Label, gui::TextStyleId::ClassicValue})
            for (const bool v1 : {false, true})
            {
                const std::string dir = v1 ? rendertest::v1AtlasDir() : rendertest::atlasDir();
                const auto& atlas = rendertest::atlas(scale, dir);
                const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
                auto renderer =
                    gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
                gui::FrameTiming timing;
                gui::DrawList dl;
                std::vector<std::uint32_t> got;
                const auto draw = [&](std::string_view text, gui::TextClip clip, int shift)
                {
                    dl.clear();
                    dl.fill({0, 0, 1280, 768}, 0xff000000u);
                    dl.text(x, y, gui::Align::Left, style, 0xffffffffu, text, 0, clip, shift);
                    REQUIRE(renderer->render(dl, timing));
                    REQUIRE(renderer->readPixels(got));
                    return got;
                };
                const int left = static_cast<int>(std::lround(room.left * scale));
                const int right = static_cast<int>(std::lround(room.right * scale));
                const float width = gui::kClipFadeLpx * scale;
                const int firstRow = static_cast<int>((y - 30) * scale), lastRow = static_cast<int>((y + 30) * scale);
                const auto red = [](std::uint32_t p) { return static_cast<int>(p >> 16 & 255u); };
                const auto reference = draw(name, {}, 0);
                for (const int shift : {0, 9, 40})
                {
                    CAPTURE(scale, static_cast<int>(style), v1, shift);
                    draw(name, room, shift);
                    long faded = 0, before = 0;
                    int worst = 0;
                    for (int row = firstRow; row < lastRow; ++row)
                        for (int col = 0; col < w; ++col)
                        {
                            const auto at = static_cast<std::size_t>(row * w + col);
                            if (col < left || col >= right)
                            {
                                worst = std::max(worst, red(got[at]));
                                continue;
                            }
                            const float centre = static_cast<float>(col) + 0.5f;
                            float weight = std::min(1.0f, (static_cast<float>(right) - centre) / width);
                            if (shift > 0)
                                weight = std::min(weight, (centre - static_cast<float>(left)) / width);
                            if (v1)
                                weight = 1;
                            const int was = red(reference[at + static_cast<std::size_t>(shift)]);
                            worst = std::max(worst, std::abs(red(got[at]) - static_cast<int>(std::lround(was * weight))));
                            if (weight < 1)
                            {
                                before += was;
                                faded += red(got[at]);
                            }
                        }
                    CHECK(worst <= 2);
                    if (! v1)
                        CHECK(faded * 3 < before * 2); // the fade took away about half the ink at the edges (a third at least)
                }
                // A name that fits its room is the same with or without the clip.
                const auto whole = draw("KICK", {}, 0);
                CHECK(draw("KICK", room, 0) == whole);
            }
}

TEST_CASE("text input keeps the caret and selection aligned with spaced UTF-8 text", "[render][text]")
{
    constexpr gui::RectF bounds {20, 20, 180, 52};
    constexpr std::string_view name = "AWä";
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        const auto& atlas = rendertest::atlas(scale);
        const auto& palette = gui::theme::palette(gui::theme::Skin::Classic);
        const gui::TextMeasure measure = [&](gui::TextStyleId style, std::string_view text) {
            return atlas.measure(gui::classicTextStyle(style), text) / scale;
        };
        gui::FocusState focus;
        gui::UiContext ctx {palette, measure, 0, focus};
        ctx.textScale = scale;
        gui::DrawList dl;
        dl.setTextFace(gui::TextFace::Classic);
        gui::TextField field {bounds};

        field.setText(name, false);
        field.build(dl, ctx);
        REQUIRE(dl.commands().size() == 4);
        const auto& text = dl.commands()[2];
        CHECK(dl.textOf(text) == name);
        CHECK(text.style == gui::TextStyleId::ClassicTitle);
        REQUIRE(text.tracking > 0);
        const float tracking = text.tracking;
        const float end = dl.commands().back().rect.x;
        field.moveCaret(-1);
        dl.clear();
        field.build(dl, ctx);
        CHECK(end - dl.commands().back().rect.x ==
              Catch::Approx(measure(gui::TextStyleId::Title, "ä") + tracking));

        field.setText(name, true);
        dl.clear();
        field.build(dl, ctx);
        REQUIRE(dl.commands().size() == 4);
        CHECK(dl.commands()[2].argb == palette.accentWeak);
        CHECK(dl.commands()[2].rect.w == Catch::Approx(measure(gui::TextStyleId::Title, name) + 2 * tracking + 4));
        CHECK(dl.commands().back().op == gui::DrawCmd::Op::Text);

        field.setText("Wide title and a longer name with several words", false);
        dl.clear();
        field.build(dl, ctx);
        REQUIRE(dl.commands().size() == 4);
        const auto clip = dl.commands()[2].textClip;
        REQUIRE(dl.commands()[2].scrollPixels > 0);
        const auto caret = dl.commands().back().rect;
        CHECK(caret.x >= clip.left);
        CHECK(caret.right() <= clip.right);
        CHECK(clip.right - caret.right() < 1.0f / scale);
    }
}

TEST_CASE("render text: the glyph run uses the same kerning as text measurement", "[render][text]")
{
    using gui::Align;
    using gui::TextStyleId;
    constexpr auto style = TextStyleId::ClassicValue;
    constexpr float origin = 128.0f, y = 96.0f;
    constexpr float tracking = 0.5f;
    constexpr std::uint32_t ink = 0xffffffffu;
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        CAPTURE(scale);
        const auto& atlas = rendertest::atlas(scale);
        const int width = static_cast<int>(1280 * scale), height = static_cast<int>(768 * scale);
        auto renderer = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(width, height), &atlas);
        gui::FrameTiming timing;
        gui::DrawList combined, separate;
        for (auto* list : {&combined, &separate})
            list->fill({0, 0, 1280, 768}, 0xff000000u);
        combined.text(origin, y, Align::Left, style, ink, "AV", tracking);
        separate.text(origin, y, Align::Left, style, ink, "A");
        const float pen = (atlas.measure(style, "AV", tracking * scale) - atlas.measure(style, "V")) / scale;
        REQUIRE(atlas.kerning(style, U'A', U'V') < -0.5f);
        separate.text(origin + pen, y, Align::Left, style, ink, "V");
        std::vector<std::uint32_t> actual, expected;
        REQUIRE(renderer->render(combined, timing));
        REQUIRE(renderer->readPixels(actual));
        REQUIRE(renderer->render(separate, timing));
        REQUIRE(renderer->readPixels(expected));
        CHECK(actual == expected);
    }
}
