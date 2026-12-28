// The effect screens (screens/effects.md "Layout"; 03-ui/screens.md UI-260…268; v1 ui/screens/effects and
// ui/widgets/EffectPanel): FX1 / FX2 insert pages under TRACK MENU, each a full-width EffectPanel body. The strip
// descriptor carries only the tab: the panel binds the six columns to the slot's current effect (UID-125, UID-826).
//   track.fx1 / track.fx2: Full template, track context bar, breadcrumb HOME › TRACK MENU › FX1.
//   track.rack / mixer.busFx: DEVICE CHAIN, the one rack every device of every chain is edited on, opened from
//     TRACK MENU and from MIXER's FX SETTING › TYPE rows (ChainScreens.h); BACK returns to where it was opened.
//
// EffectPanel (components/visuals.md "EffectPanel"; UID-825…842): the one panel every effect in every slot is edited
// on, generated from what the "fx.slots" view says of the slot's effect — no effect has a bespoke screen (UID-217).
// Geometry: panel 16,152,1248×456; header (40 lpx icon, slot caption, name, MIX hint, BYPASS, SELECT FX); option cells x = 24 + 208·(n−1), y 240, 192 × 80; base visual zone 32,336,1216×152.
// STOCK expands the plot above the strip. Arrows mark the active XY pair. The rack (track.rack) uses the
// full body height for two 35-pixel touch rows above the effect controls or the embedded plug-in editor.
// Some STOCK effects have a two-way view switch beside their options. A view only routes the next gesture.
// Its device row speaks TRACK MENU's card language: each device shows its place, icon, name and an on / bypassed dot
// (a tap on its right 44 lpx toggles BYPASS), a › after each device shows the signal's way, and empty places are
// outlines with nothing filled ("+ ADD" ends the track chain; Send and Master's fixed places read "+"). A device moves
// along its chain with the MOVE keys, a drag along the row or SHIFT + a turn of the selector. An empty device's body
// offers ADD EFFECT and, where the track can take one, ADD PLUG-IN. The NEW group’s knob glyphs sit over the strip's readouts
// (ParamColumn::readoutCentre), so each knob is above the encoder that turns it.
//   - knob n = the view's columns[n−1]; "" = empty column and glyph; the strip is rebound to them (tab FX1 / FX2 /
//     SEND FX / MASTER FX);
//   - options: Toggle, Segmented (caption on a hairline) or OptionSelector (the parameter's custom picker or enum list);
//     a momentary Toggle (FxOptionView::momentary, e.g. DELAY's KILL INPUT) works as both: a tap toggles its stored
//     value, a press-and-hold sets the option live on the engine instance (command `fx.optionLive`) and restores the
//     stored value on release;
//   - SELECT FX: popup `fx.select` (the grid of the slot shown); BYPASS: command `fx.toggleBypass`; the bus banner's
//     USE …: command `fx.setMode`. effects/Commands.md.
//   - the visual zone (UID-834/835): the slot's visual kind (lfoCurve, eqCurve, filterCurve, delayTaps, decayCurve,
//     meters, duckEnvelope, pitchSplice; effects/visuals/) drawn from the knob values through the kind's adapter;
//     its live parts (IN/OUT/GR, the duck dot and SOURCE flash, the LIMIT LED) read view "fx.live" of the slot the
//     panel asks the engine to meter (command `fx.meter` on every rebind). MULTI MODE FILTER's filterCurve diagram
//     is touch-driven (FilterTouch.h): drag its cut-off line for CUT OFF (x) and RESONANCE (y), with the held
//     steps as locks and the values shown in the encoder strip.
// Rotary focus order: SELECT FX → BYPASS → option cells left to right; push activates.
//
// The device chain fits the selected plug-in's screen alongside its controls. The corner arrows expand it to
// native size. The plug key opens the effect picker and the cross empties the slot. In the expanded view the
// context bar has SELECT FX and the strip's FX MENU holds the other slot actions.
// Screenless effects use parameter cards. The app supplies each encoder binding in fx.slots.
#include "gui/screens/effects/ChainScreens.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/PluginXy.h"
#include "gui/screens/effects/StockTouch.h"
#include "gui/screens/effects/visuals/EqTouch.h"
#include "gui/screens/effects/visuals/FilterTouch.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/effects/visuals/GateGrid.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/screens/plugin/PluginCanvas.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/LiveMarks.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <tuple>
#include <utility>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;
using Control = FxOptionView::Control;
constexpr int kKnobs = base::kKnobs;
constexpr int kMaxSegments = 8; // a Segmented option shows at most this many items

constexpr RectF kPanel {16, 152, 1248, 456};
constexpr std::int64_t kMomentaryHoldNs = 400'000'000; // a momentary option press this long holds; a shorter tap latches
constexpr RectF kRackPanel = layout::bodyRects(BodyTemplate::Full).content;
constexpr float kRackLeft = kRackPanel.x + 12, kRackRight = kRackPanel.x + kRackPanel.w - 12;
constexpr float kDeviceW = 194, kDevicePitch = kDeviceW + 12;
constexpr float kDragSlop = 40; // 25 px: a tap on the unit's panel wanders this far before it is a drag
constexpr float kRackRowH = 56, kRackKeyY = kRackPanel.y + 2;
constexpr float kRackDeviceY = kRackKeyY + kRackRowH + 6;
constexpr float kRackBodyY = kRackDeviceY + kRackRowH + layout::gap;
constexpr float kStockControlsH = 56; // match the device row's 35 display pixels
constexpr float kStockFooterH = 40;   // 24 for the two direction markers and clearance above the strip
constexpr std::string_view kSendAmount = "send.amount";
constexpr RectF kRackSendAmount{kRackLeft + 4 * kDevicePitch, kRackDeviceY, 400, kRackRowH};
constexpr RectF kSendRail{kRackSendAmount.x + 156, kRackSendAmount.y + kRackSendAmount.h / 2 - 3, 180, 6};

constexpr RectF kBanner {24, 240, 1216, 80};
constexpr RectF kBannerButton {1032, 252, 192, 56};
constexpr RectF kSelectFx {1056, 160, 192, 56}, kBypass {896, 160, 144, 56};
constexpr RectF kMixHint {400, 172, 224, 32};
constexpr RectF kPresets{312, 160, 144, 56};
constexpr RectF kAssignPlugin{600, 412, 80, 80};
constexpr float kFramePad = 16;
constexpr RectF kInlineCanvas{44, kRackBodyY + kFramePad, 864, 316};
// The rack's empty device: ADD EFFECT (the effect list, as FX does) beside ADD PLUG-IN where the track can take one,
// or alone in the middle. Lowered with the rest of the rack's body.
constexpr RectF kAddEffect{384, 334, 256, 152}, kAddPlugin{656, 334, 256, 152}, kAddEffectAlone{512, 334, 256, 152};
struct PluginControls
{
    RectF page, presets, xy, select, remove;
};
constexpr PluginControls kControlsRow{{24, 240, 400, 80}, {432, 248, 152, 56}, {672, 242, 180, 72},
                                      {1064, 242, 88, 72}, {1168, 242, 88, 72}};
constexpr PluginControls kControlsRail{{946, kRackBodyY, 306, 80}, {946, kRackBodyY + 88, 306, 72},
                                       {946, kRackBodyY + 168, 306, 80}, {946, kRackBodyY + 256, 147, 92},
                                       {1105, kRackBodyY + 256, 147, 92}};

constexpr float kExpandSize = 44;
constexpr RectF kRowExpand{600, 248, kExpandSize, kExpandSize};

RectF panelFrame(RectF image) noexcept
{
    const float w = std::max(image.w + 2 * kFramePad, kExpandSize + 4);
    const float h = std::max(image.h + 2 * kFramePad, kExpandSize + 4);
    return {image.x - (w - image.w) / 2, image.y - (h - image.h) / 2, w, h};
}

RectF cornerExpandKey(RectF frame) noexcept
{
    return {frame.right() - kExpandSize - 2, frame.y + 2, kExpandSize, kExpandSize};
}

RectF panelRect(const FxPluginView* pv, bool inChain) noexcept
{
    if (pv == nullptr || pv->width <= 0 || pv->height <= 0)
        return inChain ? kInlineCanvas : pluginCanvas::body;
    const auto native = pluginCanvas::rect(pv->width, pv->height, pv->centerCanvas);
    if (! inChain)
        return native;
    const float scale = std::min({1.0f, kInlineCanvas.w / native.w, kInlineCanvas.h / native.h});
    const float w = native.w * scale, h = native.h * scale;
    return {kInlineCanvas.x + (kInlineCanvas.w - w) / 2, kInlineCanvas.y + (kInlineCanvas.h - h) / 2, w, h};
}

constexpr float kOptionY = 240, kOptionH = 80, kKnobY = 548, kKnobR = 36;
constexpr RectF cell(int c0, int span = 1) noexcept
{
    return {24 + 208 * static_cast<float>(c0), kOptionY, 192 + 208 * static_cast<float>(span - 1), kOptionH};
}
// A knob glyph's centre: over its readout on the strip, which spreads the readouts toward the first and last encoders.
float knobCx(int n0, const tk::Palette& p) noexcept
{
    return ParamColumn::readoutCentre(n0, p);
}

// Knob glyph (components/visuals.md "KnobGlyph"): Ø 72 (value arc r 33, 4 lpx, 270° from 7:30 to 4:30), body r 26
// surface-3, pointer 3 lpx text-1 from r 8 to r 22. The value arc is a run of 4 lpx dots 2 lpx apart along a cached
// unit circle (no trigonometry per frame).
constexpr float kArcR = 33, kArcW = 4, kBodyR = 26, kStart = 135, kSweep = 270;
constexpr int kArcSteps = 78; // ≈ 2 lpx per dot along the arc
struct ArcTable
{
    std::array<float, kArcSteps + 1> c{}, s{};
    ArcTable()
    {
        for (int i = 0; i <= kArcSteps; ++i)
        {
            const float a = (kStart + kSweep * static_cast<float>(i) / kArcSteps) * 3.14159265f / 180.0f;
            c[static_cast<std::size_t>(i)] = std::cos(a);
            s[static_cast<std::size_t>(i)] = std::sin(a);
        }
    }
};
const ArcTable& arcTable()
{
    static const ArcTable t; // rt-ok: message-thread constant table, built at first use
    return t;
}

// A rack effect without a plot can use the whole panel for its controls. Keep the same horizontal centres as
// the hardware readouts, including empty positions and SHIFT assignments.
struct Dial
{
    float x, y;
    bool large;
    float radius() const noexcept { return large ? 48 : kArcR; }
    RectF hit() const noexcept
    {
        if (large)
            return {x - 64, y - 92, 128, 244};
        constexpr float reach = kKnobR + 8;
        return {x - reach, y - reach, 2 * reach, 2 * reach};
    }
};

void knobGlyph(DrawList& dl, const tk::Palette& p, Dial dial, float pos, bool bipolar, std::uint32_t arc)
{
    pos = std::clamp(pos, 0.0f, 1.0f);
    const auto [cx, cy, large] = dial;
    const float radius = dial.radius(), width = large ? 6 : kArcW, body = large ? 39 : kBodyR;
    const auto& t = arcTable();
    dl.stroke({cx - radius, cy - radius, 2 * radius, 2 * radius}, p.borderStrong, width, radius);
    if (large)
    {
        dl.fill({cx - 40, cy + 35, 80, 18}, p.bg);
        for (std::size_t i = 0; i <= kArcSteps; i += 3)
        {
            const float outer = i % (kArcSteps / 2) == 0 ? 62 : 58;
            glyph::line(dl, cx + 54 * t.c[i], cy + 54 * t.s[i], cx + outer * t.c[i], cy + outer * t.s[i],
                        2, i % (kArcSteps / 2) == 0 ? p.text2 : p.borderStrong);
        }
    }
    else
        draw::plotPanel(dl, p, {cx - 27, cy + 24, 54, 13}, 0);
    const int end = static_cast<int>(std::lround(pos * kArcSteps)), mid = kArcSteps / 2;
    const int a = bipolar ? std::min(mid, end) : 0, b = bipolar ? std::max(mid, end) : end;
    if (b > a)
        for (int i = a; i <= b; ++i)
            dl.fill({cx + radius * t.c[static_cast<std::size_t>(i)] - width / 2,
                     cy + radius * t.s[static_cast<std::size_t>(i)] - width / 2, width, width}, arc, width / 2);
    dl.fill({cx - body, cy - body, 2 * body, 2 * body}, p.surface3, body);
    const float pc = t.c[static_cast<std::size_t>(end)], ps = t.s[static_cast<std::size_t>(end)];
    glyph::line(dl, cx + 8 * pc, cy + 8 * ps, cx + (body - 4) * pc, cy + (body - 4) * ps, large ? 4 : 3, p.text1);
}

// The live marker (the value the effect hears now, moved by a modulation, a step lock or a motion lane off the set
// value): the accent dot of gui/widgets/LiveMarks.h on the value arc at `live`; nothing while it sits on the set
// position's arc step `pos`.
void liveDot(DrawList& dl, const tk::Palette& p, Dial dial, float pos, float live)
{
    const auto& t = arcTable();
    const int at = static_cast<int>(std::lround(std::clamp(live, 0.0f, 1.0f) * kArcSteps));
    if (at == static_cast<int>(std::lround(std::clamp(pos, 0.0f, 1.0f) * kArcSteps)))
        return;
    const auto i = static_cast<std::size_t>(at);
    live::dot(dl, p, dial.x + dial.radius() * t.c[i], dial.y + dial.radius() * t.s[i]);
}

class EffectPanel final : public Widget, public PresetOwner, public StripOwner, public HoldOwner
{
public:
    enum class Target : std::uint8_t
    {
        SelectFx,
        Bypass,
        OptionCell,
        Banner,
        Presets,   // PLUGIN: PRESETS
        PluginPage, // PLUGIN: the encoders' page
        SelectPlugin,
        DeviceEditor,
        PluginXy,
        RemovePlugin, // PLUGIN: empties the slot (one undo step, as NONE in either picker)
        Mix,
        AddEffect // the rack's empty device: ADD EFFECT opens the effect list
    };

    EffectPanel(const BodyArgs& a, FxSlot slot, bool rack = false) : host_(a.host), slot_(slot), rack_(rack)
    {
        EffectIcon::warm();
        (void)arcTable();
    }
    ~EffectPanel() override { releaseHold(); } // the screen was left with a momentary option still pressed

    RectF bounds() const noexcept override { return rack_ ? kRackPanel : kPanel; }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const ViewHold hold{*this};
        refresh();
        paintedHeld_ = heldOption_;
        paintedView_ = stock_.selected();
        nextRoomFrame_ = 0;
        liveShown_ = false; // the knobs and the picture ask again
        const auto& p = ctx.palette;
        if (editing())
        {
            paintEditor(dl, ctx);
            return;
        }
        draw::plotPanel(dl, p, bounds(), tk::radiusM);
        if (rack_)
            paintRack(dl, ctx);
        else
            paintHeader(dl, ctx);
        if (fxIsNone(slot().effect))
        {
            if (rack_)
            {
                paintAddChoices(dl, ctx);
                return;
            }
            dl.text(640, 380, Align::Centre, TextStyleId::Body, p.text3, "No effect in this slot. SELECT FX to choose one.");
            if (canAssignPlugin())
                paintPluginKey(dl, ctx, kAssignPlugin, Target::SelectPlugin);
            return;
        }
        if (isPlugin())
        {
            if (fxActive(slot_, mode()))
                paintPluginControls(dl, ctx);
            else
                paintInactiveBus(dl, ctx);
            return;
        }
        if (! slot().stock)
            paintOptions(dl, ctx);
        if (stock_.active() && ! stock_.current(*host_))
            stock_.end();
        showingVisual_ = ! slot().stock || ! stock_.customPlot();
        if (showingVisual_)
            paintVisual(dl, ctx);
        if (slot().stock)
        {
            if (stock_.customPlot() || (stock_.active() && ! stock_.editingQ()))
                paintStockXY(dl, ctx);
            if (fxActive(slot_, mode()))
            {
                const auto& sv = slot();
                if (sv.effect != "filter" || currentOptions()[0] != 3)
                    stock_.drawAxes(dl, ctx);
                // The gap between the middle encoder marks stays clear in every view.
                if (sv.bypass || (sv.mixHint && heardColumn(5) == 0))
                    dl.text(640, CapMid{stock_.plot().bottom() + 16}, Align::Centre, TextStyleId::Caption,
                            sv.bypass ? p.warn : p.text2, sv.bypass ? "BYPASSED" : "DRY ONLY");
            }
            paintOptions(dl, ctx); // SYNC floats on top of the modulation graph.
        }
        else if (key_.effect != "dynamiceq")
            paintKnobs(dl, ctx);
        if (liveShown_)
            paintedLive_ = liveSerialShown();
    }
    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        if (nextRoomFrame_ > 0 && nowMs >= nextRoomFrame_ && ! host_->popupOpen())
            return true;
        if (paintedView_ != stock_.selected())
            return true;
        if (heldOption_ != paintedHeld_) // a momentary option is being pressed or was released
            return true;
        if (showingVisual_ && visual_ && visual_->dirty(nowMs)) // animating: the LFO scroll, live meters, the splice clock
            return true;
        // Poll at the analyser rate, but don't rebuild the whole panel for identical frames.
        if (visual_ && key_.effect == "dynamiceq" && nowMs - eqPollMs_ >= 40)
        {
            const auto* live = host_->viewAs<FxLiveView>("fx.live");
            const bool valid = live && live->valid;
            if (valid != eqMetered_)
                return true;
            if (valid)
            {
                const auto& drawn = visual_->model();
                if (live->spectrum != drawn.spectrum)
                    return true;
                for (int b = 0; b < base::deq::kBands; ++b)
                    if (live->telemetry[b + base::deq::kBands] != drawn.detectorDb[b] ||
                        (drawn.band[b].enabled && live->telemetry[b] != drawn.changeDb[b]))
                        return true;
            }
            eqPollMs_ = nowMs;
        }
        const auto* pv = pluginView();
        if (pv != nullptr && pv->slots[static_cast<std::size_t>(slot_)].editor && pv->serial != paintedSerial_)
            return true;
        if (key_.effect == "trancegate" && visual_ && fxActive(slot_, mode()))
        {
            // Only redraw the sequencer when one of its two playheads moves.
            const auto& shown = visual_->model();
            if (shown.playing != host_->state().playing)
                return true;
            if (shown.playing)
            {
                const auto* live = host_->viewAs<FxLiveView>("fx.live");
                const auto heads = base::trance::playheads(live && live->valid ? live->telemetry[1] : 0);
                if (shown.gateLeft != heads.left || shown.gateRight != heads.right)
                    return true;
            }
        }
        if (key_.effect == "ducker") // a pad can fire and the lamp can expire with transport stopped
        {
            const auto* live = host_->viewAs<FxLiveView>("fx.live");
            if (sourceLit(live, currentOptions()[1]) != paintedFlash_)
                return true;
        }
        if (showingVisual_ && visual_ && visual_->kind() == "meters") // so do the bars
        {
            const auto* live = host_->viewAs<FxLiveView>("fx.live");
            if (live != nullptr && live->valid &&
                std::max({live->in[0], live->in[1], live->out[0], live->out[1]}) > 1e-3f)
                return true;
        }
        if (rack_ && base::isFxSend(slot_) && (track() != key_.track || scene() != key_.scene ||
                                             value(kSendAmount) != paintedSend_))
            return true;
        if (liveShown_ && liveSerialShown() != paintedLive_)
            return true; // a knob's live value moved (polled while this page is shown)
        const auto* v = view();
        if (key_.effect == "afsControl" && fxSlotOf(v, slot_).status != paintedStatus_.view())
            return true;
        return (v != nullptr ? v->changes : 0) != key_.changes ||
               (pv != nullptr ? pv->changes : 0) != key_.pluginChanges;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        refresh();
        if (editing())
            return editorInput(e);
        if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            endTouchDrag();
            gateDrag_ = {};
            return false;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            gateDrag_ = {};
            if (qDrag_.gesture || stock_.active())
                endTouchDrag();
        }
        if (rack_ && touch::isTouch(e) && (sendFaderTouch(e) || deviceDragTouch(e)))
            return true;
        if (rack_ && touch::isTouch(e) && isPlugin() && plugin().editor && fxActive(slot_, mode()) && editorInput(e))
            return true;
        // Start the selector on the active band. Turning onto another band binds both
        // encoder pages immediately, while the rack keys remain reachable to the left.
        const bool bandTurn = e.control == hal::Control::Selector && e.kind == Kind::Turn &&
                              key_.effect == "dynamiceq" && fxActive(slot_, mode());
        // SHIFT + turn moves the device under the selector's ring, else the open one. DYNAMIC EQ's bands keep the turn
        // (SHIFT holds their second page) until the selector is on the row.
        if (rack_ && e.control == hal::Control::Selector && e.kind == Kind::Turn && host_->state().shift &&
            ! (bandTurn && rackFocus_ < 0))
        {
            const auto* v = view();
            const auto slots = deviceChain(v, base::effectScope(slot_));
            if (rackFocus_ >= Device)
            {
                const int ring = std::min(rackFocus_, Device + rackShown(slots) - 1);
                if (vacant(v, slots, ring - Device))
                    return true;
                activateRack(ring, slots, false); // opens it, as a push would
            }
            moveTo(slots, placeAfter(slots, e.value));
            return true;
        }
        if (bandTurn && rackFocus_ < 0 && focus_ < 0)
            focus_ = headerCount() + slot().eqBand;
        if (rack_ && rackInput(e))
        {
            if (bandTurn && focus_ >= kRackBodyStart)
                selectBand(focus_ - kRackBodyStart);
            return true;
        }
        if (! rack_ && isPlugin() && touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (contains(hitArea(kPresets), x, y))
                return activateTarget(Target::Presets), true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int n = focusCount();
            focus_ = std::clamp(focus_ < 0 ? (e.value > 0 ? e.value - 1 : 0) : focus_ + e.value, 0, std::max(0, n - 1));
            if (bandTurn && focus_ >= headerCount())
                selectBand(focus_ - headerCount());
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            pushStop(focus_ < 0 ? 0 : focus_, e.timeNs);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Release)
        {
            if (heldOption_ >= 0)
            {
                endHold(e.timeNs);
                return true;
            }
            return false;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (gateDrag_.gesture != 0)
        {
            if (e.value == touch::kDrag)
                return paintGateSteps(x, y);
            gateDrag_ = {};
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (heldOption_ >= 0)
            {
                endHold(e.timeNs);
                return true;
            }
            const bool handled = stock_.active() || eqDrag_.active() || filterDrag_.active() || qDrag_.gesture != 0;
            endTouchDrag();
            return handled;
        }
        if (e.value == touch::kDrag && stock_.active())
            return stock_.move(*host_, x, y);
        if (e.value == touch::kDrag)
            return heldOption_ >= 0 ||
                   (qDrag_.gesture ? moveQ(x)
                                   : eqDrag_.active() ? eqDragMove(x, y)
                                                      : filterDrag_.active() && filterDragMove(x, y));
        if (e.value != touch::kDown)
            return false;
        endTouchDrag();
        const bool bus = ! fxIsInsert(slot_);
        if (! rack_ && contains(hitArea(kSelectFx), x, y))
            return activate(0), true;
        if (! rack_ && contains(hitArea(kBypass), x, y))
            return activate(1), true;
        if (addsEffect())
        {
            if (contains(addEffectRect(), x, y))
                return host_->open("fx.select"), true;
            if (canAssignPlugin() && contains(lowered(kAddPlugin), x, y))
                return host_->open("fx.pluginSelect"), true;
        }
        else if (canAssignPlugin() && contains(hitArea(kAssignPlugin), x, y))
            return host_->open("fx.pluginSelect"), true;
        if (bus && ! fxIsNone(slot().effect) && ! fxActive(slot_, mode()))
        {
            if (contains(hitArea(lowered(kBannerButton)), x, y))
                return activate(headerCount()), true;
            return false;
        }
        if (isPlugin())
        {
            const bool embedded = rack_ && plugin().editor;
            const auto controls = pluginControls(embedded);
            if (rack_ && contains(controls.presets, x, y))
                return activateTarget(Target::Presets), true;
            if (hasRackXy() && contains(controls.xy, x, y))
                return runTarget(Target::PluginXy), true;
            if (! embedded && hasRackEditor() && contains(lowered(kRowExpand), x, y))
                return runTarget(Target::DeviceEditor), true;
            if (showsPage() && contains(controls.page, x, y))
                return activateTarget(Target::PluginPage), true;
            if (contains(hitArea(controls.select), x, y))
                return host_->open("fx.pluginSelect"), true;
            if (contains(hitArea(controls.remove), x, y))
                return removePlugin(host_->state().trackScope()), true;
            if (embedded)
                return false;
            const auto& specs = shiftPage() ? shiftColumns_ : columns_;
            for (int n = 0; n < kKnobs; ++n)
                if (specs[static_cast<std::size_t>(n)] != nullptr && contains(pluginCard(n), x, y))
                {
                    host_->dragColumn(n);
                    return true;
                }
            return false;
        }
        if (key_.effect == "dynamiceq")
        {
            for (int b = 0; b < base::deq::kBands; ++b)
                if (contains(bandRect(b), x, y))
                {
                    activate(headerCount() + b);
                    const auto& st = host_->state();
                    const auto rail = qRail(bandRect(b));
                    if (st.stepHeld == 0 && x <= rail.right() + 14)
                    {
                        const float v = value(columnKey(base::deq::index(b, base::deq::Q)));
                        qDrag_ = {ParamSource::nextGesture(), st.popupSerial, st.pattern, b, x, v};
                    }
                    return true;
                }
            return eqGrab(x, y, ctx); // the graph also owns the former knob row
        }
        if (slot().stock && stock_.hasSwitch() && contains(viewSwitch(), x, y))
        {
            const auto r = viewSwitch();
            stock_.select(x >= r.x + r.w / 2);
            return true;
        }
        int index = headerCount();
        for (int c = 0; c < kKnobs; ++c)
        {
            const int oi = cellOption_[static_cast<std::size_t>(c)];
            if (oi < 0)
                continue;
            if (contains(optionRects_[static_cast<std::size_t>(oi)], x, y))
            {
                const auto key = slot().options[static_cast<std::size_t>(oi)].key;
                if (! key.empty() && host_->mapParameter(key, host_->state().trackScope()))
                    return true;
                if (slot().options[static_cast<std::size_t>(oi)].momentary)
                {
                    focus_ = index;
                    startHold(oi, e.timeNs);
                    return true;
                }
                return activate(index, x), true;
            }
            ++index;
        }
        if (slot().stock)
        {
            // A direct grab still edits a response handle. Elsewhere, use the current view.
            if (eqGrab(x, y, ctx) || filterGrab(x, y, ctx))
                return true;
            if (slot().effect == "filter" && currentOptions()[0] == 3)
                return false;
            return stock_.down(*host_, slot(), shiftPage(), x, y, eqMeter());
        }
        // A drag on a knob glyph turns its strip column (UID-163, effects.md "Interactions"): the shell turns it.
        for (int n = 0; n < kKnobs; ++n)
            if ((shiftPage() ? shiftColumns_ : columns_)[static_cast<std::size_t>(n)] != nullptr &&
                contains(dialAt(n, ctx.palette).hit(), x, y))
            {
                host_->dragColumn(n);
                return true;
            }
        if (slot().effect == "trancegate" && contains(zone(), x, y) && x >= fxvis::GateGrid{zone()}.start())
        {
            const auto& st = host_->state();
            if (st.stepHeld == 0)
            {
                gateDrag_ = {ParamSource::nextGesture(), st.popupSerial, st.pattern};
                return paintGateSteps(x, y);
            }
            return true; // pattern words are SHIFT controls, never step locks
        }
        if (eqGrab(x, y, ctx))
            return true;
        if (filterGrab(x, y, ctx))
            return true;
        return false;
    }

private:
    struct Key
    {
        FxSlot slot;
        int scene, track;
        std::string_view effect;
        std::uint32_t changes;
        std::uint32_t pluginChanges = 0;
        bool operator==(const Key&) const = default;
    };

    // The app rebuilds "fx.slots" and "fx.plugin" on every lookup, and one build() looks them up some 25 times (slot(),
    // the rack, the plug-in helpers). Nothing a build does changes them but a command (forgetViews), so while a build
    // runs one lookup of each serves it. Outside a build every lookup is fresh, as before.
    struct ViewHold
    {
        const EffectPanel& panel;
        const bool outer; // an enclosing hold keeps the views until it ends
        explicit ViewHold(const EffectPanel& p) noexcept : panel(p), outer(p.holdViews_) { panel.holdViews_ = true; }
        ~ViewHold() noexcept
        {
            if (outer)
                return;
            panel.holdViews_ = false;
            panel.forgetViews();
        }
        ViewHold(const ViewHold&) = delete;
        ViewHold& operator=(const ViewHold&) = delete;
    };
    void forgetViews() const noexcept
    {
        heldSlots_.reset();
        heldPlugin_.reset();
    }
    const FxSlotsView* view() const noexcept
    {
        if (! holdViews_)
            return host_->viewAs<FxSlotsView>("fx.slots");
        if (! heldSlots_)
            heldSlots_ = host_->viewAs<FxSlotsView>("fx.slots");
        return *heldSlots_;
    }

public:
    bool activateStripTab() override
    {
        if (! editing())
            return false;
        editorMenu();
        return true;
    }

    // Observe hardware encoder turns so an edit to a grabbed EQ band's freq/gain or CHANNEL EQ OUTPUT GAIN, or to
    // MULTI MODE FILTER's CUT OFF/RESONANCE, cancels the active drag cleanly instead of snapping back on the next
    // touch jitter, while non-conflicting knobs stay usable two-handed. Always returns false so Shell applies the turn.
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (host_ == nullptr || detents == 0 || column0 < 0 || column0 >= kKnobs)
            return false;
        if (gateDrag_.gesture != 0 && shiftPage() && column0 < base::trance::kGroups)
            gateDrag_ = {};
        if (qDrag_.gesture && column0 == (shiftPage() ? 3 : 2))
            endTouchDrag();
        if (! stock_.active() && ! eqDrag_.active() && ! filterDrag_.active())
            return false;
        refresh();
        const auto& sv = slot();
        const auto& st = host_->state();
        const auto& keys = shiftPage() ? sv.shiftColumns : sv.columns;
        if (stock_.owns(keys[static_cast<std::size_t>(column0)]))
            stock_.end();
        if (eqDrag_.active())
        {
            if (! eqDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                                  st.popupSerial))
                endTouchDrag();
            else if (eqDrag_.conflictsWithKey(keys[static_cast<std::size_t>(column0)]))
                endTouchDrag();
        }
        if (filterDrag_.active())
        {
            if (sv.effect != "filter" ||
                ! filterDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                                      st.popupSerial))
                endTouchDrag();
            else if (filterDrag_.conflictsWithKey(keys[static_cast<std::size_t>(column0)]))
                endTouchDrag();
        }
        return false;
    }

    // PresetOwner: the shown slot's presets (view "fx.presets"; the PRESET card in the context bar).
    PresetSource* presetSource() const override
    {
        const auto* v = host_ != nullptr ? host_->viewAs<FxPresetsView>("fx.presets") : nullptr;
        if (v != nullptr)
            return v->slots[static_cast<std::size_t>(slot_)];
        return host_ != nullptr && isPlugin() ? plugin().presets.source : nullptr; // an app without "fx.presets"
    }
    // The card's REPLACE key (SELECT FX) while the plug-in's own screen fills the page (the header's is not drawn then).
    std::string_view presetKey() const override
    {
        if (host_ == nullptr)
            return {};
        const ViewHold hold{*this}; // the context bar asks every frame
        refresh();
        return editing() ? std::string_view{"REPLACE"} : std::string_view{};
    }
    void presetKeyPressed() override
    {
        if (host_ != nullptr && editing())
            runTarget(Target::SelectFx);
    }

private:
    const FxPluginView* pluginView() const noexcept
    {
        if (! holdViews_)
            return host_->viewAs<FxPluginView>("fx.plugin");
        if (! heldPlugin_)
            heldPlugin_ = host_->viewAs<FxPluginView>("fx.plugin");
        return *heldPlugin_;
    }
    bool isPlugin() const noexcept { return slot().effect == "plugin"; }
    const FxPluginSlotView& plugin() const noexcept { return fxPluginOf(pluginView(), static_cast<int>(slot_)); }
    bool canAssignPlugin() const noexcept { return fxIsNone(slot().effect) && pluginView() != nullptr; }
    bool addsEffect() const noexcept { return rack_ && fxIsNone(slot().effect); } // the rack's ADD EFFECT tile
    RectF addEffectRect() const noexcept { return lowered(canAssignPlugin() ? kAddEffect : kAddEffectAlone); }
    bool hasRackXy() const noexcept { return rack_ && isPlugin() && plugin().loaded && fxActive(slot_, mode()); }
    bool hasRackEditor() const noexcept { return rack_ && isPlugin() && plugin().screen && fxActive(slot_, mode()); }
    bool editing() const noexcept { return ! rack_ && isPlugin() && plugin().screen && plugin().editor; }
    // PRESETS: in the header of an effect page; in the rack, with the plug-in's controls, which an inactive bus
    // slot does not show.
    bool hasPresetsKey() const noexcept { return isPlugin() && (! rack_ || fxActive(slot_, mode())); }
    bool showsPage() const noexcept // the PAGE cell: a plug-in with pages, in an active slot, not editing
    {
        return isPlugin() && ! editing() && plugin().pageCount > 0 && (fxIsInsert(slot_) || fxActive(slot_, mode()));
    }
    int headerCount() const noexcept // SELECT FX, BYPASS, then the external plug-in's controls
    {
        int n = 2;
        if (hasPresetsKey())
            ++n;
        if (showsPage())
            ++n;
        if (addsEffect())
            ++n;
        if (canAssignPlugin() || (isPlugin() && fxActive(slot_, mode())))
            ++n;
        if (isPlugin() && fxActive(slot_, mode()))
            ++n; // REMOVE PLUGIN
        return n + static_cast<int>(hasRackEditor()) + static_cast<int>(hasRackXy());
    }
    const FxSlotView& slot() const noexcept { return fxSlotOf(view(), slot_); }
    // What changes when a live value of this page's knobs (either page of the SHIFT tab) may have changed, not a
    // track's heard VOLUME or PAN.
    std::uint32_t liveSerialShown() const
    {
        std::uint32_t serial = 0;
        for (const auto* keys : {&slot().columns, &slot().shiftColumns})
            for (const auto key : *keys)
                if (! key.empty())
                    serial += host_->values().liveSerialOf(key);
        return serial;
    }
    bool shiftPage() const noexcept { return host_->state().shift && ! strips_[stripIndex_].shiftTab.empty(); }
    FxMode mode() const noexcept
    {
        const auto* v = view();
        return v != nullptr ? v->mode : FxMode::Both;
    }
    int scene() const noexcept { return host_->state().scene; }
    int track() const noexcept { return host_->state().selectedTrack; }
    Key currentKey() const
    {
        const auto* v = view();
        const auto* pv = pluginView();
        return {slot_, scene(), track(), fxSlotOf(v, slot_).effect, v != nullptr ? v->changes : 0, pv != nullptr ? pv->changes : 0};
    }
    void refresh() const
    {
        keepRackSlotShown();
        keepDeviceDrag();
        auto k = currentKey();
        if (bound_ && k == key_)
            return;
        if (k.slot != key_.slot || k.scene != key_.scene || (fxIsInsert(k.slot) && k.track != key_.track) ||
            k.effect != key_.effect)
            editorTouch_ = false;
        if (k.effect == "plugin" && plugin().screen)
        {
            const bool show = ! rack_ || fxActive(slot_, mode());
            if (show != plugin().editor)
            {
                host_->command({"fx.plugin.editor", static_cast<int>(slot_), host_->state().trackScope(), show ? 1 : 0});
                forgetViews(); // the command changes what the views say
                k = currentKey();
            }
        }
        rebind(k);
        // The rack's body focus may predate this device's stops (another track's, another effect's): it moves to the
        // last stop there is, or back to the device, so the ring shows what a push runs (rackInput).
        if (rack_ && focus_ >= kRackBodyStart)
        {
            const int n = focusCount();
            focus_ = n > kRackBodyStart ? std::min(focus_, n - 1) : -1;
        }
    }
    float value(std::string_view key) const { return host_->values().get(key, host_->state().trackScope()); }
    void setValue(std::string_view key, float v) { host_->values().set(key, host_->state().trackScope(), v); }

    // The momentary option under the rotary focus (a momentary Toggle Cell), -1 when the focus is not one.
    int focusedOption() const
    {
        if (focusTarget() != Target::OptionCell)
            return -1;
        int index = headerCount();
        for (int c = 0; c < kKnobs; ++c)
        {
            const int oi = cellOption_[static_cast<std::size_t>(c)];
            if (oi < 0)
                continue;
            if (index == focus_)
                return oi;
            ++index;
        }
        return -1;
    }
    // The selector's push on a stop: a momentary option is held until the release, any other stop acts at once.
    void pushStop(int index, std::int64_t timeNs)
    {
        focus_ = index;
        const int oi = focusedOption();
        if (oi >= 0 && slot().options[static_cast<std::size_t>(oi)].momentary)
            startHold(oi, timeNs);
        else
            activate(index);
    }
    // A momentary option's press: the option goes on at the engine instance at once (not stored). A short press
    // toggles the stored latch on its release; every release leaves the engine at the latch.
    void startHold(int oi, std::int64_t timeNs)
    {
        if (heldOption_ >= 0 || oi < 0 || oi >= kKnobs)
            return;
        const auto& o = slot().options[static_cast<std::size_t>(oi)];
        if (! o.momentary || o.key.empty())
            return;
        heldOption_ = oi;
        heldKey_ = o.key;
        heldSlot_ = static_cast<int>(slot_);
        heldScope_ = host_->state().trackScope();
        heldSinceNs_ = timeNs;
        host_->command({"fx.optionLive", heldSlot_, static_cast<int>(heldScope_), (oi << 1) | 1});
    }
    void endHold(std::int64_t timeNs)
    {
        if (heldOption_ < 0)
            return;
        if (timeNs - heldSinceNs_ < kMomentaryHoldNs) // a tap
            host_->values().set(heldKey_, heldScope_, latched() ? 0.0f : 1.0f);
        releaseHold();
    }
    bool latched() const { return host_->values().get(heldKey_, heldScope_) >= 0.5f; }
    // HoldOwner: also when the release cannot come here (a popup took it, the screen was left).
    void releaseHold() override
    {
        if (heldOption_ < 0)
            return;
        const int oi = std::exchange(heldOption_, -1);
        host_->command({"fx.optionLive", heldSlot_, static_cast<int>(heldScope_), (oi << 1) | (latched() ? 1 : 0)});
    }
    bool lockedValue(const ColumnSpec& s, std::string_view key, float& v) const
    {
        const auto& st = host_->state();
        return st.stepHeld > 0 && s.lockable && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v);
    }
    // The value the effect hears now (ParamSource::liveOf); not while a held step shows its locks.
    bool liveValue(std::string_view key, float& v) const
    {
        const auto& st = host_->state();
        if (! host_->values().liveOf(key, st.trackScope(), v))
            return false;
        liveShown_ = true;
        return st.stepHeld == 0;
    }
    std::uint32_t ink(const tk::Palette& p) const noexcept
    {
        return fxIsInsert(slot_) ? padInk(*host_, track()) : p.accent; // UID-836
    }

    void rebind(const Key& k) const
    {
        endTouchDrag();
        gateDrag_ = {};
        const auto& s = slot();
        bound_ = true;
        for (std::size_t n = 0; n < columns_.size(); ++n)
        {
            columns_[n] = s.columns[n].empty() ? nullptr : host_->values().spec(s.columns[n]);
            shiftColumns_[n] = s.shiftColumns[n].empty() ? nullptr : host_->values().spec(s.shiftColumns[n]);
        }
        cellOption_.fill(-1);
        for (std::size_t i = 0; i < s.options.size(); ++i)
        {
            const auto& o = s.options[i];
            optionSpecs_[i] = o.key.empty() || o.control == Control::None ? nullptr : host_->values().spec(o.key);
            if (optionSpecs_[i] == nullptr || o.cell < 0 || o.cell >= kKnobs)
                continue; // not registered for this slot: the cell stays empty (OQ-15)
            if (cellOption_[static_cast<std::size_t>(o.cell)] < 0)
                cellOption_[static_cast<std::size_t>(o.cell)] = static_cast<std::int8_t>(i);
        }
        layoutOptions(s);
        // Knob strip (UID-125): the slot's six columns; double-buffered so the shell sees a new source each time.
        stripIndex_ ^= 1;
        auto& strip = strips_[stripIndex_];
        strip.tab = editing() ? std::string_view{"FX MENU"} : (rack_ ? std::string_view{"DEVICE"} : fxTab(slot_));
        strip.groupMask = 0;
        strip.columns = s.columns;
        strip.shiftColumns = s.shiftColumns;
        const bool hasShift = std::any_of(shiftColumns_.begin(), shiftColumns_.end(), [](auto* spec) { return spec != nullptr; });
        strip.shiftTab = hasShift ? (rack_ ? std::string_view{"DEVICE · SHIFT"} : fxShiftTab(slot_)) : std::string_view {};
        strip.shiftFine = hasShift ? s.shiftFine : std::uint8_t {0};
        auto area = lowered(fxvis::kZone);
        if (s.stock)
        {
            if (fxActive(slot_, mode()))
                area.y = kOptionY + drop() + (syncOverlay(s) ? 0 : kStockControlsH + layout::gap);
            area.h = layout::stripY - kStockFooterH - area.y;
        }
        else if (s.effect == "dynamiceq")
            area.h = bounds().bottom() - 16 - area.y;
        if (s.effect == "dynamiceq")
        {
            constexpr std::string_view mainTabs[] = {"BAND 1", "BAND 2", "BAND 3", "BAND 4"};
            constexpr std::string_view shiftTabs[] = {"BAND 1 · SHIFT", "BAND 2 · SHIFT", "BAND 3 · SHIFT", "BAND 4 · SHIFT"};
            const int band = std::clamp(s.eqBand, 0, base::deq::kBands - 1);
            strip.tab = mainTabs[band];
            strip.shiftTab = shiftTabs[band];
        }
        host_->bindStrip(&strip);
        // Effects sharing a renderer kind can have different graph heights.
        const std::string_view kind = fxIsNone(s.effect) || s.effect == "plugin" ? std::string_view{} : s.visual;
        if (! visual_ || visual_->kind() != kind || visual_->bounds().h != area.h)
            visual_ = fxvis::makeFxVisual(kind, area);
        adapter_ = fxvis::visualAdapter(kind, s.effect);
        if (s.stock && s.effect == "lofi")
        {
            if (! loFiCurve_ || loFiCurve_->bounds().h != area.h)
                loFiCurve_ = fxvis::makeFilterCurve(area);
        }
        else
            loFiCurve_.reset();
        // Keep the chosen view across SYNC, bypass and parameter changes.
        if (s.stock && (k.slot != key_.slot || k.scene != key_.scene || k.track != key_.track ||
                        k.effect != key_.effect))
            stock_.bind(s, area);
        else if (s.stock)
            stock_.setPlot(area);
        if (visual_) // the engine meters this slot for the live parts (one slot at a time)
            host_->command({"fx.meter", static_cast<int>(slot_), k.scene - 1, k.track - 1});
        // Header texts.
        const auto tab = fxTab(slot_);
        if (isPlugin() && ! plugin().loaded)
            caption_.format("PLUGIN UNAVAILABLE");
        else if (isPlugin() && plugin().refused)
            caption_.format("PLUGIN COULD NOT START");
        else if (isPlugin() && ! plugin().format.empty())
            caption_.format("%.*s · %.*s", static_cast<int>(tab.size()), tab.data(),
                            static_cast<int>(plugin().format.size()), plugin().format.data());
        else if (fxIsInsert(slot_))
            caption_.format("%.*s \xC2\xB7 INSERT", static_cast<int>(tab.size()), tab.data());
        else
            caption_.format("%.*s \xC2\xB7 FX MODE %.*s", static_cast<int>(tab.size()), tab.data(),
                            static_cast<int>(fxModeName(mode()).size()), fxModeName(mode()).data());
        if (isPlugin() && plugin().pageCount > 0)
            pageText_.format("%.*s  %d/%d", static_cast<int>(plugin().page.size()), plugin().page.data(),
                             plugin().pageIndex + 1, plugin().pageCount);
        else
            pageText_.format("-");
        if (columns_[kKnobs - 1] != nullptr)
            mixText_.format("%.*s is 0", static_cast<int>(columns_[kKnobs - 1]->label.size()),
                            columns_[kKnobs - 1]->label.data());
        key_ = k;
    }

    int focusCount() const noexcept
    {
        int n = headerCount();
        if (! fxIsNone(slot().effect) && ! fxActive(slot_, mode()))
            return n + 1; // the banner's USE … button
        if (slot().effect == "dynamiceq")
            return n + base::deq::kBands;
        for (const auto c : cellOption_)
            n += c >= 0 ? 1 : 0;
        return n;
    }
    Target focusTarget() const noexcept
    {
        constexpr int header = 2;
        if (focus_ <= 0)
            return Target::SelectFx;
        if (focus_ == 1)
            return Target::Bypass;
        int i = focus_ - header;
        if (hasPresetsKey() && i-- == 0)
            return Target::Presets;
        if (showsPage() && i-- == 0)
            return Target::PluginPage;
        if (hasRackXy() && i-- == 0)
            return Target::PluginXy;
        if (addsEffect() && i-- == 0)
            return Target::AddEffect;
        if ((canAssignPlugin() || (isPlugin() && fxActive(slot_, mode()))) && i-- == 0)
            return Target::SelectPlugin;
        if (isPlugin() && fxActive(slot_, mode()) && i-- == 0)
            return Target::RemovePlugin;
        if (hasRackEditor() && i-- == 0)
            return Target::DeviceEditor;
        if (! fxIsInsert(slot_) && ! fxActive(slot_, mode()))
            return Target::Banner;
        return Target::OptionCell;
    }

    // Scope and chain rows occupy the original header. Every device keeps its address when it moves.
    enum RackKey { Track, Send, Master, Earlier, Later, Choose, Remove, SendAmount, Device };
    static constexpr int kRackBodyStart = 2; // the body's first stop: SELECT FX and BYPASS are on the rack itself
    // Keep the effect controls, visual and their touch areas together below the device row.
    static constexpr float kRackDrop = kRackBodyY - kOptionY;
    float drop() const noexcept { return rack_ ? kRackDrop : 0.0f; }
    RectF lowered(RectF r) const noexcept { return {r.x, r.y + drop(), r.w, r.h}; }
    RectF zone() const noexcept { return visual_ ? visual_->bounds() : lowered(fxvis::kZone); }
    RectF pluginCard(int column) const noexcept
    {
        if (rack_)
            return {kRackLeft + kDevicePitch * static_cast<float>(column), zone().y, kDeviceW, 244};
        return {24.0f + 208.0f * static_cast<float>(column), 336, 192, 248};
    }
    PluginControls pluginControls(bool embedded) const noexcept
    {
        if (embedded)
            return kControlsRail;
        const auto& c = kControlsRow;
        return {lowered(c.page), lowered(c.presets), lowered(c.xy), lowered(c.select), lowered(c.remove)};
    }
    static constexpr RectF rackKeyRect(int key) noexcept
    {
        if (key == SendAmount)
            return kRackSendAmount;
        if (key >= Device)
            return {kRackLeft + kDevicePitch * static_cast<float>(key - Device), kRackDeviceY, kDeviceW, kRackRowH};
        return {kRackLeft + 176.0f * static_cast<float>(key), kRackKeyY, 168, kRackRowH};
    }
    // Devices shown in the row. The track chain ends with one empty place to add a device, as on TRACK MENU; Send
    // and Master show every place they have.
    int rackShown(std::span<const FxSlot> slots) const
    {
        const int size = static_cast<int>(slots.size());
        if (base::effectScope(slot_) != base::FxScope::Track)
            return size;
        const auto* v = view();
        int shown = 1;
        for (int i = 0; i < size; ++i)
            if (! fxIsNone(fxSlotOf(v, slots[static_cast<std::size_t>(i)]).effect))
                shown = std::min(i + 2, size);
        return shown;
    }
    // Another track or an undo can leave the selection on an empty place past the end of the chain: select the last
    // device instead, or the place to add one.
    void keepRackSlotShown() const
    {
        if (! rack_ || ! fxIsInsert(slot_))
            return;
        const auto slots = deviceChain(view(), base::FxScope::Track);
        const int shown = rackShown(slots);
        const auto at = std::find(slots.begin(), slots.end(), slot_) - slots.begin();
        if (at < shown)
            return;
        slot_ = slots[static_cast<std::size_t>(shown > 1 ? shown - 2 : 0)];
        host_->state().rackSlot = slot_;
    }
    int placeOf(std::span<const FxSlot> slots) const
    {
        return static_cast<int>(std::find(slots.begin(), slots.end(), slot_) - slots.begin());
    }
    static bool vacant(const FxSlotsView* v, std::span<const FxSlot> slots, int place) noexcept
    {
        return fxIsNone(fxSlotOf(v, slots[static_cast<std::size_t>(place)]).effect);
    }
    // The place the selected device reaches past `steps` neighbouring devices (negative: earlier). It never goes into
    // the empty places after the chain.
    int placeAfter(std::span<const FxSlot> slots, int steps) const
    {
        const auto* v = view();
        const int direction = steps < 0 ? -1 : 1;
        int reached = placeOf(slots);
        if (vacant(v, slots, reached))
            return reached;
        for (int i = reached + direction; steps != 0 && i >= 0 && i < static_cast<int>(slots.size()); i += direction)
            if (! vacant(v, slots, i))
            {
                reached = i;
                steps -= direction;
            }
        return reached;
    }
    bool canMove(std::span<const FxSlot> slots, int direction) const
    {
        return placeAfter(slots, direction) != placeOf(slots);
    }
    // One edit moves the selected device to the device at `place`. A selector focus on the row goes with it.
    void moveTo(std::span<const FxSlot> slots, int place)
    {
        const auto destination = slots[static_cast<std::size_t>(place)];
        if (destination == slot_)
            return;
        host_->command({"fx.placeDevice", static_cast<int>(slot_), static_cast<int>(destination)});
        if (rackFocus_ >= Device)
            rackFocus_ = Device + placeOf(deviceChain(view(), base::effectScope(slot_)));
    }
    bool rackKeyEnabled(int key, std::span<const FxSlot> slots, const FxSlotView& selected) const
    {
        const bool occupied = ! fxIsNone(selected.effect);
        if (key == Earlier || key == Later)
            return canMove(slots, key == Earlier ? -1 : 1);
        if (key == Remove)
            return occupied;
        if (key == SendAmount)
            return base::isFxSend(slot_);
        return true;
    }
    void paintRack(DrawList& dl, const UiContext& ctx) const
    {
        constexpr std::string_view labels[] = {"TRACK", "SEND", "MASTER", "< MOVE", "MOVE >", "FX", "DEL"};
        const auto& p = ctx.palette;
        const auto* v = view();
        const auto scope = base::effectScope(slot_);
        const auto slots = deviceChain(v, scope);
        const auto& selected = fxSlotOf(v, slot_);
        const auto shown = static_cast<std::size_t>(rackShown(slots));
        // A focus past a row that got shorter (another track) shows where the selector resumes (rackInput).
        const int focus = rackFocus_ >= 0 ? std::min(rackFocus_, Device + static_cast<int>(shown) - 1) : -1;
        for (int key = Track; key < SendAmount; ++key)
        {
            const bool enabled = rackKeyEnabled(key, slots, selected);
            const auto style = key == static_cast<int>(scope) ? ButtonStyle::Primary :
                               key == Remove ? ButtonStyle::Destructive : ButtonStyle::Plain;
            Button::draw(dl, ctx, rackKeyRect(key), {labels[key], style, ! enabled, false, focus == key});
        }
        if (scope == base::FxScope::Send)
            paintSendAmount(dl, ctx);
        for (std::size_t i = 0; i < shown; ++i)
        {
            const auto slot = slots[i];
            const auto& sv = fxSlotOf(v, slot);
            const auto r = rackKeyRect(Device + static_cast<int>(i));
            const float cy = r.y + r.h / 2;
            const bool empty = fxIsNone(sv.effect);
            const bool active = slot == slot_;
            const bool focused = focus == Device + static_cast<int>(i);
            if (empty && ! active && ! focused)
                ModuleCard::emptyPlace(dl, ctx, r, tk::radiusS, true);
            else // a selected or focused empty place is a key under its ring
                draw::controlFace(dl, p, r, active ? p.surface3 : p.surface2, tk::radiusS, active);
            if (i + 1 < shown && ! empty) // the signal runs from each device to the next place
            {
                const float mx = r.right() + 6;
                glyph::line(dl, mx - 2, cy - 4, mx + 2, cy, 2, p.text3);
                glyph::line(dl, mx + 2, cy, mx - 2, cy + 4, 2, p.text3);
            }
            if (active)
                dl.stroke(r, ink(p), 2, tk::radiusS);
            if (focused)
                draw::focusRing(dl, p, r, tk::radiusS);
            if (static_cast<int>(i) == deviceDrag_.over)
                dl.stroke(r, p.accent, 3, tk::radiusS);
            if (empty)
            {
                dl.text(r.x + r.w / 2, cy, Align::Centre, TextStyleId::Caption,
                        active || focused ? p.text1 : p.text2, scope == base::FxScope::Track ? "+ ADD" : "+");
                continue;
            }
            const auto text = sv.bypass ? p.text3 : p.text1;
            FixedText<4> number;
            number.format("%d", static_cast<int>(i) + 1);
            dl.text(r.x + 12, cy, Align::Centre, TextStyleId::Caption, p.text3, number.view());
            EffectIcon::draw(dl, sv.icon.empty() ? iconIdFor(sv.effect) : sv.icon, r.x + 22, cy - 12, 24, text);
            const auto name = sv.name.empty() ? sv.effect : sv.name;
            constexpr auto style = TextStyleId::Caption;
            const float room = r.w - 90;
            // Try word breaks before falling back to the normal scrolling name for a long plug-in.
            auto split = std::string_view::npos;
            if (ctx.measure && ctx.measure(style, name) > room)
                for (auto at = name.find(' '); at != std::string_view::npos; at = name.find(' ', at + 1))
                {
                    if (ctx.measure(style, name.substr(0, at)) > room)
                        break;
                    if (ctx.measure(style, name.substr(at + 1)) <= room)
                        split = at;
                }
            if (split != std::string_view::npos)
            {
                dl.text(r.x + 52, cy - 10, Align::Left, style, text, name.substr(0, split));
                dl.text(r.x + 52, cy + 10, Align::Left, style, text, name.substr(split + 1));
            }
            else
                TrackTile::drawName(dl, ctx, r.x + 52, cy, room, style, text, name);
            const RectF dot{r.right() - 26, cy - 6, 12, 12};
            if (sv.bypass) // the right 44 lpx toggle BYPASS: a ring when bypassed, a lit dot when on
                dl.stroke(dot, p.warn, 2, 6);
            else
                dl.fill(dot, p.accent, 6);
        }
    }
    void paintSendAmount(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        paintedSend_ = value(kSendAmount);
        FixedText<24> label, amount;
        label.format("TRACK %02d SEND", track());
        amount.format("%d", static_cast<int>(paintedSend_));
        const auto r = kRackSendAmount;
        const float cy = r.y + r.h / 2;
        draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
        dl.text(r.x + 12, cy, Align::Left, TextStyleId::Label, p.text1, label.view());
        dl.fill(kSendRail, p.surface1, 3);
        const float width = kSendRail.w * paintedSend_ / 127.0f;
        if (width > 0)
            dl.fill({kSendRail.x, kSendRail.y, width, kSendRail.h}, p.accent, 3);
        dl.fill({kSendRail.x + width - 3, kSendRail.y - 6, 6, 18}, p.text1, 2);
        dl.text(r.right() - 12, cy, Align::Right, TextStyleId::ValueS, p.text1, amount.view());
        if (rackFocus_ == SendAmount)
            draw::focusRing(dl, p, r, tk::radiusS);
    }
    bool sendFaderTouch(const hal::ControlEvent& e)
    {
        const auto& st = host_->state();
        const auto x = touch::x(e);
        if (e.value == touch::kDown)
        {
            sendDragScope_ = -1;
            if (! base::isFxSend(slot_) || ! contains(kRackSendAmount, x, touch::y(e)) ||
                x < kSendRail.x - 8 || x > kSendRail.right() + 8)
                return false;
            rackFocus_ = SendAmount;
            focus_ = -1;
            sendDragScope_ = st.trackScope();
            sendDragPopup_ = st.popupSerial;
        }
        if (sendDragScope_ < 0)
            return false;
        if (sendDragScope_ == st.trackScope() && sendDragPopup_ == st.popupSerial && base::isFxSend(slot_))
        {
            const auto pos = std::clamp((x - kSendRail.x) / kSendRail.w, 0.0f, 1.0f);
            const float amount = std::round(pos * 127.0f);
            if (value(kSendAmount) != amount)
                setValue(kSendAmount, amount);
        }
        else
            sendDragScope_ = -1;
        if (e.value == touch::kUp)
            sendDragScope_ = -1;
        return true;
    }
    // The rest of a touch that went down on a device and selected it (rackInput): past a tap's wander it drags the
    // device along the row, and the lift moves it to the place outlined. A lift well off the row leaves it.
    bool deviceDragTouch(const hal::ControlEvent& e)
    {
        if (e.value == touch::kDown)
            deviceDrag_ = {};
        if (deviceDrag_.from < 0)
            return false;
        const auto* v = view();
        const auto slots = deviceChain(v, base::effectScope(slot_));
        const float dx = touch::x(e) - deviceDrag_.x, y = touch::y(e);
        if (deviceDrag_.over >= 0 || std::abs(dx) >= kDragSlop)
        {
            const bool onRow = y >= kRackDeviceY - kRackRowH && y < kRackDeviceY + 2 * kRackRowH;
            const int moved = onRow ? static_cast<int>(std::lround(dx / kDevicePitch)) : 0;
            int over = std::clamp(deviceDrag_.from + moved, 0, static_cast<int>(slots.size()) - 1);
            while (over != deviceDrag_.from && vacant(v, slots, over)) // back to the last device passed
                over += over > deviceDrag_.from ? -1 : 1;
            deviceDrag_.over = over;
        }
        if (e.value == touch::kUp)
        {
            const int place = deviceDrag_.over;
            deviceDrag_ = {};
            if (place >= 0)
                moveTo(slots, place);
        }
        return true;
    }
    // A popup, another track or scene, or an edit that takes the device off its place ends its drag.
    void keepDeviceDrag() const
    {
        if (deviceDrag_.from < 0)
            return;
        const auto& st = host_->state();
        if (st.popupSerial != deviceDrag_.popup || st.trackScope() != deviceDrag_.scope || slot_ != deviceDrag_.slot ||
            fxIsNone(slot().effect) || placeOf(deviceChain(view(), base::effectScope(slot_))) != deviceDrag_.from)
            deviceDrag_ = {};
    }
    void activateRack(int key, std::span<const FxSlot> slots, bool toggle)
    {
        if (! rackKeyEnabled(key, slots, slot()))
            return;
        if (key == SendAmount)
        {
            if (const auto* spec = host_->values().spec(kSendAmount))
            {
                SettingRequest edit;
                edit.title = "TRACK SEND AMOUNT";
                edit.rows.push_back({"AMOUNT", {}, 0, spec, value(kSendAmount)});
                edit.onCommit = [host = host_, scope = host_->state().trackScope()](int, int, float v) {
                    host->values().set(kSendAmount, scope, v);
                };
                host_->showSetting(std::move(edit));
            }
            return;
        }
        if (key <= Master)
            slot_ = deviceChain(view(), static_cast<base::FxScope>(key)).front();
        else if (key >= Device)
            slot_ = slots[static_cast<std::size_t>(key - Device)];
        host_->state().rackSlot = slot_;
        focus_ = -1;
        if (key == Earlier || key == Later)
            host_->command({"fx.moveDevice", static_cast<int>(slot_), key == Earlier ? -1 : 1});
        else if (key == Remove)
            host_->command({"fx.removeDevice", static_cast<int>(slot_)});
        else if (key == Choose || (key >= Device && fxIsNone(slot().effect)))
            host_->open("fx.select");
        else if (key >= Device && toggle)
            host_->command({"fx.toggleBypass", static_cast<int>(slot_), scene() - 1, track() - 1});
    }
    bool rackInput(const hal::ControlEvent& e)
    {
        const bool turn = e.control == hal::Control::Selector && e.kind == Kind::Turn;
        const bool push = e.control == hal::Control::SelectorPush && e.kind == Kind::Press;
        const bool down = touch::isTouch(e) && e.value == touch::kDown;
        if (! turn && ! push && ! down)
            return false;
        const auto* v = view();
        const auto slots = deviceChain(v, base::effectScope(slot_));
        const int keys = Device + rackShown(slots);
        if (down)
        {
            const float x = touch::x(e), y = touch::y(e);
            for (int key = 0; key < keys; ++key)
                if (const auto r = rackKeyRect(key); (key != SendAmount || base::isFxSend(slot_)) && contains(r, x, y))
                {
                    if (! rackKeyEnabled(key, slots, slot()))
                        return true; // a greyed key takes the tap, not the focus
                    const auto& st = host_->state();
                    const bool toggle = st.shift || x >= r.right() - 44;
                    rackFocus_ = key;
                    activateRack(key, slots, toggle);
                    if (key >= Device && ! toggle && ! fxIsNone(slot().effect))
                        deviceDrag_ = {slot_, key - Device, -1, x, st.trackScope(), st.popupSerial};
                    return true;
                }
            rackFocus_ = -1;
            return false;
        }
        // After the rack keys, the selector reaches the effect options and plug-in controls.
        const int bodyStart = kRackBodyStart;
        const int last = keys + focusCount() - bodyStart - 1;
        // The focus may predate a change of device, effect or chain length: resume from the nearest stop.
        int at = rackFocus_ >= 0 ? std::min(rackFocus_, keys - 1) : focus_ >= bodyStart ? keys + focus_ - bodyStart :
                 Device + static_cast<int>(std::find(slots.begin(), slots.end(), slot_) - slots.begin());
        at = std::clamp(at, 0, last);
        if (turn)
        {
            const int direction = e.value < 0 ? -1 : 1;
            for (int n = 0; n < std::abs(e.value); ++n)
            {
                int next = at + direction;
                while (next >= 0 && next < Device && ! rackKeyEnabled(next, slots, fxSlotOf(v, slot_)))
                    next += direction;
                if (next < 0 || next > last)
                    break;
                at = next;
            }
            rackFocus_ = at < keys ? at : -1;
            focus_ = at < keys ? -1 : bodyStart + at - keys;
        }
        else if (at < keys)
            activateRack(at, slots, host_->state().shift);
        else
            pushStop(bodyStart + at - keys, e.timeNs);
        return true;
    }

    // --- paint ---
    void paintHeader(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& s = slot();
        const auto target = focusTarget();
        if (! s.stock)
        {
            const std::string_view effect = fxIsNone(s.effect) ? std::string_view("none") : s.effect;
            EffectIcon::draw(dl, s.icon.empty() ? iconIdFor(effect) : s.icon, 40, 168, 40, p.text1);
            dl.text(96, 174, Align::Left, p.driftos ? TextStyleId::Body : TextStyleId::Caption,
                    isPlugin() && (! plugin().loaded || plugin().refused) ? p.warn : p.text2, caption_.view());
            std::string_view title = fxIsNone(s.effect) ? std::string_view("NONE") : (s.name.empty() ? s.effect : s.name);
            if (isPlugin() && ! plugin().name.empty()) // the plug-in's name, short of the PRESETS room
                title = TrackTile::middleTruncate(plugin().name, kPresets.x - 16 - 96, TextStyleId::Title, ctx.measure,
                                                  titleText_.data(), titleText_.size());
            // DRIFTOS: the effect's name one size up when it fits before the mix hint.
            const auto titleStyle =
                p.driftos && ! isPlugin() && ctx.measure && ctx.measure(TextStyleId::Value, title) <= kMixHint.x - 112
                    ? TextStyleId::Value
                    : TextStyleId::Title;
            dl.text(96, 200, Align::Left, titleStyle, p.text1, title);
        }
        if (isPlugin())
        {
            ButtonModel presets;
            presets.label = "PRESETS";
            presets.focused = focus_ >= 0 && target == Target::Presets;
            Button::draw(dl, ctx, kPresets, presets);
        }
        if (! s.stock && ! fxIsNone(s.effect) && s.mixHint && ! isPlugin())
        {
            dl.fill(kMixHint, p.surface2, 16);
            glyph::draw(dl, glyph::Kind::Info, 408, 180, 16, p.text2);
            dl.text(440, 189, Align::Left, TextStyleId::Body, p.text2, mixText_.view());
        }
        ToggleModel bypass;
        bypass.label = "BYPASS";
        bypass.on = s.bypass;
        bypass.onColour = p.warn;
        bypass.focused = focus_ >= 0 && target == Target::Bypass;
        Toggle::draw(dl, ctx, kBypass, bypass);
        ButtonModel select;
        select.label = "SELECT FX";
        select.focused = focus_ >= 0 && target == Target::SelectFx;
        Button::draw(dl, ctx, kSelectFx, select);
        draw::hline(dl, 32, 1232, 232.5f, p.border);
    }

    static int segmentCount(const ColumnSpec& s) noexcept
    {
        return std::clamp(static_cast<int>(std::lround(s.maxValue - s.minValue)) + 1, 1, kMaxSegments);
    }
    // The option's enum labels (its spec's format of each value), for a Segmented control.
    int segmentLabels(const ColumnSpec& s) const
    {
        const int n = segmentCount(s);
        for (int i = 0; i < n; ++i)
        {
            auto& t = segmentText_[static_cast<std::size_t>(i)];
            const int len = s.formatValue(s.minValue + static_cast<float>(i), t.data(), static_cast<int>(t.size()));
            segmentItems_[static_cast<std::size_t>(i)] = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        }
        return n;
    }
    int enumIndex(const ColumnSpec& s, float v) const noexcept
    {
        return std::max(0, static_cast<int>(std::lround(v - s.minValue)));
    }

    void paintInactiveBus(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        dl.fill(lowered(kBanner), p.surface2, tk::radiusM);
        glyph::draw(dl, glyph::Kind::Caution, 44, 268 + drop(), 24, p.warn);
        const std::string_view tab = base::isFxSend(slot_) ? "SEND FX" : "MASTER FX"; // the mode leaves out the whole bus
        bannerText_.format("%.*s is inactive in FX mode %.*s", static_cast<int>(tab.size()), tab.data(),
                           static_cast<int>(fxModeName(mode()).size()), fxModeName(mode()).data());
        dl.text(84, 280 + drop(), Align::Left, TextStyleId::Body, p.text1, bannerText_.view());
        ButtonModel fix;
        fix.label = base::isFxSend(slot_) ? "USE SEND" : "USE MASTER";
        fix.focused = focus_ >= 0 && focusTarget() == Target::Banner;
        Button::draw(dl, ctx, lowered(kBannerButton), fix);
    }

    // The rack's empty device: ADD EFFECT (a plus) and, where the track can take one, ADD PLUG-IN (the plug).
    void paintAddChoices(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto tile = [&](RectF r, Target target, std::string_view label) {
            const bool focused = focus_ >= 0 && focusTarget() == target;
            draw::controlFace(dl, p, r, p.surface2, tk::radiusM, focused);
            dl.text(r.x + r.w / 2, r.y + 116, Align::Centre, TextStyleId::Label, p.text1, label);
            if (focused)
                draw::focusRing(dl, p, r, tk::radiusM);
        };
        const auto fx = addEffectRect();
        tile(fx, Target::AddEffect, "ADD EFFECT");
        const float cx = fx.x + fx.w / 2;
        glyph::line(dl, cx, fx.y + 34, cx, fx.y + 82, 4, p.accent);
        glyph::line(dl, cx - 24, fx.y + 58, cx + 24, fx.y + 58, 4, p.accent);
        if (! canAssignPlugin())
            return;
        const auto plug = lowered(kAddPlugin);
        tile(plug, Target::SelectPlugin, "ADD PLUG-IN");
        glyph::draw(dl, glyph::Kind::Plug, plug.x + plug.w / 2 - 25, plug.y + 33, 50, p.text1);
    }
    void paintPluginKey(DrawList& dl, const UiContext& ctx, RectF rect, Target target) const
    {
        const bool remove = target == Target::RemovePlugin;
        const bool focused = focus_ >= 0 && focusTarget() == target;
        const float size = remove ? 46.0f : 50.0f;
        const auto& p = ctx.palette;
        draw::controlFace(dl, p, rect, p.surface2, tk::radiusS, focused);
        glyph::draw(dl, remove ? glyph::Kind::Close : glyph::Kind::Plug,
                    rect.x + (rect.w - size) / 2, rect.y + (rect.h - size) / 2, size, remove ? p.rec : p.text1);
        if (focused)
            draw::focusRing(dl, p, rect, tk::radiusS);
    }

    void paintExpandKey(DrawList& dl, const UiContext& ctx, RectF rect) const
    {
        const auto& p = ctx.palette;
        const bool focused = focus_ >= 0 && focusTarget() == Target::DeviceEditor;
        draw::controlFace(dl, p, rect, p.surface3, tk::radiusS, focused);
        const float cx = rect.x + rect.w / 2, cy = rect.y + rect.h / 2;
        // Two outward-facing arrows on the diagonal.
        for (float direction : {-1.0f, 1.0f})
        {
            const float x = cx + direction * 12, y = cy - direction * 12;
            glyph::line(dl, cx + direction * 2, cy - direction * 2, x, y, 3, p.accent);
            glyph::line(dl, x - direction * 10, y, x, y, 3, p.accent);
            glyph::line(dl, x, y + direction * 10, x, y, 3, p.accent);
        }
        if (focused)
            draw::focusRing(dl, p, rect, tk::radiusS);
    }

    void paintPluginControls(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const bool embedded = rack_ && plugin().editor;
        const auto controls = pluginControls(embedded);
        if (showsPage())
        {
            OptionSelectorModel page;
            page.caption = "PAGE";
            page.value = pageText_.view();
            page.focused = focus_ >= 0 && focusTarget() == Target::PluginPage;
            OptionSelector::draw(dl, ctx, controls.page, page);
        }
        if (rack_)
        {
            Button::draw(dl, ctx, controls.presets,
                         {"PRESETS", ButtonStyle::Plain, false, false, focus_ >= 0 && focusTarget() == Target::Presets});
            if (hasRackXy())
                Button::draw(dl, ctx, controls.xy,
                             {"XY PAD", ButtonStyle::Plain, false, false, focus_ >= 0 && focusTarget() == Target::PluginXy});
            if (! embedded && hasRackEditor())
                paintExpandKey(dl, ctx, lowered(kRowExpand));
        }
        paintPluginKey(dl, ctx, controls.select, Target::SelectPlugin);
        paintPluginKey(dl, ctx, controls.remove, Target::RemovePlugin);
        if (embedded)
        {
            paintEditor(dl, ctx);
            return;
        }
        const auto& sv = slot();
        const auto& keys = shiftPage() ? sv.shiftColumns : sv.columns;
        const auto& specs = shiftPage() ? shiftColumns_ : columns_;
        const auto colour = sv.bypass ? p.text3 : ink(p);
        for (int n = 0; n < kKnobs; ++n)
        {
            const auto i = static_cast<std::size_t>(n);
            const auto* spec = specs[i];
            if (spec == nullptr)
                continue;
            const auto r = pluginCard(n);
            const float cx = r.x + r.w / 2;
            draw::controlFace(dl, p, r, p.surface2, tk::radiusM, false);
            char label[64], text[96], fitted[96];
            const float v = value(keys[i]);
            spec->formatValue(v, text, sizeof text);
            dl.text(cx, r.y + 52, Align::Centre, TextStyleId::Label, p.text2,
                    TrackTile::middleTruncate(spec->label, r.w - 16, TextStyleId::Label, ctx.measure, label, sizeof label));
            const auto style = fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS, TextStyleId::Body},
                                        text, r.w - 16);
            dl.text(cx, r.y + 124, Align::Centre, style, p.text1,
                    TrackTile::middleTruncate(text, r.w - 16, style, ctx.measure, fitted, sizeof fitted));
            const RectF bar{r.x + 16, r.bottom() - 44, r.w - 32, 8};
            dl.fill(bar, p.surface1, 4);
            const float width = bar.w * spec->normalised(v);
            if (width > 0)
                dl.fill({bar.x, bar.y, width, bar.h}, colour, 4);
        }
    }

    // Pack only registered controls, in selector order. Drawing, hit testing and segment selection share these
    // rectangles. Reserve a title even if a future descriptor fills all six cells.
    static bool syncOverlay(const FxSlotView& sv)
    {
        return sv.stock && (sv.effect == "chorus" || sv.effect == "flanger" || sv.effect == "phaser");
    }
    RectF viewSwitch() const
    {
        return {32, rack_ ? kRackBodyY : 160, 336, kStockControlsH};
    }

    RectF eqMeter() const
    {
        const auto tabs = viewSwitch();
        const float left = tabs.right() + layout::gap;
        // The rack lays its two type selectors out from the right. Standalone FX has a separate row.
        const float right = rack_ ? rackTitle_.right() : left + 336;
        return {left, tabs.y, right - left, tabs.h};
    }

    void layoutOptions(const FxSlotView& sv) const
    {
        float width = 0;
        int count = 0;
        for (const int oi : cellOption_)
        {
            if (oi < 0)
                continue;
            const auto i = static_cast<std::size_t>(oi);
            const auto& o = sv.options[i];
            auto& r = optionRects_[i];
            r = cell(o.cell);
            if (sv.stock)
                r.h = kStockControlsH;
            if (syncOverlay(sv))
            {
                r = {1072, kOptionY + drop() + 8, 160, kStockControlsH};
                continue;
            }
            if (! rack_)
                continue;
            r.y = kRackBodyY;
            if (o.control == Control::Segmented)
                r.w = std::max(256.0f, 96.0f * static_cast<float>(segmentCount(*optionSpecs_[i])));
            else if (o.control == Control::Selector)
                r.w = 256;
            width += r.w;
            ++count;
        }
        constexpr float gap = 12;
        const bool spread = sv.stock && sv.effect == "filter";
        const float room = kRackRight - kRackLeft - (spread ? -gap : 320) - gap * static_cast<float>(count);
        const float scale = width > 0 && (spread || width > room) ? room / width : 1.0f;
        rackTitle_ = {kRackLeft, kRackBodyY, kRackRight - kRackLeft, kOptionH};
        if (! rack_ || syncOverlay(sv))
            return;
        if (sv.stock && sv.effect == "ducker")
        {
            // SOURCE and SYNC are the only controls on this row.
            float x = 32;
            for (const int oi : cellOption_)
                if (oi >= 0)
                {
                    auto& r = optionRects_[static_cast<std::size_t>(oi)];
                    r.x = x;
                    x += r.w + gap;
                }
            return;
        }
        for (auto it = cellOption_.rbegin(); it != cellOption_.rend(); ++it)
        {
            if (*it < 0)
                continue;
            auto& r = optionRects_[static_cast<std::size_t>(*it)];
            r.w *= scale;
            r.x = rackTitle_.right() - r.w;
            rackTitle_.w -= r.w + gap;
        }
    }

    void paintRackTitle(DrawList& dl, const UiContext& ctx, const FxSlotView& sv) const
    {
        const auto& p = ctx.palette;
        const auto r = rackTitle_;
        const auto scope = base::effectScope(slot_);
        const auto slots = deviceChain(view(), scope);
        const int index = static_cast<int>(std::find(slots.begin(), slots.end(), slot_) - slots.begin()) + 1;
        FixedText<40> caption;
        if (scope == base::FxScope::Track)
            caption.format("TRACK %02d  ·  DEVICE %d", track(), index);
        else
            caption.format("%s  ·  DEVICE %d", scope == base::FxScope::Send ? "SEND" : "MASTER", index);
        dl.fill(r, p.bg, tk::radiusM);
        EffectIcon::draw(dl, sv.icon.empty() ? iconIdFor(sv.effect) : sv.icon, r.x + 16, r.y + 16, 48,
                         sv.bypass ? p.text3 : ink(p));
        dl.text(r.x + 80, r.y + 23, Align::Left, TextStyleId::Caption, p.text2, caption.view());
        const auto name = sv.name.empty() ? sv.effect : sv.name;
        const float w = r.w - 96;
        const auto style = fitStyle(ctx.measure, {TextStyleId::Title, TextStyleId::Body, TextStyleId::Label}, name, w);
        dl.text(r.x + 80, r.y + 54, Align::Left, style, p.text1,
                TrackTile::middleTruncate(name, w, style, ctx.measure, titleText_.data(), titleText_.size()));
        const std::string_view note = sv.bypass ? "BYPASSED" : sv.mixHint ? mixText_.view() : std::string_view{};
        if (! note.empty())
            dl.text(r.right() - 16, r.y + 23, Align::Right, TextStyleId::Caption, sv.bypass ? p.warn : p.text2, note);
    }

    void paintOptions(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& sv = slot();
        if (! fxActive(slot_, mode()))
        {
            paintInactiveBus(dl, ctx);
            return;
        }
        // The device row already names Dynamic EQ. Its four bands share the full row below.
        if (sv.effect == "dynamiceq")
            return;
        if (rack_ && ! sv.stock)
            paintRackTitle(dl, ctx, sv);
        if (sv.stock && stock_.hasSwitch())
            stock_.drawSwitch(dl, ctx, viewSwitch());
        if (sv.stock && sv.effect == "eq2")
            stock_.drawEqQ(dl, ctx, eqMeter(), heardColumn(stock_.qColumn()));
        int focusIndex = headerCount();
        for (int c = 0; c < kKnobs; ++c)
        {
            const int oi = cellOption_[static_cast<std::size_t>(c)];
            if (oi < 0)
                continue;
            const auto& o = sv.options[static_cast<std::size_t>(oi)];
            const auto& spec = *optionSpecs_[static_cast<std::size_t>(oi)];
            const bool focused = focus_ == focusIndex++;
            const float v = value(o.key);
            const auto r = optionRects_[static_cast<std::size_t>(oi)];
            switch (o.control)
            {
            case Control::Toggle:
            {
                if (sv.stock && spec.label == "SYNC")
                {
                    const bool on = v >= 0.5f;
                    const auto colour = on ? p.accent : p.text2;
                    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
                    const RectF face{r.x + 6, r.y + 4, r.w - 12, r.h - 8};
                    dl.fill(face, theme::withOpacity(p.bg, 0.75f), 10);
                    if (focused)
                        draw::focusRing(dl, p, r, tk::radiusS);
                    else
                        dl.stroke(face, colour, 2, 10);
                    const RectF lamp{cx - 48, cy - 7, 14, 14};
                    if (on)
                        dl.fill(lamp, colour, 7);
                    else
                        dl.stroke(lamp, colour, 2, 7);
                    dl.text(cx + 11, CapMid{cy}, Align::Centre, TextStyleId::BodyStrong, colour, "SYNC");
                    break;
                }
                ToggleModel m;
                m.label = spec.label;
                // A held momentary control reads on while the finger is down, whatever its stored value.
                m.on = v >= 0.5f || oi == heldOption_;
                m.pressed = oi == heldOption_;
                m.focused = focused;
                Toggle::draw(dl, ctx, r, m);
                break;
            }
            case Control::Segmented:
            {
                const int n = segmentLabels(spec);
                SegmentedModel m;
                m.items = std::span<const std::string_view>(segmentItems_.data(), static_cast<std::size_t>(n));
                m.selected = std::min(enumIndex(spec, v), n - 1);
                // An option bracketed to its knobs needs no caption: the bracket names what it governs.
                m.caption = sv.stock || sv.bracketOption == oi ? std::string_view{} : spec.label;
                m.captionBackground = p.surface1;
                m.focused = focused;
                Segmented::draw(dl, ctx, sv.stock ? r : RectF{r.x, r.y + 24, r.w, 56}, m);
                break;
            }
            case Control::Selector:
            case Control::None:
            {
                OptionSelectorModel m;
                m.caption = spec.label;
                const int len = spec.formatValue(v, valueText_.data(), static_cast<int>(valueText_.size()));
                m.value = {valueText_.data(), static_cast<std::size_t>(std::max(0, len))};
                m.focused = focused;
                if (sv.stock)
                {
                    // Put the selector's caption and current value on one line above the graph.
                    draw::controlFace(dl, p, r, p.surface2, tk::radiusS, focused);
                    const auto caption = sv.effect == "eq2" ? (oi == 0 ? "B1" : "B2") : spec.label;
                    const float mid = r.y + r.h / 2;
                    dl.text(r.x + 12, CapMid{mid}, Align::Left, TextStyleId::Label, p.text2, caption);
                    const float labelW = ctx.measure ? ctx.measure(TextStyleId::Label, caption) : 64;
                    const float room = r.w - 60 - labelW;
                    const auto style = fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label,
                                                               TextStyleId::Caption}, m.value, room);
                    dl.text(r.right() - 36, CapMid{mid}, Align::Right, style, p.text1,
                            TrackTile::middleTruncate(m.value, room, style, ctx.measure, titleText_.data(), titleText_.size()));
                    glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 28, mid - 9, 18, p.text2);
                    if (focused)
                        draw::focusRing(dl, p, r, tk::radiusS);
                }
                else
                    OptionSelector::draw(dl, ctx, r, m);
                break;
            }
            }
        }
        // UID-828: a bracket from the bound option's bottom centre to the knobs it governs (LO-FI PRE | POST → 4–5).
        if (! sv.stock && sv.bracketOption >= 0 && sv.bracketKnobs != 0 && sv.bracketOption < kKnobs &&
            optionSpecs_[static_cast<std::size_t>(sv.bracketOption)] != nullptr)
        {
            const auto& option = optionRects_[static_cast<std::size_t>(sv.bracketOption)];
            const float bx = option.x + option.w / 2;
            int first = kKnobs, last = -1;
            for (int n = 0; n < kKnobs; ++n)
                if ((sv.bracketKnobs >> n) & 1u)
                    first = std::min(first, n), last = std::max(last, n);
            const float dy = drop();
            draw::vline(dl, bx, kOptionY + kOptionH + dy, 328 + dy, p.borderStrong);
            draw::hline(dl, std::min(bx, knobCx(first, p)), std::max(bx, knobCx(last, p)), 328 + dy, p.borderStrong);
            for (int n = first; n <= last; ++n)
                if ((sv.bracketKnobs >> n) & 1u)
                    draw::vline(dl, knobCx(n, p), 328 + dy, 508 + dy, p.borderStrong);
        }
    }

    static bool sourceLit(const FxLiveView* live, int source) noexcept
    {
        return live != nullptr && live->valid && source >= 0 && source < base::kTracks &&
               ((live->triggerMask >> source) & 1u) != 0;
    }

    RectF bandRect(int b) const noexcept
    {
        constexpr float gap = 8;
        constexpr float pitch = (kRackRight - kRackLeft + gap) / base::deq::kBands;
        return {kRackLeft + b * pitch, kOptionY + drop(), pitch - gap, kOptionH};
    }
    // One full-height touch target. Only the narrow detector meter at the right is read-only.
    static RectF qRail(RectF r) noexcept { return {r.x + 16, r.y + 51, r.w - 58, 6}; }

    // A tap selects without editing. Drag relative to the first touch, using the encoder's 0.1 Q grid.
    bool moveQ(float x)
    {
        namespace d = base::deq;
        const auto& st = host_->state();
        const auto& sv = slot();
        if (st.stepHeld || host_->popupOpen() || st.popupSerial != qDrag_.popup || st.pattern != qDrag_.pattern ||
            ! fxActive(slot_, mode()) || sv.effect != "dynamiceq" || sv.eqBand != qDrag_.band)
        {
            endTouchDrag();
            return false;
        }
        const float dx = x - qDrag_.x;
        constexpr float tapSlop = 6.0f; // canvas pixels
        if (! qDrag_.moved && std::abs(dx) < tapSlop)
            return true;
        qDrag_.moved = true;
        const auto shape = d::choice(value(columnKey(d::index(sv.eqBand, d::Shape))));
        const float steps = shape == d::Bell ? d::kQSteps : d::kShelfQSteps;
        const float start = std::min(qDrag_.initial * d::kQSteps, steps);
        const float step = std::clamp(std::round(start + dx * steps / qRail(bandRect(sv.eqBand)).w), 0.0f, steps);
        const auto key = columnKey(d::index(sv.eqBand, d::Q));
        const float next = step == std::round(start) ? qDrag_.initial : step / d::kQSteps;
        if (next != value(key))
        {
            const ParamSource::ParamEdit edit{key, next};
            host_->values().setParams(st.trackScope(), {&edit, 1}, qDrag_.gesture);
        }
        return true;
    }
    void selectBand(int b)
    {
        if (slot().eqBand == b)
            return;
        if (host_->command({"fx.eqBand", static_cast<int>(slot_), b}))
        {
            forgetViews();
            refresh();
        }
    }
    void paintBands(DrawList& dl, const UiContext& ctx, const fxvis::VisualModel& m) const
    {
        const auto& p = ctx.palette;
        for (int b = 0; b < base::deq::kBands; ++b)
        {
            const auto r = bandRect(b);
            const auto& band = m.band[b];
            const auto colour = theme::trackIndicator(p, fxvis::kBandColours[b]);
            const bool selected = b == m.dynamicBand;
            dl.fill(r, selected ? theme::mix(p.bg, colour, 0.16f) : p.bg, tk::radiusM);
            dl.stroke(r, focus_ == headerCount() + b ? p.text1 : selected ? colour : p.borderStrong,
                      selected ? 2 : 1, tk::radiusM);
            const auto shape = band.type == 2 ? "BELL" : band.type == 0 ? "LOW" : "HIGH";
            FixedText<32> caption, db, q;
            caption.format("%d  %s", b + 1, band.enabled ? shape : "OFF");
            db.format("%+.1f dB", static_cast<double>(m.changeDb[b]));
            q.format("Q %.1f", static_cast<double>(band.q));
            dl.text(r.x + 12, r.y + 22, Align::Left, TextStyleId::Label, colour, caption.view());
            dl.text(r.x + 130, r.y + 22, Align::Centre, TextStyleId::Label, p.text1, q.view());
            dl.text(r.right() - 36, r.y + 22, Align::Right, TextStyleId::Label, p.text2, db.view());
            const auto rail = qRail(r);
            const float pos = rail.w * (band.q - 0.3f) / (band.type == 2 ? 11.7f : 1.7f);
            dl.fill(rail, p.surface3, 2);
            if (pos > 0)
                dl.fill({rail.x, rail.y, pos, rail.h}, colour, 2);
            dl.fill({rail.x + pos - 11, rail.y - 8, 22, 22}, colour, 11);

            // Detector level rises beside the slider. The threshold is a fixed tick, outside its touch area.
            const RectF meter{r.right() - 20, r.y + 12, 8, r.h - 24};
            const auto height = [meter](float v) { return meter.h * std::clamp(1.0f + v / 72.0f, 0.0f, 1.0f); };
            dl.fill(meter, p.surface3, 1);
            const float level = height(m.detectorDb[b]);
            if (level > 0)
                dl.fill({meter.x, meter.bottom() - level, meter.w, level}, colour, 1);
            dl.fill({meter.x - 4, meter.bottom() - height(m.bandThreshold[b]) - 1, meter.w + 8, 2}, p.text1);
        }
    }

    void paintVisual(DrawList& dl, const UiContext& ctx) const
    {
        const auto& sv = slot();
        if (! visual_)
        {
            paintedStatus_.set(sv.status);
            if (rack_ && sv.effect == "afsControl")
            {
                // This insert controls the hardware. Its other three encoder positions are free for the owner
                // and loop status, including when another track takes over.
                const auto& p = ctx.palette;
                const RectF r{646, zone().y, kRackRight - 646, 244};
                dl.fill(r, p.bg, tk::radiusM);
                dl.text(r.x + 32, r.y + 44, Align::Left, TextStyleId::Caption, p.text2, "HARDWARE CONTROL");
                const std::string_view status = sv.bypass ? "BYPASSED" :
                                                sv.status.empty() ? "STATUS UNAVAILABLE" : sv.status;
                dl.text(r.x + 32, r.y + 80, Align::Left, TextStyleId::Title, p.text1, status);
                draw::hline(dl, r.x + 32, r.right() - 32, r.y + 122, p.border);
                dl.text(r.x + 32, r.y + 160, Align::Left, TextStyleId::Caption, p.text2, "INSERT AUDIO");
                dl.text(r.x + 32, r.y + 196, Align::Left, TextStyleId::Title, p.text1, "PASS THROUGH");
            }
            else if (! sv.status.empty())
                dl.text(40, kOptionY + 30 + drop(), Align::Left, TextStyleId::Body, ctx.palette.text2, sv.status);
            return;
        }
        const auto& st = host_->state();
        const auto opts = currentOptions();
        // Band type can change without a slot rebind. Update the markers and the next stroke together.
        if (sv.stock && sv.effect == "eq2")
            for (int b = 0; b < 2; ++b)
                stock_.eqGain(b, fxvis::eqBandHasGain(sv.effect, b, opts));
        if (eqDrag_.active())
        {
            const auto cols = fxvis::eqBandColumns(sv.effect, eqDrag_.band);
            const bool hg = fxvis::eqBandHasGain(sv.effect, eqDrag_.band, opts) &&
                            ! columnKey(cols.gain).empty() && columnSpec(cols.gain) != nullptr;
            if (host_->popupOpen() || ! fxActive(slot_, mode()) ||
                ! eqDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                                  st.popupSerial) ||
                eqDrag_.hasGain != hg)
                endTouchDrag();
        }
        if (filterDrag_.active())
        {
            if (host_->popupOpen() || ! fxActive(slot_, mode()) || sv.effect != "filter" || opts[0] < 0 ||
                opts[0] >= 3 ||
                ! filterDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                                      st.popupSerial) ||
                columnKey(0).empty() || columnSpec(0) == nullptr || columnKey(2).empty() ||
                columnSpec(2) == nullptr)
                endTouchDrag();
        }
        const auto* live = host_->viewAs<FxLiveView>("fx.live");
        if (sv.effect == "dynamiceq")
        {
            eqPollMs_ = ctx.nowMs;
            eqMetered_ = live && live->valid;
        }
        const bool dragging = eqDrag_.active() || filterDrag_.active() || stock_.active();
        fxvis::VisualModel m = buildVisualModel(ctx.nowMs, ctx.palette, dragging, live);
        if (sv.stock)
        {
            // Keep the hot handle, with its values shown once by the encoder strip.
            m.dragBand = eqDrag_.active() ? eqDrag_.band : -1;
            m.filterDrag = filterDrag_.active();
        }
        else if (dragging)
            fillDragReadout(m);
        paintedFlash_ = m.sourceFlash;
        if (m.dynamicBand >= 0 && fxActive(slot_, mode()))
            paintBands(dl, ctx, m);
        visual_->setModel(m);
        visual_->build(dl, ctx);
        if (sv.stock && stock_.picture() == StockTouch::Plot::Duck && fxActive(slot_, mode()))
            stock_.drawDuck(dl, ctx, m);
    }

    fxvis::VisualModel buildVisualModel(double nowMs, const tk::Palette& pal, bool suppressLive,
                                        const FxLiveView* meters) const
    {
        const auto& sv = slot();
        const auto& st = host_->state();
        fxvis::VisualInputs in;
        for (std::size_t n = 0; sv.allKnobs.empty() && n < columns_.size(); ++n)
        {
            if (const auto* s = columns_[n])
            {
                const auto key = sv.columns[n];
                const bool draggingKey = suppressLive && draggingParam(key);
                float v = value(key);
                if (float live = 0;
                    ! lockedValue(*s, key, v) && ! draggingKey && liveValue(key, live))
                    v = live; // the picture shows what the effect hears
                in.knob01[n] = s->normalised(v);
            }
            if (const auto* spec = shiftColumns_[n])
                in.knob01[n + base::kKnobs] = spec->normalised(value(sv.shiftColumns[n]));
        }
        in.options = currentOptions();
        if (sv.effect == "dynamiceq")
        {
            in.options[0] = sv.eqBand;
            for (std::size_t i = 0; i < sv.allKnobs.size(); ++i)
            {
                const auto key = sv.allKnobs[i];
                float v = value(key);
                if (i < base::kKnobs)
                    if (const auto* spec = host_->values().spec(key))
                    {
                        float live = 0;
                        if (! lockedValue(*spec, key, v) && liveValue(key, live))
                            v = live;
                    }
                in.knob01[i] = v;
            }
        }
        in.sync = sv.sync;
        in.bus = sv.effect != "delay" && ! fxIsInsert(slot_);
        in.shiftHeld = shiftPage();
        in.bpm = std::strtod(st.bpm.text, nullptr);
        if (in.bpm <= 0)
            in.bpm = 120;
        in.slotColour = ink(pal);
        in.skin = st.skin;
        if (sv.visual == "duckEnvelope") // the SOURCE chip in that track's PAD COLOR (option 2: track 1–16 → 0–15)
            in.sourcePadColour = padColour(*host_, (in.options[1] >= 0 ? in.options[1] : 0) + 1);
        if (const auto* live = meters; live != nullptr && live->valid)
        {
            in.in = live->in;
            in.out = live->out;
            in.telemetry = live->telemetry;
            in.metered = true;
            in.spectrum = live->spectrum;
            in.sourceFlash = sourceLit(live, in.options[1]);
        }
        if (st.playing && ! wasPlaying_)
            lfoOriginMs_ = nowMs; // the LFO scroll restarts when the transport starts
        wasPlaying_ = st.playing;
        fxvis::VisualModel m;
        adapter_(in, m);
        m.colour = in.slotColour;
        m.playing = st.playing;
        m.lfoStartMs = lfoOriginMs_;
        if (fxIsInsert(slot_) && sv.bypass)
            m.opacity = 0.4f;
        return m;
    }

    void paintEditor(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const RectF area = rack_ ? kInlineCanvas : pluginCanvas::body;
        dl.fill(area, p.bg);
        const auto* pv = pluginView();
        paintedSerial_ = pv != nullptr ? pv->serial : 0;
        const auto image = panelRect(pv, rack_);
        const auto frame = panelFrame(image);
        if (rack_)
        {
            dl.fill(frame, p.surface2, tk::radiusS);
            dl.stroke(frame, p.borderStrong, 1, tk::radiusS);
        }
        if (pv != nullptr && pv->pixels != nullptr && pv->width > 0 && pv->height > 0)
        {
            // A reduced rack panel can lose whole strokes of a label to nearest sampling. Keep native editors 1:1.
            const bool reduced = rack_ && image.w < static_cast<float>(pv->width) * touch::kToCanvas;
            dl.image(image, pv->image, 0xFFFFFFFFu, reduced ? ImageFilter::Linear : ImageFilter::Nearest);
        }
        else
            dl.text(area.x + area.w / 2, area.y + area.h / 2,
                    Align::Centre, TextStyleId::Body, p.text3, "Opening the plug-in's screen\xE2\x80\xA6");
        if (rack_)
            paintExpandKey(dl, ctx, cornerExpandKey(frame));
    }

    float heardColumn(int column) const
    {
        const auto& sv = slot();
        const bool shifted = shiftPage();
        const auto key = (shifted ? sv.shiftColumns : sv.columns)[column];
        const auto* spec = (shifted ? shiftColumns_ : columns_)[column];
        if (! spec)
            return 0.0f;
        float v = value(key), live = 0;
        if (! lockedValue(*spec, key, v) && ! draggingParam(key) && liveValue(key, live))
            v = live;
        return spec->normalised(v);
    }

    void paintStockXY(DrawList& dl, const UiContext& ctx) const
    {
        const auto& sv = slot();
        const bool dim = sv.bypass || ! fxActive(slot_, mode());
        const float u = heardColumn(stock_.horizontal()), v = heardColumn(stock_.vertical());
        const auto colour = theme::withOpacity(ink(ctx.palette), dim ? 0.4f : 1.0f);
        const auto r = stock_.plot();
        using Plot = StockTouch::Plot;
        switch (stock_.picture())
        {
        case Plot::Space:
            fxvis::drawSpace(dl, ctx, r, u, v, colour,
                             dim ? 0.0f : static_cast<float>(std::fmod(ctx.nowMs, 1800.0) / 1800.0));
            if (! dim)
                nextRoomFrame_ = ctx.nowMs + 40;
            break;
        case Plot::Filter:
            if (loFiCurve_)
            {
                const int type = currentOptions()[0]; // Lo-Fi lists HP, LP, BP, OFF.
                const bool off = type < 0 || type == 3;
                fxvis::VisualModel m;
                m.filterType = type == 0 ? 1 : type == 2 ? 2 : 0;
                m.cutoffHz = fxvis::filterFrequencyFrom01(u);
                m.resonance = fxvis::filterQFrom01(v);
                m.filterDrag = stock_.active();
                m.colour = colour;
                m.opacity = off ? 0.64f : 1.0f;
                loFiCurve_->setModel(m);
                loFiCurve_->build(dl, ctx);
                if (off)
                    dl.text(r.x + 20, CapMid{r.y + 20}, Align::Left, TextStyleId::Caption, ctx.palette.text2, "LP PREVIEW");
            }
            break;
        case Plot::Drive:
            fxvis::drawDrive(dl, ctx, r, u, v, colour);
            break;
        case Plot::Band:
            fxvis::drawBand(dl, ctx, r, u, v, colour);
            break;
        case Plot::Duck:
            break; // The envelope already has two handles.
        default:
            stock_.drawXY(dl, ctx, u, v, colour);
            break;
        }
    }

    Dial dialAt(int n, const tk::Palette& p) const noexcept
    {
        const bool large = rack_ && ! visual_;
        return {knobCx(n, p), large ? zone().y + 92 : kKnobY + drop(), large};
    }

    void paintKnobs(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& sv = slot();
        const bool bypassed = fxIsInsert(slot_) && sv.bypass;
        const auto baseInk = theme::withOpacity(ink(p), bypassed ? 0.4f : 1.0f);
        const bool shifted = shiftPage();
        const auto& keys = shifted ? sv.shiftColumns : sv.columns;
        const auto& specs = shifted ? shiftColumns_ : columns_;
        for (std::size_t n = 0; n < keys.size(); ++n)
        {
            const auto key = keys[n];
            const auto* s = specs[n];
            if (s == nullptr)
                continue; // an empty position is an empty glyph (UID-826)
            float v = value(key);
            const bool locked = lockedValue(*s, key, v);
            const auto arc = locked ? theme::withOpacity(p.mod, bypassed ? 0.4f : 1.0f) : baseInk; // UID-836
            const auto dial = dialAt(static_cast<int>(n), p);
            if (dial.large)
            {
                const auto r = dial.hit();
                dl.fill(r, p.bg, tk::radiusM);
                const auto limit = [&](float y, std::string_view label, float value) {
                    char text[48], fitted[48];
                    s->formatValue(value, text, sizeof text);
                    constexpr auto style = TextStyleId::Caption;
                    dl.text(r.x + 10, y, Align::Left, style, p.text3, label);
                    dl.text(r.right() - 10, y, Align::Right, style, p.text1,
                            TrackTile::middleTruncate(text, r.w - 54, style, ctx.measure, fitted, sizeof fitted));
                };
                limit(r.bottom() - 60, "MIN", s->minValue);
                limit(r.bottom() - 30, "MAX", s->maxValue);
            }
            knobGlyph(dl, p, dial, s->normalised(v), s->bipolar, arc);
            const bool draggingKey = draggingParam(key);
            if (float live = 0; ! locked && ! draggingKey && liveValue(key, live))
                liveDot(dl, p, dial, s->normalised(v), s->normalised(live));
        }
    }

    // --- input ---
    void endTouchDrag() const noexcept
    {
        stock_.end();
        eqDrag_.end();
        filterDrag_.end();
        qDrag_ = {};
    }

    bool draggingParam(std::string_view key) const noexcept
    {
        if (key.empty())
            return false;
        if (stock_.owns(key))
            return true;
        if (eqDrag_.active() &&
            (key == eqDrag_.freqKey.view() || (eqDrag_.hasGain && key == eqDrag_.gainKey.view())))
            return true;
        return filterDrag_.active() && (key == filterDrag_.cutoffKey.view() || key == filterDrag_.qKey.view());
    }

    std::string_view columnKey(int idx) const noexcept
    {
        const auto keys = slot().allKnobs;
        if (idx >= 0 && static_cast<std::size_t>(idx) < keys.size())
            return keys[static_cast<std::size_t>(idx)];
        if (idx < 0 || idx >= base::kEffectPage)
            return {};
        return idx < kKnobs ? slot().columns[static_cast<std::size_t>(idx)]
                            : slot().shiftColumns[static_cast<std::size_t>(idx - kKnobs)];
    }

    const ColumnSpec* columnSpec(int idx) const noexcept
    {
        if (! slot().allKnobs.empty())
            return idx < 0 ? nullptr : host_->values().spec(columnKey(idx));
        if (idx < 0 || idx >= base::kEffectPage)
            return nullptr;
        return idx < kKnobs ? columns_[static_cast<std::size_t>(idx)]
                            : shiftColumns_[static_cast<std::size_t>(idx - kKnobs)];
    }

    std::array<int, 4> currentOptions() const
    {
        std::array<int, 4> opts{-1, -1, -1, -1};
        const auto& sv = slot();
        for (std::size_t i = 0; i < opts.size(); ++i)
            if (const auto* s = optionSpecs_[i])
                opts[i] = static_cast<int>(std::lround(value(sv.options[i].key) - s->minValue));
        return opts;
    }

    float shownParam(const ColumnSpec* spec, std::string_view key) const
    {
        if (spec == nullptr || key.empty())
            return 0.0f;
        float v = value(key);
        lockedValue(*spec, key, v);
        return v;
    }

    void fillDragReadout(fxvis::VisualModel& m) const
    {
        m.dragBand = -1;
        m.filterDrag = false;
        m.dragReadout[0] = '\0';
        if (! eqDrag_.active() || eqDrag_.band >= m.bandCount)
        {
            if (! filterDrag_.active())
                return;
            const auto* cSpec = columnSpec(0);
            const auto* qSpec = columnSpec(2);
            if (cSpec == nullptr || qSpec == nullptr)
                return;
            char cb[24]{}, qb[24]{};
            cSpec->formatValue(shownParam(cSpec, filterDrag_.cutoffKey.view()), cb, static_cast<int>(sizeof cb));
            qSpec->formatValue(shownParam(qSpec, filterDrag_.qKey.view()), qb, static_cast<int>(sizeof qb));
            m.filterDrag = true;
            std::snprintf(m.dragReadout.data(), m.dragReadout.size(), "CUT %.10s  RES %.6s", cb, qb);
            return;
        }
        m.dragBand = eqDrag_.band;
        const auto cols = fxvis::eqBandColumns(eqDrag_.effect, eqDrag_.band);
        const auto* fSpec = columnSpec(cols.freq);
        const auto* gSpec = eqDrag_.hasGain ? columnSpec(cols.gain) : nullptr;
        char fb[24]{}, gb[24]{};
        if (fSpec != nullptr)
            fSpec->formatValue(shownParam(fSpec, eqDrag_.freqKey.view()), fb, static_cast<int>(sizeof fb));
        if (gSpec != nullptr)
            gSpec->formatValue(shownParam(gSpec, eqDrag_.gainKey.view()), gb, static_cast<int>(sizeof gb));
        const auto pfx = fxvis::eqBandPrefix(eqDrag_.effect, eqDrag_.band);
        if (gSpec != nullptr)
            std::snprintf(m.dragReadout.data(), m.dragReadout.size(), "%.*s %.10s %.10s",
                          static_cast<int>(std::min<std::size_t>(pfx.size(), 3)), pfx.data(), fb, gb);
        else
            std::snprintf(m.dragReadout.data(), m.dragReadout.size(), "%.*s %.10s",
                          static_cast<int>(std::min<std::size_t>(pfx.size(), 3)), pfx.data(), fb);
    }

    // A rebind (including another slot, scene, track or effect) cancels the stroke.
    struct GateDrag
    {
        std::uint64_t gesture = 0;
        std::uint32_t popup = 0;
        int pattern = 0, last = -1, level = -1;
    };
    mutable GateDrag gateDrag_ {};

    bool paintGateSteps(float x, float y)
    {
        using namespace base::trance;
        const auto& st = host_->state();
        if (host_->popupOpen() || st.popupSerial != gateDrag_.popup || st.pattern != gateDrag_.pattern ||
            st.stepHeld > 0 || ! fxActive(slot_, mode()) || slot().effect != "trancegate")
        {
            gateDrag_ = {};
            return false;
        }
        const fxvis::GateGrid grid{zone()};
        const int step = grid.stepAt(x), amount = grid.levelAt(y);
        if (step == gateDrag_.last && amount == gateDrag_.level)
            return true;
        // Fill gaps when the panel skips columns during a quick swipe.
        const int dir = step > gateDrag_.last ? 1 : -1;
        const int first = gateDrag_.last < 0 || step == gateDrag_.last ? step : gateDrag_.last + dir;
        Pattern before {};
        const auto& keys = slot().shiftColumns;
        for (int i = 0; i < kGroups; ++i)
            before[i] = word(value(keys[i]));
        auto after = before;
        for (int i = first; i != step + dir; i += dir)
        {
            auto& group = after[i / kGroupSize];
            group = withLevel(group, i, amount);
        }
        gateDrag_.last = step;
        gateDrag_.level = amount;
        std::array<ParamSource::ParamEdit, kGroups> edits {};
        std::size_t n = 0;
        for (int i = 0; i < kGroups; ++i)
            if (before[i] != after[i] && ! keys[i].empty())
                edits[n++] = {keys[i], fraction(after[i])};
        if (n)
            host_->values().setParams(st.trackScope(), {edits.data(), n}, gateDrag_.gesture);
        return true;
    }

    bool eqGrab(float x, float y, const UiContext& ctx)
    {
        const auto& sv = slot();
        if (isPlugin() || fxIsNone(sv.effect) || ! fxActive(slot_, mode()) || ! visual_ ||
            visual_->kind() != "eqCurve" || ! fxvis::eqSupportsTouch(sv.effect))
            return false;
        const auto hitModel = buildVisualModel(ctx.nowMs, ctx.palette, false, host_->viewAs<FxLiveView>("fx.live"));
        const int b = fxvis::eqHitHandle(zone(), hitModel, x, y);
        if (b < 0)
            return false;
        if (sv.effect == "dynamiceq")
        {
            focus_ = -1;
            selectBand(b);
        }
        const auto cols = fxvis::eqBandColumns(sv.effect, b);
        const auto fKey = columnKey(cols.freq);
        const auto gKey = columnKey(cols.gain);
        const auto oKey = columnKey(cols.output);
        const auto* fSpec = columnSpec(cols.freq);
        if (fKey.empty() || fSpec == nullptr)
            return false;
        const auto* gSpec = columnSpec(cols.gain);
        const auto opts = currentOptions();
        const bool hg = fxvis::eqBandHasGain(sv.effect, b, opts) && ! gKey.empty() && gSpec != nullptr;
        const auto& st = host_->state();
        if (st.stepHeld > 0)
        {
            const bool fLock = fSpec->lockable;
            const bool gLock = hg && gSpec->lockable;
            if (! fLock && ! gLock)
                return true; // un-lockable band (bus, SHIFT-only): swallow touch without altering track base
        }
        const float fVal = shownParam(fSpec, fKey);
        const float gVal = hg ? shownParam(gSpec, gKey) : 0.0f;
        const auto* oSpec = columnSpec(cols.output);
        const float outDb = oSpec != nullptr && ! oKey.empty()
                                ? fxvis::eqOutputGainDb(sv.effect, shownParam(oSpec, oKey))
                                : 0.0f;
        if (sv.stock && sv.effect == "eq2")
            stock_.select(b == 1);
        eqDrag_.start(zone(), b, slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                      st.popupSerial, hg, fKey, hg ? gKey : std::string_view{}, oKey, fVal, gVal, outDb, x, y);
        return eqDrag_.active();
    }

    bool eqDragMove(float x, float y)
    {
        const auto& sv = slot();
        const auto& st = host_->state();
        if (host_->popupOpen() || isPlugin() || fxIsNone(sv.effect) || ! fxActive(slot_, mode()) ||
            ! eqDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(), st.popupSerial))
        {
            endTouchDrag();
            return false;
        }
        const auto opts = currentOptions();
        const auto cols = fxvis::eqBandColumns(sv.effect, eqDrag_.band);
        const bool hg = fxvis::eqBandHasGain(sv.effect, eqDrag_.band, opts) && ! columnKey(cols.gain).empty() &&
                        columnSpec(cols.gain) != nullptr;
        if (eqDrag_.hasGain != hg)
        {
            endTouchDrag();
            return false;
        }
        const auto* fSpec = columnSpec(cols.freq);
        const auto* gSpec = eqDrag_.hasGain ? columnSpec(cols.gain) : nullptr;
        const auto* oSpec = columnSpec(cols.output);
        if (fSpec == nullptr)
        {
            endTouchDrag();
            return false;
        }
        const auto fKey = eqDrag_.freqKey.view();
        const auto gKey = eqDrag_.gainKey.view();
        const auto oKey = eqDrag_.outputKey.view();
        const float curF = shownParam(fSpec, fKey);
        const float curG = gSpec != nullptr ? shownParam(gSpec, gKey) : 0.0f;
        const float outDb = oSpec != nullptr && ! oKey.empty()
                                ? fxvis::eqOutputGainDb(sv.effect, shownParam(oSpec, oKey))
                                : 0.0f;
        float nf = curF, ng = curG;
        eqDrag_.valuesAt(zone(), x, y, outDb, curF, curG, nf, ng);
        if (st.stepHeld > 0)
        {
            const auto steps = st.heldPatternSteps();
            const bool fLock = fSpec->lockable;
            const bool gLock = gSpec != nullptr && gSpec->lockable;
            if ((! fLock && ! gLock) || steps.none())
                return true;
            const bool fChanged = fLock && nf != curF;
            const bool gChanged = gLock && ng != curG;
            if (! fChanged && ! gChanged)
                return true;
            const auto scope = st.trackScope();
            auto& vals = host_->values();
            std::array<ParamSource::LockEdit, base::kStepsPerPattern * 2> edits{};
            std::size_t count = 0;
            for (int s = 0; s < base::kStepsPerPattern; ++s)
            {
                if (! steps[s])
                    continue;
                const int step = s + 1;
                if (fChanged)
                    edits[count++] = {fKey, step, nf};
                if (gChanged)
                    edits[count++] = {gKey, step, ng};
            }
            if (count > 0)
            {
                vals.setLocks(scope, {edits.data(), count}, eqDrag_.gesture);
                host_->state().markStepKeysEdited();
            }
            return true;
        }
        std::array<ParamSource::ParamEdit, 2> edits {};
        std::size_t count = 0;
        if (nf != curF)
            edits[count++] = {fKey, nf};
        if (gSpec != nullptr && ng != curG)
            edits[count++] = {gKey, ng};
        if (count > 0)
            host_->values().setParams(st.trackScope(), {edits.data(), count}, eqDrag_.gesture);
        return true;
    }

    // MULTI MODE FILTER: the cut-off line is the handle. X sets CUT OFF on the log axis, Y moves RESONANCE by the
    // curve's dB scale; with a step held both become locks (insert slots only; a bus swallows the touch).
    bool filterGrab(float x, float y, const UiContext& ctx)
    {
        const auto& sv = slot();
        if (isPlugin() || sv.effect != "filter" || ! fxActive(slot_, mode()) || ! visual_ ||
            visual_->kind() != "filterCurve")
            return false;
        const auto hitModel = buildVisualModel(ctx.nowMs, ctx.palette, false, host_->viewAs<FxLiveView>("fx.live"));
        if (hitModel.filterType >= 3 || ! fxvis::filterHitLine(zone(), hitModel, x, y))
            return false;
        const auto cutoffKey = columnKey(0);
        const auto qKey = columnKey(2);
        const auto* cutoffSpec = columnSpec(0);
        const auto* qSpec = columnSpec(2);
        if (cutoffKey.empty() || qKey.empty() || cutoffSpec == nullptr || qSpec == nullptr)
            return false;
        const auto& st = host_->state();
        if (st.stepHeld > 0 && ! cutoffSpec->lockable && ! qSpec->lockable)
            return true; // un-lockable (bus): swallow touch without altering the track base
        filterDrag_.start(zone(), hitModel, slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                          st.popupSerial, cutoffKey, qKey, shownParam(cutoffSpec, cutoffKey),
                          shownParam(qSpec, qKey), x, y);
        return filterDrag_.active();
    }

    bool filterDragMove(float x, float y)
    {
        const auto& sv = slot();
        const auto& st = host_->state();
        if (host_->popupOpen() || isPlugin() || sv.effect != "filter" || ! fxActive(slot_, mode()) ||
            ! filterDrag_.matches(slot_, scene(), st.pattern, track(), sv.effect, st.heldPatternSteps(),
                                  st.popupSerial))
        {
            endTouchDrag();
            return false;
        }
        const auto opts = currentOptions();
        if (opts[0] < 0 || opts[0] >= 3)
        {
            endTouchDrag();
            return false;
        }
        const auto* cutoffSpec = columnSpec(0);
        const auto* qSpec = columnSpec(2);
        if (cutoffSpec == nullptr || qSpec == nullptr)
        {
            endTouchDrag();
            return false;
        }
        const auto cutoffKey = filterDrag_.cutoffKey.view();
        const auto qKey = filterDrag_.qKey.view();
        const float curC = shownParam(cutoffSpec, cutoffKey);
        const float curQ = shownParam(qSpec, qKey);
        float nc = curC, nq = curQ;
        filterDrag_.valuesAt(zone(), x, y, curC, curQ, nc, nq);
        if (st.stepHeld > 0)
        {
            const auto steps = st.heldPatternSteps();
            const bool cLock = cutoffSpec->lockable;
            const bool qLock = qSpec->lockable;
            if ((! cLock && ! qLock) || steps.none())
                return true;
            const bool cChanged = cLock && nc != curC;
            const bool qChanged = qLock && nq != curQ;
            if (! cChanged && ! qChanged)
                return true;
            const auto scope = st.trackScope();
            auto& vals = host_->values();
            std::array<ParamSource::LockEdit, base::kStepsPerPattern * 2> edits{};
            std::size_t count = 0;
            for (int s = 0; s < base::kStepsPerPattern; ++s)
            {
                if (! steps[s])
                    continue;
                const int step = s + 1;
                if (cChanged)
                    edits[count++] = {cutoffKey, step, nc};
                if (qChanged)
                    edits[count++] = {qKey, step, nq};
            }
            if (count > 0)
            {
                vals.setLocks(scope, {edits.data(), count}, filterDrag_.gesture);
                host_->state().markStepKeysEdited();
            }
            return true;
        }
        std::array<ParamSource::ParamEdit, 2> edits {};
        std::size_t count = 0;
        if (nc != curC)
            edits[count++] = {cutoffKey, nc};
        if (nq != curQ)
            edits[count++] = {qKey, nq};
        if (count > 0)
            host_->values().setParams(st.trackScope(), {edits.data(), count}, filterDrag_.gesture);
        return true;
    }

    void activateOption(int oi, float x)
    {
        const auto& o = slot().options[static_cast<std::size_t>(oi)];
        const auto& spec = *optionSpecs_[static_cast<std::size_t>(oi)];
        const float v = value(o.key);
        switch (o.control)
        {
        case Control::Toggle:
            setValue(o.key, v >= 0.5f ? 0.0f : 1.0f); // SYNC: the view swaps the rate/time columns (UID-830)
            break;
        case Control::Segmented:
        {
            const int n = segmentLabels(spec);
            int i = (enumIndex(spec, v) + 1) % std::max(n, 1); // push steps to the next segment
            if (x >= 0)
            {
                const auto r = optionRects_[static_cast<std::size_t>(oi)];
                i = std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(n))), 0, n - 1);
            }
            setValue(o.key, spec.minValue + static_cast<float>(i));
            break;
        }
        case Control::Selector:
            host_->showOptionList(o.key);
            break;
        case Control::None:
            break;
        }
    }
    void activateTarget(Target t)
    {
        constexpr int base = 2; // SELECT FX and BYPASS, then PRESETS and PAGE
        if (t == Target::Presets)
            focus_ = base;
        else if (t == Target::PluginPage)
            focus_ = base + 1;
        activate(focus_);
    }
    // REMOVE PLUGIN: the slot goes back to NONE, the plug-in's state kept for undo (fx.pluginSelect with no choice).
    void removePlugin(int scope)
    {
        editorTouch_ = false;
        focus_ = 0;
        host_->command({"fx.pluginSelect", static_cast<int>(slot_), scope, -1});
    }
    void editorMenu()
    {
        ListRequest menu;
        menu.title = fxTab(slot_);
        const auto item = [&menu](std::string_view label, Target target)
        {
            menu.items.push_back({label, {}, {}, static_cast<int>(target)});
        };
        item("SELECT PLUGIN", Target::SelectPlugin);
        item("SELECT FX", Target::SelectFx);
        item(slot().bypass ? "ENABLE EFFECT" : "BYPASS EFFECT", Target::Bypass);
        if (! slot().pluginMixKey.empty())
            item("WET / DRY MIX", Target::Mix);
        item("PRESETS", Target::Presets);
        if (plugin().pageCount > 1)
            item("NEXT PARAMETER PAGE", Target::PluginPage);
        if (! fxActive(slot_, mode()))
            item(base::isFxSend(slot_) ? "USE SEND FX" : "USE MASTER FX", Target::Banner);
        item("REMOVE PLUGIN", Target::RemovePlugin); // last: it empties the slot
        menu.onChoose = [this, sceneAtOpen = scene(), trackAtOpen = track(),
                         scope = host_->state().trackScope()](int, const ListItem& entry)
        {
            const auto target = static_cast<Target>(entry.value);
            if (target == Target::RemovePlugin)
                removePlugin(scope);
            else if (scene() == sceneAtOpen && (! fxIsInsert(slot_) || track() == trackAtOpen))
                runTarget(target);
        };
        host_->showList(std::move(menu));
    }

    // EDITOR: the plug-in's screen takes the selector and the touches inside it (the body belongs to the editor).
    bool editorInput(const hal::ControlEvent& e)
    {
        const int scope = host_->state().trackScope();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
            return host_->command({"fx.plugin.selector", 0, e.value, scope});
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (host_->state().shift)
            {
                editorMenu();
                return true;
            }
            return host_->command({"fx.plugin.selector", 1, 0, scope});
        }
        if (! touch::isTouch(e))
            return false;
        const auto* pv = pluginView();
        const float x = touch::x(e), y = touch::y(e);
        const auto r = panelRect(pv, rack_);
        if (rack_ && e.value == touch::kDown && contains(cornerExpandKey(panelFrame(r)), x, y))
        {
            editorTouch_ = false;
            runTarget(Target::DeviceEditor);
            return true;
        }
        if (pv == nullptr || pv->pixels == nullptr || pv->width <= 0 || pv->height <= 0)
        {
            editorTouch_ = false;
            return false;
        }
        if (e.value == touch::kDown)
            editorTouch_ = contains(r, x, y);
        if (! editorTouch_)
            return false;
        const int phase = e.value == touch::kDown ? 0 : (e.value == touch::kDrag ? 1 : 2);
        const int px = pluginCanvas::pixel(x, r.x, pv->width, r.w / static_cast<float>(pv->width));
        const int py = pluginCanvas::pixel(y, r.y, pv->height, r.h / static_cast<float>(pv->height));
        host_->command({"fx.plugin.touch", phase, px, py});
        editorTouch_ = phase != 2;
        return true;
    }
    void activate(int index, float x = -1)
    {
        focus_ = index;
        runTarget(focusTarget(), x);
    }
    void runTarget(Target target, float x = -1)
    {
        endTouchDrag();
        switch (target)
        {
        case Target::Mix:
        {
            const auto key = slot().pluginMixKey;
            const auto* spec = host_->values().spec(key);
            if (spec != nullptr)
            {
                SettingRequest mix;
                mix.title = "WET / DRY MIX";
                mix.rows.push_back({"MIX", {}, 0, spec, value(key)});
                mix.onCommit = [host = host_, key, scope = host_->state().trackScope()](int, int, float v) {
                    host->values().set(key, scope, v);
                };
                host_->showSetting(std::move(mix));
            }
            return;
        }
        case Target::Presets: // the PRESETS browser over this slot's presets (the plug-in's)
            editorTouch_ = false;
            openPresetBrowser(*host_, presetSource());
            return;
        case Target::PluginPage:
            host_->command({"fx.plugin.page", static_cast<int>(slot_), host_->state().trackScope(), 1});
            return;
        case Target::PluginXy:
            host_->open(deviceXyOf(host_->current().id));
            return;
        case Target::DeviceEditor:
            host_->open(deviceEditorOf(host_->current().id));
            return;
        case Target::SelectPlugin:
            host_->open("fx.pluginSelect");
            return;
        case Target::RemovePlugin:
            removePlugin(host_->state().trackScope());
            return;
        case Target::SelectFx:
        case Target::AddEffect:
            host_->open("fx.select");
            return;
        case Target::Bypass:
            host_->command({"fx.toggleBypass", static_cast<int>(slot_), scene() - 1, track() - 1});
            return;
        case Target::Banner:
            host_->command({"fx.setMode", scene() - 1, base::isFxSend(slot_) ? 1 : 2, 0});
            return;
        case Target::OptionCell:
        {
            int k = focus_ - headerCount();
            if (slot().effect == "dynamiceq")
            {
                selectBand(k);
                return;
            }
            for (int c = 0; c < kKnobs; ++c)
            {
                const int oi = cellOption_[static_cast<std::size_t>(c)];
                if (oi < 0)
                    continue;
                if (k-- == 0)
                {
                    activateOption(oi, x);
                    return;
                }
            }
            return;
        }
        }
    }

    ScreenHost* host_;
    mutable FxSlot slot_; // the rack keeps it inside the chain it shows (keepRackSlotShown)
    mutable bool holdViews_ = false; // a build() runs: view() and pluginView() keep their first lookup (ViewHold)
    mutable std::optional<const FxSlotsView*> heldSlots_;
    mutable std::optional<const FxPluginView*> heldPlugin_;
    bool rack_;
    int rackFocus_ = -1;
    int sendDragScope_ = -1;
    std::uint32_t sendDragPopup_ = 0;
    mutable float paintedSend_ = 0;
    mutable int focus_ = -1; // the rack keeps it on a stop it shows (refresh)
    // A momentary option button held down (touch or selector push); the cell paints on while `heldOption_ == oi`.
    int heldOption_ = -1;
    mutable int paintedHeld_ = -1;
    mutable int paintedView_ = 0;
    mutable double nextRoomFrame_ = 0;
    mutable std::unique_ptr<fxvis::FxVisual> loFiCurve_;
    std::string_view heldKey_{};
    int heldSlot_ = -1;
    std::uint16_t heldScope_ = 0;
    std::int64_t heldSinceNs_ = 0;
    mutable Key key_{};
    mutable bool bound_ = false;
    mutable std::array<const ColumnSpec*, kKnobs> columns_ {}, shiftColumns_ {};
    mutable std::array<const ColumnSpec*, kKnobs> optionSpecs_ {};
    mutable std::array<std::int8_t, kKnobs> cellOption_ {}; // option index per cell, -1 = empty
    mutable std::array<RectF, kKnobs> optionRects_ {};
    mutable RectF rackTitle_ {};
    mutable std::array<StripSpec, 2> strips_ {};
    mutable std::unique_ptr<fxvis::FxVisual> visual_;
    mutable fxvis::VisualAdapter adapter_ = nullptr;
    mutable double lfoOriginMs_ = 0;
    mutable bool paintedFlash_ = false;
    mutable bool wasPlaying_ = false;
    mutable std::size_t stripIndex_ = 0;
    mutable FixedText<40> caption_, mixText_, pageText_;
    mutable FixedText<48> paintedStatus_;
    mutable std::array<char, 128> titleText_{};
    mutable std::uint64_t paintedSerial_ = 0;
    mutable bool liveShown_ = false;      // a knob of this page has a live value (the engine reports it)
    mutable double eqPollMs_ = 0;
    mutable bool eqMetered_ = false;
    mutable std::uint32_t paintedLive_ = 0; // the live serial the knobs were painted at
    mutable bool editorTouch_ = false;
    // A hidden LEVEL meter cannot decay while TIMING owns the plot. Ignore its dirty flag until LEVEL returns.
    mutable bool showingVisual_ = false;
    mutable StockTouch stock_{};
    mutable fxvis::EqDrag eqDrag_{};
    mutable fxvis::FilterDrag filterDrag_{};
    struct QDrag
    {
        std::uint64_t gesture = 0;
        std::uint32_t popup = 0;
        int pattern = 0, band = 0;
        float x = 0, initial = 0;
        bool moved = false;
    };
    mutable QDrag qDrag_{};
    struct DeviceDrag
    {
        FxSlot slot {};
        int from = -1; // the device's place, -1 = no finger on a device
        int over = -1; // the place the lift would give it, -1 = still a tap
        float x = 0;
        std::uint16_t scope = 0;
        std::uint32_t popup = 0;
    };
    mutable DeviceDrag deviceDrag_{};
    mutable FixedText<64> bannerText_;
    mutable std::array<std::array<char, 24>, kMaxSegments> segmentText_{};
    mutable std::array<std::string_view, kMaxSegments> segmentItems_{};
    mutable std::array<char, 32> valueText_{};
};

std::unique_ptr<Widget> makeEffectPanel(const ScreenSpec& s, const BodyArgs& a)
{
    // Every DEVICE CHAIN and DEVICE PANEL shows the device at rackSlot; its opener (TRACK MENU, MIXER) sets it.
    if (isDeviceChain(s.id) || isDeviceEditor(s.id))
        return std::make_unique<EffectPanel>(a, a.host ? a.host->state().rackSlot : FxSlot::Fx1, isDeviceChain(s.id));
    for (int address = 0; address < base::kFxSlotCount; ++address)
    {
        const auto slot = static_cast<FxSlot>(address);
        if (s.id == base::effectSlotPage(slot))
            return std::make_unique<EffectPanel>(a, slot);
    }
    return std::make_unique<EffectPanel>(a, FxSlot::Fx1);
}
} // namespace

void registerEffects(ScreenRegistry& screens, BodyRegistry& bodies)
{
    registerPluginXy(screens, bodies);
    bodies.add("EffectPanel", &makeEffectPanel);
    // DEVICE CHAIN and its DEVICE PANEL, once under TRACK MENU and once under MIXER (ChainScreens.h): one body, one
    // look, and BACK returns to where the chain was opened.
    for (const auto& [chainId, editorId, parent] : {std::tuple{chain::kTrack, chain::kTrackEditor, "track.menu"},
                                                    std::tuple{chain::kMixer, chain::kMixerEditor, "mixer"}})
    {
        screens.add(ScreenSpec {.id = chainId, .title = "DEVICE CHAIN", .parent = parent,
                                .body = BodyTemplate::Full, .contextBar = ContextBarKind::TrackContext,
                                .rail = {}, .bodyComponent = "EffectPanel", .strip = {"DEVICE", {}}});
        screens.add(ScreenSpec {.id = editorId, .title = "DEVICE PANEL", .parent = chainId,
                                .body = BodyTemplate::Full, .contextBar = ContextBarKind::TrackContext,
                                .rail = {}, .bodyComponent = "EffectPanel", .strip = {"DEVICE", {}}});
    }
    for (int address = 0; address < base::kFxSlotCount; ++address)
    {
        const auto slot = static_cast<FxSlot>(address);
        if (slot == FxSlot::Send || slot == FxSlot::Master)
            continue;
        screens.add(ScreenSpec {.id = base::effectSlotPage(slot),
                                .title = base::effectSlotTab(slot),
                                .parent = "track.menu",
                                .body = BodyTemplate::Full,
                                .contextBar = ContextBarKind::TrackContext,
                                .rail = {},
                                .bodyComponent = "EffectPanel",
                                .strip = {base::effectSlotTab(slot), {}}});
    }
}
} // namespace gui::screens
