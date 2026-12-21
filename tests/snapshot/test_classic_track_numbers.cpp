// SP-16 CLASSIC HOME, TRACK SETTING and MIXER: check the visible numeral ink in each number chip at the unit's
// 800 × 480. An odd number of free rows or columns cannot split evenly, so opposite margins may differ by one pixel.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

namespace
{
int checkInk(const snapshot::Image& img, int x0, int y0, int width, int height)
{
    const auto lum = [&img](int x, int y)
    {
        const auto c = img.px[static_cast<std::size_t>(y * img.w + x)];
        return 0.30f * static_cast<float>((c >> 16) & 0xFF) + 0.59f * static_cast<float>((c >> 8) & 0xFF) +
               0.11f * static_cast<float>(c & 0xFF);
    };
    const int x1 = x0 + width, y1 = y0 + height; // exclusive
    const float fill = lum(x0 + 3, y0 + height / 2);
    int first = x1, last = x0 - 1, top = y1, bottom = y0 - 1;
    for (int y = y0 + 1; y < y1 - 1; ++y)
        for (int x = x0 + 1; x < x1 - 1; ++x)
            if (lum(x, y) < 0.55f * fill)
            {
                first = std::min(first, x);
                last = std::max(last, x);
                top = std::min(top, y);
                bottom = y;
            }
    REQUIRE(first <= last);
    const int left = first - x0, right = x1 - 1 - last;
    const int above = top - y0, below = y1 - 1 - bottom;
    CAPTURE(left, right, above, below);
    CHECK(std::abs(left - right) <= 1);
    CHECK(std::abs(above - below) <= 1);
    return bottom - top + 1;
}
} // namespace

TEST_CASE("snapshot.classic track numbers: HOME centres 1 to 16 in their chips", "[snapshot][classic]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->current().id == "home");
    const auto img = snapshot::render(fx.settle(), 800, 480);
    constexpr float scale = 800.0f / 1280.0f, panelPixel = 1.6f;
    for (int t = 1; t <= 16; ++t)
    {
        CAPTURE(t);
        const auto tile = gui::layout::trackTile(t, true);
        // The chip of TrackTile's Classic header: 18 × 17 panel pixels, 8 in and 9 down from the tile's corner.
        const int x0 = static_cast<int>(std::lround((tile.x + 8 * panelPixel) * scale));
        const int y0 = static_cast<int>(std::lround((tile.y + 9 * panelPixel) * scale));
        CHECK(checkInk(img, x0, y0, 18, 17) <= 8);
    }
}

TEST_CASE("snapshot.classic track numbers: TRACK SETTING uses HOME's chips and numerals for 1 to 16",
          "[snapshot][classic]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("trackSetting"));
    const auto img = snapshot::render(fx.settle(), 800, 480);
    constexpr float scale = 800.0f / 1280.0f, panelPixel = 1.6f;
    for (int t = 1; t <= 16; ++t)
    {
        CAPTURE(t);
        const auto tile = gui::layout::trackTile(t);
        // The chip of TrackTile's Classic header: 18 × 17 panel pixels, 8 in and 9 down from the tile's corner.
        const int x0 = static_cast<int>(std::lround((tile.x + 8 * panelPixel) * scale));
        const int y0 = static_cast<int>(std::lround((tile.y + 9 * panelPixel) * scale));
        CHECK(checkInk(img, x0, y0, 18, 17) <= 8);
    }
}

TEST_CASE("snapshot.classic track numbers: MIXER centres nine-pixel numerals on all sixteen strips", "[snapshot][classic]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("mixer"));
    const auto img = snapshot::render(fx.settle(), 800, 480);
    for (int t = 1; t <= 16; ++t)
    {
        CAPTURE(t);
        CHECK(checkInk(img, 138 + 36 * (t - 1), 373, 32, 24) == 9);
    }
}
