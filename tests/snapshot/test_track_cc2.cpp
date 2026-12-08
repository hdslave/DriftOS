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
    gui::screens::SynthCcNames names {};
    names[1][3] = longName;
    fx.views[gui::screens::kSynthCcNamesView] = &names;
    REQUIRE(fx.shell->open("track.cc2"));

    const auto caption = [&](double now) {
        fx.dl.clear();
        fx.shell->frame(fx.dl, now);
        return std::find_if(fx.dl.commands().begin(), fx.dl.commands().end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == longName &&
                   cmd.rect.y >= gui::layout::columnTop;
        });
    };
    auto label = caption(fx.now + 10);
    REQUIRE(label != fx.dl.commands().end());
    CHECK(label->style == gui::TextStyleId::BodyStrong);
    CHECK(label->argb == gui::theme::palette(gui::theme::Skin::Dark).text1);
    CHECK(label->marquee);
    CHECK(label->scrollPixels == 0);
    const auto column = gui::layout::column(3);
    CHECK(label->textClip.left > column.x);
    CHECK(label->textClip.right < column.right());

    label = caption(fx.now + 1510);
    REQUIRE(label != fx.dl.commands().end());
    CHECK(label->scrollPixels > 0);
    CHECK(fx.shell->strip().model().columns[3].inactive);
    fx.shell->state().reduceMotion = true;
    label = caption(fx.now + 1600);
    REQUIRE(label != fx.dl.commands().end());
    CHECK_FALSE(label->marquee);
    CHECK(label->scrollPixels == 0);
}
