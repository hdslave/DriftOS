// Stock import, native reopen, and rack edits through the same track menu and effect picker as the panel.
#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// STOCK shows the selected position on the device row, without a duplicate title over the plot.
static bool selectedDevice(const gui::DrawList& dl, int position)
{
    return std::ranges::any_of(dl.commands(), [position](const auto& c) {
        return c.op == gui::DrawCmd::Op::Stroke && c.rect.x == 28 + 206 * (position - 1) &&
               c.rect.y == 216 && c.rect.w == 194 && c.rect.h == 56 && c.strokeWidth == 2;
    });
}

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
    const auto drawnAt = [&](std::string_view label) { // the text's place in the frame's commands, −1: not drawn
        const auto& cmds = dl.commands();
        const auto it = std::ranges::find_if(
            cmds, [&](const auto& cmd) { return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label; });
        return it == cmds.end() ? -1 : static_cast<int>(it - cmds.begin());
    };
    for (auto label : {"TRACK", "SEND", "MASTER"})
        CHECK(drew(label));
    CHECK_FALSE(drew("SEND B"));
    CHECK_FALSE(drew("SEND A"));
    CHECK_FALSE(drew("RACK"));
    CHECK_FALSE(drew("TRACK 01 SEND"));
    CHECK(selectedDevice(dl, 2));
    CHECK(drew("BYPASSED"));
    tap(638, 206); // move earlier near the bottom edge of the taller key
    const auto view = [&] { return shell.viewAs<gui::screens::FxSlotsView>("fx.slots"); };
    REQUIRE(view()->trackOrder[0] == FxSlot::Fx2);
    CHECK(view()->trackOrder[1] == FxSlot::Fx1);
    CHECK(selectedDevice(dl, 1));
    tap(201, 268); // the right 44 lpx of the device now in first position, where its on / bypassed dot is
    CHECK_FALSE(inserts[1].bypass);
    CHECK_FALSE(drew("BYPASSED"));
    CHECK(inserts[0].type == EffectType::PlateReverb);
    // The row ends with one place to add a device; the empty places after it are not offered.
    const int added = third ? 3 : 2;
    const auto deviceX = [](int position) { return 125.0f + 206.0f * static_cast<float>(position); };
    // The focus ring on a rack place: the first command draw::focusRing gives for it in the shell's theme.
    const auto ringOn = [&](int position) {
        gui::DrawList ring;
        const gui::RectF r{28 + 206.0f * static_cast<float>(position), 216, 194, 56};
        gui::draw::focusRing(ring, gui::theme::palette(shell.state().skin), r, gui::tokens::radiusS);
        REQUIRE_FALSE(ring.commands().empty());
        const auto& want = ring.commands().front();
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == want.op && cmd.argb == want.argb && cmd.rect.x == want.rect.x &&
                   cmd.rect.y == want.rect.y && cmd.rect.w == want.rect.w && cmd.rect.h == want.rect.h;
        });
    };
    tap(deviceX(added + 1), 218);
    CHECK(shell.state().rackSlot == FxSlot::Fx2);
    CHECK(shell.popupDepth() == 0);
    CHECK(drew("+ ADD"));
    tap(deviceX(added), 268);
    REQUIRE(shell.state().rackSlot == base::insertFxSlot(added));
    REQUIRE(shell.popupDepth() == 1);
    CHECK_FALSE(drew("BACK")); // the groups have no parent: ✕ closes them
    tap(408, 200);             // NEW: NONE, the EQs, then A to Z, on two pages
    REQUIRE(shell.popupDepth() == 1);
    CHECK(drawnAt("NONE") >= 0);
    CHECK(drawnAt("NONE") < drawnAt("CHANNEL EQ"));
    CHECK(drawnAt("CHANNEL EQ") < drawnAt("PARAM EQ"));
    CHECK(drawnAt("PARAM EQ") < drawnAt("ANALOG FILTER CTRL"));
    CHECK(drawnAt("ANALOG FILTER CTRL") < drawnAt("AUTO PAN"));
    CHECK(drawnAt("AUTO PAN") < drawnAt("AUTO WAH"));
    CHECK(drew("BACK"));
    tap(892, 680); // the BACK key, left of the page buttons
    REQUIRE(shell.popupDepth() == 1);
    CHECK_FALSE(drew("CHANNEL EQ"));
    CHECK(drew("STOCK"));
    tap(176, 200); // STOCK in the effect picker's groups
    REQUIRE(shell.popupDepth() == 1);
    tap(400, 200); // its second entry
    REQUIRE(shell.popupDepth() == 0);
    REQUIRE(inserts[static_cast<std::size_t>(added)].type == EffectType::Chorus); // STOCK's first effect
    CHECK(view()->trackOrder[static_cast<std::size_t>(added)] == base::insertFxSlot(added));
    const auto chain = view()->trackOrder;
    tap(810, 174); // MOVE > is greyed on the last device: it never moves into the empty places
    CHECK(view()->trackOrder == chain);
    using Kind = hal::ControlEvent::Kind;
    // The greyed key took the tap but not the focus: the selector goes on from the new device to the place after it.
    host.control({Kind::Turn, hal::Control::Selector, 1}, ++now);
    host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
    host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
    draw();
    REQUIRE(shell.popupDepth() == 1);
    CHECK(shell.state().rackSlot == base::insertFxSlot(added + 1));
    shell.back();
    draw();
    REQUIRE(shell.popupDepth() == 0);
    tap(deviceX(added), 218);
    REQUIRE(shell.state().rackSlot == base::insertFxSlot(added));
    tap(1160, 206); // delete selected device
    CHECK(inserts[static_cast<std::size_t>(added)].type == EffectType::Off);
    REQUIRE(bus.undo());
    CHECK(inserts[static_cast<std::size_t>(added)].type != EffectType::Off);
    tap(75, 218); // first device is the original chorus after the move
    tap(1160, 174);
    CHECK(inserts[1].type == EffectType::Off);
    CHECK(view()->trackOrder.front() == FxSlot::Fx1);
    REQUIRE(bus.undo());
    CHECK(view()->trackOrder.front() == FxSlot::Fx2);
    CHECK(inserts[1].type == EffectType::Chorus);
    tap(deviceX(added), 218);
    REQUIRE(shell.state().rackSlot == base::insertFxSlot(added));
    CHECK(ringOn(added));
    CHECK_FALSE(ringOn(0));
    shell.selectTrack(3); // an empty chain: the selection moves to its one place to add a device
    draw();
    CHECK(shell.state().rackSlot == FxSlot::Fx1);
    CHECK(drew("ADD EFFECT")); // the empty device's body; no plug-in host here, so no ADD PLUG-IN
    CHECK_FALSE(drew("ADD PLUG-IN"));
    CHECK(ringOn(0)); // the focus from track 1's longer row shows on the last place there is, where it resumes
    // The selector resumes from there: one detent back, past the hidden SEND AMOUNT and the greyed DEL, reaches FX.
    host.control({Kind::Turn, hal::Control::Selector, -1}, ++now);
    host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
    host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
    draw();
    REQUIRE(shell.popupDepth() == 1);
    CHECK(drew("DEVICE 1 \xC2\xB7 TRACK 3")); // SELECT FX, for the first place of track 3's chain
    shell.back();
    draw();
    REQUIRE(shell.popupDepth() == 0);
    REQUIRE(shell.current().id == "track.rack");
    shell.selectTrack(1);
    draw();
    CHECK(shell.state().rackSlot == FxSlot::Fx1);
    tap(989, 206); // FX on FX1, the reverb: second in track 1's chain since the chorus moved earlier
    REQUIRE(shell.popupDepth() == 1);
    CHECK(drew("DEVICE 2 \xC2\xB7 TRACK 1"));
    shell.back();
    draw();
    REQUIRE(shell.popupDepth() == 0);
    tap(225, 206);
    REQUIRE(shell.state().rackSlot == FxSlot::Send);
    REQUIRE(drew("TRACK 01 SEND"));
    tap(1190, 268); // upper end of the send fader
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
    drag(1099, 244, 982, 284); // follow the drag outside the rail, clamped at zero
    CHECK(bus.project().scenes[0].tracks[1].send.amount == 0);
    CHECK(bus.project().scenes[0].tracks[0].send.amount == 127);
    tap(922, 218); // open the precise amount editor from the track label
    REQUIRE(shell.popupDepth() == 1);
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
    tap(450, 268); // third Send device
    REQUIRE(shell.state().rackSlot == FxSlot::Send3);
    REQUIRE(shell.popupDepth() == 1);
    tap(176, 200); // STOCK
    REQUIRE(shell.popupDepth() == 1);
    tap(176, 380); // its sixth entry, DELAY's place (NONE, CHORUS, FLANGER, 2 BAND EQ, MULTI MODE FILTER, DELAY)
    REQUIRE(shell.popupDepth() == 0);
    CHECK(gui::screens::fxSlotOf(view(), FxSlot::Send3).effect == "delayBus"); // a bus's own DELAY
    tap(450, 206);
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
    drag(799, 380, 445, 380); // swipe the chip bodies to reveal the end of the chain
    CHECK(shell.current().id == "track.menu");
    CHECK(view()->trackOrder == before);
    tap(823, 380); // its ADD tile opens the picker for the next place
    CHECK(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == base::insertFxSlot(added + 1));
    CHECK(shell.popupDepth() == 1);

}

TEST_CASE("the rack's body focus moves to a stop the next track's device has, where a push acts", "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using Kind = hal::ControlEvent::Kind;
    const int fx1 = static_cast<int>(FxSlot::Fx1);
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, fx1, 0, 0, EffectType::Compressor));  // several options
    REQUIRE(domain::selectFxType(bus, fx1, 0, 1, EffectType::Chorus));      // one: SYNC
    REQUIRE(domain::selectFxType(bus, fx1, 0, 2, EffectType::PlateReverb)); // none
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto push = [&] {
        host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
        host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
        draw();
    };
    // Classic snaps the ring to screen pixels. Draw the reference at the option's actual position.
    const auto optionRing = [&](gui::RectF rect) {
        gui::DrawList ring;
        gui::draw::focusRing(ring, gui::theme::palette(shell.state().skin), rect, gui::tokens::radiusS);
        REQUIRE_FALSE(ring.commands().empty());
        const auto same = [](const auto& a, const auto& b) {
            return a.op == b.op && a.argb == b.argb && a.strokeWidth == b.strokeWidth &&
                   a.rect.x == b.rect.x && a.rect.y == b.rect.y && a.rect.w == b.rect.w && a.rect.h == b.rect.h;
        };
        return ! std::ranges::search(dl.commands(), ring.commands(), same).empty();
    };
    shell.state().rackSlot = FxSlot::Fx1;
    REQUIRE(shell.open("track.rack"));
    draw();
    CHECK_FALSE(optionRing({1060, 280, 192, 56}));
    host.control({Kind::Turn, hal::Control::Selector, 20}, ++now); // past + ADD, to the compressor's last option
    draw();
    REQUIRE(optionRing({1060, 280, 192, 56})); // SOFT KNEE
    const auto& chorus = bus.project().scenes[0].tracks[1].insertFx[0];
    REQUIRE_FALSE(chorus.sync);
    shell.selectTrack(2);
    draw();
    REQUIRE(shell.state().rackSlot == FxSlot::Fx1);
    CHECK(optionRing({1072, 288, 160, 56})); // the focus shows on the chorus's one option, SYNC …
    push();
    CHECK(chorus.sync); // … and a push turns it on
    shell.selectTrack(3);
    draw();
    CHECK_FALSE(optionRing({1072, 288, 160, 56})); // the plate has no option: the focus goes back to its device …
    push();
    CHECK(shell.popupDepth() == 0); // … where a push only selects it (not the + ADD place after it)
    CHECK(shell.state().rackSlot == FxSlot::Fx1);
    CHECK(shell.current().id == "track.rack");
}

TEST_CASE("the rack lowers the effect body under its device row, and its touches follow it", "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    const int fx1 = static_cast<int>(FxSlot::Fx1);
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, fx1, 0, 0, EffectType::Chorus));           // SYNC and its knobs
    REQUIRE(domain::selectFxType(bus, fx1, 0, 1, EffectType::ParametricEqFour)); // the EQ's handles
    REQUIRE(domain::selectFxType(bus, fx1, 0, 2, EffectType::LoFi));            // two switches and one pad
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    const auto gesture = [&](float x0, float y0, float x1, float y1) {
        host.touch({TouchKind::Down, point(x0), point(y0)}, ++now);
        host.touch({TouchKind::Move, point(x1), point(y1)}, ++now);
        host.touch({TouchKind::Up, point(x1), point(y1)}, ++now);
        draw();
    };
    const auto drewRect = [&](gui::RectF r) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.rect.x == r.x && cmd.rect.y == r.y && cmd.rect.w == r.w && cmd.rect.h == r.h;
        });
    };
    shell.state().rackSlot = FxSlot::Fx1;
    REQUIRE(shell.open("track.rack"));
    for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
        draw();
    // At 800 × 480 both rows are 35 pixels tall. The effect controls start 8 lpx below the devices.
    for (int i = 0; i < 7; ++i)
        CHECK(drewRect({28 + 176.0f * static_cast<float>(i), 154, 168, 56}));
    CHECK(drewRect({28, 216, 194, 56}));
    CHECK(drewRect({1078, 292, 148, 48}));
    CHECK_FALSE(drewRect({24, 240, 192, 80}));
    CHECK(drewRect({32, 280, 1216, 328}));
    const float firstEncoder = gui::layout::columnCentre(0);
    CHECK_FALSE(drewRect({firstEncoder - 26, 588 - 26, 52, 52}));

    const auto& chorus = bus.project().scenes[0].tracks[0].insertFx[0];
    const auto params = chorus.params;
    gesture(92, 368, 92, 368); // tapping the expanded graph preserves both values
    CHECK(chorus.params == params);
    gesture(92, 734, 92, 674); // drag the RATE label beneath the rack plot
    CHECK(chorus.params != params);
    REQUIRE_FALSE(chorus.sync);
    gesture(1150, 276, 1150, 276); // the margin above SYNC
    CHECK_FALSE(chorus.sync);
    gesture(1150, 342, 1150, 342); // the foot of the rack's SYNC
    CHECK(chorus.sync);

    shell.selectTrack(2);
    draw();
    const auto& eq = bus.project().scenes[0].tracks[1].insertFx[0];
    float hx = -1, hy = -1;
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == "1" && cmd.rect.y >= 376 && cmd.rect.y <= 528)
            hx = cmd.rect.x, hy = cmd.rect.y;
    REQUIRE(hx >= 0);
    // 26 lpx under the handle drawn: inside its 34 lpx reach, outside the reach of a handle 40 lpx higher.
    const double freq = eq.params[0], gain = eq.params[1];
    gesture(hx, hy + 26, hx + 120, hy - 32);
    CHECK(eq.params[0] > freq + 0.08);
    CHECK(eq.params[1] > gain + 0.20);

    shell.selectTrack(3);
    draw();
    const auto& lofi = bus.project().scenes[0].tracks[2].insertFx[0];
    CHECK_FALSE(drewRect({firstEncoder - 39, 468 - 39, 78, 78}));
    CHECK(drewRect({32, 344, 1216, 264})); // 165 display pixels for the pad
    CHECK(drewRect({32, 284, 336, 48}));   // compact two-way switch
    const auto checkAxis = [&](int column, std::string_view label) {
        CAPTURE(column, label);
        const gui::RectF badge{gui::layout::columnCentre(column) - 34, 612, 68, 24};
        CHECK(drewRect(badge));
        CHECK(std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label && cmd.rect.x >= badge.x &&
                   cmd.rect.x < badge.right() && cmd.rect.y >= badge.y && cmd.rect.y < badge.bottom();
        }));
    };
    checkAxis(1, "X"); // REDUCTION
    checkAxis(2, "Y"); // BIT DEPTH
    REQUIRE(lofi.type2 == 1);
    // The four filter modes get 60 screen pixels each. Test both edges of the compact row.
    for (int mode = 0; mode < 4; ++mode)
    {
        const float x = 600 + 96 * static_cast<float>(mode) + 48;
        const float y = mode % 2 == 0 ? 284.0f : 332.0f;
        gesture(x, y, x, y);
        CHECK(lofi.type1 == mode);
    }
    gesture(1010, 324, 1010, 324);
    CHECK(lofi.type2 == 0);
    CHECK(lofi.type1 == 3);
    const auto before = lofi.params;
    gesture(92, 731, 92, 667); // edit PREAMP directly on the encoder strip
    CHECK(lofi.params[0] > before[0]);
    CHECK(lofi.params[1] == before[1]);
}

TEST_CASE("the rack's devices show place, icon, name and state; empty places are wells; an empty device offers ADD EFFECT",
          "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    using Kind = hal::ControlEvent::Kind;
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx1), 0, 0, EffectType::Chorus));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    const auto gesture = [&](float x0, float y0, float x1, float y1) {
        host.touch({TouchKind::Down, point(x0), point(y0)}, ++now);
        host.touch({TouchKind::Move, point(x1), point(y1)}, ++now);
        host.touch({TouchKind::Up, point(x1), point(y1)}, ++now);
        draw();
    };
    const auto tap = [&](float x, float y) { gesture(x, y, x, y); };
    const auto turn = [&](int detents) {
        host.control({Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}, ++now);
        draw();
    };
    const auto push = [&] {
        host.control({Kind::Press, hal::Control::SelectorPush}, ++now);
        host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
        draw();
    };
    const auto palette = [&] { return gui::theme::palette(shell.state().skin); };
    const auto drewRect = [&](gui::DrawCmd::Op op, gui::RectF r, std::uint32_t argb) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == op && cmd.argb == argb && cmd.rect.x == r.x && cmd.rect.y == r.y && cmd.rect.w == r.w &&
                   cmd.rect.h == r.h;
        });
    };
    // An empty place: a key's outline in border-strong just inside it, nothing filled, no dashes (dashedRect's first run).
    const auto outlinedEmpty = [&](gui::RectF r) {
        return drewRect(gui::DrawCmd::Op::Stroke, {r.x + 0.75f, r.y + 0.75f, r.w - 1.5f, r.h - 1.5f},
                        palette().borderStrong) &&
               ! std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
                   return cmd.op == gui::DrawCmd::Op::Fill &&
                          ((cmd.rect.x == r.x && cmd.rect.y == r.y && cmd.rect.w == r.w && cmd.rect.h == r.h) ||
                           (cmd.rect.x == r.x + 8 && cmd.rect.y == r.y && cmd.rect.w == 6 && cmd.rect.h == 1));
               });
    };
    const auto drewBox = [&](gui::RectF r) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.rect.x == r.x && cmd.rect.y == r.y && cmd.rect.w == r.w && cmd.rect.h == r.h;
        });
    };
    const auto textAt = [&](std::string_view label, gui::RectF in) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label && cmd.rect.x >= in.x &&
                   cmd.rect.x < in.right() && cmd.rect.y >= in.y && cmd.rect.y < in.bottom();
        });
    };
    const auto drew = [&](std::string_view label) { return textAt(label, {0, 0, 1280, 768}); };
    const auto ringOn = [&](gui::RectF r, float radius) {
        gui::DrawList ring;
        gui::draw::focusRing(ring, palette(), r, radius);
        REQUIRE_FALSE(ring.commands().empty());
        const auto& want = ring.commands().front();
        return drewRect(want.op, want.rect, want.argb);
    };
    shell.state().rackSlot = FxSlot::Fx1;
    REQUIRE(shell.open("track.rack"));
    for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
        draw();
    // The chorus: its place number at the tile's left, then its icon and name; a lit dot in the right 44 lpx.
    const gui::RectF chorus{28, 216, 194, 56}, add{234, 216, 194, 56};
    CHECK(textAt("1", {28, 216, 30, 56}));
    CHECK(textAt("CHORUS", chorus));
    CHECK(drewRect(gui::DrawCmd::Op::Fill, {196, 238, 12, 12}, palette().accent));
    // The place to add a device is a solid outline with the panel showing through: no well, no dashes.
    CHECK(outlinedEmpty(add));
    CHECK(textAt("+ ADD", add));
    const auto& insert = bus.project().scenes[0].tracks[0].insertFx[0];
    REQUIRE_FALSE(insert.bypass);
    tap(210, 268); // the dot's 44 lpx: BYPASS, and the dot becomes a warn ring
    CHECK(insert.bypass);
    CHECK(drewRect(gui::DrawCmd::Op::Stroke, {196, 238, 12, 12}, palette().warn));
    CHECK_FALSE(drewRect(gui::DrawCmd::Op::Fill, {196, 238, 12, 12}, palette().accent));
    tap(210, 218);
    REQUIRE_FALSE(insert.bypass);

    // The place to add: selecting it opens the effect list; behind it the body offers ADD EFFECT alone (no plug-ins).
    tap(328, 213); // in the gap between SEND and + ADD
    CHECK(shell.state().rackSlot == FxSlot::Fx1);
    CHECK(shell.popupDepth() == 0);
    tap(328, 268);
    REQUIRE(shell.popupDepth() == 1);
    shell.back();
    draw();
    REQUIRE(shell.popupDepth() == 0);
    REQUIRE(shell.state().rackSlot == FxSlot::Fx2);
    const gui::RectF tile{512, 374, 256, 152};
    CHECK(drewBox(tile));
    CHECK(textAt("ADD EFFECT", tile));
    CHECK_FALSE(drew("ADD PLUG-IN"));
    CHECK_FALSE(drew("Empty device. Tap FX for an effect."));
    tap(520, 378); // inside the tile's top-left corner
    CHECK(shell.popupDepth() == 1);
    shell.back();
    draw();
    tap(504, 378); // 8 lpx left of the tile: nothing opens
    CHECK(shell.popupDepth() == 0);
    // The selector: from the place, one detent reaches the tile (its ring), a push opens the list.
    tap(328, 218);
    shell.back();
    draw();
    CHECK_FALSE(ringOn(tile, gui::tokens::radiusM));
    turn(1);
    CHECK(ringOn(tile, gui::tokens::radiusM));
    push();
    CHECK(shell.popupDepth() == 1);
    shell.back();
    draw();

    // SEND's four fixed places read "+": quieter than the track chain's one place to add.
    tap(285, 174);
    CHECK(drew("+"));
    CHECK_FALSE(drew("+ ADD"));
    CHECK(outlinedEmpty({440, 216, 194, 56}));
}

TEST_CASE("every theme gives STOCK a full graph and encoder strip without rotary controls", "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx1), 0, 0, EffectType::Chorus));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    const auto gesture = [&](float x0, float y0, float x1, float y1) {
        host.touch({TouchKind::Down, point(x0), point(y0)}, ++now);
        host.touch({TouchKind::Move, point(x1), point(y1)}, ++now);
        host.touch({TouchKind::Up, point(x1), point(y1)}, ++now);
        draw();
    };
    const auto knobBody = [&](float cx, float cy) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.rect.x == cx - 26 && cmd.rect.y == cy - 26 && cmd.rect.w == 52 && cmd.rect.h == 52;
        });
    };
    const auto skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::Dark, gui::theme::Skin::Light,
                               gui::theme::Skin::DriftOS, gui::theme::Skin::Noir);
    CAPTURE(static_cast<int>(skin));
    shell.state().skin = skin;
    const auto page = GENERATE(std::string_view("track.rack"), std::string_view("track.fx1"));
    CAPTURE(page);
    shell.state().rackSlot = FxSlot::Fx1;
    REQUIRE(shell.open(page));
    for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
        draw();
    const float y = page == "track.rack" ? 588 : 548;
    CHECK_FALSE(knobBody(92, y));
    CHECK_FALSE(knobBody(1187, y));
    CHECK_FALSE(knobBody(120, y));
    CHECK_FALSE(knobBody(1160, y));
    const auto& chorus = bus.project().scenes[0].tracks[0].insertFx[0];
    const auto params = chorus.params;
    gesture(52, 684, 52, 684); // tapping a readout leaves the sound alone
    CHECK(chorus.params == params);
    gesture(150, 730, 150, 670); // the whole RATE label takes a swipe
    CHECK(chorus.params != params);
    host.control({.kind = hal::ControlEvent::Kind::Press, .control = hal::Control::Shift}, ++now);
    gesture(60, 720, 79, 700); // 12 px each way, as a tap on the unit wanders
    CHECK(chorus.params == params);
    gesture(60, 730, 60, 640); // several steps, so that the next touch can only get back by a reset
    CHECK(chorus.params != params);
    gesture(60, 700, 68, 709); // stay below the strip’s 8-pixel downward turn threshold
    CHECK(chorus.params == params);
    host.control({.kind = hal::ControlEvent::Kind::Release, .control = hal::Control::Shift}, ++now);
}

TEST_CASE("TRACK MENU labels bypassed devices on full and slim chains in every theme", "[app][device-rack][chain-badge]")
{
    const auto skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::Dark, gui::theme::Skin::Light,
                               gui::theme::Skin::DriftOS, gui::theme::Skin::Noir);
    const auto type = GENERATE(model::TrackType::Sample, model::TrackType::Deck);
    CAPTURE(static_cast<int>(skin), static_cast<int>(type));
    auto project = std::make_unique<model::Project>();
    auto& track = project->scenes[0].tracks[0];
    track.type = type;
    track.insertFx[0].type = model::EffectType::Chorus;
    track.insertFx[0].bypass = true;
    track.insertFx[1].type = model::EffectType::Compressor;
    edit::CommandBus bus(std::move(project));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    shell.state().skin = skin;
    REQUIRE(shell.open("track.menu"));
    gui::DrawList dl;
    const auto& palette = gui::theme::palette(skin);
    const bool slim = type == model::TrackType::Deck;
    const gui::RectF badge = slim ? gui::RectF{248, 556, 44, 22} : gui::RectF{417, 351, 68, 22};
    const auto check = [&](bool bypass, double now) {
        dl.clear();
        shell.frame(dl, now);
        CHECK(std::ranges::count_if(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == palette.warn &&
                   cmd.rect.x == badge.x && cmd.rect.y == badge.y && cmd.rect.w == badge.w && cmd.rect.h == badge.h;
        }) == (bypass ? 1 : 0));
        CHECK(std::ranges::count_if(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && cmd.argb == palette.onAccent &&
                   cmd.rect.x == badge.x + badge.w / 2 && dl.textOf(cmd) == (slim ? "BYP" : "BYPASS");
        }) == (bypass ? 1 : 0));
    };
    shell.frame(dl, 1000);
    check(true, 1600);
    REQUIRE(shell.command({"fx.toggleBypass", static_cast<int>(base::FxSlot::Fx1), 0, 0}));
    check(false, 2200);
}

TEST_CASE("TRACK MENU's devices move by the grip and bypass with SHIFT or BYPASS mode", "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx1), 0, 0, EffectType::Chorus));
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx2), 0, 0, EffectType::Compressor));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    const auto gesture = [&](float x0, float y0, float x1, float y1) {
        host.touch({TouchKind::Down, point(x0), point(y0)}, ++now);
        host.touch({TouchKind::Move, point(x1), point(y1)}, ++now);
        host.touch({TouchKind::Up, point(x1), point(y1)}, ++now);
        draw();
    };
    const auto palette = [&] { return gui::theme::palette(shell.state().skin); };
    const auto filled = [&](gui::RectF r, std::uint32_t argb) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == argb && cmd.rect.x == r.x && cmd.rect.y == r.y &&
                   cmd.rect.w == r.w && cmd.rect.h == r.h;
        });
    };
    const auto outlinedEmpty = [&](gui::RectF r) { // a solid border-strong outline just inside, nothing filled
        const gui::RectF in{r.x + 0.75f, r.y + 0.75f, r.w - 1.5f, r.h - 1.5f};
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
                   return cmd.op == gui::DrawCmd::Op::Stroke && cmd.argb == palette().borderStrong &&
                          cmd.rect.x == in.x && cmd.rect.y == in.y && cmd.rect.w == in.w && cmd.rect.h == in.h;
               }) &&
               ! std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
                   return cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.x >= r.x && cmd.rect.right() <= r.right() &&
                          cmd.rect.y >= r.y && cmd.rect.bottom() <= r.bottom() && (cmd.rect.h == 1 || (cmd.rect.w == r.w && cmd.rect.h == r.h));
               });
    };
    const auto view = [&] { return shell.viewAs<gui::screens::FxSlotsView>("fx.slots"); };
    const auto open = [&] {
        REQUIRE(shell.open("track.menu"));
        for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
            draw();
    };
    open();
    // The device chain card spans cards 3-5 (x 384, 3 x 160 + 2 x 16): devices 8 lpx inside it, 126 apart, 116 tall.
    const gui::RectF first{392, 310, 118, 116}, add{644, 310, 118, 116};
    CHECK(filled(first, palette().surface1));
    CHECK_FALSE(filled({first.right() - 20, first.y + 8, 12, 12}, palette().accent));
    CHECK(outlinedEmpty(add)); // the place to add a device: an outline, no well, no dashes
    const auto& inserts = bus.project().scenes[0].tracks[0].insertFx;
    // 41 lpx under the device's top: inside the 44 lpx band, so the drag moves the device past its neighbour.
    const auto before = view()->trackOrder;
    REQUIRE(before[0] == FxSlot::Fx1);
    gesture(420, 351, 580, 351);
    CHECK(shell.current().id == "track.menu");
    CHECK(view()->trackOrder[0] == FxSlot::Fx2);
    CHECK(view()->trackOrder[1] == FxSlot::Fx1);
    REQUIRE(bus.undo());
    REQUIRE(view()->trackOrder == before);
    draw();
    // A tap anywhere on the device in BYPASS mode toggles it and stays on TRACK MENU.
    REQUIRE_FALSE(inserts[0].bypass);
    const auto button = gui::layout::bypassBox;
    const float x = button.x + button.w / 2, y = button.y + button.h / 2;
    gesture(x, y, x, y);
    REQUIRE(shell.state().bypassMode);
    gesture(451, 380, 451, 380);
    CHECK(inserts[0].bypass);
    CHECK(shell.current().id == "track.menu");
    gesture(x, y, x, y);
    REQUIRE_FALSE(shell.state().bypassMode);
    host.control({.kind = hal::ControlEvent::Kind::Press, .control = hal::Control::Shift}, ++now);
    gesture(451, 380, 451, 380);
    CHECK_FALSE(inserts[0].bypass);
    CHECK(shell.current().id == "track.menu");
    gesture(451, 380, 451, 380);
    CHECK(inserts[0].bypass);
    host.control({.kind = hal::ControlEvent::Kind::Release, .control = hal::Control::Shift}, ++now);
    // Outside BYPASS mode even a tap on the former button opens the device and leaves it bypassed.
    gesture(496, 324, 496, 324);
    CHECK(inserts[0].bypass);
    CHECK(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == FxSlot::Fx1);
}

TEST_CASE("a tap on TRACK MENU's devices that wanders as a finger does on the unit's panel still opens and adds",
          "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx1), 0, 0, EffectType::Chorus));
    REQUIRE(domain::selectFxType(bus, static_cast<int>(FxSlot::Fx2), 0, 0, EffectType::Compressor));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    // Down at the first point, a move to each later one, up at the last: the unit sends a move for every 2 px.
    const auto path = [&](std::initializer_list<std::pair<float, float>> points) {
        auto it = points.begin();
        host.touch({TouchKind::Down, point(it->first), point(it->second)}, ++now);
        for (++it; it != points.end(); ++it)
            host.touch({TouchKind::Move, point(it->first), point(it->second)}, ++now);
        const auto last = *(points.end() - 1);
        host.touch({TouchKind::Up, point(last.first), point(last.second)}, ++now);
        draw();
    };
    const auto menu = [&] {
        for (int i = 0; i < 4 && (shell.popupDepth() > 0 || shell.current().id != "track.menu"); ++i)
            shell.back();
        if (shell.current().id != "track.menu")
            REQUIRE(shell.open("track.menu"));
        for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
            draw();
        REQUIRE(shell.current().id == "track.menu");
        REQUIRE(shell.popupDepth() == 0);
    };
    const auto& inserts = bus.project().scenes[0].tracks[0].insertFx;
    // The card spans x 384…896, y 268…436; CHORUS is at x 392, COMPRESSOR at 518, + ADD at 644, all from y 310, 116 tall.
    menu();
    SECTION("a wandering tap on a device's body opens it")
    {
        path({{451, 390}, {463, 381}, {485, 398}, {487, 399}}); // 35 lpx (22 px) across, 8 down, as taps on a unit wander
        CHECK(shell.current().id == "track.rack");
        CHECK(shell.state().rackSlot == FxSlot::Fx1);
        CHECK(shell.popupDepth() == 0);
    }
    SECTION("a wandering tap on + ADD opens the effect picker for the next place")
    {
        path({{703, 380}, {690, 392}, {680, 396}}); // 23 lpx back, 16 down
        CHECK(shell.current().id == "track.rack");
        CHECK(shell.state().rackSlot == FxSlot::Fx3);
        CHECK(shell.popupDepth() == 1);
    }
    SECTION("a wandering tap at the top right opens the device without bypassing it")
    {
        REQUIRE_FALSE(inserts[0].bypass);
        path({{488, 330}, {498, 340}, {500, 342}}); // 12 lpx each way, inside the 44 lpx band
        CHECK_FALSE(inserts[0].bypass);
        CHECK(shell.current().id == "track.rack");
        CHECK(shell.state().rackSlot == FxSlot::Fx1);
    }
    SECTION("a tap at a device's foot opens it though the lift wanders past the card")
    {
        path({{451, 420}, {451, 434}, {451, 448}}); // the card ends at 436
        CHECK(shell.current().id == "track.rack");
        CHECK(shell.state().rackSlot == FxSlot::Fx1);
    }
    SECTION("with SHIFT it bypasses the device it went down on, or the one left of the gap it went down in")
    {
        using Kind = hal::ControlEvent::Kind;
        host.control({.kind = Kind::Press, .control = hal::Control::Shift}, ++now);
        path({{496, 380}, {520, 372}, {531, 370}}); // CHORUS, 35 lpx across onto COMPRESSOR
        CHECK(inserts[0].bypass);
        CHECK_FALSE(inserts[1].bypass);
        CHECK(shell.current().id == "track.menu");
        path({{514, 380}, {520, 372}}); // the 8 lpx between them: CHORUS again
        CHECK_FALSE(inserts[0].bypass);
        CHECK_FALSE(inserts[1].bypass);
        path({{640, 380}}); // between COMPRESSOR and + ADD
        CHECK_FALSE(inserts[0].bypass);
        CHECK(inserts[1].bypass);
        // Over a gap, under it, right of + ADD and beyond: nothing.
        for (const auto& miss : {std::pair {514.0f, 290.0f}, std::pair {514.0f, 432.0f}, std::pair {766.0f, 380.0f},
                                 std::pair {840.0f, 380.0f}})
        {
            path({miss});
            CHECK_FALSE(inserts[0].bypass);
            CHECK(inserts[1].bypass);
            CHECK(shell.popupDepth() == 0);
        }
        CHECK(shell.current().id == "track.menu");
        host.control({.kind = Kind::Release, .control = hal::Control::Shift}, ++now);
        path({{514, 380}}); // without SHIFT the card opens the rack
        CHECK(shell.current().id == "track.rack");
    }
    SECTION("the device under the finger is outlined until the finger lifts, drags or opens a popup")
    {
        const auto outlined = [&](float x) {
            draw();
            const auto accent = gui::theme::palette(shell.state().skin).accent;
            return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
                return cmd.op == gui::DrawCmd::Op::Stroke && cmd.argb == accent && cmd.rect.x == x &&
                       cmd.rect.y == 310 && cmd.rect.w == 118 && cmd.rect.h == 116;
            });
        };
        REQUIRE_FALSE(outlined(518));
        for (const auto shift : {hal::ControlEvent::Kind::Release, hal::ControlEvent::Kind::Press,
                                 hal::ControlEvent::Kind::Release}) // the gap right of it: only SHIFT + tap acts there
        {
            host.control({.kind = shift, .control = hal::Control::Shift}, ++now);
            host.touch({TouchKind::Down, point(640), point(390)}, ++now);
            CHECK(outlined(518) == (shift == hal::ControlEvent::Kind::Press));
            path({{640, 390}, {640, 434}}); // a drag, so the lift does nothing
        }
        host.touch({TouchKind::Down, point(577), point(390)}, ++now);
        CHECK(outlined(518));
        host.touch({TouchKind::Move, point(607), point(390)}, ++now);
        CHECK(outlined(518));
        SECTION("drags")
        {
            host.touch({TouchKind::Move, point(577), point(434)}, ++now);
            CHECK_FALSE(outlined(518));
        }
        SECTION("opens a popup, which takes the lift")
        {
            REQUIRE(shell.open("fx.select"));
            host.touch({TouchKind::Up, point(577), point(390)}, ++now);
            shell.back();
            REQUIRE(shell.popupDepth() == 0);
            CHECK_FALSE(outlined(518));
        }
    }
    SECTION("past 40 lpx the touch is a swipe and opens nothing")
    {
        path({{451, 390}, {475, 390}, {499, 390}}); // 48 lpx
        CHECK(shell.current().id == "track.menu");
        CHECK(shell.popupDepth() == 0);
        CHECK_FALSE(inserts[0].bypass);
    }
    SECTION("a touch on the chain whose lift goes to a popup leaves nothing behind: MIXER's taps focus it, then open it")
    {
        path({{200, 224}}); // the name row: TRACK NAME, and the row keeps the focus
        REQUIRE(shell.popupDepth() == 1);
        shell.back();
        REQUIRE(shell.popupDepth() == 0);
        draw();
        host.touch({TouchKind::Down, point(451), point(390)}, ++now); // a finger on CHORUS...
        using Kind = hal::ControlEvent::Kind;
        host.control({Kind::Press, hal::Control::SelectorPush}, ++now); // ...while a push opens TRACK NAME
        host.control({Kind::Release, hal::Control::SelectorPush}, ++now);
        REQUIRE(shell.popupDepth() == 1);
        host.touch({TouchKind::Up, point(451), point(390)}, ++now); // the popup takes the lift
        shell.back();
        REQUIRE(shell.popupDepth() == 0);
        REQUIRE(shell.current().id == "track.menu");
        draw();
        path({{990, 380}}); // MIXER: a card's first tap focuses it (the chain's leftover touch would open the rack)
        CHECK(shell.current().id == "track.menu");
        path({{990, 380}});
        CHECK(shell.current().id == "mixer");
    }
}

TEST_CASE("TRACK MENU's chain follows a swipe from where it became one, and a dragged device scrolls back to the start",
          "[app][device-rack]")
{
    using base::FxSlot;
    using model::EffectType;
    using TouchKind = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    // Five devices and + ADD: the chain is 6 x 126 - 8 = 748 lpx in a 496 lpx window, so it scrolls up to 252.
    for (auto [slot, type] : {std::pair{FxSlot::Fx1, EffectType::Chorus}, std::pair{FxSlot::Fx2, EffectType::Compressor},
                              std::pair{FxSlot::Fx3, EffectType::Flanger}, std::pair{FxSlot::Fx4, EffectType::Phaser},
                              std::pair{FxSlot::Fx5, EffectType::Distortion}})
        REQUIRE(domain::selectFxType(bus, static_cast<int>(slot), 0, 0, type));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    const auto path = [&](std::initializer_list<std::pair<float, float>> points) {
        auto it = points.begin();
        host.touch({TouchKind::Down, point(it->first), point(it->second)}, ++now);
        for (++it; it != points.end(); ++it)
            host.touch({TouchKind::Move, point(it->first), point(it->second)}, ++now);
        const auto last = *(points.end() - 1);
        host.touch({TouchKind::Up, point(last.first), point(last.second)}, ++now);
        draw();
    };
    const auto view = [&] { return shell.viewAs<gui::screens::FxSlotsView>("fx.slots"); };
    REQUIRE(shell.open("track.menu"));
    for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
        draw();
    SECTION("a swipe of 240 lpx scrolls the chain 200: the first 40 only made it a swipe")
    {
        const auto before = view()->trackOrder;
        path({{866, 330}, {826, 330}, {626, 330}}); // swipe from the top right of device four, outside the grip
        REQUIRE(shell.current().id == "track.menu");
        CHECK(view()->trackOrder == before);
        // Scrolled 200, the third device spans x 444...562 here; scrolled 240 (a jump by the slop) it would be the fourth.
        path({{546, 380}});
        CHECK(shell.current().id == "track.rack");
        CHECK(shell.state().rackSlot == FxSlot::Fx3);
    }
    SECTION("a device dragged toward the chain's left end scrolls the chain back and moves to the front")
    {
        path({{799, 380}, {445, 380}}); // scroll to the end: the third device is the first in view, at x 392
        REQUIRE(shell.current().id == "track.menu");
        REQUIRE(view()->trackOrder[2] == FxSlot::Fx3);
        // By its grip, down 50 lpx (a drag), then 20 and 32 lpx left into the edge: the chain scrolls back to its start.
        path({{420, 330}, {420, 380}, {400, 380}, {388, 380}});
        CHECK(shell.current().id == "track.menu");
        CHECK(view()->trackOrder[0] == FxSlot::Fx3);
        CHECK(view()->trackOrder[1] == FxSlot::Fx1);
    }
}

TEST_CASE("an EXTERNAL MIDI track's DEVICE CHAIN opens its own inserts", "[app][device-rack][synthInput]")
{
    using base::FxSlot;
    using model::EffectType;
    auto project = std::make_unique<model::Project>(edit::CommandBus {}.project());
    auto& synth = project->scenes[0].tracks[0];
    synth.type = model::TrackType::As1;
    synth.insertFx[0].type = EffectType::PlateReverb;
    synth.insertFx[1].type = EffectType::Chorus;
    synth.insertFx[1].bypass = true;
    synth.insertFx[1].params[2] = 0.625;
    synth.insertFx[2].type = EffectType::TapeEcho;
    std::swap(synth.insertOrder[0], synth.insertOrder[2]);
    edit::CommandBus bus(std::move(project));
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
    REQUIRE(shell.open("track.menu"));
    draw();
    const auto drew = [&](std::string_view label) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label;
        });
    };
    CHECK_FALSE(drew("DEVICE CHAIN"));
    tap(703, 382); // the old rack area belongs to CC3 until the synth returns audio
    REQUIRE(shell.current().id == "track.menu");
    CHECK(shell.strip().model().tab == "CC3");
    shell.values().set("track.synthInput", shell.state().trackScope(), 1);
    draw();
    CHECK(drew("DEVICE CHAIN"));
    tap(703, 382); // the second device: the chain holds three, beside the CC1-CC4 tiles
    REQUIRE(shell.current().id == "track.rack");
    CHECK(shell.state().rackSlot == FxSlot::Fx2);
    CHECK(selectedDevice(dl, 2));
    shell.back();
    draw();
    REQUIRE(shell.current().id == "track.menu");
    REQUIRE(bus.undo()); // undo AUDIO IN while its second device has focus
    draw();
    CHECK_FALSE(drew("DEVICE CHAIN"));
    CHECK(shell.strip().model().tab == "MIDI MIXER");
    REQUIRE(bus.redo());
    draw();
    CHECK(drew("DEVICE CHAIN"));
    const auto& chorus = bus.project().scenes[0].tracks[0].insertFx[1];
    CHECK(chorus.type == EffectType::Chorus);
    CHECK(chorus.bypass);
    CHECK(chorus.params[2] == 0.625);
    CHECK(bus.project().scenes[0].tracks[0].insertOrder[0] == 2);
    tap(703, 382);
    REQUIRE(shell.current().id == "track.rack");
    REQUIRE(bus.undo()); // losing AUDIO inside the device also returns to TRACK MENU
    draw();
    CHECK(shell.current().id == "track.menu");
    CHECK_FALSE(drew("DEVICE CHAIN"));

    const auto bundle = std::filesystem::path(APP_ARTIFACT_DIR) / "midi-audio-off.sixteen";
    REQUIRE(services::store::saveBundle(bus.project(), bundle));
    auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened);
    const auto& saved = reopened.value().project->scenes[0].tracks[0];
    CHECK(saved.synthInput == 0);
    CHECK(saved.insertOrder[0] == 2);
    CHECK(saved.insertFx[2].type == EffectType::TapeEcho);
    CHECK(saved.insertFx[1].bypass);
    CHECK(saved.insertFx[1].params[2] == 0.625);

    shell.state().rackSlot = FxSlot::Send;
    REQUIRE(shell.open("mixer.busFx"));
    draw();
    tap(100, 174); // TRACK is unavailable, the buses still work
    CHECK(shell.state().rackSlot == FxSlot::Send);
    tap(450, 174); // MASTER
    CHECK(shell.state().rackSlot == FxSlot::Master);
    REQUIRE(bus.redo());
    draw();
    tap(100, 174);
    CHECK(shell.state().rackSlot == FxSlot::Fx3); // Tape Echo is first in the restored chain
    REQUIRE(bus.undo());
    draw();
    CHECK(shell.current().id == "mixer");
}

namespace
{
// DEVICE CHAIN with three devices on track 1, on SEND and on MASTER, driven by touch and by the panel's controls.
struct ChainBench
{
    using FxSlot = base::FxSlot;
    using EffectType = model::EffectType;
    using Kind = hal::ControlEvent::Kind;
    using TouchKind = hal::TouchEvent::Kind;
    static constexpr float kMoveEarlierX = 638, kMoveLaterX = 810, kRemoveX = 1160, kKeyY = 182, kDeviceY = 244;

    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, ""};
    gui::DrawList dl;
    double now = 1000;

    ChainBench()
    {
        for (auto [slot, type] : {std::pair{FxSlot::Fx1, EffectType::Chorus}, std::pair{FxSlot::Fx2, EffectType::Compressor},
                                  std::pair{FxSlot::Fx3, EffectType::Flanger}, std::pair{FxSlot::Send, EffectType::Reverb},
                                  std::pair{FxSlot::Send2, EffectType::SendDelay}, std::pair{FxSlot::Send3, EffectType::Chorus},
                                  std::pair{FxSlot::Master, EffectType::Compressor}, std::pair{FxSlot::Master2, EffectType::Distortion},
                                  std::pair{FxSlot::Master3, EffectType::Limiter}})
            REQUIRE(domain::selectFxType(bus, static_cast<int>(slot), 0, 0, type));
    }
    gui::Shell& shell() { return host.shell(); }
    void draw() // as the app does: only what changed is painted again
    {
        now += 300;
        if (! shell().dirty(now))
            return;
        dl.clear();
        shell().frame(dl, now);
    }
    void open(FxSlot slot)
    {
        shell().state().rackSlot = slot;
        REQUIRE(shell().open("track.rack"));
        for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
            draw();
    }
    // The places of `scope` that hold a device, in the order they run.
    std::vector<FxSlot> chain(base::FxScope scope)
    {
        const auto* v = shell().viewAs<gui::screens::FxSlotsView>("fx.slots");
        REQUIRE(v != nullptr);
        std::vector<FxSlot> out;
        for (const auto slot : gui::screens::deviceChain(v, scope))
            if (! gui::screens::fxIsNone(gui::screens::fxSlotOf(v, slot).effect))
                out.push_back(slot);
        return out;
    }
    static float deviceX(int place) { return 28 + 206.0f * static_cast<float>(place) + 60; }
    void touch(TouchKind kind, float x, float y)
    {
        host.touch({kind, static_cast<int>(std::lround(x / gui::touch::kToCanvas)),
                    static_cast<int>(std::lround(y / gui::touch::kToCanvas))}, ++now);
    }
    void path(std::initializer_list<std::pair<float, float>> points)
    {
        touch(TouchKind::Down, points.begin()->first, points.begin()->second);
        for (auto it = points.begin() + 1; it != points.end(); ++it)
            touch(TouchKind::Move, it->first, it->second);
        const auto last = *(points.end() - 1);
        touch(TouchKind::Up, last.first, last.second);
        draw();
    }
    void tap(float x, float y) { path({{x, y}}); }
    void turn(int detents)
    {
        host.control({Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}, ++now);
        draw();
    }
    void shiftTurn(int detents)
    {
        host.control({.kind = Kind::Press, .control = hal::Control::Shift}, ++now);
        turn(detents);
        host.control({.kind = Kind::Release, .control = hal::Control::Shift}, ++now);
    }
    bool drew(std::string_view label) const
    {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label;
        });
    }
    // The outline of the place a dragged device would take.
    bool dropShownOn(int place)
    {
        const auto accent = gui::theme::palette(shell().state().skin).accent;
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Stroke && cmd.argb == accent && cmd.strokeWidth == 3 && cmd.rect.y == 216 &&
                   cmd.rect.x == 28 + 206.0f * static_cast<float>(place) && cmd.rect.w == 194 && cmd.rect.h == 56;
        });
    }
};
using Chain = std::vector<base::FxSlot>;
} // namespace

TEST_CASE("MOVE re-orders SEND's and MASTER's devices as it does a track's, and the selection follows",
          "[app][device-rack][bus-order]")
{
    using base::FxScope;
    using base::FxSlot;
    const auto [scope, first, second, third, name] =
        GENERATE(table<FxScope, FxSlot, FxSlot, FxSlot, std::string>({
            {FxScope::Track, FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3, "TRACK 01"},
            {FxScope::Send, FxSlot::Send, FxSlot::Send2, FxSlot::Send3, "SEND"},
            {FxScope::Master, FxSlot::Master, FxSlot::Master2, FxSlot::Master3, "MASTER"}}));
    CAPTURE(name);
    ChainBench b;
    b.open(first);
    const auto before = b.bus.project();
    const auto changes = [&] { return b.shell().viewAs<gui::screens::FxSlotsView>("fx.slots")->changes; };
    const auto unmoved = changes();
    REQUIRE(b.chain(scope) == Chain {first, second, third});
    b.tap(b.kMoveLaterX, b.kKeyY);
    CHECK(b.chain(scope) == Chain {second, first, third});
    CHECK(changes() != unmoved); // the screen shows an order changed elsewhere too (an undo)
    CHECK(b.shell().state().rackSlot == first);
    CHECK(selectedDevice(b.dl, 2));
    b.tap(b.kMoveLaterX, b.kKeyY);
    CHECK(b.chain(scope) == Chain {second, third, first});
    b.tap(b.kMoveLaterX, b.kKeyY); // last: the key is greyed, though a bus has empty places after it
    CHECK(b.chain(scope) == Chain {second, third, first});
    b.tap(b.kMoveEarlierX, b.kKeyY);
    CHECK(b.chain(scope) == Chain {second, first, third});
    // The row is drawn in the new order: its first device is the one that was second.
    b.tap(b.deviceX(0), b.kDeviceY);
    CHECK(b.shell().state().rackSlot == second);
    for (int step = 0; step < 3; ++step)
        REQUIRE(b.bus.undo());
    CHECK(b.bus.project() == before);
}

TEST_CASE("a device dragged along the rack's row takes the place it is dropped on, as one undo step",
          "[app][device-rack][bus-order]")
{
    using base::FxScope;
    using base::FxSlot;
    const auto [scope, first, second, third] =
        GENERATE(table<FxScope, FxSlot, FxSlot, FxSlot>({
            {FxScope::Track, FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3},
            {FxScope::Send, FxSlot::Send, FxSlot::Send2, FxSlot::Send3},
            {FxScope::Master, FxSlot::Master, FxSlot::Master2, FxSlot::Master3}}));
    CAPTURE(static_cast<int>(scope));
    ChainBench b;
    b.open(second);
    const Chain start {first, second, third};
    REQUIRE(b.chain(scope) == start);
    const auto before = b.bus.project();
    const float x = b.deviceX(0), y = b.kDeviceY;
    using enum hal::TouchEvent::Kind;

    SECTION("the drop place is outlined while the finger moves, and the lift moves the device there")
    {
        b.touch(Down, x, y);
        b.draw();
        CHECK(b.shell().state().rackSlot == first); // selected at the down, as a tap
        CHECK_FALSE(b.dropShownOn(0));
        b.touch(Move, x + 32, y); // still a tap
        b.draw();
        CHECK_FALSE(b.dropShownOn(0));
        b.touch(Move, x + 48, y);
        b.draw();
        CHECK(b.dropShownOn(0));
        b.touch(Move, x + 206, y);
        b.draw();
        CHECK(b.dropShownOn(1));
        CHECK(b.chain(scope) == start); // nothing moves before the lift
        b.touch(Move, x + 412, y);
        b.draw();
        CHECK(b.dropShownOn(2));
        b.touch(Up, x + 412, y);
        b.draw();
        CHECK(b.chain(scope) == Chain {second, third, first});
        CHECK(b.shell().state().rackSlot == first);
        for (int place = 0; place < 3; ++place)
            CHECK_FALSE(b.dropShownOn(place));
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project() == before);
    }
    SECTION("past the last device it takes the last place, and to the left the first")
    {
        b.path({{x, y}, {x + 300, y}, {1240, y}});
        CHECK(b.chain(scope) == Chain {second, third, first});
        b.path({{b.deviceX(2), y}, {200, y}, {4, y}});
        CHECK(b.chain(scope) == start);
    }
    SECTION("a tap that wanders 30 px selects the device and moves nothing")
    {
        b.path({{x, y}, {x + 20, y + 10}, {x + 48, y - 48}});
        CHECK(b.shell().state().rackSlot == first);
        CHECK(b.bus.project() == before);
    }
    SECTION("the on / bypassed dot's end of the device only toggles BYPASS")
    {
        b.path({{212, y}, {212 + 206, y}});
        CHECK(b.chain(scope) == start);
        CHECK(domain::fxSlotOf(b.bus.project(), static_cast<int>(first), 0, 0).bypass);
    }
    SECTION("lifted well off the row, the device stays")
    {
        b.path({{x, y}, {x + 206, y}, {x + 206, y + 120}});
        CHECK(b.chain(scope) == start);
    }
    SECTION("a popup, another track or another edit of the chain ends the drag")
    {
        b.touch(Down, x, y);
        b.touch(Move, x + 206, y);
        b.draw();
        REQUIRE(b.dropShownOn(1));
        SECTION("a popup opened and closed")
        {
            REQUIRE(b.shell().open("fx.select"));
            b.shell().back();
        }
        SECTION("another track") { b.shell().selectTrack(2); }
        SECTION("the device removed")
        {
            REQUIRE(domain::selectFxType(b.bus, static_cast<int>(first), 0, 0, model::EffectType::Off));
        }
        const auto kept = b.chain(scope);
        b.draw();
        CHECK_FALSE(b.dropShownOn(1));
        b.touch(Move, x + 412, y);
        b.touch(Up, x + 412, y);
        b.draw();
        CHECK(b.chain(scope) == kept);
    }
}

TEST_CASE("SEND's amount still follows a drag along its rail beside the devices", "[app][device-rack][bus-order]")
{
    ChainBench b;
    b.open(base::FxSlot::Send);
    b.path({{1010, 244}, {1099, 244}});
    CHECK(b.bus.project().scenes[0].tracks[0].send.amount == 64);
    CHECK(b.chain(base::FxScope::Send) == Chain {base::FxSlot::Send, base::FxSlot::Send2, base::FxSlot::Send3});
}

TEST_CASE("SHIFT + turn moves the selected device one place per detent on every chain", "[app][device-rack][bus-order]")
{
    using base::FxScope;
    using base::FxSlot;
    const auto [scope, first, second, third] =
        GENERATE(table<FxScope, FxSlot, FxSlot, FxSlot>({
            {FxScope::Track, FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3},
            {FxScope::Send, FxSlot::Send, FxSlot::Send2, FxSlot::Send3},
            {FxScope::Master, FxSlot::Master, FxSlot::Master2, FxSlot::Master3}}));
    CAPTURE(static_cast<int>(scope));
    ChainBench b;
    const bool bands = GENERATE(false, true);
    if (bands)
        REQUIRE(domain::selectFxType(b.bus, static_cast<int>(first), 0, 0, model::EffectType::DynamicEq));
    b.open(first);
    const auto before = b.bus.project();
    if (bands) // the turn picks a band of DYNAMIC EQ, on either page, until the device itself is tapped
    {
        b.shiftTurn(1);
        CHECK(b.bus.project() == before);
        b.tap(b.deviceX(0), b.kDeviceY);
    }
    b.shiftTurn(1);
    CHECK(b.chain(scope) == Chain {second, first, third});
    b.shiftTurn(-1);
    CHECK(b.chain(scope) == Chain {first, second, third});
    b.shiftTurn(5); // it stops at the last device
    CHECK(b.chain(scope) == Chain {second, third, first});
    CHECK(b.shell().state().rackSlot == first);
    b.shiftTurn(1);
    CHECK(b.chain(scope) == Chain {second, third, first});
    REQUIRE(b.bus.undo()); // each turn is one step
    CHECK(b.chain(scope) == Chain {first, second, third});
    REQUIRE(b.bus.undo());
    REQUIRE(b.bus.undo());
    CHECK(b.bus.project() == before);
    // A focused device takes the selector's focus with it: one detent and a push select the device before it.
    b.tap(b.deviceX(0), b.kDeviceY);
    b.shiftTurn(2);
    REQUIRE(b.chain(scope) == Chain {second, third, first});
    b.turn(-1);
    b.host.control({ChainBench::Kind::Press, hal::Control::SelectorPush}, ++b.now);
    b.host.control({ChainBench::Kind::Release, hal::Control::SelectorPush}, ++b.now);
    CHECK(b.shell().state().rackSlot == third);
}

TEST_CASE("SHIFT + turn moves the device under the selector's ring, not the one still open", "[app][device-rack][bus-order]")
{
    using base::FxScope;
    using base::FxSlot;
    const auto [scope, first, second, third] =
        GENERATE(table<FxScope, FxSlot, FxSlot, FxSlot>({
            {FxScope::Track, FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3},
            {FxScope::Send, FxSlot::Send, FxSlot::Send2, FxSlot::Send3},
            {FxScope::Master, FxSlot::Master, FxSlot::Master2, FxSlot::Master3}}));
    CAPTURE(static_cast<int>(scope));
    ChainBench b;
    b.open(first);
    const auto before = b.bus.project();
    b.turn(1); // the ring is on the second device; the first is still open
    REQUIRE(b.shell().state().rackSlot == first);

    SECTION("it opens and moves, and the ring goes with it")
    {
        b.shiftTurn(1);
        CHECK(b.chain(scope) == Chain {first, third, second});
        CHECK(b.shell().state().rackSlot == second);
        b.shiftTurn(-2);
        CHECK(b.chain(scope) == Chain {second, first, third});
        REQUIRE(b.bus.undo());
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project() == before);
    }
    SECTION("an empty place has nothing to move")
    {
        b.turn(2);
        b.shiftTurn(-1);
        b.shiftTurn(1);
        CHECK(b.bus.project() == before);
        CHECK(b.shell().state().rackSlot == first);
    }
    SECTION("with the ring on a rack key it is the open device that moves")
    {
        b.turn(-2);
        b.shiftTurn(1);
        CHECK(b.chain(scope) == Chain {second, first, third});
        CHECK(b.shell().state().rackSlot == first);
    }
}

TEST_CASE("a drag in the rack passes devices, not the empty place a removed one left", "[app][device-rack][bus-order]")
{
    using base::FxScope;
    using base::FxSlot;
    const auto [scope, first, second, third] =
        GENERATE(table<FxScope, FxSlot, FxSlot, FxSlot>({
            {FxScope::Send, FxSlot::Send, FxSlot::Send2, FxSlot::Send3},
            {FxScope::Master, FxSlot::Master, FxSlot::Master2, FxSlot::Master3}}));
    CAPTURE(static_cast<int>(scope));
    ChainBench b;
    b.open(second);
    b.tap(b.kRemoveX, b.kKeyY);
    REQUIRE(b.chain(scope) == Chain {first, third});
    const auto before = b.bus.project();
    const float y = b.kDeviceY;
    using enum hal::TouchEvent::Kind;
    // From either side: over the empty place the device keeps its own, and past it takes the other device's.
    for (const auto& [from, step] : {std::pair {0, 1}, std::pair {2, -1}})
    {
        CAPTURE(from);
        const float x = b.deviceX(from), place = 206.0f * static_cast<float>(step);
        b.touch(Down, x, y);
        b.touch(Move, x + place, y);
        b.draw();
        CHECK(b.dropShownOn(from));
        CHECK_FALSE(b.dropShownOn(1));
        b.touch(Up, x + place, y);
        b.draw();
        CHECK(b.bus.project() == before);
        CHECK(b.bus.undoLabel() != "MOVE DEVICE");
        b.touch(Down, x, y);
        b.touch(Move, x + 2 * place, y);
        b.draw();
        CHECK(b.dropShownOn(from + 2 * step));
        b.touch(Up, x + 2 * place, y);
        b.draw();
        CHECK(b.chain(scope) == Chain {third, first});
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project() == before);
        b.draw();
    }
}

TEST_CASE("a bus the FX mode leaves out is named as a whole, whichever device is open", "[app][device-rack][bus-order]")
{
    const bool send = GENERATE(true, false);
    CAPTURE(send);
    ChainBench b;
    b.open(send ? base::FxSlot::Send3 : base::FxSlot::Master3);
    b.tap(b.kMoveEarlierX, b.kKeyY); // it runs second now, though its address is still the third
    REQUIRE(b.shell().command({"fx.setMode", 0, static_cast<int>(send ? model::FxMode::Master : model::FxMode::Send)}));
    b.draw();
    CHECK(b.drew(send ? "SEND FX is inactive in FX mode MASTER" : "MASTER FX is inactive in FX mode SEND"));
}
