// End-to-end tests for touch-draggable EQ handles across 2 BAND EQ, PARAMETRIC EQ, and CHANNEL EQ
// through the real CommandBus, GuiHost, Shell, FxKeys, and EffectPanel across FX1-FX3, SEND, and MASTER.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "base/DynamicEq.h"
#include "base/FxSlot.h"
#include "domain/FxPresets.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistryOrder.h"
#include "services/store/ModelCodec.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/render/OffscreenRenderer.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/EqTouch.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>

namespace
{
namespace fxvis = gui::screens::fxvis;

struct Bench
{
    edit::CommandBus bus;
    app::GuiHost host;
    explicit Bench(app::EngineHost* engine = nullptr) : host{bus, engine, APP_SOURCE_DIR "/resources/atlas"} {}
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

    // The mixer's DEVICE CHAIN (SEND and MASTER) draws its device body 40 lower than a single-slot page
    // (EffectScreens' kRackBodyY - kOptionY).
    static constexpr float kRackDrop = 40.0f;
    float drop = 0.0f; // kRackDrop while openSlot shows the mixer's DEVICE CHAIN
    bool stock = false;
    gui::RectF zone() const
    {
        if (stock)
            return {fxvis::kZone.x, 304 + drop, fxvis::kZone.w, drop ? 264.0f : 304.0f};
        return {fxvis::kZone.x, fxvis::kZone.y + drop, fxvis::kZone.w, fxvis::kZone.h};
    }

    static int panelCoord(float canvas) { return static_cast<int>(std::lround(canvas / gui::touch::kToCanvas)); }

    void down(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Down, panelCoord(cx), panelCoord(cy)}, ++now); }
    void move(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Move, panelCoord(cx), panelCoord(cy)}, ++now); }
    void up(float cx, float cy) { host.touch({hal::TouchEvent::Kind::Up, panelCoord(cx), panelCoord(cy)}, ++now); }

    bool findZoneText(std::string_view tag, float& x, float& y) const
    {
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text)
                continue;
            const auto z = zone();
            if (c.rect.x >= z.x - 1 && c.rect.x <= z.right() + 1 && c.rect.y >= z.y - 1 && c.rect.y <= z.bottom() + 1 &&
                dl.textOf(c) == tag)
            {
                x = c.rect.x;
                y = c.rect.y;
                return true;
            }
        }
        return false;
    }

    std::string findReadoutPill(float& pillX) const
    {
        // The readout pill text sits near the top of kZone (ry = zone.y + 6, ph = 24 -> mid ~354).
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
            shell().state().rackSlot = slot; // the mixer's DEVICE CHAIN shows rackSlot's device
        stock = type == model::EffectType::ParametricEq2;
        drop = onBus ? kRackDrop : 0.0f;
        if (! shell().open(screen))
            return false;
        render();
        return true;
    }
};

constexpr base::FxSlot kAllSlots[] = {base::FxSlot::Fx1, base::FxSlot::Fx2, base::FxSlot::Fx3, base::FxSlot::Send,
                                      base::FxSlot::Master};
} // namespace

TEST_CASE("fx eq touch: 2 BAND EQ recalls coincident frequencies and INIT separates them", "[app][fx][eq-touch]")
{
    using namespace services::store;
    const auto init = domain::withFxType({}, model::EffectType::ParametricEq2, 0, 0);
    auto previous = init;
    previous.params[0] = previous.params[3] = 0.566;
    const auto bytes = cbor::encode(toCbor(previous));
    model::EffectSlot saved;
    DecodeReport report;
    fromCbor(cbor::decode(bytes).value(), saved, report);
    REQUIRE(saved == previous);
    const auto recalled = domain::withFxPreset(init, domain::fxPresetPayload(saved, 0), 0, 0, false);
    REQUIRE(recalled.ok());
    CHECK(recalled.value().params[0] == Catch::Approx(0.566));
    CHECK(recalled.value().params[3] == Catch::Approx(0.566));
    const auto reset = domain::withFxPreset(recalled.value(), {}, 0, 0, false);
    REQUIRE(reset.ok());
    CHECK(reset.value().params == init.params);

    // Both handles on older, coincident shelves must still be selectable without a jump.
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
    for (int k : {0, 3})
        REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, k, recalled.value().params[k]));
    b.render();
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    REQUIRE(b.findZoneText("1", x1, y1));
    REQUIRE(b.findZoneText("2", x2, y2));
    CHECK(x2 - x1 >= fxvis::kEqMinSep - 0.5f);
    const auto& eq = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const auto before = eq.params;
    b.down(x1, y1);
    b.up(x1, y1);
    b.down(x2, y2);
    b.up(x2, y2);
    CHECK(eq.params == before);
}

TEST_CASE("fx eq touch: 2 BAND EQ drags both bands across all slots, respects HPF/LPF freq-only, keeps options",
          "[app][fx][eq-touch]")
{
    for (const auto slot : kAllSlots)
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::ParametricEq2));
        const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(slot), 0, 0);
        const double initF1 = fxSlot.params[0]; // b1freq (k=0)
        const double initG1 = fxSlot.params[1]; // b1gain (k=1)
        const double initF2 = fxSlot.params[3]; // b2freq (k=3)
        const double initG2 = fxSlot.params[4]; // b2gain (k=4)

        // New low and high shelves start around 200 Hz and 4 kHz with a flat response.
        CHECK(initF1 == Catch::Approx(0.333));
        CHECK(initF2 == Catch::Approx(0.767));
        CHECK(initG1 == Catch::Approx(2.0 / 3));
        CHECK(initG2 == Catch::Approx(2.0 / 3));
        float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        REQUIRE(b.findZoneText("2", x2, y2));
        CHECK(x2 - x1 > 0.4f * b.zone().w);

        // Zero-jump grab on handle 1.
        b.down(x1, y1);
        b.move(x1, y1);
        CHECK(fxSlot.params[0] == Catch::Approx(initF1).margin(1e-3));
        CHECK(fxSlot.params[1] == Catch::Approx(initG1).margin(0.02));

        // Drag B1 down-left to low frequency & cut gain. Values stay in the encoder strip.
        const float cut = b.zone().h * 0.21f;
        b.move(x1 - 240.0f, y1 + cut);
        b.render();
        CHECK(fxSlot.params[0] < initF1 - 0.15);
        CHECK(fxSlot.params[1] < initG1 - 0.15);
        float pillX = 0;
        CHECK(b.findReadoutPill(pillX).empty());
        b.up(x1 - 240.0f, y1 + cut);
        b.render();
        CHECK(b.findReadoutPill(pillX).empty());

        // Drag B2 up-right to high frequency & boost gain (full -30..+15 dB range).
        REQUIRE(b.findZoneText("2", x2, y2));
        b.down(x2, y2);
        const float boost = b.zone().h * 0.27f;
        b.move(x2 + 200.0f, y2 - boost);
        CHECK(fxSlot.params[3] > initF2 + 0.12);
        CHECK(fxSlot.params[4] > initG2 + 0.20);
        b.up(x2 + 200.0f, y2 - boost);
    }

    // HPF on Band 1: freq-only drag (gain stays unchanged).
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
    domain::setFxOption(b.bus, static_cast<int>(base::FxSlot::Fx1), 0, 0, "type1", 0); // HPF
    domain::setFxKnob(b.bus, static_cast<int>(base::FxSlot::Fx1), 0, 0, 1, 0.8);       // non-zero stored gain
    b.render();
    float x1 = 0, y1 = 0;
    REQUIRE(b.findZoneText("1", x1, y1));
    const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
    const double savedGain = fxSlot.params[1];
    b.down(x1, y1);
    b.move(x1 - 160.0f, y1 - 60.0f);
    b.render();
    CHECK(fxSlot.params[0] < 0.5);
    CHECK(fxSlot.params[1] == Catch::Approx(savedGain)); // gain untouched on HPF!
    float pillX = 0;
    CHECK(b.findReadoutPill(pillX).empty());
    b.up(x1 - 160.0f, y1 - 60.0f);

    // Tapping option cell 0 (BAND1 TYPE) still opens its option list popup.
    b.down(120.0f, 280.0f);
    b.up(120.0f, 280.0f);
    CHECK(b.shell().topPopup() != nullptr);
}

TEST_CASE("fx eq touch: PARAMETRIC EQ drags all 4 bands including SHIFT bands 3-4 directly from main page",
          "[app][fx][eq-touch]")
{
    for (const auto slot : kAllSlots)
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::ParametricEqFour));
        const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(slot), 0, 0);

        // Drag band 1 (main) and band 4 (SHIFT) without holding SHIFT.
        float x1 = 0, y1 = 0, x4 = 0, y4 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        REQUIRE(b.findZoneText("4", x4, y4));

        const double initF1 = fxSlot.params[0];
        const double initG1 = fxSlot.params[1];
        b.down(x1, y1);
        b.move(x1 + 120.0f, y1 - 24.0f);
        CHECK(fxSlot.params[0] > initF1 + 0.08);
        CHECK(fxSlot.params[1] > initG1 + 0.20);
        b.up(x1 + 120.0f, y1 - 24.0f);

        // Band 4 lives in shiftParams[3] (freq) and shiftParams[4] (gain).
        b.render();
        REQUIRE(b.findZoneText("4", x4, y4));
        b.down(x4, y4);
        b.move(x4 - 140.0f, y4 + 24.0f);
        b.render();
        REQUIRE(fxSlot.shiftParams.has_value());
        CHECK((*fxSlot.shiftParams)[3] < 0.80);
        CHECK((*fxSlot.shiftParams)[4] < 0.30);
        float pillX = 0;
        const std::string pill = b.findReadoutPill(pillX);
        CHECK(pill.rfind("B4 ", 0) == 0);
        CHECK(pillX < 640.0f); // handle is on right half -> pill on left corner
        b.up(x4 - 140.0f, y4 + 24.0f);
    }
}

TEST_CASE("fx eq touch: CHANNEL EQ drags LC/L/M/H/HC, toggles OFF<->ON cuts, and honors OUTPUT GAIN offset",
          "[app][fx][eq-touch]")
{
    for (const auto slot : kAllSlots)
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::ChannelEq));
        const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(slot), 0, 0);

        float xl = 0, yl = 0;
        // LC starts OFF (params[0] == 0.0); drag right to turn ON, then drag far left to turn back OFF.
        REQUIRE(b.findZoneText("LC", xl, yl));
        CHECK(fxSlot.params[0] == Catch::Approx(0.0));
        b.down(xl, yl);
        b.move(xl + 180.0f, yl - 30.0f);
        b.render();
        CHECK(fxSlot.params[0] > 0.2);
        CHECK(fxSlot.params[1] == Catch::Approx(0.5)); // LC is freq-only; LOW GAIN untouched
        CHECK(fxSlot.params[5] == Catch::Approx(0.5)); // OUTPUT GAIN untouched
        float pillX = 0;
        CHECK(b.findReadoutPill(pillX).rfind("LC ", 0) == 0);
        b.move(fxvis::eqPlotX0(fxvis::kZone) - 40.0f, yl);
        CHECK(fxSlot.params[0] == Catch::Approx(0.0)); // back OFF
        b.up(fxvis::eqPlotX0(fxvis::kZone) - 40.0f, yl);

        // HC starts OFF (shiftParams[0] default 1.0); drag left to engage, then far right to turn OFF.
        b.render();
        float xh = 0, yh = 0;
        REQUIRE(b.findZoneText("HC", xh, yh));
        b.down(xh, yh);
        b.move(xh - 180.0f, yh + 30.0f);
        REQUIRE(fxSlot.shiftParams.has_value());
        CHECK((*fxSlot.shiftParams)[0] < 0.85);
        b.move(fxvis::eqPlotX1(fxvis::kZone) + 40.0f, yh);
        CHECK((*fxSlot.shiftParams)[0] == Catch::Approx(1.0));
        b.up(fxvis::eqPlotX1(fxvis::kZone) + 40.0f, yh);

        // Extreme OUTPUT GAIN (+15 dB): handle M grabs cleanly with zero jump on MID FREQ and MID GAIN!
        domain::setFxKnob(b.bus, static_cast<int>(slot), 0, 0, 5, 1.0); // OUTPUT = +15 dB
        b.render();
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));
        const double midF0 = fxSlot.params[2];
        const double midG0 = fxSlot.params[3];
        b.down(xm, ym);
        b.move(xm, ym);
        CHECK(fxSlot.params[2] == Catch::Approx(midF0).margin(0.015));
        CHECK(fxSlot.params[3] == Catch::Approx(midG0).margin(0.01));
        b.move(xm + 100.0f, ym + 24.0f); // drag down -> lower MID GAIN despite +15 dB OUTPUT clamp
        CHECK(fxSlot.params[2] > midF0 + 0.08);
        CHECK(fxSlot.params[3] < midG0 - 0.15);
        b.up(xm + 100.0f, ym + 24.0f);

        // L (shift lofreq + main low gain) and H (shift hifreq + main high gain) both work directly.
        domain::setFxKnob(b.bus, static_cast<int>(slot), 0, 0, 5, 0.5); // reset OUTPUT to 0 dB
        b.render();
        float xlo = 0, ylo = 0, xhi = 0, yhi = 0;
        REQUIRE(b.findZoneText("L", xlo, ylo));
        b.down(xlo, ylo);
        b.move(xlo + 60.0f, ylo - 16.0f);
        CHECK((*fxSlot.shiftParams)[1] > 0.55); // lofreq moved
        CHECK(fxSlot.params[1] > 0.60);         // low gain moved
        b.up(xlo + 60.0f, ylo - 16.0f);

        b.render();
        REQUIRE(b.findZoneText("H", xhi, yhi));
        b.down(xhi, yhi);
        b.move(xhi - 60.0f, yhi + 16.0f);
        CHECK((*fxSlot.shiftParams)[3] < 0.70); // hifreq moved
        CHECK(fxSlot.params[4] < 0.40);         // high gain moved
        b.up(xhi - 60.0f, yhi + 16.0f);
    }
}

TEST_CASE("fx eq touch: step locks (single, multi, partial CHANNEL EQ, FX3, locked OUTPUT, non-lockable refusal)",
          "[app][fx][eq-touch]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;

    SECTION("single and multi-step locks on FX1 2 BAND EQ write locks and mark step keys edited")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
        const double baseF = fxSlot.params[0], baseG = fxSlot.params[1];

        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Press, Step5}, ++b.now);
        b.render();
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        b.move(x1 - 150.0f, y1 - 40.0f);
        CHECK(b.shell().state().stepKeyHold(3).edited);
        CHECK(b.shell().state().stepKeyHold(5).edited);
        // Track base untouched; steps 3 & 5 (0-based 2 & 4) both locked!
        CHECK(fxSlot.params[0] == Catch::Approx(baseF));
        CHECK(fxSlot.params[1] == Catch::Approx(baseG));
        const auto& pat = b.bus.project().scenes[0].patterns[0];
        const auto* f3 = pat.lock(2, 0, model::LockSlot::Fx1P1);
        const auto* g3 = pat.lock(2, 0, model::LockSlot::Fx1P2);
        const auto* f5 = pat.lock(4, 0, model::LockSlot::Fx1P1);
        const auto* g5 = pat.lock(4, 0, model::LockSlot::Fx1P2);
        REQUIRE(f3 != nullptr);
        REQUIRE(g3 != nullptr);
        REQUIRE(f5 != nullptr);
        REQUIRE(g5 != nullptr);
        CHECK(f3->value == Catch::Approx(f5->value));
        CHECK(g3->value == Catch::Approx(g5->value));
        CHECK(f3->value < baseF - 0.08);
        CHECK(g3->value > baseG + 0.10);

        // Releasing a step mid-drag cancels the drag cleanly (further move does not edit base or locks).
        const double lockedF3 = f3->value;
        b.host.control({Release, Step5}, ++b.now);
        b.move(x1 + 200.0f, y1 + 40.0f);
        CHECK(fxSlot.params[0] == Catch::Approx(baseF));
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1)->value == Catch::Approx(lockedF3));
        b.up(x1 + 200.0f, y1 + 40.0f);
        b.host.control({Release, Step3}, ++b.now);
    }

    SECTION("FX3 main band locks cleanly; SHIFT-only band and bus slots refuse without mutating base")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx3, model::EffectType::ParametricEqFour));
        const auto& fx3 = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx3), 0, 0);
        const double baseF1 = fx3.params[0];
        b.host.control({Press, Step2}, ++b.now);
        b.render();

        // Band 1 on FX3 is lockable -> writes Fx3P1/Fx3P2 lock.
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        b.move(x1 + 100.0f, y1 - 16.0f);
        b.up(x1 + 100.0f, y1 - 16.0f);
        CHECK(fx3.params[0] == Catch::Approx(baseF1));
        CHECK(b.bus.project().scenes[0].patterns[0].lock(1, 0, model::LockSlot::Fx3P1) != nullptr);

        // Band 3 (SHIFT-only) is NOT lockable -> touch swallowed, shiftParams untouched!
        float x3 = 0, y3 = 0;
        REQUIRE(b.findZoneText("3", x3, y3));
        b.down(x3, y3);
        b.move(x3 - 120.0f, y3 + 24.0f);
        b.up(x3 - 120.0f, y3 + 24.0f);
        CHECK_FALSE(fx3.shiftParams.has_value());
        b.host.control({Release, Step2}, ++b.now);

        // SEND bus slot while step held -> refused without mutating base.
        REQUIRE(b.openSlot(base::FxSlot::Send, model::EffectType::ChannelEq));
        const auto& sendFx = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Send), 0, 0);
        const double sendMidF = sendFx.params[2], sendMidG = sendFx.params[3];
        b.host.control({Press, Step1}, ++b.now);
        b.render();
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));
        b.down(xm, ym);
        b.move(xm + 120.0f, ym - 24.0f);
        b.up(xm + 120.0f, ym - 24.0f);
        CHECK(sendFx.params[2] == Catch::Approx(sendMidF));
        CHECK(sendFx.params[3] == Catch::Approx(sendMidG));
        b.host.control({Release, Step1}, ++b.now);
    }

    SECTION("holding an existing step trigger and EQ-dragging preserves the trigger and coalesces undo")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        // Add existing triggers on steps 3 and 5 via physical step keys first.
        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Release, Step3}, ++b.now);
        b.host.control({Press, Step5}, ++b.now);
        b.host.control({Release, Step5}, ++b.now);
        const auto& pat = b.bus.project().scenes[0].patterns[0];
        REQUIRE(pat.cells[0][2].trig == model::Trig::Full);
        REQUIRE(pat.cells[0][4].trig == model::Trig::Full);

        // Hold existing Step 3 + Step 5, perform a gentle 1-axis-first diagonal drag (tick 1 crosses freq only,
        // tick 2+ crosses gain too), then release both step keys.
        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Press, Step5}, ++b.now);
        b.render();
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        for (int step = 1; step <= 12; ++step)
            b.move(x1 - static_cast<float>(step) * 8.0f, y1 - static_cast<float>(step) * 1.5f);
        b.up(x1 - 96.0f, y1 - 18.0f);
        b.host.control({Release, Step5}, ++b.now);
        b.host.control({Release, Step3}, ++b.now);

        // Both existing triggers MUST remain Trig::Full (not toggled off!) and carry their new locks.
        CHECK(pat.cells[0][2].trig == model::Trig::Full);
        CHECK(pat.cells[0][4].trig == model::Trig::Full);
        REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P1) != nullptr);
        REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P2) != nullptr);
        REQUIRE(pat.lock(4, 0, model::LockSlot::Fx1P1) != nullptr);
        REQUIRE(pat.lock(4, 0, model::LockSlot::Fx1P2) != nullptr);

        // One single UNDO must revert the entire 12-tick 1-axis-first diagonal multi-step drag cleanly!
        REQUIRE(b.bus.undo());
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1) == nullptr);
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P2) == nullptr);
        CHECK(pat.lock(4, 0, model::LockSlot::Fx1P1) == nullptr);
        CHECK(pat.lock(4, 0, model::LockSlot::Fx1P2) == nullptr);

        // Stair-stepped L-shaped drag (alternating X-only and Y-only ticks) also coalesces into ONE undo step!
        b.host.control({Press, Step3}, ++b.now);
        b.render();
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        float cx = x1, cy = y1;
        for (int i = 0; i < 6; ++i)
        {
            cx -= 12.0f;
            b.move(cx, cy); // X-only tick
            cy -= 6.0f;
            b.move(cx, cy); // Y-only tick
        }
        b.up(cx, cy);
        b.host.control({Release, Step3}, ++b.now);
        CHECK(pat.cells[0][2].trig == model::Trig::Full);
        REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P1) != nullptr);
        REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P2) != nullptr);
        REQUIRE(b.bus.undo());
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1) == nullptr);
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P2) == nullptr);

        // Pressing & releasing Step 3 WITHOUT dragging still toggles the existing trigger off normally.
        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Release, Step3}, ++b.now);
        CHECK(pat.cells[0][2].trig == model::Trig::Off);
    }

    SECTION("multi-step drag locks non-focused unlocked step even when target equals track base")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.50); // track base B1 freq = 0.50
        b.host.control({Press, Step5}, ++b.now);
        b.host.control({Release, Step5}, ++b.now);
        b.host.router().values().setLock("fx1.eq2.b1freq", 0, 5, 0.25f); // focused step 5 locked at 0.25
        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Press, Step5}, ++b.now);
        b.render();
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        b.move(x1, y1); // zero motion -> must NOT copy step 5's 0.25 lock onto step 3!
        CHECK(b.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Fx1P1) == nullptr);
        // Drag right by +0.25 of the plot span -> lands on 0.50 (matching track base): BOTH steps must be locked!
        const float span = fxvis::eqPlotX1(fxvis::kZone) - fxvis::eqPlotX0(fxvis::kZone);
        b.move(x1 + 0.25f * span, y1);
        b.up(x1 + 0.25f * span, y1);
        const auto* l3 = b.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Fx1P1);
        const auto* l5 = b.bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Fx1P1);
        REQUIRE(l3 != nullptr);
        REQUIRE(l5 != nullptr);
        CHECK(l3->value == Catch::Approx(l5->value));
        CHECK(l3->value == Catch::Approx(0.50).margin(0.01));
        b.host.control({Release, Step5}, ++b.now);
        b.host.control({Release, Step3}, ++b.now);
    }

    SECTION("ModelParamSource::setLocks and UiRouter mixed-owner setLocks work cleanly")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        auto& values = b.shell().values();
        const gui::ParamSource::LockEdit cat1[] = {{"track.volume", 2, 80.0f}};
        const gui::ParamSource::LockEdit cat2[] = {{"track.volume", 2, 70.0f}, {"track.pan", 2, -20.0f}};
        values.setLocks(0, cat1, 77);
        values.setLocks(0, cat2, 77);
        const auto& pat = b.bus.project().scenes[0].patterns[0];
        REQUIRE(pat.lock(1, 0, model::LockSlot::Volume) != nullptr);
        REQUIRE(pat.lock(1, 0, model::LockSlot::Pan) != nullptr);
        CHECK(pat.lock(1, 0, model::LockSlot::Volume)->value == Catch::Approx(70.0));
        CHECK(pat.lock(1, 0, model::LockSlot::Pan)->value == Catch::Approx(-20.0));
        REQUIRE(b.bus.undo()); // single undo reverts merged catalogue gesture!
        CHECK(pat.lock(1, 0, model::LockSlot::Volume) == nullptr);
        CHECK(pat.lock(1, 0, model::LockSlot::Pan) == nullptr);

        // Mixed-owner fallback (catalogue + FxKeys) still applies every lock cleanly.
        const gui::ParamSource::LockEdit mixed[] = {{"fx1.eq2.b1freq", 4, 0.30f}, {"track.volume", 4, 64.0f}};
        values.setLocks(0, mixed, 0);
        REQUIRE(pat.lock(3, 0, model::LockSlot::Fx1P1) != nullptr);
        REQUIRE(pat.lock(3, 0, model::LockSlot::Volume) != nullptr);
        CHECK(pat.lock(3, 0, model::LockSlot::Fx1P1)->value == Catch::Approx(0.30));
        CHECK(pat.lock(3, 0, model::LockSlot::Volume)->value == Catch::Approx(64.0));
    }

    SECTION("CHANNEL EQ step hold locks L gain without touching SHIFT lofreq, and respects step-locked OUTPUT GAIN")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ChannelEq));
        const auto& ch = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
        b.host.control({Press, Step3}, ++b.now);
        b.host.control({Release, Step3}, ++b.now);
        // Lock OUTPUT GAIN on step 3 to +12 dB (0.9) via the real ParamSource.
        b.host.router().values().setLock("fx1.channeleq.output", 0, 3, 0.9f);

        b.host.control({Press, Step3}, ++b.now);
        b.render();

        // Dragging M starts at +12 dB output offset with zero jump on MID GAIN lock!
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));
        b.down(xm, ym);
        b.move(xm, ym);
        const auto& pat = b.bus.project().scenes[0].patterns[0];
        CHECK(pat.lock(2, 0, model::LockSlot::Fx1P4) == nullptr); // zero-motion drag wrote no lock
        b.move(xm + 80.0f, ym - 16.0f);
        b.up(xm + 80.0f, ym - 16.0f);
        const auto* midLock = pat.lock(2, 0, model::LockSlot::Fx1P4);
        REQUIRE(midLock != nullptr);
        CHECK(midLock->value > 0.60); // boosted from 0 dB, NOT jumped to +12 dB

        // Dragging L while holding step 3 writes ONLY LOW GAIN lock (Fx1P2), never mutating SHIFT lofreq!
        b.render();
        float xlo = 0, ylo = 0;
        REQUIRE(b.findZoneText("L", xlo, ylo));
        b.down(xlo, ylo);
        b.move(xlo + 90.0f, ylo - 20.0f);
        b.up(xlo + 90.0f, ylo - 20.0f);
        CHECK_FALSE(ch.shiftParams.has_value()); // SHIFT lofreq untouched!
        const auto* lowLock = pat.lock(2, 0, model::LockSlot::Fx1P2);
        REQUIRE(lowLock != nullptr);
        CHECK(lowLock->value > 0.65);

        // Dragging HC (SHIFT-only) while holding step 3 leaves shiftParams untouched.
        float xhc = 0, yhc = 0;
        REQUIRE(b.findZoneText("HC", xhc, yhc));
        b.down(xhc, yhc);
        b.move(xhc - 120.0f, yhc);
        b.up(xhc - 120.0f, yhc);
        CHECK_FALSE(ch.shiftParams.has_value());
        b.host.control({Release, Step3}, ++b.now);
    }
}

TEST_CASE("fx eq touch: encoder conflict cancels drag while non-conflicting Q turn works two-handed",
          "[app][fx][eq-touch]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;

    SECTION("2 BAND EQ: turning B1 Q keeps drag alive; turning B1 FREQ cancels drag cleanly")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        const auto& fxSlot = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));

        b.down(x1, y1);
        b.move(x1 - 100.0f, y1 - 16.0f);
        const double qBefore = fxSlot.params[2]; // B1 Q = Knob1 (col 0, internal k=2)
        b.host.control({Turn, Knob1, 4}, ++b.now);
        CHECK(fxSlot.params[2] > qBefore); // Q moved two-handed

        // Drag is STILL active after turning Q!
        const double fAfterQ = fxSlot.params[0];
        b.move(x1 - 160.0f, y1 - 24.0f);
        CHECK(fxSlot.params[0] < fAfterQ - 0.03);

        // Turning conflicting B1 FREQ (Knob2) cancels active drag so subsequent moves do nothing.
        b.host.control({Turn, Knob2, 2}, ++b.now);
        const double fAfterEnc = fxSlot.params[0];
        b.move(x1 + 200.0f, y1 + 40.0f);
        CHECK(fxSlot.params[0] == Catch::Approx(fAfterEnc));
        b.up(x1 + 200.0f, y1 + 40.0f);
    }

    SECTION("CHANNEL EQ: turning OUTPUT GAIN cancels active M drag cleanly")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ChannelEq));
        const auto& ch = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));

        b.down(xm, ym);
        b.move(xm + 80.0f, ym - 16.0f);
        const double midBefore = ch.params[3];

        // Knob6 = OUTPUT GAIN -> must cancel drag!
        b.host.control({Turn, Knob6, 5}, ++b.now);
        CHECK(ch.params[5] > 0.5);
        b.move(xm - 150.0f, ym + 40.0f);
        CHECK(ch.params[3] == Catch::Approx(midBefore)); // drag cancelled, MID GAIN did not jump!
        b.up(xm - 150.0f, ym + 40.0f);
    }
}

TEST_CASE("fx eq touch: inactive bus ignores grabs; track switch, bus page switch, and miss tap clear drag",
          "[app][fx][eq-touch]")
{
    Bench b;
    // Open SEND bus page with Channel EQ, then set FX MODE to MASTER so SEND is inactive.
    REQUIRE(b.openSlot(base::FxSlot::Send, model::EffectType::ChannelEq));
    b.host.router().command({"fx.setMode", 0, 2, 0}); // FxMode::Master
    b.render();

    const auto& sendFx = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Send), 0, 0);
    const double midF0 = sendFx.params[2], midG0 = sendFx.params[3];
    float xm = 0, ym = 0;
    REQUIRE(b.findZoneText("M", xm, ym));
    b.down(xm, ym);
    b.move(xm + 120.0f, ym - 24.0f);
    b.up(xm + 120.0f, ym - 24.0f);
    CHECK(sendFx.params[2] == Catch::Approx(midF0));
    CHECK(sendFx.params[3] == Catch::Approx(midG0));

    // Tap USE SEND FX banner button (kBannerButton = 1032, 252, 192 x 56, lowered in the DEVICE CHAIN) -> SEND becomes
    // active and draggable!
    b.down(1128.0f, 280.0f + Bench::kRackDrop);
    b.up(1128.0f, 280.0f + Bench::kRackDrop);
    b.render();
    REQUIRE(b.findZoneText("M", xm, ym));
    b.down(xm, ym);
    b.move(xm + 120.0f, ym - 24.0f);
    CHECK(sendFx.params[2] > midF0 + 0.08);

    // Miss tap (no prior kUp) clears stale active drag so subsequent moves do nothing.
    const double midAfter = sendFx.params[2];
    b.down(b.zone().x + 12.0f, b.zone().y + 12.0f); // empty corner of zone, outside hit radius
    b.move(xm - 120.0f, ym + 32.0f);
    CHECK(sendFx.params[2] == Catch::Approx(midAfter));
    b.up(xm - 120.0f, ym + 32.0f);

    // Switching track mid-drag cancels drag so track 2 is not mutated.
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2, 0, 0));
    REQUIRE(domain::selectFxType(b.bus, static_cast<int>(base::FxSlot::Fx1), 0, 1, model::EffectType::ParametricEq2));
    const auto& t2Fx = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 1);
    const double t2F0 = t2Fx.params[0];
    b.render();
    float x1 = 0, y1 = 0;
    REQUIRE(b.findZoneText("1", x1, y1));
    b.down(x1, y1);
    b.shell().selectTrack(2);
    b.move(x1 - 200.0f, y1 - 30.0f);
    CHECK(t2Fx.params[0] == Catch::Approx(t2F0));
    b.up(x1 - 200.0f, y1 - 30.0f);

    // Modal popup opened and closed mid-drag (even without an intervening frame) clears drag cleanly via popupSerial.
    Bench b2;
    REQUIRE(b2.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2, 0, 0));
    b2.render();
    REQUIRE(b2.findZoneText("1", x1, y1));
    const auto& t1Fx = domain::fxSlotOf(b2.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
    b2.down(x1, y1);
    b2.move(x1 - 120.0f, y1 - 16.0f);
    b2.render();
    float pillX = 0.0f;
    CHECK(b2.findReadoutPill(pillX).empty());
    const auto hot = [&] {
        for (const auto& c : b2.dl.commands())
            if (c.rect.y >= b2.zone().y && c.rect.y <= b2.zone().bottom() && c.radius == fxvis::kEqHotRadius &&
                c.rect.w == 2 * fxvis::kEqHotRadius)
                return true;
        return false;
    };
    CHECK(hot());
    const double fBeforePopup = t1Fx.params[0];
    b2.shell().open("bpmQuantize");
    REQUIRE(b2.shell().popupOpen());
    b2.shell().dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++b2.now);
    REQUIRE_FALSE(b2.shell().popupOpen());
    b2.render();
    b2.render();
    b2.render(); // let the popup's close fade finish so only the EQ panel draws in kZone
    CHECK_FALSE(hot());
    b2.move(x1 + 200.0f, y1 + 40.0f);
    CHECK(t1Fx.params[0] == Catch::Approx(fBeforePopup));

    // Pattern switch mid-drag while holding a step cancels drag and never bleeds locks into pattern 2.
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    b2.host.control({Press, Step2}, ++b2.now);
    b2.render();
    REQUIRE(b2.findZoneText("1", x1, y1));
    b2.down(x1, y1);
    b2.shell().state().pattern = 2; // pattern advances from 1 to 2 mid-drag
    b2.move(x1 + 160.0f, y1 - 24.0f);
    b2.up(x1 + 160.0f, y1 - 24.0f);
    CHECK(b2.bus.project().scenes[0].patterns[1].lock(1, 0, model::LockSlot::Fx1P1) == nullptr);
    b2.host.control({Release, Step2}, ++b2.now);

    // eq2 HPF -> PEAK option change mid-drag cancels drag symmetrically (same as PEAK -> HPF).
    Bench b3;
    REQUIRE(b3.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2, 0, 0));
    domain::setFxOption(b3.bus, 0, 0, 0, "type1", 0); // HPF (freq-only)
    b3.render();
    const auto& hpFx = domain::fxSlotOf(b3.bus.project(), 0, 0, 0);
    REQUIRE(b3.findZoneText("1", x1, y1));
    b3.down(x1, y1);
    b3.move(x1 - 80.0f, y1);
    const double freqBeforeSwitch = hpFx.params[0];
    const double gainBeforeSwitch = hpFx.params[1];
    domain::setFxOption(b3.bus, 0, 0, 0, "type1", 2); // switch HPF -> PEAK mid-drag
    b3.move(x1 + 180.0f, y1 - 36.0f);                // must cancel instead of dragging with stale gainless state!
    b3.render();
    CHECK(hpFx.params[0] == Catch::Approx(freqBeforeSwitch));
    CHECK(hpFx.params[1] == Catch::Approx(gainBeforeSwitch));
    CHECK(b3.findReadoutPill(pillX).empty());
    b3.up(x1 + 180.0f, y1 - 36.0f);
}

namespace
{
void renderGallery(bool dynamic)
{
    gui::render::OffscreenRenderer r;
    std::string err;
    REQUIRE(r.open(800, 480, std::string(APP_SOURCE_DIR) + "/resources/atlas", err));
    r.setDamageTracking(false);

    const auto save = [&](const gui::DrawList& dl, std::string_view name) {
        const auto px = r.draw(dl);
        REQUIRE(px.size() == 800u * 480u);
        const std::string path = std::string(APP_ARTIFACT_DIR) + "/" + std::string(name) + ".ppm";
        std::FILE* f = std::fopen(path.c_str(), "wb");
        REQUIRE(f != nullptr);
        std::fprintf(f, "P6\n800 480\n255\n");
        for (const auto p : px)
        {
            const unsigned char rgb[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8),
                                          static_cast<unsigned char>(p)};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    };

    const auto setSkin = [](Bench& b, gui::theme::Skin skin) {
        const float pref = skin == gui::theme::Skin::Classic ? 3.0f : (skin == gui::theme::Skin::DriftOS ? 2.0f : 0.0f);
        b.host.router().values().set("ui.theme", 0, pref);
        b.shell().state().skin = skin;
    };

    if (dynamic)
    {
        app::EngineHost engine{2, 0, base::kEngineRate};
        Bench b(&engine);
        setSkin(b, gui::theme::Skin::Classic);
        // Initialise the shell's font metrics at the panel resolution before laying out the breadcrumb.
        platform::shared::MemorySurface surface({800, 480});
        REQUIRE(b.host.frame(surface, b.now));
        REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::DynamicEq));
        b.shell().selectTrack(1);
        b.shell().state().rackSlot = base::FxSlot::Fx1;
        REQUIRE(b.shell().open("track.rack"));
        b.render();
        constexpr float ranges[] = {0.29f, 0.24f, 0.66f, 0.31f};
        constexpr float gains[] = {0.61f, 0.43f, 0.54f, 0.57f};
        constexpr int qSteps[] = {12, 24, 40, 5};
        for (int band = 0; band < base::deq::kBands; ++band)
        {
            domain::setFxKnob(b.bus, 0, 0, 0, band, static_cast<double>(ranges[band]));
            domain::setFxKnob(b.bus, 0, 0, 0, base::deq::index(band, base::deq::Q), qSteps[band] / 117.0);
            domain::setFxKnob(b.bus, 0, 0, 0, base::deq::index(band, base::deq::Gain), static_cast<double>(gains[band]));
        }
        domain::setFxKnob(b.bus, 0, 0, 0, base::deq::index(3, base::deq::Shape), 1);
        b.host.router().command({"fx.eqBand", 0, 1});
        engine.sync().installProject(b.bus.project());
        constexpr int n = base::kBlockFrames;
        alignas(16) float left[n]{}, right[n]{};
        float* outputs[] = {left, right};
        for (int i = 0; i < 8; ++i)
            engine.process({{}, outputs, n});
        // Excite the actual band detectors and spectrum with a short harmonic stack.
        for (int block = 0; block < 96; ++block)
        {
            for (int j = 0; j < n; ++j)
            {
                const double t = 2 * std::numbers::pi * (block * n + j) / base::kEngineRate;
                left[j] = static_cast<float>(0.26 * std::sin(97 * t) + 0.22 * std::sin(411 * t) +
                                             0.14 * std::cos(1840 * t) + 0.13 * std::sin(9010 * t));
                right[j] = static_cast<float>(0.83 * static_cast<double>(left[j]) + 0.09 * std::cos(3900 * t));
            }
            engine.engine().fx().processInsert(0, left, right);
        }
        engine.process({{}, outputs, n});
        REQUIRE(engine.takeFeed().fx.dynamicEq[1] < -1.0f);
        b.now += 1000; // let the panel finish fading in
        const auto capture = [&](std::string_view name) {
            b.host.router().frame(b.now);
            const auto& dl = b.render();
            save(dl, name);
            CHECK(b.shell().current().id == "track.rack");
            int sliders = 0, meters = 0, plots = 0, dials = 0;
            for (const auto& cmd : dl.commands())
            {
                if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.y == 376 && cmd.rect.w == fxvis::kZone.w &&
                    cmd.rect.h == 240)
                    ++plots;
                if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.radius == 33 && cmd.rect.y > 530)
                    ++dials;
                if (cmd.rect.y < 280 || cmd.rect.y >= 360)
                    continue;
                if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.w == 8 && cmd.rect.h == 56)
                    ++meters;
                if (cmd.op != gui::DrawCmd::Op::Text)
                    continue;
                CHECK(dl.textOf(cmd) != "DYNAMIC EQ");
                if (dl.textOf(cmd).starts_with("Q "))
                {
                    // One Q control in each quarter, including the former title.
                    CHECK(cmd.rect.x == Catch::Approx(158 + 308 * sliders).margin(1));
                    ++sliders;
                }
            }
            CHECK(sliders == base::deq::kBands);
            CHECK(meters == base::deq::kBands);
            CHECK(plots == 1);
            CHECK(dials == 0);
            const auto measure = r.measure();
            float previousEnd = 0;
            for (std::string_view label : {"HOME", "TRACK MENU", "DEVICE CHAIN"})
            {
                CAPTURE(label);
                bool found = false;
                for (const auto& cmd : dl.commands())
                    if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.y < 40 && dl.textOf(cmd) == label)
                    {
                        CHECK(cmd.rect.x > previousEnd);
                        previousEnd = cmd.rect.x + measure(cmd.style, label);
                        found = true;
                        break;
                    }
                CHECK(found);
            }
        };
        capture("eq-classic-dynamic");
        b.host.control({hal::ControlEvent::Kind::Press, hal::Control::Shift, 127}, ++b.now);
        capture("eq-classic-dynamic-shift");
        b.host.control({hal::ControlEvent::Kind::Release, hal::Control::Shift, 0}, ++b.now);
        return;
    }

    // 1. SP-16 CLASSIC: 2 BAND EQ active drag on B1 (readouts in strip)
    {
        Bench b;
        setSkin(b, gui::theme::Skin::Classic);
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        b.move(x1 - 240.0f, y1 - 28.0f);
        save(b.render(), "eq-classic-eq2-drag");
        b.up(x1 - 240.0f, y1 - 28.0f);
    }

    // 2. SP-16 CLASSIC: PARAMETRIC EQ active drag on SHIFT band 3 (readout pill top-left)
    {
        Bench b;
        setSkin(b, gui::theme::Skin::Classic);
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEqFour));
        domain::setFxKnob(b.bus, 0, 0, 0, 1, 0.72); // B1 +6.6 dB
        domain::setFxKnob(b.bus, 0, 0, 0, 4, 0.35); // B2 -4.5 dB
        b.render();
        float x3 = 0, y3 = 0;
        REQUIRE(b.findZoneText("3", x3, y3));
        b.down(x3, y3);
        b.move(x3 + 40.0f, y3 - 26.0f);
        save(b.render(), "eq-classic-parameq-drag");
        b.up(x3 + 40.0f, y3 - 26.0f);
    }

    // 3. SP-16 CLASSIC: CHANNEL EQ rest (LC/HC dimmed OFF, L/M/H shaped) + active drag (LC/HC engaged, dragging M)
    {
        Bench b;
        setSkin(b, gui::theme::Skin::Classic);
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ChannelEq));
        domain::setFxKnob(b.bus, 0, 0, 0, 1, 0.70); // LOW +6 dB
        domain::setFxKnob(b.bus, 0, 0, 0, 3, 0.35); // MID -4.5 dB
        domain::setFxKnob(b.bus, 0, 0, 0, 4, 0.65); // HIGH +4.5 dB
        save(b.render(), "eq-classic-channeleq-rest");

        domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.35); // LO CUT ON (~70 Hz)
        domain::setFxKnob(b.bus, 0, 0, 0, 6, 0.78); // HI CUT ON (~10.5 kHz)
        b.render();
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));
        b.down(xm, ym);
        b.move(xm + 70.0f, ym - 24.0f);
        save(b.render(), "eq-classic-channeleq-drag");
        b.up(xm + 70.0f, ym - 24.0f);
    }

    // 4. DRIFTOS: CHANNEL EQ active drag (verify round circles + sharp pill contrast)
    {
        Bench b;
        setSkin(b, gui::theme::Skin::DriftOS);
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ChannelEq));
        domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.35);
        domain::setFxKnob(b.bus, 0, 0, 0, 1, 0.70);
        domain::setFxKnob(b.bus, 0, 0, 0, 4, 0.65);
        domain::setFxKnob(b.bus, 0, 0, 0, 6, 0.78);
        b.render();
        float xm = 0, ym = 0;
        REQUIRE(b.findZoneText("M", xm, ym));
        b.down(xm, ym);
        b.move(xm - 90.0f, ym - 22.0f);
        save(b.render(), "eq-driftos-channeleq-drag");
        b.up(xm - 90.0f, ym - 22.0f);
    }
}
} // namespace

TEST_CASE("fx eq touch: render gallery frames for visual review", "[.][eq-gallery]")
{
    renderGallery(false);
}

TEST_CASE("Dynamic EQ Classic panel", "[.][dynamic-eq-gallery]")
{
    renderGallery(true);
}

TEST_CASE("undo quality: lock no-op guards, Motion/AmpEnv/EQ drags, and per-pattern MIDI program coalescing",
          "[fx][eq-touch][undo]")
{
    using enum hal::Control;
    using enum hal::ControlEvent::Kind;

    SECTION("no-op step lock turns do not clear redo or push undo entries")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::InsertDelay));
        auto& values = b.shell().values();
        values.setLock("track.volume", 0, 1, 100.0f);
        values.setLock("fx1.delay.feedback", 0, 1, 0.4f);
        REQUIRE(b.bus.undo());
        REQUIRE(b.bus.canRedo());
        const auto depthBefore = b.bus.history().undoDepth();
        // Same value on already-locked step must be a complete no-op.
        values.setLock("track.volume", 0, 1, 100.0f);
        CHECK(b.bus.history().undoDepth() == depthBefore);
        CHECK(b.bus.canRedo());

        values.setLock("fx1.delay.feedback", 0, 1, 0.4f);
        REQUIRE(b.bus.undo());
        REQUIRE(b.bus.canRedo());
        values.setLock("track.volume", 0, 1, 100.0f);
        const gui::ParamSource::LockEdit sameCat[] = {{"track.volume", 1, 100.0f}};
        values.setLocks(0, sameCat, 10);
        CHECK(b.bus.canRedo());

        values.setLock("fx1.delay.feedback", 0, 1, 0.4f);
        const auto fxDepth = b.bus.history().undoDepth();
        values.setLock("fx1.delay.feedback", 0, 1, 0.4f);
        CHECK(b.bus.history().undoDepth() == fxDepth);
        const gui::ParamSource::LockEdit sameFx[] = {{"fx1.delay.feedback", 1, 0.4f}};
        values.setLocks(0, sameFx, 11);
        CHECK(b.bus.history().undoDepth() == fxDepth);
    }

    SECTION("MotionScreen finger swipe across multiple steps is one undo step")
    {
        Bench b;
        b.shell().values().setLock("track.volume", 0, 1, 80.0f);
        REQUIRE(b.shell().open("track.motion"));
        b.render();
        const auto depthBefore = b.bus.history().undoDepth();
        b.down(320.0f, 260.0f);
        b.move(520.0f, 240.0f);
        b.move(760.0f, 280.0f);
        b.up(760.0f, 280.0f);
        CHECK(b.bus.history().undoDepth() == depthBefore + 1);
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project().scenes[0].patterns[0].lock(5, 0, model::LockSlot::Volume) == nullptr);
    }

    SECTION("AmpEnvelopeScreen diagonal handle-0 drag coalesces attack and velocity into one undo step")
    {
        Bench b;
        auto& values = b.shell().values();
        const auto scope = b.shell().state().trackScope();
        const gui::ParamSource::ParamEdit env1[] = {{"env.attack", 10.0f}, {"env.velocity", 90.0f}};
        const gui::ParamSource::ParamEdit env2[] = {{"env.attack", 25.0f}, {"env.velocity", 110.0f}};
        values.setParams(scope, env1, 900);
        values.setParams(scope, env2, 900);
        CHECK(b.bus.history().undoDepth() == 1);
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project().scenes[0].tracks[0].ampEnv.attack == Catch::Approx(0.0));
        CHECK(b.bus.project().scenes[0].tracks[0].ampEnv.volume == 127);
    }

    SECTION("base-track 2D EQ drag is one undo step separate from subsequent individual knob turns")
    {
        Bench b;
        REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::ParametricEq2));
        const auto& fx = domain::fxSlotOf(b.bus.project(), static_cast<int>(base::FxSlot::Fx1), 0, 0);
        const double origF = fx.params[0], origG = fx.params[1];
        b.bus.checkpoint();
        const auto baseDepth = b.bus.history().undoDepth();
        float x1 = 0, y1 = 0;
        REQUIRE(b.findZoneText("1", x1, y1));
        b.down(x1, y1);
        for (int i = 1; i <= 5; ++i)
            b.move(x1 - static_cast<float>(i) * 10.0f, y1 - static_cast<float>(i) * 4.0f);
        b.up(x1 - 50.0f, y1 - 20.0f);
        CHECK(b.bus.history().undoDepth() == baseDepth + 1);
        // Individual knob turn on same frequency param starts its own undo step.
        REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, 0, 0.75));
        CHECK(b.bus.history().undoDepth() == baseDepth + 2);
        REQUIRE(b.bus.undo());
        REQUIRE(b.bus.undo());
        CHECK(fx.params[0] == Catch::Approx(origF));
        CHECK(fx.params[1] == Catch::Approx(origG));
        CHECK_FALSE(b.bus.dirty());
    }

    SECTION("PatternMidiProgram turns coalesce per field without merging Program and Bank MSB")
    {
        Bench b;
        auto& p = const_cast<model::Project&>(b.bus.project());
        p.midi.output.programPerPattern = true;
        b.bus.checkpoint();
        auto& values = b.shell().values();
        values.set("midi.program", 0, 5.0f);
        values.set("midi.program", 0, 12.0f);
        CHECK(b.bus.history().undoDepth() == 1);
        values.set("midi.bankMsb", 0, 2.0f);
        values.set("midi.bankMsb", 0, 4.0f);
        CHECK(b.bus.history().undoDepth() == 2);
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project().scenes[0].patterns[0].midiPrograms[0].bankMsb == -1);
        CHECK(b.bus.project().scenes[0].patterns[0].midiPrograms[0].program == 12);
        REQUIRE(b.bus.undo());
        CHECK(b.bus.project().scenes[0].patterns[0].midiPrograms[0].program == -1);
    }
}

TEST_CASE("fx touch: TRANCE GATE paints whole strokes on inserts and buses, with one undo", "[app][fx][trancegate]")
{
    for (const auto address : {base::FxSlot::Fx1, base::FxSlot::Send, base::FxSlot::Master})
    {
        Bench b;
        REQUIRE(b.openSlot(address, model::EffectType::TranceGate));
        if (address == base::FxSlot::Fx1)
        {
            b.shell().state().rackSlot = address;
            REQUIRE(b.shell().open("track.rack"));
            b.drop = Bench::kRackDrop;
            b.render();
        }
        const auto& slot = domain::fxSlotOf(b.bus.project(), static_cast<int>(address), 0, 0);
        const auto initial = slot.params;
        float x, y;
        REQUIRE(b.findZoneText("OFF", x, y));
        REQUIRE(b.findZoneText("16", x, y));
        const float bottom = b.zone().bottom() - 15;
        b.down(124, bottom); // OFF under step one
        b.render();
        b.move(1204, bottom); // reach step sixteen in one move
        b.up(1204, bottom);
        REQUIRE(slot.shiftParams);
        for (int k = 0; k < 4; ++k)
            CHECK((*slot.shiftParams)[k] == 0);
        REQUIRE(b.bus.undo());
        CHECK_FALSE(slot.shiftParams);
        REQUIRE(b.bus.redo());
        b.down(124, b.zone().y + 25);
        b.move(196, b.zone().y + 62);
        b.move(268, b.zone().y + 99);
        b.up(268, b.zone().y + 99);
        REQUIRE(slot.shiftParams);
        CHECK((*slot.shiftParams)[0] == Catch::Approx(0b11100100 / 255.0));
        CHECK(slot.params == initial);

        b.host.control({hal::ControlEvent::Kind::Press, hal::Control::Step2}, ++b.now);
        b.down(124, bottom);
        b.up(124, bottom);
        b.host.control({hal::ControlEvent::Kind::Release, hal::Control::Step2}, ++b.now);
        REQUIRE(slot.shiftParams);
        CHECK((*slot.shiftParams)[0] == Catch::Approx(0b11100100 / 255.0));
    }
}

TEST_CASE("fx eq touch: dynamic EQ selects a band, drags, and rebinds both knob pages", "[app][fx][eq-touch][dynamiceq]")
{
    namespace d = base::deq;
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    for (const auto slot : kAllSlots)
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::DynamicEq));
        const auto& s = domain::fxSlotOf(b.bus.project(), static_cast<int>(slot), 0, 0);
        float x = 0, y = 0;
        REQUIRE(b.findZoneText("4", x, y));
        const auto initial = b.bus.history().undoDepth();
        b.down(x, y);
        b.move(x - 95, y - 21);
        b.up(x - 95, y - 21);
        b.render();
        CHECK(s.knob(d::index(3, d::Frequency), 1) < 0.81);
        CHECK(s.knob(d::index(3, d::Gain), 0) > 0.6);
        CHECK(s.knob(d::index(0, d::Gain), 0.5) == 0.5);
        CHECK(b.bus.history().undoDepth() == initial + 1);
        b.host.control({Turn, Knob5, -8}, ++b.now);
        CHECK(s.params[3] < 0.5);
        CHECK(s.params[0] == 0.5);
        b.host.control({Press, Shift, 127}, ++b.now);
        b.render();
        b.host.control({Turn, Knob4, 1}, ++b.now);
        b.host.control({Release, Shift, 0}, ++b.now);
        CHECK(s.knob(d::index(3, d::Shape), 0) == 1);
        b.render();
        const auto depth = b.bus.history().undoDepth();
        bool found = false;
        for (const auto& cmd : b.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && b.dl.textOf(cmd) == "2  BELL")
            {
                found = true;
                x = cmd.rect.x + 30;
                y = cmd.rect.y;
                break;
            }
        REQUIRE(found);
        b.down(x, y);
        b.up(x, y);
        b.render();
        CHECK(b.bus.history().undoDepth() == depth);
        b.host.control({Turn, Knob5, 3}, ++b.now);
        CHECK(s.params[1] > 0.5);
        CHECK(s.params[3] < 0.5);
        if (slot == base::FxSlot::Fx1)
        {
            const auto range = s.params[1];
            b.host.control({Press, Step3}, ++b.now);
            b.render();
            b.host.control({Turn, Knob5, -6}, ++b.now);
            b.host.control({Release, Step3}, ++b.now);
            const auto& pattern = b.bus.project().scenes[0].patterns[0];
            const auto* lock = pattern.lock(2, 0, model::LockSlot::Fx1P2);
            REQUIRE(lock != nullptr);
            CHECK(lock->value < range);
            CHECK(s.params[1] == range);
            CHECK(pattern.lock(2, 0, model::LockSlot::Fx1P5) == nullptr);
        }
    }
}

TEST_CASE("fx eq touch: Dynamic EQ tap and selector bind every control on both band pages",
          "[app][fx][eq-touch][dynamiceq]")
{
    namespace d = base::deq;
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    Bench b;
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::DynamicEq));
    b.shell().state().rackSlot = base::FxSlot::Fx1;
    REQUIRE(b.shell().open("track.rack"));
    const auto page = [&](int band, bool shift) {
        CAPTURE(band, shift);
        b.render();
        const auto& strip = b.shell().strip().model();
        const std::string title = "BAND " + std::to_string(band + 1) + (shift ? " · SHIFT" : "");
        CHECK(strip.tab == title);
        const auto* view = static_cast<const gui::screens::FxSlotsView*>(b.host.router().view("fx.slots"));
        REQUIRE(view != nullptr);
        const auto& v = view->slots[0];
        REQUIRE(v.eqBand == band);
        REQUIRE(v.allKnobs.size() == base::kEffectKnobs);
        const int mainKeys[] = {d::index(band, d::Frequency), d::index(band, d::Gain), d::index(band, d::Q),
                                d::index(band, d::Threshold), band, d::index(band, d::Ratio)};
        const int shiftKeys[] = {d::index(band, d::Attack), d::index(band, d::Release), d::index(band, d::Mode),
                                 d::index(band, d::Shape), d::kOutput, d::kMix};
        for (int n = 0; n < base::kKnobs; ++n)
        {
            const auto& column = strip.columns[n];
            REQUIRE(column.spec != nullptr);
            CHECK(column.spec == b.shell().values().spec(v.allKnobs[shift ? shiftKeys[n] : mainKeys[n]]));
        }
    };
    const auto depth = b.bus.history().undoDepth();
    page(0, false);
    b.host.control({Turn, Selector, 1}, ++b.now);
    page(1, false);
    for (int band = 0; band < d::kBands; ++band)
    {
        const float x = 158.0f + 308.0f * band;
        b.down(x, 303);
        b.up(x, 303);
        page(band, false);
        b.host.control({Press, Shift, 127}, ++b.now);
        page(band, true);
        b.host.control({Release, Shift, 0}, ++b.now);
    }
    b.host.control({Press, Shift, 127}, ++b.now);
    for (int band = 2; band >= 0; --band)
    {
        b.host.control({Turn, Selector, -1}, ++b.now);
        page(band, true);
    }
    b.host.control({Release, Shift, 0}, ++b.now);
    CHECK(b.bus.history().undoDepth() == depth);
    // Turning an encoder immediately after the selector must edit the new band, even before a redraw.
    b.host.control({Turn, Selector, 2}, ++b.now);
    b.host.control({Turn, Knob2, 5}, ++b.now);
    const auto& s = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    CHECK(s.knob(d::index(2, d::Gain), 0.5) > 0.5);
    CHECK(s.knob(d::index(0, d::Gain), 0.5) == 0.5);
}

TEST_CASE("fx eq touch: Dynamic EQ graph takes the former knob row and restores the static EQ layout",
          "[app][fx][eq-touch][dynamiceq]")
{
    namespace d = base::deq;
    Bench b;
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::DynamicEq));
    b.shell().state().rackSlot = base::FxSlot::Fx1;
    REQUIRE(b.shell().open("track.rack"));
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Frequency), 0.406));
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Gain), 0));
    b.render();
    // At -15 dB, handle 1 sits over the old third dial. A drag up by 32.4 canvas pixels adds 6 dB.
    b.down(530, 577);
    b.move(530, 545);
    b.up(530, 545);
    b.render();
    const auto& s = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    CHECK(s.knob(d::index(0, d::Gain), 0) == Catch::Approx(0.2).margin(0.01));
    const auto height = [&] {
        for (const auto& cmd : b.render().commands())
            if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.w == fxvis::kZone.w && cmd.rect.y == 376)
                return cmd.rect.h;
        return 0.0f;
    };
    CHECK(height() == 240);
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::ParametricEqFour));
    CHECK(height() == fxvis::kZone.h);
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::DynamicEq));
    CHECK(height() == 240);
}

TEST_CASE("fx eq touch: Dynamic EQ rack Q sliders select, drag and release without editing other bands",
          "[app][fx][eq-touch][dynamiceq]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    namespace d = base::deq;
    for (const auto slot : {base::FxSlot::Fx1, base::FxSlot::Send, base::FxSlot::Master})
    {
        CAPTURE(static_cast<int>(slot));
        Bench b;
        REQUIRE(b.openSlot(slot, model::EffectType::DynamicEq));
        if (slot == base::FxSlot::Fx1)
        {
            b.shell().home();
            b.shell().state().rackSlot = slot;
            REQUIRE(b.shell().open("track.rack"));
            b.render();
        }
        const int address = static_cast<int>(slot);
        const auto q = [&](int band) {
            const auto& s = domain::fxSlotOf(b.bus.project(), address, 0, 0);
            return s.knob(d::index(band, d::Q), 7.0 / 117);
        };
        const auto depth = b.bus.history().undoDepth();
        const double initial = q(0);
        // The first slider sits in the former title. Selecting it, including touch jitter, is edit-free.
        b.down(122, 322);
        b.move(125, 323);
        b.up(125, 323);
        CHECK(b.bus.history().undoDepth() == depth);
        // The thin vertical meter at the right is read-only, even if a drag crosses the slider.
        b.down(312, 334);
        b.move(120, 334);
        b.up(120, 334);
        CHECK(q(0) == initial);
        // Use the full height, from the band caption down to the bottom edge.
        b.down(60, 288);
        b.move(175, 349);
        CHECK(q(0) > 0.4);
        b.render();
        b.move(330, 349);
        b.up(330, 349);
        CHECK(q(0) == 1);
        CHECK(q(1) == initial);
        CHECK(b.bus.history().undoDepth() == depth + 1);
        REQUIRE(b.bus.undo());
        CHECK(q(0) == initial);

        REQUIRE(domain::setFxKnob(b.bus, address, 0, 0, d::index(1, d::Shape), 1));
        b.host.control({Press, Shift, 127}, ++b.now);
        b.render();
        b.down(500, 322);
        b.move(740, 322);
        b.up(740, 322);
        b.host.control({Release, Shift, 0}, ++b.now);
        CHECK(q(1) == Catch::Approx(17.0 / 117).margin(1e-6));
        CHECK(q(0) == initial);
        b.render();
        b.down(122, 322);
        b.render();
        b.host.control({Turn, Knob3, 1}, ++b.now);
        const double turned = q(0);
        CHECK(turned > initial);
        b.move(300, 322);
        b.up(300, 322);
        CHECK(q(0) == turned);
    }
}

TEST_CASE("fx eq touch: Dynamic EQ shelf Q responds on the first detent after a narrow bell",
          "[app][fx][eq-touch][dynamiceq]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    namespace d = base::deq;
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, model::EffectType::DynamicEq));
    CHECK(d::choice(-1) == d::LowShelf);
    CHECK(d::choice(std::numeric_limits<float>::quiet_NaN()) == d::LowShelf);
    CHECK(d::choice(1000) == d::HighShelf);
    const auto readQ = [&] { return d::q(b.shell().values().get("fx1.dynamiceq.b1q", 0)); };
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Q), 1));
    REQUIRE(readQ() == Catch::Approx(12));
    for (double shape : {0.0, 1.0})
    {
        REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Shape), shape));
        b.render();
        CHECK(readQ() == Catch::Approx(2));
        b.host.control({Turn, Knob3, 1}, ++b.now);
        CHECK(readQ() == Catch::Approx(2));
        REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Shape), 0.5));
        CHECK(readQ() == Catch::Approx(12));
    }
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, d::index(0, d::Shape), 1));
    b.render();
    b.host.control({Turn, Knob3, -1}, ++b.now);
    CHECK(readQ() == Catch::Approx(1.9));
    CHECK(domain::fxSlotOf(b.bus.project(), 0, 0, 0).knob(d::index(0, d::Q), 0) == Catch::Approx(16.0 / 117));
}

TEST_CASE("fx eq touch: Dynamic EQ stops metering outside the Device Chain and resumes on return",
          "[app][fx][eq-touch][dynamiceq]")
{
    app::EngineHost engine{2, 0, base::kEngineRate};
    Bench b(&engine);
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::DynamicEq));
    engine.sync().installProject(b.bus.project());
    b.shell().state().rackSlot = base::FxSlot::Fx1;
    const auto metered = [&] {
        b.host.router().frame(++b.now);
        b.render();
        alignas(16) float left[base::kBlockFrames]{}, right[base::kBlockFrames]{};
        float* outputs[] = {left, right};
        for (int i = 0; i < 8; ++i)
            engine.process({{}, outputs, base::kBlockFrames});
        return engine.takeFeed().fx.meteredSlot;
    };
    REQUIRE(b.shell().open("track.rack"));
    REQUIRE(metered() == 0);
    b.host.router().frame(b.now + 50);
    b.render();
    REQUIRE(b.shell().body() != nullptr);
    CHECK_FALSE(b.shell().body()->dirty(b.now + 50));
    // The first new detector value after silence must still wake the page.
    alignas(16) float left[base::kBlockFrames]{0.5f}, right[base::kBlockFrames]{};
    engine.engine().fx().processInsert(0, left, right);
    float* outputs[] = {left, right};
    engine.process({{}, outputs, base::kBlockFrames});
    engine.takeFeed(); // GuiHost snapshots the feed before routing and checking for a repaint.
    b.host.router().frame(b.now + 110);
    CHECK(b.shell().body()->dirty(b.now + 110));
    b.shell().home();
    CHECK(metered() == -1);
    REQUIRE(b.shell().open("track.rack"));
    CHECK(metered() == 0);
    b.shell().state().rackSlot = base::FxSlot::Fx2;
    CHECK(metered() == -1);
}

TEST_CASE("fx eq touch: extended controls survive presets, engine translation and project recall", "[app][fx][dynamiceq]")
{
    using namespace services::store;
    constexpr auto type = model::EffectType::DynamicEq;
    const auto init = domain::withFxType({}, type, 0, 0);
    const auto presets = domain::fxFactoryPresets(domain::fxPresetFamily(type));
    REQUIRE_FALSE(presets.empty());
    for (const auto& p : presets)
    {
        CAPTURE(p.name);
        auto applied = domain::withFxPreset(init, p.payload, 0, 0, true);
        REQUIRE(applied.ok());
        CHECK_FALSE(domain::fxAtDefaults(applied.value(), 0, 0));
        const auto payload = domain::fxPresetPayload(applied.value(), 0);
        const auto recalled = domain::withFxPreset(init, payload, 0, 0, false);
        REQUIRE(recalled.ok());
        CHECK(domain::fxPresetPayload(recalled.value(), 0) == payload);
    }
    Bench b;
    REQUIRE(b.openSlot(base::FxSlot::Fx1, type));
    const int shape = base::deq::index(3, base::deq::Shape);
    REQUIRE(domain::setFxKnob(b.bus, 0, 0, 0, shape, 1));
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, model::EffectType::ChannelEq));
    REQUIRE(domain::selectFxType(b.bus, 0, 0, 0, type));
    const auto& s = domain::fxSlotOf(b.bus.project(), 0, 0, 0);
    const auto bytes = cbor::encode(toCbor(s));
    model::EffectSlot saved;
    DecodeReport report;
    fromCbor(cbor::decode(bytes).value(), saved, report);
    CHECK(report.warnings.empty());
    CHECK(s == saved);
    const auto list = fx::engineTypes(fx::EffectRegistry::builtin(), fx::SlotKind::Insert);
    const auto settings = engine::fxbank::settingsOf(saved, fx::SlotKind::Insert, list);
    REQUIRE(settings.type >= 0);
    CHECK(settings.params[shape] == 1);
    CHECK(settings.params[base::deq::index(2, base::deq::Gain)] == 0.5f);
    CHECK(settings.params[base::deq::index(0, base::deq::Frequency)] == Catch::Approx(0.233));
}
