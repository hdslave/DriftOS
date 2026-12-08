// MIDI CC2 against v1's frame (tests/snapshot/v1/track_cc2.dl): opened on the fixture's MIDI track.
// v2's MIDI parameters are lockable (the firmware's MIDI lock table, catalogue lockSlot MidiNote…Cc2P6), so each
// column caption has the mod dot v1's frame lacked; the reference is v2's frame since the larger text styles.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/screens/miditrack/SynthPresetView.h"

TEST_CASE("snapshot.track_cc2: MIDI CC2 matches the MIDI track reference", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::selectFixtureTrack(fx, "track.cc2");
    snapshot::checkScreen(fx, "track.cc2", "track_cc2");
}

TEST_CASE("snapshot.track_cc2: mapped captions stay readable and scroll inside the strip", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::selectFixtureTrack(fx, "track.cc2");
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("midi.cc2.p4.active", scope, 0);
    fx.values.set("ui.scrollNames", 0, 1);
    constexpr std::string_view longName = "FX Clock Sync ON Off01";
    constexpr std::string_view longerName = "FX Clock Sync Rate for External MIDI Clock";
    gui::screens::SynthCcNames names {};
    names[1][3] = longName;
    names[1][4] = longerName;
    fx.views[gui::screens::kSynthCcNamesView] = &names;
    REQUIRE(fx.shell->open("track.cc2"));

    constexpr unsigned hold = 36;
    const auto frame = [&](std::uint64_t step) {
        fx.dl.clear();
        const auto now = fx.now + 10 + static_cast<double>(step) * (1000.0 / 30);
        fx.shell->frame(fx.dl, now, 0.625f, gui::TextScrollTick {step, hold});
    };
    const auto caption = [&](std::string_view name) -> const gui::DrawCmd& {
        const auto commands = fx.dl.commands();
        const auto label = std::find_if(commands.begin(), commands.end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == name &&
                   cmd.rect.y >= gui::layout::columnTop;
        });
        REQUIRE(label != commands.end());
        return *label;
    };
    frame(0);
    CHECK(caption(longName).style == gui::TextStyleId::BodyStrong);
    CHECK(caption(longName).argb == gui::theme::palette(gui::theme::Skin::Dark).text1);
    CHECK(caption(longName).marquee);
    CHECK(caption(longName).scrollPixels == 0);
    CHECK(caption(longerName).scrollPixels == 0);
    const auto column = gui::layout::column(3);
    CHECK(caption(longName).textClip.left > column.x);
    CHECK(caption(longName).textClip.right < column.right());
    const int shorter = caption(longName).scrollTravelPixels;
    const int longer = caption(longerName).scrollTravelPixels;
    REQUIRE(shorter > 3);
    REQUIRE(longer > shorter + 3);

    frame(hold + 3);
    CHECK(caption(longName).scrollPixels == 3);
    CHECK(caption(longerName).scrollPixels == 3);
    frame(hold + shorter + 3);
    CHECK(caption(longName).scrollPixels == shorter);
    CHECK(caption(longerName).scrollPixels == shorter + 3);
    frame(hold * 2 + longer - 1);
    CHECK(caption(longName).scrollPixels == shorter);
    CHECK(caption(longerName).scrollPixels == longer);
    frame(hold * 2 + longer);
    CHECK(caption(longName).scrollPixels == 0);
    CHECK(caption(longerName).scrollPixels == 0);

    CHECK(fx.shell->strip().model().columns[3].inactive);
    fx.shell->state().reduceMotion = true;
    frame(hold * 2 + longer + hold + 3);
    CHECK_FALSE(caption(longName).marquee);
    CHECK(caption(longName).scrollPixels == 0);
    CHECK(caption(longerName).scrollPixels == 0);
}
