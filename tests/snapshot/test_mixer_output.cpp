// OUTPUT SETTING against v1's frame (tests/snapshot/v1/mixer_output.dl): the output-variant ChannelStrips, the HP /
// MASTER bus pair, the routing rail and strip, opened from HOME.
#include "gui/core/Layout.h"
#include "gui/widgets/Meter.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string_view>

TEST_CASE("snapshot.mixer_output: OUTPUT SETTING is v1's frame pixel for pixel but for HP's marker", "[snapshot]")
{
    // v1 set HP LEVEL's marker by the faders' law; the headphones play 6 dB under it (mix::HeadphoneRouter), and the
    // marker stands there now. Nothing but the two places of that marker differs.
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    const auto d = fx.against("mixer_output");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    constexpr float top = gui::Meter::kBusTop, bottom = gui::Meter::kBusBottom;
    CHECK(d.differing > 0);
    CHECK(static_cast<float>(d.x0) >= gui::Meter::kBusX);
    CHECK(static_cast<float>(d.x1) <= gui::Meter::kBusX + gui::Meter::kBusW);
    CHECK(static_cast<float>(d.y0) >= gui::meterY(0.0f, top, bottom) - 4);
    CHECK(static_cast<float>(d.y1) <= gui::meterY(-6.0206f, top, bottom) + 4);
    CHECK(d.differing < 800); // two caps of 28 x 5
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
