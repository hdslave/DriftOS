// OUTPUT SETTING against v1's frame (tests/snapshot/v1/mixer_output.dl): the output-variant ChannelStrips, the HP /
// MASTER bus pair, the routing rail and strip, opened from HOME.
#include "gui/core/Layout.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string_view>

TEST_CASE("snapshot.mixer_output: OUTPUT SETTING is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    const auto d = fx.against("mixer_output");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.mixer_output: Classic shows ASSIGN MODE and HP CUE whole on the narrow rail", "[snapshot]")
{
    // Centred on the 144 lpx rail, left of the chevron, a value had 60 lpx and read "M …CH" and "MA…ER". One that does
    // not fit there is centred in the whole box left of the chevron.
    snapshot::ShellFixture fx;
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("mixer.output"));
    const auto& dl = fx.settle();
    const auto rail = gui::layout::railItem(0, false, gui::layout::railNarrowW);
    for (const std::string_view value : {"M + 6CH", "MASTER"})
    {
        CAPTURE(value);
        int drawn = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text || dl.textOf(c) != value || c.rect.x >= rail.right())
                continue;
            ++drawn;
            REQUIRE(c.align == gui::Align::Centre);
            const float half = snapshot::measure(c.style, value) / 2;
            CHECK(c.rect.x - half >= rail.x + 12);           // inside the value's box
            CHECK(c.rect.x + half <= rail.right() - 38 - 4); // clear of the chevron
        }
        CHECK(drawn == 1);
    }
}
