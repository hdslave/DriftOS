// DELAY's KILL INPUT (the model's type2, a momentary Bool option in cell 2): the option row, the panel's
// press-and-hold (a hold cuts the delay's input on the engine instance at once; a tap toggles the saved latch), its end
// when the release cannot reach the panel, and the engine's live-option path, with a running engine.
// The audio behaviour is in tests/unit/fx/test_fx_delay.cpp.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/FxSlot.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/InsertDelay.h"
#include "gui/core/Shell.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/sequence/QuantizePopup.h"
#include "gui/theme/Skin.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    std::unique_ptr<app::GuiHost> gui;
    gui::DrawList dl;
    double now = 1000.0;

    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        gui = std::make_unique<app::GuiHost>(bus, &host, APP_SOURCE_DIR "/resources/atlas");
    }
    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            host.engine().process(io);
        }
        host.collect();
        host.takeFeed();
        bus.flush();
        if (gui)
            gui->router().frame(now + 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return gui->router().command({id, a, b, c}); }
    void touch(hal::TouchEvent::Kind kind, int x, int y, std::int64_t timeNs)
    {
        hal::TouchEvent e;
        e.kind = kind;
        e.x = x;
        e.y = y;
        e.timeNs = timeNs;
        gui->touch(e, now += 1);
    }
    const gui::DrawList& frame()
    {
        dl.clear();
        now += 100;
        gui->shell().frame(dl, now);
        return dl;
    }
    fx::InsertDelay* delay()
    {
        const auto types = host.engine().fx().types(fx::SlotKind::Insert);
        const int type = fx::typeIndexOf(types, "delay");
        if (type < 0)
            return nullptr;
        auto& proc = host.engine().fx().slot(engine::fxbank::insertSlot(0, 0));
        auto* shell = proc.shell(type);
        return shell != nullptr ? dynamic_cast<fx::InsertDelay*>(shell->effect()) : nullptr;
    }
};
} // namespace

TEST_CASE("fx delay: KILL INPUT is a momentary option; hold cuts the engine input, tap latches it", "[app][fx][delay]")
{
    Rig r;
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::InsertDelay));
    r.run(8);
    auto* effect = r.delay();
    REQUIRE(effect != nullptr);
    CHECK_FALSE(effect->killInput());

    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.gui->router().view("fx.slots"));
    REQUIRE(slots != nullptr);
    const auto& option = slots->slots[0].options[2];
    CHECK(option.key == "fx1.delay.type2");
    CHECK(option.cell == 2);
    CHECK(option.control == gui::screens::FxOptionView::Control::Toggle);
    CHECK(option.momentary);
    auto& values = r.gui->router().values();
    const auto* spec = values.spec("fx1.delay.type2");
    REQUIRE(spec != nullptr);
    CHECK(spec->label == "KILL INPUT");
    CHECK(spec->kind == gui::ColumnSpec::Kind::Bool);
    CHECK(values.get("fx1.delay.type2", 0) == 0.0f);
    // MODE (option 1) is not momentary: the live command refuses it.
    CHECK_FALSE(r.cmd("fx.optionLive", 0, 0, (1 << 1) | 1));

    auto& shell = r.gui->shell();
    shell.state().scene = 1;
    shell.selectTrack(1);
    shell.home();
    REQUIRE(shell.open("track.fx1"));
    const auto& draw = r.frame();
    bool label = false;
    for (const auto& c : draw.commands())
        label = label || (c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == "KILL INPUT");
    CHECK(label);

    // The KILL INPUT cell: cell 2 of the option row (24 + 208·2 … 192 wide, y 240) on the 800 × 480 logical screen.
    constexpr int kx = 335, ky = 175;
    // Press and hold (0.6 s): the engine's instance is cut while held, the stored latch stays off.
    r.touch(hal::TouchEvent::Kind::Down, kx, ky, 1'000'000'000);
    r.run(2);
    CHECK(effect->killInput());
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 0);
    r.touch(hal::TouchEvent::Kind::Up, kx, ky, 1'600'000'000);
    r.run(2);
    CHECK_FALSE(effect->killInput());
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 0);

    // A tap (0.1 s) toggles the stored latch on: the model edit and the live value agree, and the slot keeps it.
    r.touch(hal::TouchEvent::Kind::Down, kx, ky, 2'000'000'000);
    r.run(2);
    CHECK(effect->killInput());
    r.touch(hal::TouchEvent::Kind::Up, kx, ky, 2'100'000'000);
    r.run(2);
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 1);
    CHECK(effect->killInput());
    CHECK(values.get("fx1.delay.type2", 0) == 1.0f);
    // A second tap latches it off again.
    r.touch(hal::TouchEvent::Kind::Down, kx, ky, 3'000'000'000);
    r.touch(hal::TouchEvent::Kind::Up, kx, ky, 3'100'000'000);
    r.run(2);
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 0);
    CHECK_FALSE(effect->killInput());
    // A slot holding another effect refuses the delay's live option.
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::Reverb));
    r.run(2);
    CHECK_FALSE(r.cmd("fx.optionLive", 0, 0, (2 << 1) | 1));
}

TEST_CASE("fx delay: KILL INPUT ends when its release cannot reach the panel", "[app][fx][delay]")
{
    // The release goes elsewhere once the screen is left or a popup is over it: the hold ends there and then, at the
    // stored latch, and the release that follows edits nothing.
    const bool latched = GENERATE(false, true);
    const int how = GENERATE(0, 1, 2, 3, 4);
    CAPTURE(latched, how);
    Rig r;
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::InsertDelay));
    if (latched)
        REQUIRE(domain::setFxOption(r.bus, 0, 0, 0, "type2", 1));
    r.run(8);
    auto* effect = r.delay();
    REQUIRE(effect != nullptr);
    CHECK(effect->killInput() == latched);
    auto& shell = r.gui->shell();
    shell.state().scene = 1;
    shell.selectTrack(1);
    shell.home();
    REQUIRE(shell.open("track.fx1"));
    (void) r.frame();
    constexpr int kx = 335, ky = 175;
    r.touch(hal::TouchEvent::Kind::Down, kx, ky, 1'000'000'000);
    r.run(2);
    REQUIRE(effect->killInput());
    switch (how)
    {
        case 0: shell.home(); break;
        case 1: REQUIRE(shell.open("mixer.meter")); break;
        case 2: shell.back(); break;
        case 3: r.gui.reset(); break; // the app closes
        default: gui::screens::openQuantizePopup(shell, 0, base::stepBit(0)); break; // any popup over the panel
    }
    if (r.gui)
        (void) r.frame();
    r.run(2);
    CHECK(effect->killInput() == latched);
    if (! r.gui)
        return;
    r.touch(hal::TouchEvent::Kind::Up, kx, ky, 1'100'000'000); // as short as a tap
    r.run(4);
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == (latched ? 1 : 0));
    CHECK(effect->killInput() == latched);
}

TEST_CASE("fx delay: KILL INPUT follows the selector's push in the device chain", "[app][fx][delay]")
{
    using Kind = hal::ControlEvent::Kind;
    Rig r;
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::InsertDelay));
    r.run(8);
    auto* effect = r.delay();
    REQUIRE(effect != nullptr);
    auto& shell = r.gui->shell();
    shell.state().scene = 1;
    shell.selectTrack(1);
    shell.state().rackSlot = base::FxSlot::Fx1;
    shell.home();
    REQUIRE(shell.open("track.rack"));
    (void) r.frame();
    const auto push = [&](Kind kind, std::int64_t timeNs) {
        r.gui->control({.kind = kind, .control = hal::Control::SelectorPush, .timeNs = timeNs}, r.now += 1);
        r.run(2);
    };
    r.gui->control({.kind = Kind::Turn, .control = hal::Control::Selector, .value = 40}, r.now += 1); // the last stop
    (void) r.frame();
    push(Kind::Press, 1'000'000'000);
    CHECK(effect->killInput());
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 0);
    push(Kind::Release, 1'600'000'000);
    CHECK_FALSE(effect->killInput());
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 0);
    push(Kind::Press, 2'000'000'000); // a short push latches it
    push(Kind::Release, 2'100'000'000);
    CHECK(effect->killInput());
    CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type2 == 1);
}

TEST_CASE("fx delay: KILL INPUT gallery frame (SP-16 CLASSIC)", "[.][delay-gallery]")
{
    Rig r;
    r.gui->router().values().set("ui.theme", 0, 3.0f); // SP-16 CLASSIC
    r.gui->shell().state().skin = gui::theme::Skin::Classic;
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::InsertDelay));
    domain::setFxKnob(r.bus, 0, 0, 0, 0, 0.33); // TIME
    domain::setFxKnob(r.bus, 0, 0, 0, 1, 0.97); // FEEDBACK
    domain::setFxKnob(r.bus, 0, 0, 0, 2, 0.55); // HI CUT
    domain::setFxKnob(r.bus, 0, 0, 0, 5, 0.65); // MIX
    REQUIRE(domain::setFxOption(r.bus, 0, 0, 0, "type1", 1)); // TAPE
    REQUIRE(domain::setFxOption(r.bus, 0, 0, 0, "type2", 1)); // KILL INPUT latched on
    r.run(4);
    auto& shell = r.gui->shell();
    shell.state().scene = 1;
    shell.selectTrack(1);
    shell.home();
    REQUIRE(shell.open("track.fx1"));
    platform::shared::MemorySurface surface({800, 480});
    double t = 2000.0;
    for (int i = 0; i < 8; ++i) // load the atlas, then let the slide into the panel settle
        (void) r.gui->frame(surface, t += 200.0);
    const std::string path = std::string(APP_ARTIFACT_DIR) + "/delay-kill-classic.ppm";
    REQUIRE(r.gui->writeScreenshot(path));

    // The same device on track 1 open in the DEVICE CHAIN (TRACK MENU's track.rack): the rack's device row and panel.
    shell.state().rackSlot = base::FxSlot::Fx1;
    shell.home();
    REQUIRE(shell.open("track.rack"));
    for (int i = 0; i < 8; ++i)
        (void) r.gui->frame(surface, t += 200.0);
    REQUIRE(r.gui->writeScreenshot(std::string(APP_ARTIFACT_DIR) + "/delay-kill-device-chain.ppm"));
}
