// TRACK MENU's DEVICE CHAIN under the selector: the rotary stops on each device and on the place to add one, the
// knobs edit the device it is on (its six columns, as the rack page binds them), a push opens that device (adds one on
// the empty place, toggles its bypass in BYPASS mode) and BACK resumes on it.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <string_view>

TEST_CASE("TRACK MENU: the selector steps through the device chain and the knobs edit the device it is on",
          "[app][device-rack][track-menu]")
{
    using namespace services::interop::sp16;
    using base::FxSlot;
    using model::EffectType;
    using Kind = hal::ControlEvent::Kind;
    const auto effect = [](std::string node, std::string type, bool bypass) {
        std::vector<Var> knobs;
        for (double value : {0.375, 0.5, 0.75, 0.625, 0.25, 0.5})
            knobs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(value)}));
        return Node{std::move(node),
                    {{"effectType", Var::ofString(std::move(type))}, {"params", Var::ofArray(std::move(knobs))},
                     {"bBypass", Var::ofBool(bypass)}},
                    {}};
    };
    Node track{"TrackData0", {}, {effect("InsertFx0", "Reverb", false), effect("InsertFx1", "Chorus", true)}};
    Node tree{"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {std::move(track)}}}};
    const auto bundle = std::filesystem::path(APP_ARTIFACT_DIR) / "chain-rotary.sixteen";
    REQUIRE(importPrjBytes(writeContainer(tree), "Chain.prj", bundle, {}));
    auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened);
    edit::CommandBus bus(std::move(reopened.value().project));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto turn = [&](hal::Control c, int detents) {
        host.control({Kind::Turn, c, static_cast<std::int16_t>(detents)}, ++now);
        draw();
    };
    const auto push = [&] {
        host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
        host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
        draw();
    };
    // The strip's tab: the one text drawn that starts with `prefix`.
    const auto drewStarting = [&](std::string_view prefix) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).starts_with(prefix);
        });
    };
    const auto& inserts = bus.project().scenes[0].tracks[0].insertFx;
    REQUIRE(inserts[0].type == EffectType::PlateReverb);
    REQUIRE(inserts[1].type == EffectType::Chorus);
    REQUIRE(inserts[1].bypass);
    REQUIRE(shell.open("track.menu"));
    draw();
    REQUIRE_FALSE(drewStarting("DEVICE 1 \xC2\xB7 "));

    // BROWSE holds the focus on a SAMPLE track: SAMPLING/EDIT, PLAYBACK, AMP ENVELOPE, then the chain's first device.
    turn(hal::Control::Selector, 4);
    CHECK(drewStarting("DEVICE 1 \xC2\xB7 "));
    const auto reverb = inserts[0].params, chorus = inserts[1].params;
    turn(hal::Control::Knob1, 3);
    CHECK(inserts[0].params != reverb); // knob 1 edits the device the rotary is on
    CHECK(inserts[1].params == chorus); // and nothing else in the chain
    CHECK(shell.current().id == "track.menu");

    // One detent on: the second device, bypassed, still edits (as a tap opens it in the rack).
    turn(hal::Control::Selector, 1);
    CHECK(drewStarting("DEVICE 2 \xC2\xB7 "));
    CHECK_FALSE(drewStarting("DEVICE 1 \xC2\xB7 "));
    const auto reverbAfter = inserts[0].params;
    turn(hal::Control::Knob1, 3);
    CHECK(inserts[1].params != chorus);
    CHECK(inserts[0].params == reverbAfter);

    // BYPASS mode: a push toggles the device's bypass and stays on TRACK MENU.
    shell.state().bypassMode = true;
    push();
    CHECK_FALSE(inserts[1].bypass);
    CHECK(shell.current().id == "track.menu");
    shell.state().bypassMode = false;

    // A push opens the device in the rack; BACK resumes on it with its knobs.
    push();
    REQUIRE(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == FxSlot::Fx2);
    CHECK(shell.popupDepth() == 0);
    shell.back();
    draw();
    REQUIRE(shell.current().id == "track.menu");
    CHECK(drewStarting("DEVICE 2 \xC2\xB7 "));

    // The place to add a device: no device knobs; past it the rotary goes on to MIXER, and back returns to it.
    turn(hal::Control::Selector, 1);
    CHECK_FALSE(drewStarting("DEVICE 1 \xC2\xB7 "));
    CHECK_FALSE(drewStarting("DEVICE 2 \xC2\xB7 "));
    turn(hal::Control::Selector, 1);
    CHECK_FALSE(drewStarting("DEVICE 1 \xC2\xB7 "));
    CHECK_FALSE(drewStarting("DEVICE 2 \xC2\xB7 "));
    turn(hal::Control::Selector, -2); // MIXER → the place to add → the second device
    CHECK(drewStarting("DEVICE 2 \xC2\xB7 "));
    turn(hal::Control::Selector, -2); // → the first device → AMP ENVELOPE
    CHECK_FALSE(drewStarting("DEVICE 1 \xC2\xB7 "));
    turn(hal::Control::Selector, 3); // → device 1 → device 2 → the place to add
    CHECK_FALSE(drewStarting("DEVICE 2 \xC2\xB7 "));

    // A push on the place to add opens the rack there with SELECT FX, as a tap on + ADD does.
    push();
    REQUIRE(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == FxSlot::Fx3);
    CHECK(shell.popupDepth() == 1);
}
