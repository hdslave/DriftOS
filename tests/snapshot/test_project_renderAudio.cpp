// RENDER AUDIO against v1's frame (tests/snapshot/v1/project_renderAudio.dl): the target toggles (OUT1-2 MASTER on),
// RENDER MODE / REMAINDER / DESTINATION, the summary and RENDER, and the REPEATS / BIT DEPTH / NORMALIZE strip served
// as screen-local columns (RenderColumns.h), with no render host, opened from HOME.
#include "gui/screens/render/RenderColumns.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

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
