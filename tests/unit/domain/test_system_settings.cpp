// The project-stored UTILITY settings (domain/SystemSettings): MIDI switches and channel maps, the touch strip's user
// sets and PITCH RANGE through the bus, each one undo step, coalescing on the same value (SET-002, RIB-004).
#include "domain/SystemSettings.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include "params/MidiFxTarget.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

namespace sys = domain::system;

TEST_CASE("system settings: MIDI switches and channels are undoable project edits")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    REQUIRE(p.midi.input.clock);
    CHECK(sys::setMidiValue(bus, {false, sys::MidiField::Clock, 0}, 0));
    CHECK_FALSE(p.midi.input.clock);
    CHECK_FALSE(sys::setMidiValue(bus, {false, sys::MidiField::Clock, 0}, 0)); // no change, no command
    CHECK(bus.undo());
    CHECK(p.midi.input.clock);

    // An encoder turned through channels: one undo step back to the start.
    for (int ch = 4; ch <= 9; ++ch)
        sys::setMidiValue(bus, {false, sys::MidiField::Channel, 2}, ch);
    CHECK(p.midi.input.channels[2] == 9);
    CHECK(bus.undo());
    CHECK(p.midi.input.channels[2] == 3);

    // IN accepts OFF (0), OUT does not (A p.48).
    sys::setMidiValue(bus, {false, sys::MidiField::Channel, 0}, -5);
    CHECK(p.midi.input.channels[0] == 0);
    sys::setMidiValue(bus, {true, sys::MidiField::Channel, 0}, 0);
    CHECK(p.midi.output.channels[0] == 1);
    sys::setMidiValue(bus, {true, sys::MidiField::Channel, 5}, 40);
    CHECK(p.midi.output.channels[5] == 16);

    // CHANNEL MAPPING RESET: one step, the other direction untouched.
    sys::setMidiValue(bus, {false, sys::MidiField::Channel, 7}, 1);
    CHECK(sys::resetMidiChannels(bus, false));
    CHECK(p.midi.input.channels == model::kDefaultChannels);
    CHECK(p.midi.output.channels[5] == 16);
    CHECK_FALSE(sys::resetMidiChannels(bus, false));
    CHECK(bus.undo());
    CHECK(p.midi.input.channels[7] == 1);
    CHECK(p.midi.input.channels[0] == 0);
}

TEST_CASE("system settings: the UTILITY keys of the project")
{
    edit::CommandBus bus;
    CHECK(sys::isProjectSetting("midi.in.noteCc"));
    CHECK(sys::isProjectSetting("ribbon.userTop"));
    CHECK_FALSE(sys::isProjectSetting("midi.syncSource"));
    CHECK(sys::projectSetting(bus.project(), "midi.out.channel", 3).value() == 4.0f);
    CHECK(sys::setProjectSetting(bus, "midi.out.songPosition", 0, 0.0f));
    CHECK_FALSE(bus.project().midi.output.songPosition);
    CHECK(sys::projectSetting(bus.project(), "midi.out.songPosition", 0).value() == 0.0f);
    CHECK_FALSE(sys::setProjectSetting(bus, "pads.velocity", 0, 1.0f));
    CHECK_FALSE(sys::projectSetting(bus.project(), "pads.velocity", 0).has_value());
}

TEST_CASE("system settings: touch strip user sets")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    CHECK(sys::ribbonItems(p, 0) == 0);
    // A place past the end appends.
    CHECK(sys::assignRibbonItem(bus, 0, 5, "playback.pitch"));
    CHECK(p.ribbon.user[0][0].target == "playback.pitch");
    CHECK(sys::assignRibbonItem(bus, 0, 1, "filter.cutoff"));
    CHECK(sys::assignRibbonItem(bus, 0, 2, "amp.level"));
    CHECK(sys::ribbonItems(p, 0) == 3);
    CHECK_FALSE(sys::assignRibbonItem(bus, 0, 1, "filter.cutoff")); // already there

    // BOTTOM / TOP VALUE: coalesced, clamped, only on places in use; reached by key with scope set × 8 + place.
    CHECK(sys::setProjectSetting(bus, "ribbon.userTop", 1, 0.7f));
    sys::setRibbonRange(bus, 0, 1, true, 0.5);
    sys::setRibbonRange(bus, 0, 1, false, -3.0);
    CHECK(p.ribbon.user[0][1].top == 0.5);
    CHECK(p.ribbon.user[0][1].bottom == 0.0);
    CHECK_FALSE(sys::setRibbonRange(bus, 0, 6, true, 0.2));
    sys::setRibbonRange(bus, 0, 1, false, 0.25);
    CHECK(sys::projectSetting(p, "ribbon.userBottom", 1).value() == 0.25f);
    CHECK(bus.undo()); // the bottom
    CHECK(p.ribbon.user[0][1].bottom == 0.0);
    CHECK(bus.undo()); // the top, one step for both turns
    CHECK(p.ribbon.user[0][1].top == 1.0);

    // DELETE: the later items move up; one undo step brings it back.
    CHECK(sys::deleteRibbonItem(bus, 0, 0));
    CHECK(p.ribbon.user[0][0].target == "filter.cutoff");
    CHECK(p.ribbon.user[0][1].target == "amp.level");
    CHECK(p.ribbon.user[0][2].target.empty());
    CHECK_FALSE(sys::deleteRibbonItem(bus, 0, 2));
    CHECK(bus.undo());
    CHECK(p.ribbon.user[0][0].target == "playback.pitch");
    CHECK(sys::assignRibbonItem(bus, 0, 1, "")); // an empty target deletes
    CHECK(sys::ribbonItems(p, 0) == 2);
    CHECK(sys::ribbonItems(p, 1) == 0);

    // PITCH RANGE: one step.
    CHECK(sys::setPitchRange(bus, -1200, 1200));
    CHECK(p.ribbon.pitchTopCents == 1200);
    CHECK(p.ribbon.pitchBottomCents == -1200);
    CHECK(bus.undo());
    CHECK(p.ribbon.pitchTopCents == 200);
    CHECK(p.ribbon.pitchBottomCents == -200);
}

TEST_CASE("system settings: STRIP QUICK MAP adds to the end, removes on a second time, and stops at 8", "[ribbon]")
{
    using What = sys::QuickMap::What;
    edit::CommandBus bus;
    const auto& p = bus.project();
    std::vector<std::string> keys;
    for (const auto& s : params::catalogue())
        if (s.has(params::kStripTarget) && keys.size() < 9)
            keys.emplace_back(s.key);
    REQUIRE(keys.size() == 9);

    // Not a strip target, or a set that is not a USER bank: nothing changes.
    CHECK(sys::quickMapRibbon(bus, 0, "no.such.key").what == What::Refused);
    CHECK(sys::quickMapRibbon(bus, 0, "").what == What::Refused);
    CHECK(sys::quickMapRibbon(bus, model::kAftertouchMappings, keys[0]).what == What::Refused);
    CHECK(sys::quickMapRibbon(bus, -1, keys[0]).what == What::Refused);
    CHECK_FALSE(bus.canUndo());

    // Each one joins the end of the bank, one undo step each.
    auto r = sys::quickMapRibbon(bus, 1, keys[0]);
    CHECK(r.what == What::Added);
    CHECK(r.place == 0);
    CHECK(p.ribbon.user[1][0].target == keys[0]);
    CHECK(sys::ribbonItems(p, 0) == 0);
    r = sys::quickMapRibbon(bus, 1, keys[1]);
    CHECK(r.what == What::Added);
    CHECK(r.place == 1);
    CHECK(bus.undo());
    CHECK(sys::ribbonItems(p, 1) == 1);
    CHECK(bus.redo());
    CHECK(sys::ribbonItems(p, 1) == 2);

    // A second time removes it and the later places move up.
    r = sys::quickMapRibbon(bus, 1, keys[0]);
    CHECK(r.what == What::Removed);
    CHECK(r.place == 0);
    CHECK(sys::ribbonItems(p, 1) == 1);
    CHECK(p.ribbon.user[1][0].target == keys[1]);
    CHECK(bus.undo());
    CHECK(p.ribbon.user[1][0].target == keys[0]);
    CHECK(p.ribbon.user[1][1].target == keys[1]);

    // Full at 8.
    for (int i = 2; i < 8; ++i)
        CHECK(sys::quickMapRibbon(bus, 1, keys[static_cast<std::size_t>(i)]).what == What::Added);
    CHECK(sys::ribbonItems(p, 1) == model::kRibbonItems);
    r = sys::quickMapRibbon(bus, 1, keys[8]);
    CHECK(r.what == What::Full);
    CHECK(sys::ribbonItems(p, 1) == model::kRibbonItems);
    CHECK(sys::quickMapRibbon(bus, 1, keys[3]).what == What::Removed); // full, but removing still works

    // A MIDI FX knob address is a strip target too.
    const auto knob = params::midifx::keyOf({2, params::midifx::Type::Arp, params::midifx::arp::Rate});
    r = sys::quickMapRibbon(bus, 0, knob);
    CHECK(r.what == What::Added);
    CHECK(p.ribbon.user[0][0].target == knob);
}

TEST_CASE("system settings: AT RELEASE of the project and of an AFTERTOUCH SETTING place", "[aftertouch]")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    constexpr int bank = model::kAftertouchMappings;
    CHECK(sys::aftertouchRelease(p, -1) == 0); // AUTO
    CHECK(sys::isProjectSetting("ribbon.atRelease"));
    CHECK(sys::isProjectSetting("ribbon.atPlaceRelease"));
    // An encoder turned through the choices: one undo step back to AUTO.
    for (int c = 1; c <= 5; ++c)
        CHECK(sys::setProjectSetting(bus, "ribbon.atRelease", 0, static_cast<float>(c)));
    CHECK(p.ribbon.aftertouchRelease == 5);
    CHECK(*sys::projectSetting(p, "ribbon.atRelease", 0) == 5.0f);
    CHECK(bus.undo());
    CHECK(p.ribbon.aftertouchRelease == 0);
    CHECK_FALSE(sys::setAftertouchRelease(bus, -1, 0)); // no change, no command
    CHECK(sys::setAftertouchRelease(bus, -1, 99));       // clamped to the last choice
    CHECK(p.ribbon.aftertouchRelease == 14);

    // A place's own (scope 2 × 8 + place); a new target keeps it, DELETE clears it.
    REQUIRE(sys::assignRibbonItem(bus, bank, 3, "track.pan"));
    CHECK(sys::setProjectSetting(bus, "ribbon.atPlaceRelease", bank * model::kRibbonItems + 3, 7.0f));
    CHECK(p.ribbon.aftertouch[3].release == 7);
    CHECK(*sys::projectSetting(p, "ribbon.atPlaceRelease", bank * model::kRibbonItems + 3) == 7.0f);
    REQUIRE(sys::assignRibbonItem(bus, bank, 3, "track.volume"));
    CHECK(p.ribbon.aftertouch[3].release == 7);
    CHECK(sys::deleteRibbonItem(bus, bank, 3));
    CHECK(p.ribbon.aftertouch[3].release == 0);
    CHECK(bus.undo());
    CHECK(p.ribbon.aftertouch[3].release == 7);
}

TEST_CASE("External MIDI XY mappings follow track numbers across scenes and undo independently", "[midi]")
{
    edit::CommandBus bus;
    const auto& out = bus.project().midi.output;
    CHECK(out.padX[2] == 85);
    CHECK(out.padY[2] == 86);
    CHECK(out.padTouch[2] == -1);
    REQUIRE(sys::setProjectSetting(bus, "midi.out.padX", 18, 74));
    CHECK(sys::projectSetting(bus.project(), "midi.out.padX", 2) == 74);
    CHECK(out.padX[1] == 85);
    CHECK(out.xyX == 85);
    CHECK(out.padY[2] == 86);
    CHECK(out.padTouch[2] == -1);
    CHECK(out.padInvert[2] == 0);
    CHECK(out.pluginThru[2] == 0);
    REQUIRE(sys::setProjectSetting(bus, "midi.out.padTouch", 2, 120));
    CHECK(out.padTouch[2] == 119);
    CHECK(bus.undo());
    CHECK(out.padTouch[2] == -1);
    CHECK(out.padX[2] == 74);
}

TEST_CASE("Scene MIDI routes override legacy defaults and undo independently", "[midi]")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    REQUIRE(sys::setMidiValue(bus, {true, sys::MidiField::PluginThru, 2}, 7));
    CHECK(sys::projectSetting(p, "midi.out.pluginThru", 18) == 7);
    REQUIRE(sys::setProjectSetting(bus, "midi.out.pluginThru", 18, 0));
    CHECK(sys::projectSetting(p, "midi.out.pluginThru", 2) == 7);
    CHECK(sys::projectSetting(p, "midi.out.pluginThru", 18) == 0);
    REQUIRE(sys::setProjectSetting(bus, "midi.out.notesTo", 18, 256));
    CHECK(p.scenes[1].tracks[2].midi.notesTo == 256);
    CHECK(p.scenes[0].tracks[2].midi.notesTo == 0);
    REQUIRE(sys::setProjectSetting(bus, "midi.out.pluginCapture", 18, 18));
    CHECK(p.scenes[1].tracks[2].midi.captureTo == 18);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(p.scenes[1].tracks[2].midi.pluginThru == -1);
    CHECK(sys::projectSetting(p, "midi.out.pluginThru", 18) == 7);
}
