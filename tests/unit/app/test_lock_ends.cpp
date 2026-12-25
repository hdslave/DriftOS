// Lock end modes in the app (model/LockEnds.h, after tristantinus's SP-16 APP): with a step held, a tap on a locked
// column of the strip cycles its lock (the mixer's STEP ↔ LATCH, an insert knob's STEP → LATCH → RING; one undo step
// a tap), the strip tags a LATCH lock, a knob edit keeps the mode; the other locks take no modes.
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/render/DrawList.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <string_view>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
namespace L = gui::layout;

namespace
{
constexpr unsigned kStepLatch = 1u << gui::ParamSource::kLockStep | 1u << gui::ParamSource::kLockLatch;
constexpr unsigned kStepLatchRing = kStepLatch | 1u << gui::ParamSource::kLockRing;

struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void touch(float x, float y)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        e.source = hal::kSourceVirtual; // as GuiHost::touch
        e.value = gui::touch::kDown;
        gui.control(e, now);
        e.value = gui::touch::kUp;
        gui.control(e, now += 10);
    }
    void tapColumn(int n0) { touch(L::columnX(n0) + L::columnW / 2, L::stripY + L::tabH + 40); }
    gui::DrawList draw;
    void frame()
    {
        draw.clear();
        gui.shell().frame(draw, now);
    }
    model::LockChange change(int step0, model::LockSlot slot) const
    {
        const auto* l = bus.project().scenes[0].patterns[0].lock(step0, 0, slot);
        REQUIRE(l != nullptr);
        return l->change;
    }
};

struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    Area()
    {
        ctx.bus = &bus;
        app::registerTrackArea(router, ctx);
    }
};
} // namespace

TEST_CASE("lock ends in the app: a held step's tap on a locked column cycles STEP and LATCH", "[app][lockend]")
{
    Rig r;
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("home"));
    auto& values = shell.values();
    constexpr std::string_view volume = "track.volume";
    CHECK(values.lockEnds(volume) == kStepLatch);
    CHECK(values.lockEnds("track.pan") == kStepLatch);
    CHECK(values.lockEnds("send.amount") == kStepLatch);
    CHECK(values.lockEnds("playback.pitch") == 0u); // a lock that acts at its note: STEP only
    CHECK(values.lockEndOf(volume, 0, 3) == -1);
    r.ev(Kind::Press, Control::Step3); // the lock belongs to an existing trigger
    r.ev(Kind::Release, Control::Step3, 0);
    values.setLock(volume, 0, 3, 50);
    CHECK(values.lockEndOf(volume, 0, 3) == gui::ParamSource::kLockStep);

    r.tapColumn(0); // no step held: nothing
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Revert);

    r.ev(Kind::Press, Control::Step3);
    REQUIRE(shell.state().stepHeld > 0);
    r.frame();
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].locked);
    CHECK(shell.strip().model().columns[0].subReadout.empty());
    r.tapColumn(0);
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Hold);
    CHECK(values.lockEndOf(volume, 0, 3) == gui::ParamSource::kLockLatch);
    r.frame();
    CHECK(shell.strip().model().columns[0].subReadout == "LATCH");

    r.ev(Kind::Turn, Control::Knob1, 2); // an edit of the value keeps the mode
    float v = 0;
    REQUIRE(values.lockOf(volume, 0, 3, v));
    CHECK(v == 52);
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Hold);

    r.tapColumn(1); // PAN holds no lock on the step: nothing
    CHECK(values.lockEndOf("track.pan", 0, 3) == -1);
    r.tapColumn(0); // back to STEP
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Revert);
    r.ev(Kind::Release, Control::Step3, 0);
    REQUIRE(r.bus.undo()); // the last tap
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Hold);
    values.setLockEnd(volume, 0, 3, gui::ParamSource::kLockRing); // the mixer's locks have no RING: refused
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Hold);
}

TEST_CASE("lock ends in the app: an insert knob's lock cycles STEP, LATCH and RING; held steps follow the first one's",
          "[app][lockend]")
{
    Area a;
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(a.router.view("fx.select"));
    REQUIRE(sel != nullptr);
    int delay = -1;
    for (std::size_t i = 0; i < sel->insert.size(); ++i)
        if (sel->insert[i].icon == "delay")
            delay = static_cast<int>(i);
    REQUIRE(a.router.command({"fx.select", 0, 0, delay}));
    auto& values = a.router.values();
    constexpr std::string_view time = "fx1.delay.time";
    CHECK(values.lockEnds(time) == kStepLatchRing);
    const auto change = [&](int step0) {
        const auto* l = a.bus.project().scenes[0].patterns[0].lock(step0, 0, model::LockSlot::Fx1P1);
        REQUIRE(l != nullptr);
        return l->change;
    };
    values.setLock(time, 0, 3, 0.5f);
    values.setLock(time, 0, 5, 0.1f);
    const std::uint64_t held = 1u << 2 | 1u << 4 | 1u << 6; // steps 3, 5 and 7 (7 holds no lock)
    CHECK(values.cycleLockEnd(time, 0, held));
    CHECK(change(2) == model::LockChange::Hold);
    CHECK(change(4) == model::LockChange::Hold);
    CHECK(a.bus.project().scenes[0].patterns[0].lock(6, 0, model::LockSlot::Fx1P1) == nullptr);
    values.setLock(time, 0, 3, 0.6f); // a value edit keeps it
    CHECK(change(2) == model::LockChange::Hold);
    values.setLockEnd(time, 0, 5, gui::ParamSource::kLockStep);
    CHECK(values.cycleLockEnd(time, 0, held)); // step 3 decides: LATCH → RING for both
    CHECK(change(2) == model::LockChange::Ring);
    CHECK(change(4) == model::LockChange::Ring);
    CHECK(values.lockEndOf(time, 0, 3) == gui::ParamSource::kLockRing);
    CHECK(values.cycleLockEnd(time, 0, held)); // RING → STEP
    CHECK(change(2) == model::LockChange::Revert);
    CHECK(change(4) == model::LockChange::Revert);
    CHECK_FALSE(values.cycleLockEnd(time, 0, 1u << 6)); // no lock on the held step
    CHECK(values.cycleLockEnd(time, 0, held)); // STEP → LATCH for both: one undo step
    CHECK(change(2) == model::LockChange::Hold);
    CHECK(change(4) == model::LockChange::Hold);
    REQUIRE(a.bus.undo());
    CHECK(change(2) == model::LockChange::Revert);
    CHECK(change(4) == model::LockChange::Revert);
    values.setLockEnd(time, 0, 3, gui::ParamSource::kLockRing);
    CHECK(values.clearLocks(time, 0, held) == 2); // SHIFT + tap: off all of them, one undo step with the end modes
    CHECK(values.lockEndOf(time, 0, 3) == -1);
    CHECK(values.lockEndOf(time, 0, 5) == -1);
    CHECK(values.clearLocks(time, 0, held) == 0);
    REQUIRE(a.bus.undo());
    CHECK(change(2) == model::LockChange::Ring);
    CHECK(change(4) == model::LockChange::Revert);
}

TEST_CASE("lock ends in the app: a tap with several held steps is one undo step", "[app][lockend]")
{
    Rig r;
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("home"));
    auto& values = shell.values();
    constexpr std::string_view volume = "track.volume";
    values.setLock(volume, 0, 3, 50);
    values.setLock(volume, 0, 5, 60);
    const std::uint64_t held = 1u << 2 | 1u << 4;
    CHECK(values.cycleLockEnd(volume, 0, held));
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Hold);
    CHECK(r.change(4, model::LockSlot::Volume) == model::LockChange::Hold);
    REQUIRE(r.bus.undo());
    CHECK(r.change(2, model::LockSlot::Volume) == model::LockChange::Revert);
    CHECK(r.change(4, model::LockSlot::Volume) == model::LockChange::Revert);
    float v = 0;
    REQUIRE(values.lockOf(volume, 0, 5, v)); // the locks themselves stay
    CHECK(v == 60);
}
