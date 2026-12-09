// RENDER AUDIO against v1's frame (tests/snapshot/v1/project_renderAudio.dl): the target toggles (OUT1-2 MASTER on),
// RENDER MODE / REMAINDER / DESTINATION, the summary and RENDER, and the REPEATS / BIT DEPTH / NORMALIZE strip served
// as screen-local columns (RenderColumns.h), with no render host, opened from HOME.
#include "gui/screens/render/RenderColumns.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace
{
snapshot::LocalColumn renderColumn(std::string_view key)
{
    return {gui::screens::renderColumn(key), gui::screens::renderDefault(key)};
}
} // namespace

TEST_CASE("snapshot.project_renderAudio: RENDER AUDIO is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto d = fx.against("project_renderAudio");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.project_renderAudio: MIX sits as far above its toggles as INDIVIDUAL TRACKS above theirs",
          "[snapshot]")
{
    // MIX was 4 lpx nearer its toggles (y 212) than INDIVIDUAL TRACKS to theirs (y 316): it sat on the buttons.
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto& dl = fx.settle();
    float mix = -1, individual = -1;
    for (const auto& c : dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Text)
            continue;
        if (dl.textOf(c) == "MIX")
            mix = c.rect.y;
        else if (dl.textOf(c) == "INDIVIDUAL TRACKS")
            individual = c.rect.y;
    }
    REQUIRE(mix > 0);
    REQUIRE(individual > 0);
    CHECK(212 - mix == 316 - individual);
}

TEST_CASE("snapshot.project_renderAudio: OUT1-2 and MASTER share the room under the lamp evenly", "[snapshot]")
{
    // The two lines sat 16 lpx apart, 5 lpx between their capitals and 9 and 12 lpx above and below. Measured on the
    // pixels of the OUT1-2 MASTER toggle (32, 212, 180 × 60; its lamp ends at y 223), at both atlas scales: the clear
    // rows above, between and below the ink (9, 7 and 8 lpx at scale 1 on 2026-12-08) differ by two pixels at most.
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto& dl = fx.settle();
    for (const float scale : {1.0f, 0.625f})
    {
        CAPTURE(scale);
        const int w = static_cast<int>(1280 * scale), h = static_cast<int>(768 * scale);
        const auto img = snapshot::render(dl, w, h);
        const auto at = [&](float lpx) { return static_cast<int>(lpx * scale); };
        const std::uint32_t face = img.px[static_cast<std::size_t>(at(268) * w + at(40))];
        std::vector<int> inked;
        for (int y = at(224); y < at(272); ++y)
        {
            bool ink = false;
            for (int x = at(44); x < at(200); ++x)
                ink |= img.px[static_cast<std::size_t>(y * w + x)] != face;
            if (ink)
                inked.push_back(y);
        }
        REQUIRE(inked.size() > 4);
        int split = 0; // the first row of the second line
        for (std::size_t i = 1; i < inked.size(); ++i)
            if (inked[i] > inked[i - 1] + 1)
                split = static_cast<int>(i);
        REQUIRE(split > 0);
        const float px = 1 / scale; // lpx per pixel
        const float above = (inked.front() - 223 * scale) * px;
        const float between = (inked[static_cast<std::size_t>(split)] - inked[static_cast<std::size_t>(split) - 1] - 1) * px;
        const float below = (272 * scale - inked.back() - 1) * px;
        INFO("above " << above << " between " << between << " below " << below << " lpx");
        CHECK(std::max({above, between, below}) - std::min({above, between, below}) <= 2 * px + 0.5f);
        CHECK(between >= 6);
    }
}
