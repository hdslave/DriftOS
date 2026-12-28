// MULTI MODE FILTER's response-diagram touch control (FilterTouch.h; EffectScreens' filterGrab/filterDragMove):
// the cut-off line handle drags CUT OFF (x) and RESONANCE (y) through the real CommandBus, GuiHost, Shell, FxKeys and
// EffectPanel across FX1-FX3, SEND and MASTER.
#include "app/GuiHost.h"
#include "base/FxSlot.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/FilterTouch.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/theme/Skin.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>

namespace
{
namespace fxvis = gui::screens::fxvis;

struct Bench
{
    edit::CommandBus bus;
    app::GuiHost host;
    explicit Bench() : host{bus, nullptr, APP_SOURCE_DIR "/resources/atlas"} {}
    gui::DrawList dl;
    double now = 1000.0;

    gui::Shell& shell() { return host.shell(); }
    const gui::DrawList& render()
    {
        dl.clear();
        now += 100.0;
        shell().frame(dl, now);
        return dl;
    }
    static constexpr float kRackDrop = 40.0f;
    float drop = 0.0f;
    gui::RectF zone() const
    {
        return {fxvis::kZone.x, 304 + drop, fxvis::kZone.w, drop ? 264.0f : 304.0f};
    }
    static int panelCoord(float canvas) { return static_cast<int>(std::lround(canvas / gui::touch::kToCanvas)); }
    void down(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Down, panelCoord(cx), panelCoord(cy)}, ++now); }
    void move(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Move, panelCoord(cx), panelCoord(cy)}, ++now); }
    void up(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Up, panelCoord(cx), panelCoord(cy)}, ++now); }

    std::string findReadoutPill(float& pillX) const
    {
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text)
                continue;
            const auto z = zone();
            if (c.rect.x >= z.x && c.rect.x <= z.right() && c.rect.y >= z.y && c.rect.y <= z.y + 34.0f)
            {
                pillX = c.rect.x;
                return std::string(dl.textOf(c));
            }
        }
        return {};
    }

    bool openSlot(base::FxSlot slot, model::EffectType type, int scene = 0, int track = 0)
    {
        const int slotIdx = static_cast<int>(slot);
        if (! domain::selectFxType(bus, slotIdx, scene, track, type))
            return false;
        if (slot == base::FxSlot::Send || slot == base::FxSlot::Master)
            host.router().command({"fx.setMode", scene, slot == base::FxSlot::Send ? 1 : 2, 0});
        shell().state().scene = scene + 1;
        shell().selectTrack(track + 1);
        shell().home();
        const std::string_view screen = slot == base::FxSlot::Fx1   ? "track.fx1"
                                        : slot == base::FxSlot::Fx2 ? "track.fx2"
                                        : slot == base::FxSlot::Fx3 ? "track.fx3"
                                                                    : "mixer.busFx";
        const bool onBus = slot == base::FxSlot::Send || slot == base::FxSlot::Master;
        if (onBus)
            shell().state().rackSlot = slot;
        drop = onBus ? kRackDrop : 0.0f;
        if (! shell().open(screen))
            return false;
        render();
        return true;
    }
};

constexpr base::FxSlot kAllSlots[] = {base::FxSlot::Fx1, base::FxSlot::Fx2, base::FxSlot::Fx3, base::FxSlot::Send,
                                      base::FxSlot::Master};

float filterLineX(const Bench& b, float cutoff01)
{
    const auto z = b.zone();
    return fxvis::logX(fxvis::filterFrequencyFrom01(cutoff01), z.x + 24.0f, z.right() - 24.0f);
}

// A ParamSource layer that only reports live (engine-modulated) values, like the engine's FX feed.
struct LiveLayer final : gui::ParamSource
{
    std::map<std::pair<std::string, std::uint16_t>, float> live;
    std::uint32_t serial = 1;
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}
    bool liveOf(std::string_view key, std::uint16_t scope, float& value) const override
    {
        const auto it = live.find({std::string(key), scope});
        if (it == live.end())
            return false;
        value = it->second;
        return true;
    }
    std::uint32_t liveSerial() const override { return serial; }
};
} // namespace

TEST_CASE("fx filter touch: the cut-off line drags CUT OFF horizontally and RESONANCE vertically in every slot",
          "[app][fx][filter-touch]")
{
    for (const auto slot : kAllSlots)
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::MultiModeFilter));
        const int slotIdx = static_cast<int>(slot);
        const auto& fx = domain::fxSlotOf(b.bus.project(), slotIdx, 0, 0);
        const double baseC = fx.params[0], baseQ = fx.params[2];
        const float x = filterLineX(b, static_cast<float>(baseC));
        const float y = b.zone().y + 90.0f;

        // Zero-motion grab leaves the stored values untouched.
        b.down(x, y);
        b.move(x, y);
        CHECK(fx.params[0] == Catch::Approx(baseC).margin(1e-4));
        CHECK(fx.params[2] == Catch::Approx(baseQ).margin(1e-4));

        // Drag right 180 lpx: CUT OFF rises by about 180 / (plot width) on the log axis.
        b.move(x + 180.0f, y);
        CHECK(fx.params[0] > baseC + 0.13);
        CHECK(fx.params[0] < baseC + 0.18);
        const double movedC = fx.params[0];

        // Drag up 40 lpx: RESONANCE rises (Q × about 6 at the 2.5 lpx/dB default scale), CUT OFF unchanged.
        b.move(x + 180.0f, y - 40.0f);
        CHECK(fx.params[2] > baseQ + 0.25);
        CHECK(fx.params[2] < baseQ + 0.45);
        CHECK(fx.params[0] == Catch::Approx(movedC).margin(1e-4));

        const auto hot = [&] {
            for (const auto& c : b.dl.commands())
                if (c.rect.y >= b.zone().y && c.rect.y <= b.zone().bottom() && c.radius == fxvis::kFilterHotRadius &&
                    c.rect.w == 2 * fxvis::kFilterHotRadius)
                    return true;
            return false;
        };
        // The strip shows both live values throughout the drag.
        b.render();
        float pillX = 0;
        CHECK(hot());
        CHECK(b.findReadoutPill(pillX).empty());
        b.up(x + 180.0f, y - 40.0f);
        b.render();
        CHECK_FALSE(hot());
    }
}

TEST_CASE("fx filter touch: TYPE OFF and AUTO WAH's diagram ignore the grab", "[app][fx][filter-touch]")
{
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::MultiModeFilter));
    const auto& fx = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const float x = filterLineX(b, static_cast<float>(fx.params[0]));
    const float y = b.zone().y + 90.0f;

    REQUIRE(domain::setFxOption(b.bus, 0, 0, 0, "type1", 3)); // OFF
    b.render();
    const double cBefore = fx.params[0], qBefore = fx.params[2];
    b.down(x, y);
    b.move(x + 120.0f, y - 30.0f);
    b.up(x + 120.0f, y - 30.0f);
    CHECK(fx.params[0] == Catch::Approx(cBefore));
    CHECK(fx.params[2] == Catch::Approx(qBefore));

    // AUTO WAH draws the same filterCurve kind but its own parameters; the filter's touch does not take it and its
    // diagram draws no touch handle.
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::AutoWah));
    int handles = 0;
    for (const auto& c : b.dl.commands())
        handles += c.op == gui::DrawCmd::Op::Fill && c.radius == fxvis::kFilterHandleRadius &&
                           c.rect.w == 2 * c.radius
                       ? 1
                       : 0;
    CHECK(handles == 0);
    const auto& autoWah = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const auto paramsBefore = autoWah.params;
    b.down(x, y);
    b.move(x + 120.0f, y - 30.0f);
    b.up(x + 120.0f, y - 30.0f);
    CHECK(autoWah.params == paramsBefore);
}

TEST_CASE("fx filter touch: held steps lock CUT OFF and RESONANCE; bus slots refuse without mutating the base",
          "[app][fx][filter-touch]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;

    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::MultiModeFilter));
    const auto& fx = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const double baseC = fx.params[0], baseQ = fx.params[2];
    b.host.control({Press, Step3}, ++b.now);
    b.host.control({Press, Step5}, ++b.now);
    b.render();
    const float x = filterLineX(b, static_cast<float>(baseC));
    const float y = b.zone().y + 90.0f;
    b.down(x, y);
    b.move(x - 150.0f, y - 24.0f);
    CHECK(b.shell().state().stepKeyHold(3).edited);
    CHECK(b.shell().state().stepKeyHold(5).edited);
    CHECK(fx.params[0] == Catch::Approx(baseC));
    CHECK(fx.params[2] == Catch::Approx(baseQ));
    const auto& pat = b.bus.project().scenes[0].patterns[0];
    const auto* c3 = pat.lock(2, 0, model::LockSlot::Fx1P1);
    const auto* q3 = pat.lock(2, 0, model::LockSlot::Fx1P3);
    const auto* c5 = pat.lock(4, 0, model::LockSlot::Fx1P1);
    const auto* q5 = pat.lock(4, 0, model::LockSlot::Fx1P3);
    REQUIRE(c3 != nullptr);
    REQUIRE(q3 != nullptr);
    REQUIRE(c5 != nullptr);
    REQUIRE(q5 != nullptr);
    CHECK(c3->value == Catch::Approx(c5->value));
    CHECK(q3->value == Catch::Approx(q5->value));
    CHECK(c3->value < baseC - 0.08);
    CHECK(q3->value > baseQ + 0.10);

    // Releasing a step mid-drag cancels the drag: no further locks or base edit.
    const double lockedC3 = c3->value;
    b.host.control({Release, Step5}, ++b.now);
    b.move(x + 200.0f, y + 40.0f);
    CHECK(fx.params[0] == Catch::Approx(baseC));
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1)->value == Catch::Approx(lockedC3));
    b.up(x + 200.0f, y + 40.0f);
    b.host.control({Release, Step3}, ++b.now);

    // A bus slot's parameters are not lockable: with a step held the touch is swallowed and changes nothing.
    Bench busBench;
    REQUIRE(busBench.openSlot(base::FxSlot::Send, model::EffectType::MultiModeFilter));
    const auto& send = domain::fxSlotOf(busBench.bus.project(), static_cast<int>(base::FxSlot::Send), 0, 0);
    const double sendC = send.params[0], sendQ = send.params[2];
    busBench.host.control({Press, Step1}, ++busBench.now);
    busBench.render();
    const float bx = filterLineX(busBench, static_cast<float>(sendC));
    const float by = busBench.zone().y + 90.0f;
    busBench.down(bx, by);
    busBench.move(bx + 120.0f, by - 24.0f);
    busBench.up(bx + 120.0f, by - 24.0f);
    CHECK(send.params[0] == Catch::Approx(sendC));
    CHECK(send.params[2] == Catch::Approx(sendQ));
    busBench.host.control({Release, Step1}, ++busBench.now);
}

TEST_CASE("fx filter touch: a non-conflicting GAIN turn stays two-handed; CUT OFF or RESONANCE cancels the drag",
          "[app][fx][filter-touch]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;

    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::MultiModeFilter));
    const auto& fx = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const double baseGain = fx.params[1];
    const float x = filterLineX(b, static_cast<float>(fx.params[0]));
    const float y = b.zone().y + 90.0f;

    b.down(x, y);
    b.move(x - 80.0f, y - 16.0f);
    // Knob2 = GAIN (k1) is not part of the drag: its turn works while the finger stays down.
    b.host.control({Turn, Knob2, 4}, ++b.now);
    CHECK(fx.params[1] > baseGain + 0.05);
    const double cAfterGain = fx.params[0];
    b.move(x - 140.0f, y - 24.0f);
    CHECK(fx.params[0] < cAfterGain - 0.03);

    // Knob1 = CUT OFF conflicts: the drag ends, and further touch motion does nothing.
    b.host.control({Turn, Knob1, 2}, ++b.now);
    const double cAfterEncoder = fx.params[0];
    b.move(x + 200.0f, y + 50.0f);
    CHECK(fx.params[0] == Catch::Approx(cAfterEncoder));
    b.up(x + 200.0f, y + 50.0f);
}

TEST_CASE("fx filter touch: a live-modulated handle grabs with zero jump and the hot handle follows the base values",
          "[app][fx][filter-touch]")
{
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::MultiModeFilter));
    const auto& fx = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.30));
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, 2, 5.0 / 98.0));
    const auto scope = b.shell().state().trackScope();
    LiveLayer layer;
    layer.live[{"fx1.filter.cutoff", scope}] = 0.60f; // the engine applies a modulation away from the stored values
    layer.live[{"fx1.filter.q", scope}] = 0.50f;
    b.host.router().addValues(&layer);
    b.render();

    // Touch the handle at its live (drawn) position; zero motion must leave the stored values alone.
    const float liveX = filterLineX(b, 0.60f);
    const float y = b.zone().y + 90.0f;
    b.down(liveX, y);
    b.move(liveX, y);
    CHECK(fx.params[0] == Catch::Approx(0.30).margin(0.002));
    CHECK(fx.params[2] == Catch::Approx(5.0 / 98.0).margin(0.002));

    // Moving right 100 lpx moves the stored cut-off from 0.30, not from the live 0.60.
    b.move(liveX + 100.0f, y);
    CHECK(fx.params[0] > 0.35);
    CHECK(fx.params[0] < 0.45);
    const double movedC = fx.params[0];
    b.render();
    float hotX = -1.0f;
    for (const auto& c : b.dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.radius == fxvis::kFilterHotRadius && c.rect.w == 2 * c.radius)
            hotX = c.rect.x + c.rect.w * 0.5f;
    CHECK(hotX == Catch::Approx(filterLineX(b, static_cast<float>(movedC))).margin(1.5));
    b.up(liveX + 100.0f, y);
}

TEST_CASE("fx filter touch: the handle sits on the response curve and the hit band follows the cut-off line",
          "[app][fx][filter-touch]")
{
    fxvis::VisualModel m;
    m.filterType = 0;
    m.slopeDb = 12;
    m.cutoffHz = 1000.0f;
    m.resonance = 3.0f;
    m.filterGainDb = 0.0f;
    m.mix = 1.0f;
    const auto zone = fxvis::kZone;
    const auto p = fxvis::filterHandlePos(zone, m);
    CHECK(p.x == Catch::Approx(fxvis::logX(1000.0f, zone.x + 24.0f, zone.right() - 24.0f)));
    const float scale = fxvis::filterPlotPerDb(zone, m);
    const float expectY = std::clamp(fxvis::filterZeroY(zone) -
                                         fxvis::FilterLaw(m).db(fxvis::warped(1000.0f)) * scale,
                                     zone.y + 4, fxvis::filterFloorY(zone));
    CHECK(p.y == Catch::Approx(expectY).margin(0.01));
    CHECK(fxvis::filterHitLine(zone, m, p.x, p.y));
    CHECK(fxvis::filterHitLine(zone, m, p.x + fxvis::kFilterHitHalfWidth - 1.0f, zone.y + 10.0f));
    CHECK_FALSE(fxvis::filterHitLine(zone, m, p.x + fxvis::kFilterHitHalfWidth + 2.0f, p.y));
    m.filterType = 3;
    CHECK_FALSE(fxvis::filterHitLine(zone, m, p.x, p.y));
}

TEST_CASE("fx filter touch: gallery frames (SP-16 CLASSIC and Dark)", "[.][filter-gallery]")
{
    const auto capture = [](gui::theme::Skin skin, std::string_view name, bool drag)
    {
        Bench b;
        b.host.router().values().set("ui.theme", 0,
                                     skin == gui::theme::Skin::Classic ? 3.0f : 2.0f);
        b.shell().state().skin = skin;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::MultiModeFilter));
        domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.566); // CUT OFF ~1 kHz
        domain::setFxKnob(b.bus, 0, 0, 0, 1, 2.0 / 3.0); // GAIN 0 dB
        domain::setFxKnob(b.bus, 0, 0, 0, 2, 0.35); // RESONANCE ~3.6
        domain::setFxKnob(b.bus, 0, 0, 0, 5, 1.0); // MIX 100
        REQUIRE(domain::setFxOption(b.bus, 0, 0, 0, "type2", 1)); // 24 dB/Oct
        b.render();
        platform::shared::MemorySurface surface({800, 480});
        double t = 3000.0;
        for (int i = 0; i < 4; ++i)
            (void) b.host.frame(surface, t += 200.0);
        if (drag)
        {
            const float x = filterLineX(b, 0.566f);
            const float y = b.zone().y + 90.0f;
            b.host.touch({hal::TouchEvent::Kind::Down, Bench::panelCoord(x), Bench::panelCoord(y)}, t += 100.0);
            (void) b.host.frame(surface, t += 200.0);
            b.host.touch({hal::TouchEvent::Kind::Move, Bench::panelCoord(x + 140.0f), Bench::panelCoord(y - 30.0f)},
                         t += 100.0);
            for (int i = 0; i < 3; ++i)
                (void) b.host.frame(surface, t += 200.0);
        }
        const auto path = std::string(APP_ARTIFACT_DIR) + "/filter-touch-" + std::string(name) + ".ppm";
        REQUIRE(b.host.writeScreenshot(path));
    };
    capture(gui::theme::Skin::Classic, "classic-rest", false);
    capture(gui::theme::Skin::Classic, "classic-drag", true);
    capture(gui::theme::Skin::Dark, "dark-drag", true);
}
