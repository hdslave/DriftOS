// SP-16 CLASSIC HOME: every track ID sits in the middle of its number chip at the unit's 800 × 480. VALUE S figures are
// tabular, so "10" … "16" used to lean right (a 3 px gap left of "10", 1 px right of it); draw::classicTrackNumber
// centres the ID on its ink. An ID whose ink leaves an odd number of free columns cannot split them evenly, so the
// two gaps may differ by one pixel and no more.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

TEST_CASE("snapshot.classic track numbers: HOME centres 1 to 16 in their chips", "[snapshot][classic]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->current().id == "home");
    const auto img = snapshot::render(fx.settle(), 800, 480);
    constexpr float scale = 800.0f / 1280.0f, panelPixel = 1.6f;
    auto lum = [&img](int x, int y)
    {
        const auto c = img.px[static_cast<std::size_t>(y * img.w + x)];
        return 0.30f * static_cast<float>((c >> 16) & 0xFF) + 0.59f * static_cast<float>((c >> 8) & 0xFF) +
               0.11f * static_cast<float>(c & 0xFF);
    };
    for (int t = 1; t <= 16; ++t)
    {
        CAPTURE(t);
        const auto tile = gui::layout::trackTile(t, true);
        // The chip of TrackTile's Classic header: 18 × 17 panel pixels, 8 in and 9 down from the tile's corner.
        const int x0 = static_cast<int>(std::lround((tile.x + 8 * panelPixel) * scale));
        const int y0 = static_cast<int>(std::lround((tile.y + 9 * panelPixel) * scale));
        const int x1 = x0 + 18, y1 = y0 + 17; // exclusive
        float fill = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                fill = std::max(fill, lum(x, y));
        int first = -1, last = -1;
        for (int x = x0; x < x1; ++x)
            for (int y = y0 + 1; y < y1 - 1; ++y)
                if (lum(x, y) < 0.55f * fill)
                {
                    first = first < 0 ? x : first;
                    last = x;
                    break;
                }
        REQUIRE(first >= 0);
        const int left = first - x0, right = x1 - 1 - last;
        CAPTURE(left, right);
        CHECK(std::abs(left - right) <= 1);
    }
}
