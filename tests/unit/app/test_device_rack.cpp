// Stock import, native reopen, and rack edits through the same track menu and effect picker as the panel.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>

TEST_CASE("stock inserts open directly as ordered track devices", "[app][device-rack]")
{
    using namespace services::interop::sp16;
    using base::FxSlot;
    using model::EffectType;
    const auto effect = [](std::string node, std::string type, bool bypass) {
        std::vector<Var> knobs;
        for (double value : {0.375, 0.5, 0.75, 0.625, 0.25, 0.5})
            knobs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(value)}));
        return Node{std::move(node), {{"effectType", Var::ofString(std::move(type))}, {"params", Var::ofArray(std::move(knobs))},
                                     {"bBypass", Var::ofBool(bypass)}}, {}};
    };
    Node track{"TrackData0", {}, {effect("InsertFx0", "Reverb", false), effect("InsertFx1", "Chorus", true)}};
    bool third = false;
    SECTION("stock FX1 and FX2") {}
    SECTION("SP16App adds its third insert")
    {
        third = true;
        track.children.push_back(effect("InsertFx2", "TapeEcho", false));
    }
    Node tree{"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {std::move(track)}}}};
    const auto bundle = std::filesystem::path(APP_ARTIFACT_DIR) / (third ? "three-devices.sixteen" : "two-devices.sixteen");
    const auto imported = importPrjBytes(writeContainer(tree), "Devices.prj", bundle, {});
    REQUIRE(imported);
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
    const auto tap = [&](float x, float y) {
        const int px = static_cast<int>(std::lround(x / gui::touch::kToCanvas));
        const int py = static_cast<int>(std::lround(y / gui::touch::kToCanvas));
        host.touch({hal::TouchEvent::Kind::Down, px, py}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, px, py}, ++now);
        draw();
    };
    const auto drag = [&](float fromX, float fromY, float toX, float toY) {
        const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
        host.touch({hal::TouchEvent::Kind::Down, point(fromX), point(fromY)}, ++now);
        host.touch({hal::TouchEvent::Kind::Move, point(toX), point(toY)}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, point(toX), point(toY)}, ++now);
        draw();
    };
    const auto& inserts = bus.project().scenes[0].tracks[0].insertFx;
    REQUIRE(inserts[0].type == EffectType::PlateReverb);
    REQUIRE(inserts[1].type == EffectType::Chorus);
    CHECK(inserts[1].bypass);
    CHECK(inserts[0].params[3] == 0.625);
    if (third)
        CHECK(inserts[2].params[1] == 0.5);
    CHECK(inserts[2].type == (third ? EffectType::TapeEcho : EffectType::Off));
    REQUIRE(shell.open("track.menu"));
    draw();
    tap(543, 382); // second device in the inline strip
    REQUIRE(shell.current().id == "track.rack");
    REQUIRE(shell.popupDepth() == 0);
    CHECK(shell.state().rackSlot == FxSlot::Fx2);
    const auto drew = [&](std::string_view label) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label;
        });
    };
    for (auto label : {"TRACK", "SEND", "MASTER"})
        CHECK(drew(label));
    CHECK_FALSE(drew("SEND B"));
    CHECK_FALSE(drew("SEND A"));
    CHECK_FALSE(drew("RACK"));
    CHECK_FALSE(drew("TRACK 01 SEND"));
    tap(638, 174); // move earlier
    const auto view = [&] { return shell.viewAs<gui::screens::FxSlotsView>("fx.slots"); };
    REQUIRE(view()->trackOrder[0] == FxSlot::Fx2);
    CHECK(view()->trackOrder[1] == FxSlot::Fx1);
    tap(201, 218); // ON/OFF of the device now in first position
    CHECK_FALSE(inserts[1].bypass);
    CHECK(inserts[0].type == EffectType::PlateReverb);
    tap(1070, 218); // sixth device, empty
    REQUIRE(shell.state().rackSlot == FxSlot::Fx6);
    REQUIRE(shell.popupDepth() == 1);
    tap(400, 200); // second entry in the actual effect picker
    REQUIRE(shell.popupDepth() == 0);
    REQUIRE(inserts[5].type != EffectType::Off);
    tap(1160, 174); // delete selected device
    CHECK(inserts[5].type == EffectType::Off);
    REQUIRE(bus.undo());
    CHECK(inserts[5].type != EffectType::Off);
    tap(75, 218); // first device is the original chorus after the move
    tap(1160, 174);
    CHECK(inserts[1].type == EffectType::Off);
    CHECK(view()->trackOrder.front() == FxSlot::Fx1);
    REQUIRE(bus.undo());
    CHECK(view()->trackOrder.front() == FxSlot::Fx2);
    CHECK(inserts[1].type == EffectType::Chorus);
    tap(225, 174);
    REQUIRE(shell.state().rackSlot == FxSlot::Send);
    REQUIRE(drew("TRACK 01 SEND"));
    tap(1190, 218); // upper end of the send fader
    CHECK(bus.project().scenes[0].tracks[0].send.amount == 127);
    shell.selectTrack(2);
    draw();
    REQUIRE(drew("TRACK 02 SEND"));
    CHECK(shell.state().rackSlot == FxSlot::Send);
    tap(1099, 218);
    CHECK(bus.project().scenes[0].tracks[1].send.amount == 64);
    CHECK(bus.project().scenes[0].tracks[0].send.amount == 127);
    REQUIRE(drew("64"));
    shell.values().set("send.amount", shell.state().trackScope(), 42);
    draw();
    CHECK(drew("42"));
    drag(1099, 218, 982, 244); // follow the drag outside the rail, clamped at zero
    CHECK(bus.project().scenes[0].tracks[1].send.amount == 0);
    CHECK(bus.project().scenes[0].tracks[0].send.amount == 127);
    tap(922, 218); // open the precise amount editor from the track label
    REQUIRE(shell.popupDepth() == 1);
    using Kind = hal::ControlEvent::Kind;
    host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
    host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
    host.control({Kind::Turn, hal::Control::Selector, 1}, ++now);
    host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
    host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
    CHECK(bus.project().scenes[0].tracks[1].send.amount == 1);
    shell.back();
    shell.selectTrack(1);
    draw();
    CHECK(drew("127"));
    tap(450, 218); // third Send device
    REQUIRE(shell.state().rackSlot == FxSlot::Send3);
    REQUIRE(shell.popupDepth() == 1);
    tap(400, 200);
    CHECK_FALSE(gui::screens::fxIsNone(gui::screens::fxSlotOf(view(), FxSlot::Send3).effect));
    tap(450, 174);
    REQUIRE(shell.state().rackSlot == FxSlot::Master);
    CHECK_FALSE(drew("TRACK 01 SEND"));
    CHECK(inserts[1].type == EffectType::Chorus);
    REQUIRE(shell.open("track.menu"));
    draw();
    tap(445, 382); // first chip follows the new playback order
    CHECK(shell.state().rackSlot == FxSlot::Fx2);
    REQUIRE(shell.open("track.menu"));
    draw();
    const auto before = view()->trackOrder;
    drag(425, 328, 665, 328); // grip across two devices
    CHECK(shell.current().id == "track.menu");
    CHECK(view()->trackOrder[2] == FxSlot::Fx2);
    REQUIRE(bus.undo());
    CHECK(view()->trackOrder == before); // the whole gesture is one undo
    drag(425, 328, 942, 375); // drop outside the rack, over MIXER
    CHECK(view()->trackOrder == before);
    drag(799, 380, 445, 380); // swipe the chip bodies to reveal the last device
    CHECK(shell.current().id == "track.menu");
    CHECK(view()->trackOrder == before);
    tap(823, 380);
    CHECK(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == FxSlot::Fx6);

}
