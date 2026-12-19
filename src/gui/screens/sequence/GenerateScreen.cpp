// GENERATE starts with a Euclidean wheel and the step sequencer. Zularic (cells and parts)
// and Woggle (clock modulation and rolls) can be explored independently or together.
// Opening a panel only changes the controls. Removing a configured module is an undoable edit.
#include "gui/screens/sequence/GenerateView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "params/GenCellPreview.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr float kTwoPi = 6.283185307179586f;
constexpr float kHalfPi = 1.5707963267948966f;

// The top controls are 35 px high on the 800 x 480 panel.
constexpr RectF kActiveBtn{16, 152, 180, 56};
constexpr RectF kRouteSeg{208, 152, 276, 56};
constexpr RectF kRouteHint{496, 152, 284, 56};
constexpr RectF kWriteBtn{792, 152, 200, 56};
constexpr RectF kModeSeg{1004, 152, 260, 56};
constexpr float kTopMid = kActiveBtn.y + kActiveBtn.h * 0.5f;

constexpr RectF kWheelPanel{16, 216, 612, 328};
constexpr RectF kWogglePanel{648, 216, 616, 328};
// The header keys share their full painted bounds with the touch handler.
constexpr RectF kKitButton{392, 220, 100, 48};
constexpr RectF kZularicButton{500, 220, 116, 48};
constexpr RectF kitChoice(int i) noexcept
{
    return {660 + 120.0f * static_cast<float>(i % 5), 317 + 68.0f * static_cast<float>(i / 5), 112, 60};
}
constexpr RectF kLinkKit{660, 462, 288, 64};
constexpr RectF kUnlinkKit{960, 462, 292, 64};
constexpr RectF kLibraryButton{26, 220, 90, 48};
constexpr RectF kWoggleMode{780, 220, 288, 48};
constexpr std::string_view kWoggleModes[] = {"PATCH", "GROOVE"};
constexpr RectF kWoggleButton{1080, 220, 172, 48};
constexpr float kHeaderMid = kZularicButton.y + kZularicButton.h * 0.5f;
constexpr RectF kPrevArrow{124, 220, 64, 48};
constexpr RectF kNextArrow{320, 220, 64, 48};
constexpr RectF addCard(int i) noexcept
{
    return {kWogglePanel.x, kWogglePanel.y + 170.0f * static_cast<float>(i), kWogglePanel.w, 158};
}
constexpr RectF rhythmButton(int i) noexcept
{
    return {662 + 149.0f * static_cast<float>(i % 4), 276 + 66.0f * static_cast<float>(i / 4), 140, 60};
}
constexpr RectF adjustButton(int row, int side) noexcept
{
    return {348.0f + 200.0f * static_cast<float>(side), 280.0f + 88.0f * static_cast<float>(row), 68, 72};
}
constexpr std::string_view kAdjustKeys[] = {"seq.gen.hits", "seq.gen.length", "seq.gen.rotate"};
constexpr std::string_view kAdjustNames[] = {"HITS", "LENGTH", "ROTATE"};
constexpr std::string_view kRouteHints[] = {"Play the generated rhythm", "Keep matching steps only",
                                            "Fill gaps between steps"};
constexpr float kWheelCx = 196, kWheelCy = 404, kWheelOuterR = 112, kWheelInnerR = 76, kWheelHubR = 36;
constexpr RectF kPartMatrix{364, 276, 248, 258};
constexpr RectF partRowRect(int i) noexcept
{
    return {kPartMatrix.x, kPartMatrix.y + 66.0f * static_cast<float>(i), kPartMatrix.w, 60.0f};
}

constexpr RectF kScope{668, 276, 400, 152};
constexpr RectF telemetryRect(int i) noexcept
{
    return {668.0f + 146.0f * static_cast<float>(i), 440.0f, 138.0f, 88.0f};
}
// Tile 3's lower line: CLOCK's switch (SYNC / FREE), its own button below SEED.
constexpr RectF clockRect() noexcept
{
    const RectF r = telemetryRect(3);
    return {r.x, r.y + r.h * 0.5f, r.w, r.h * 0.5f};
}
// WOGGLE's patch: a jack per destination beside the scope (HITS, ROTATE, SLIDE), and SLIDE's GRID / FREE switch.
// The cables run from the scope into the patched jacks. Tile 1 picks the INPUT that feeds them.
constexpr int kJacks = 3;
constexpr RectF jackRect(int i) noexcept
{
    return {1080.0f, 276.0f + 54.0f * static_cast<float>(i), i == 2 ? 92.0f : 164.0f, 44.0f};
}
constexpr RectF kSlideModeBtn{1178, 384, 66, 44};
constexpr std::string_view kJackKeys[kJacks] = {"seq.gen.toHits", "seq.gen.toRotate", "seq.gen.toSlide"};
constexpr std::string_view kJackNames[kJacks] = {"HITS", "ROTATE", "SLIDE"};
constexpr std::string_view kInputNames[2] = {"WOGGLED", "STEPPED"};
constexpr std::string_view kSlideNames[2] = {"GRID", "FREE"};

// Bottom 16-step interaction strip (y 552..632, h 80)
constexpr RectF kStepPanel {16, 552, 1248, 80};
constexpr RectF kBarTag {24, 560, 84, 64};
constexpr float kStepX0 = 114, kStepPitch = 72, kStepW = 64;
constexpr RectF stepCellRect(int n) noexcept
{
    return {kStepX0 + kStepPitch * static_cast<float>(n), 560.0f, kStepW, 64.0f};
}

constexpr std::string_view kRouteLabels[3] = {"PLAY", "GATE", "ADD"};
constexpr std::string_view kPartLabels[4] = {"BODY", "ECHO", "GHOST", "HALF"};
constexpr std::string_view kModeLabels[2] = {"STEP", "PERFORM"};
constexpr std::string_view kEditLabels[2] = {"STEP", "EDITOR"};
constexpr const char* kRateNames[] = {"1/16", "1/8", "1/4", "1 BAR", "2 BARS", "4 BARS"};
enum Focus
{
    Active,
    Route,
    Zularic,
    Woggle,
    Write,
    Step
};
constexpr int kPressedSeed = 10, kPressedBar = 11, kPrevCell = 12, kNextCell = 13, kPressedInput = 14,
              kPressedSlideMode = 15, kPressedJack = 16, // + the jack's index
              kPressedClock = 24;

// FREE RATE's readout, from its knob's labels: "FREE 1.00 Hz".
void freeText(char* out, std::size_t size, int freeRate) noexcept
{
    const auto* spec = params::find("seq.gen.freeRate");
    if (spec != nullptr && freeRate >= 0 && static_cast<std::size_t>(freeRate) < spec->enumLabels.size())
    {
        const auto label = spec->enumLabels[static_cast<std::size_t>(freeRate)];
        std::snprintf(out, size, "FREE %.*s", static_cast<int>(label.size()), label.data());
    }
    else
        std::snprintf(out, size, "FREE");
}

// A slide in steps: whole on GRID, to a tenth of a step on FREE (its 1/48 step units).
void slideText(char* out, std::size_t size, const char* prefix, int slide48, int mode) noexcept
{
    if (mode == 1)
        std::snprintf(out, size, "%s%+.1f", prefix, static_cast<double>(slide48) / 48.0);
    else
        std::snprintf(out, size, "%s%+d", prefix, slide48 / 48);
}

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

// Draw a smooth stepped line segment using DrawList rectangles (same approach as effects VisualDraw).
void drawLine(DrawList& dl, float x0, float y0, float x1, float y1, float width, std::uint32_t colour)
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float dist = std::max(std::abs(dx), std::abs(dy));
    const int steps = std::clamp(static_cast<int>(std::ceil(dist / 3.0f)), 1, 64);
    const float half = width * 0.5f;
    for (int i = 0; i < steps; ++i)
    {
        const float t0 = static_cast<float>(i) / static_cast<float>(steps);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(steps);
        const float ax = x0 + dx * t0, ay = y0 + dy * t0;
        const float bx = x0 + dx * t1, by = y0 + dy * t1;
        const float lx = std::min(ax, bx) - half;
        const float ly = std::min(ay, by) - half;
        const float w = std::max(std::abs(bx - ax) + width, width);
        const float h = std::max(std::abs(by - ay) + width, width);
        dl.fill({lx, ly, w, h}, colour, half);
    }
}

void drawCircleFill(DrawList& dl, float cx, float cy, float r, std::uint32_t colour)
{
    dl.fill({cx - r, cy - r, 2 * r, 2 * r}, colour, r);
}

void drawCircleStroke(DrawList& dl, float cx, float cy, float r, float width, std::uint32_t colour)
{
    dl.stroke({cx - r, cy - r, 2 * r, 2 * r}, colour, width, r);
}

void drawPillBar(DrawList& dl, const UiContext& ctx, RectF r, std::span<const std::string_view> items, int selected,
                 bool focused, std::uint32_t activeInk = 0, bool brightActive = true)
{
    const auto& p = ctx.palette;
    const int n = static_cast<int>(items.size());
    if (n <= 0)
        return;
    draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
    const float segW = r.w / static_cast<float>(n);
    const std::uint32_t fillSel = activeInk != 0 ? activeInk : p.accent;
    for (int i = 0; i < n; ++i)
    {
        const RectF cell {r.x + segW * static_cast<float>(i), r.y, segW, r.h};
        const bool sel = i == selected;
        if (sel)
        {
            const RectF inner {cell.x + 3, cell.y + 3, cell.w - 6, cell.h - 6};
            dl.fill(inner, fillSel, tk::radiusXs);
        }
        else if (i > 0 && i - 1 != selected)
            draw::vline(dl, cell.x, r.y + 8, r.bottom() - 8, p.border);
        const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, items[i], cell.w - 10);
        const std::uint32_t textInk = sel ? (brightActive ? p.onAccent : p.text1) : p.text2;
        dl.text(cell.x + cell.w * 0.5f, CapMid {cell.y + cell.h * 0.5f}, Align::Centre, style, textInk, items[i]);
    }
    if (focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

// Pure Euclidean fallback when the "generate" view isn't attached (standalone GUI / snapshot tests).
bool fallbackEuclid(int hits, int steps, int rotate, int part, int index) noexcept
{
    if (steps < 1)
        return false;
    const int k = std::clamp(hits, 0, steps);
    const auto wrap = [steps](int v) noexcept {
        int m = v % steps;
        return m < 0 ? m + steps : m;
    };
    const auto body = [steps](int h, int i) noexcept { return h > 0 && ((i * h) % steps) < h; };
    const int at = wrap(wrap(index) - rotate);
    switch (part & 3)
    {
    case 1: return body(k, wrap(at - steps / 2));
    case 2: return k > 0 && k < steps && ! body(k, at);
    case 3: return body(k / 2, at);
    default: return body(k, at);
    }
}

// An empty column is unbound, so hidden controls cannot respond to a knob, touch or reset.
// CLOCK FREE puts FREE RATE on RATE's knob.
enum class RhythmPage { Plain, Fixed, Euclid, Random, Kit };

constexpr StripSpec generateStrip(RhythmPage page, bool woggle, bool free = false)
{
    const bool z = page != RhythmPage::Plain;
    const bool adjustable = z && page != RhythmPage::Fixed && page != RhythmPage::Kit;
    const auto second = ! z ? "seq.gen.length" : adjustable ? "seq.gen.hits" : woggle ? "seq.gen.roll" : "seq.gen.route";
    return {"GENERATE",
            {page == RhythmPage::Kit ? "seq.gen.kit" : z ? "seq.gen.cell" : "seq.gen.hits", second, "seq.gen.rotate",
             z ? "seq.gen.part" : woggle ? "seq.gen.roll" : "",
             woggle ? "seq.gen.woggle" : "", woggle ? (free ? "seq.gen.freeRate" : "seq.gen.rate") : ""},
            static_cast<std::uint8_t>(woggle ? 1u << 4 : 0u),
            {woggle ? "seq.gen.smooth" : "", woggle ? "seq.gen.disturb" : "",
             ! woggle ? "" : adjustable ? "seq.gen.roll" : "seq.gen.input",
             woggle ? "seq.gen.drift" : page == RhythmPage::Fixed || page == RhythmPage::Kit ? "" : "seq.gen.route",
             woggle || page == RhythmPage::Random ? "seq.gen.seed" : "",
             adjustable ? "seq.gen.length" : woggle ? "seq.gen.clock" : ""},
            "GENERATE SHIFT"};
}

struct Panels
{
    bool zularic = false;
    bool woggle = false;
    bool kit = false;
    bool browse = false; // temporarily show the library while Woggle keeps playing
};

class GenerateBody final : public Widget, public StripOwner, public LeaveGuard
{
public:
    explicit GenerateBody(const BodyArgs& a) noexcept : host_(a.host) {}

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto v = currentView();
        const int track = host_ != nullptr ? host_->state().selectedTrack : 1;
        const std::uint32_t trackInk = host_ != nullptr ? padInk(*host_, track) : theme::trackColour(track);
        const std::uint32_t liveInk = v.enabled ? trackInk : theme::withOpacity(trackInk, 0.42f);

        buildTopBar(dl, ctx, v, trackInk);
        const auto open = panels(v);
        const bool band = perform_ && (page_ == 1 || v.performance == 3);
        if (! band)
            buildWheelModule(dl, ctx, v, trackInk, liveInk, open);
        if (band)
            performancePanel(dl, ctx, v);
        else if (open_.kit || (v.kit != 0 && ! v.kitCell && ! open.woggle && ! open.browse && ! perform_))
            buildKit(dl, ctx, v);
        else if (perform_ && ! open.browse)
            performancePanel(dl, ctx, v);
        else if (open.woggle)
        {
            buildPatchBridge(dl, ctx, v, liveInk);
            buildWoggleModule(dl, ctx, v, trackInk, liveInk);
        }
        else if (open.zularic)
            buildLibrary(dl, ctx, v);
        else
            buildAddCards(dl, ctx);
        if (! band)
            buildStepStrip(dl, ctx, v, trackInk, liveInk);
        drawnBar_ = shownBar();
        drawnPlaying_ = host_ != nullptr && host_->state().playing;
    }

    bool dirty(double) const override
    {
        // A hardware BAR change can arrive without a touch. Draw once more on STOP to clear the playhead.
        return host_ != nullptr && (host_->state().playing || drawnPlaying_ || shownBar() != drawnBar_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp<int>(focus_ + e.value, Active, Step);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activateFocus();
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // --- Knob strip (StripOwner): tab tap jumps back to SEQUENCE. WRITE STEPS is the top bar's button, not a knob, so
    // a stray turn cannot rewrite the pattern.
    bool activateStripTab() override
    {
        if (host_ == nullptr)
            return false;
        host_->open("track.sequence");
        return true;
    }

    const StripSpec* contextualStrip() const override
    {
        static constexpr auto variants = [](RhythmPage page) {
            return std::array{generateStrip(page, false), generateStrip(page, true), generateStrip(page, true, true)};
        };
        static constexpr auto plain = variants(RhythmPage::Plain);
        static constexpr auto fixed = variants(RhythmPage::Fixed);
        static constexpr auto kit = variants(RhythmPage::Kit);
        static constexpr auto euclid = variants(RhythmPage::Euclid);
        static constexpr auto random = variants(RhythmPage::Random);
        const auto v = currentControls();
        const auto open = panels(v);
        if (perform_)
        {
            static constexpr StripSpec live{"PERFORM",
                                            {"seq.gen.cell", "seq.gen.roll", "seq.gen.activity", "seq.gen.pocket",
                                             "seq.gen.woggle", "seq.gen.rate"},
                                            0,
                                            {"seq.gen.rotate", "seq.gen.maxCount", "seq.gen.response", "seq.gen.drift",
                                             "seq.gen.seed", "seq.gen.clock"},
                                            "PERFORM SHIFT"};
            static constexpr auto freeLive = []
            {
                auto result = live;
                result.columns[5] = "seq.gen.freeRate";
                return result;
            }();
            return v.clock ? &freeLive : &live;
        }
        const auto& choices = ! open.zularic           ? plain
                              : v.kit && ! v.kitCell   ? kit
                              : v.fixedRhythm()        ? fixed
                              : v.cellName == "RANDOM" ? random
                                                       : euclid;
        // Browsing temporarily covers the Woggle panel. Keep the knobs in place.
        return &choices[open.woggle || open.browse ? (v.clock == 1 ? 2 : 1) : 0];
    }

    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (! perform_ || column != 0 || ! host_ || host_->state().shift)
            return;
        const int t = host_->state().selectedTrack;
        if (trackFlag(*host_, "seq.gen.kit", t) && ! trackFlag(*host_, "seq.gen.kitCell", t))
            c.valueText = "ROLE BEAT";
    }

    bool stripTurn(int column, const ColumnSpec&, int detents, bool) override
    {
        if (perform_)
        {
            const auto v = currentControls();
            if (v.performance == 3)
                return true;
            if (column == 0 && ! host_->state().shift && v.kit && ! v.kitCell)
            {
                const auto* spec = params::find("seq.gen.cell");
                if (spec && ! spec->enumLabels.empty())
                    editGen(host_->state().selectedTrack, 0,
                            detents < 0 ? static_cast<int>(spec->enumLabels.size()) - 1 : 0);
                return true;
            }
            return false;
        }
        // Keep a module open while its last active control crosses zero.
        const auto* strip = contextualStrip();
        const auto key = (host_->state().shift ? strip->shiftColumns : strip->columns)[static_cast<std::size_t>(column)];
        if (key == "seq.gen.cell" || key == "seq.gen.part")
            open_.zularic = true;
        if (key == "seq.gen.roll" || key == "seq.gen.woggle" || key == "seq.gen.drift")
            open_.woggle = true;
        return false;
    }

private:
    Panels panels(const GenerateControls& v) const
    {
        const int scope = host_ != nullptr ? host_->state().trackScope() : 0;
        if (scope_ != scope || project_ != v.projectGeneration)
        {
            scope_ = scope;
            project_ = v.projectGeneration;
            open_ = {};
        }
        const bool z = perform_ || open_.zularic || v.hasZularic();
        const bool w = open_.woggle || v.hasWoggle();
        if (! z || (! w && ! perform_ && ! v.kit))
            open_.browse = false;
        return {z, w && ! perform_ && ! open_.browse, open_.kit, open_.browse};
    }

    void togglePanel(int which, const GenerateControls& v)
    {
        const auto open = panels(v);
        const bool z = which == Zularic;
        if (open.browse)
        {
            open_.browse = false;
            if (! z)
                return;
        }
        const bool shown = z ? open.zularic : open.woggle;
        const bool configured = z ? v.hasZularic() : v.hasWoggle();
        if (shown && configured && ! host_->command({"seq.gen.remove", host_->state().selectedTrack - 1, z ? 0 : 1, 0}))
            return;
        (z ? open_.zularic : open_.woggle) = ! shown;
        focus_ = which;
    }

    GenerateControls currentControls() const
    {
        if (host_ != nullptr)
            if (const auto* v = host_->viewAs<GenerateControls>("generate.controls"))
                return *v;
        return currentView(); // standalone hosts may only provide the full view
    }

    GenerateView currentView() const
    {
        if (host_ != nullptr)
            if (const auto* v = host_->viewAs<GenerateView>("generate"); v != nullptr)
                return *v;
        // Fallback from ParamSource so standalone GUI tests render cleanly without an engine.
        GenerateView v;
        if (host_ != nullptr)
        {
            const int t = host_->state().selectedTrack;
            v.enabled = std::lround(trackParam(*host_, "seq.gen.on", t, 0)) != 0;
            v.kit = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.kit", t, 0)));
            v.kitCell = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.kitCell", t, 0))) != 0;
            v.fixed = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.fixed", t, 0))) != 0;
            v.activity = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.activity", t, 50)));
            v.pocket = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.pocket", t, 0)));
            v.maxCount = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.maxCount", t, 4)));
            v.response = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.response", t, 100)));
            v.listen = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.listen", t, 0)));
            v.relation = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.relation", t, 0)));
            v.phrase = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.phrase", t, 0)));
            v.balance = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.balance", t, 50)));
            v.pins = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.pins", t, 0)));
            v.rests = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rests", t, 0)));
            v.hitDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.hitDepth", t, 100)));
            v.turnDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.turnDepth", t, 100)));
            v.slideDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.slideDepth", t, 100)));
            v.accentDepth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.accentDepth", t, 100)));
            v.hits = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.hits", t, 4)));
            v.length = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.length", t, 16)));
            v.rotate = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rotate", t, 0)));
            v.part = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.part", t, 0))), 0, 3);
            v.woggle = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.woggle", t, 0)));
            v.rate = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rate", t, 3))), 0, 5);
            v.smooth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.smooth", t, 35)));
            v.disturb = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.disturb", t, 30)));
            v.burst = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.roll", t, 0)));
            if (v.burst == 0)
            {
                v.burst = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.burst", t, 0)));
                v.legacyBurst = v.burst > 0;
            }
            v.route = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.route", t, 0))), 0, 2);
            v.seed = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.seed", t, 0)));
            v.cell = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.cell", t, 0)));
            v.groove = std::lround(trackParam(*host_, "seq.gen.groove", t, 0)) != 0;
            v.toHits = std::lround(trackParam(*host_, "seq.gen.toHits", t, 1)) != 0;
            v.toRotate = std::lround(trackParam(*host_, "seq.gen.toRotate", t, 1)) != 0;
            v.toSlide = std::lround(trackParam(*host_, "seq.gen.toSlide", t, 0)) != 0;
            v.input = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.input", t, 0))), 0, 1);
            v.slide = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.slide", t, 0))), 0, 1);
            v.drift = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.drift", t, 0))), 0, 100);
            v.clock = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.clock", t, 0))), 0, 1);
            v.freeRate = std::clamp(
                static_cast<int>(std::lround(trackParam(*host_, "seq.gen.freeRate", t, 10))), 0, 23); // 1 Hz
            if (const auto* spec = params::find("seq.gen.cell");
                spec != nullptr && v.cell >= 0 && static_cast<std::size_t>(v.cell) < spec->enumLabels.size())
                v.cellName = spec->enumLabels[static_cast<std::size_t>(v.cell)];
        }
        v.effectiveLength = v.length == 0 ? 16 : std::clamp(v.length, 1, 32);
        v.wheelSteps = std::clamp(v.effectiveLength, 1, GenerateView::kMaxWheelSteps);
        v.liveHits = std::clamp(v.hits, 0, v.effectiveLength);
        v.liveRotate = v.rotate;
        for (int pt = 0; pt < 4; ++pt)
        {
            std::uint32_t m = 0;
            for (int i = 0; i < v.wheelSteps; ++i)
                if (fallbackEuclid(v.liveHits, v.effectiveLength, v.liveRotate, pt, i))
                    m |= std::uint32_t {1} << i;
            v.partMasks[static_cast<std::size_t>(pt)] = m;
        }
        v.basePartMask = v.partMasks[static_cast<std::size_t>(v.part)];
        v.wheelOut = v.basePartMask;
        for (int i = 0; i < v.wheelSteps; ++i)
            if (((v.wheelOut >> i) & 1u) != 0)
            {
                v.output.set(static_cast<std::size_t>(i));
                v.stepVel[static_cast<std::size_t>(i)] = 100;
                v.wheelVel[static_cast<std::size_t>(i)] = 100;
            }
        return v;
    }

    int shownBar() const noexcept { return host_ != nullptr ? host_->state().bars.shown() : 0; }

    void setParam(std::string_view key, float value)
    {
        if (key == "seq.gen.cell" || key == "seq.gen.part")
            open_.zularic = true;
        if (host_ != nullptr)
            host_->values().set(key, host_->state().trackScope(), value);
    }

    void writeSteps(const GenerateControls& v)
    {
        const auto open = panels(v);
        if (v.enabled && host_->command({"seq.gen.print", host_->state().selectedTrack - 1, 0, 0}))
            open_.woggle = open.woggle || open.browse;
    }

    void activateFocus()
    {
        const auto v = currentControls();
        switch (focus_)
        {
        case Active:
            setParam("seq.gen.on", v.enabled ? 0.0f : 1.0f);
            break;
        case Route:
            setParam("seq.gen.route", static_cast<float>((v.route + 1) % 3));
            break;
        case Zularic:
        case Woggle:
            togglePanel(focus_, v);
            break;
        case Write:
            writeSteps(v);
            break;
        case Step:
            host_->open("track.sequence");
            break;
        default: break;
        }
    }

    void buildTopBar(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk) const
    {
        const auto& p = ctx.palette;
        // 1. ACTIVE ON/OFF toggle button with lamp
        const bool on = v.enabled;
        draw::controlFace(dl, p, kActiveBtn, pressed_ == Active ? p.surface3 : (on ? p.accentWeak : p.surface2),
                          tk::radiusS, on);
        if (on)
            dl.stroke({kActiveBtn.x + 1, kActiveBtn.y + 1, kActiveBtn.w - 2, kActiveBtn.h - 2}, trackInk, 2,
                      tk::radiusS);
        const RectF lamp{kActiveBtn.x + 16, kTopMid - 6, 22, 12};
        draw::toggleLamp(dl, p, lamp, on, trackInk);
        dl.text(kActiveBtn.x + 50, CapMid{kTopMid}, Align::Left, TextStyleId::Label, on ? p.text1 : p.text3,
                on ? "GEN ON" : "GEN OFF");
        if (focus_ == Active)
            draw::focusRing(dl, p, kActiveBtn, tk::radiusS);

        // 2. ROUTE (PLAY / GATE / ADD)
        if (perform_)
        {
            Button::draw(dl, ctx, catchButton,
                         {v.performance == 3 ? "RELEASE" : "CATCH BAR",
                          v.performance == 3 ? ButtonStyle::Primary : ButtonStyle::Plain});
            Button::draw(dl, ctx, fillButton,
                         {v.performance == 1   ? "QUEUED"
                          : v.performance == 2 ? "FILLING"
                                               : "FILL",
                          v.performance == 1 || v.performance == 2 ? ButtonStyle::Primary : ButtonStyle::Plain});
        }
        else
            drawPillBar(dl, ctx, kRouteSeg, kRouteLabels, v.route, focus_ == Route, on ? trackInk : p.surface3, on);

        // Describe the generator over successive passes, not just this frame's draw.
        // PATCH must reach half a step before rounding can move a hit.
        const int n = std::max(1, v.effectiveLength);
        const bool random = ! v.fixed && v.cellName == "RANDOM" && v.hits > 0 && v.hits < n;
        const bool canRotate = v.fixedRhythm() || (v.hits > 0 && v.hits < n);
        const bool phrase = ! v.groove && v.phrase != 0;
        const bool patch =
            ! v.groove &&
            ((! v.fixedRhythm() && v.toHits && (v.woggle * v.hitDepth + 50) / 100 * std::max(1, n / 4) >= 50) ||
             (canRotate && v.toRotate && (v.woggle * v.turnDepth + 50) / 100 * std::max(1, n / 2) >= 50) ||
             ((v.fixedRhythm() || v.hits > 0) && v.toSlide &&
              (v.woggle * v.slideDepth + 50) / 100 * std::clamp(n / 4, 1, 8) >= 50));
        const bool rolls = v.burst > 0 && v.route != 1 && v.canRoll;
        const bool timing = v.drift > 0 || (v.woggle > 0 && (v.groove || (v.toSlide && v.slide != 0)));
        const bool accents = v.woggle > 0 && v.route != 1 && v.added.any();
        const bool feel = timing || accents;
        const bool changing =
            ! v.frozen && (phrase || random || patch || v.variesByStep || v.preStepLfo || v.kitVaries);
        const auto headline = v.performance == 3 ? "BAR HELD"
                              : v.frozen         ? "FROZEN"
                              : changing         ? "HITS CAN CHANGE"
                                                 : "HITS REPEAT";
        const std::string_view detail = v.performance == 3   ? "Last bar / mutes live"
                                        : v.performance == 2 ? "One-bar fill"
                                        : phrase             ? "Four-bar phrase"
                                        : v.frozen           ? "MIDI FX take"
                                        : random             ? "RANDOM redraws hits"
                                        : patch              ? "PATCH moves hits"
                                        : v.variesByStep     ? "Chance / conditions"
                                        : v.preStepLfo       ? "Live step LFO"
                                        : v.kitVaries        ? "KIT follows other hits"
                                        : v.kitPeers         ? (rolls ? "Live kit + rolls" : "KIT follows mutes")
                                        : rolls && feel      ? "Rolls + feel vary"
                                        : rolls              ? "Rolls vary"
                                        : timing && accents  ? "Timing + accents vary"
                                        : timing             ? "Timing varies"
                                        : accents            ? "Accents vary"
                                                             : kRouteHints[std::clamp(v.route, 0, 2)];
        const auto ink = changing ? p.warn : p.accent;
        const float centre = kRouteHint.x + kRouteHint.w * 0.5f;
        dl.fill(kRouteHint, p.surface2, tk::radiusS);
        dl.fill({kRouteHint.x, kRouteHint.y, kRouteHint.w, 29}, ink, tk::radiusXs);
        dl.text(centre, CapMid{kTopMid - 13}, Align::Centre, TextStyleId::ValueS, p.onAccent, headline);
        char preview[64];
        auto line = detail;
        if (! v.enabled && ! v.frozen)
        {
            std::snprintf(preview, sizeof preview, "PREVIEW  %.*s", static_cast<int>(detail.size()), detail.data());
            line = preview;
        }
        dl.text(centre, CapMid{kTopMid + 14}, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, line, kRouteHint.w - 12),
                p.text1, line);

        // Keep the edit range and the number of changed triggers visible before the tap.
        if (perform_ && (v.performance || gesture_ || ribbon_))
            Button::draw(dl, ctx, kWriteBtn, {"LIVE ONLY", ButtonStyle::Plain});
        else if (! on)
            Button::draw(dl, ctx, kWriteBtn, {"WRITE STEPS", ButtonStyle::Plain, true, false, focus_ == Write});
        else
        {
            draw::controlFace(dl, p, kWriteBtn, pressed_ == Write ? p.surface3 : p.surface2, tk::radiusS);
            const float mid = kWriteBtn.x + kWriteBtn.w * 0.5f;
            dl.text(mid, CapMid{kTopMid - 10}, Align::Centre, TextStyleId::Label, p.text1, "WRITE STEPS");
            char range[48];
            std::snprintf(range, sizeof range, "%d-%d  +%d  -%d", v.loopStart + 1, v.loopStart + v.loopLength,
                          static_cast<int>(v.added.count()), static_cast<int>(v.gated.count()));
            dl.text(mid, CapMid{kTopMid + 10}, Align::Centre, TextStyleId::Caption, v.gated.any() ? p.warn : p.text2,
                    range);
            if (focus_ == Write)
                draw::focusRing(dl, p, kWriteBtn, tk::radiusS);
        }

        // 5. STEP | GENERATE mode switcher
        if (perform_)
            drawPillBar(dl, ctx, kModeSeg, kEditLabels, 1, focus_ == Step, p.accent);
        else
            drawPillBar(dl, ctx, kModeSeg, kModeLabels, 1, focus_ == Step, p.accent);
    }

    void buildAddCards(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        for (int i = 0; i < 2; ++i)
        {
            const auto r = addCard(i);
            const auto ink = i == 0 ? p.accent : p.mod;
            const float cy = r.y + r.h * 0.5f;
            draw::controlFace(dl, p, r, p.surface2, tk::radiusM);
            if (focus_ == (i == 0 ? Zularic : Woggle))
                draw::focusRing(dl, p, r, tk::radiusM);
            drawCircleStroke(dl, r.x + 52, cy, 25, 2, ink);
            dl.fill({r.x + 40, cy - 1.5f, 24, 3}, ink);
            dl.fill({r.x + 50.5f, cy - 12, 3, 24}, ink);
            dl.text(r.x + 100, CapMid{cy - 21}, Align::Left, TextStyleId::Title, p.text1,
                    i == 0 ? "ZULARIC" : "WOGGLE CLOCK MOD");
            dl.text(r.x + 100, CapMid{cy + 18}, Align::Left, TextStyleId::Body, p.text2,
                    i == 0 ? "Try presets and four variations" : "Add groove or vary the hits");
            // A rhythm and a stepped clock trace, distinct from the live step strip below.
            const float x = r.right() - 134;
            if (i == 0)
            {
                constexpr unsigned rows[] = {0x49, 0x94, 0x49};
                for (int row = 0; row < 3; ++row)
                    for (int bit = 0; bit < 8; ++bit)
                        dl.fill({x + 14 * static_cast<float>(bit), cy - 25 + 19 * static_cast<float>(row), 10, 13},
                                (rows[row] >> bit) & 1u ? ink : p.borderStrong, 2);
            }
            else
            {
                constexpr float levels[] = {10, -22, -4, 23, -14, 4};
                for (std::size_t k = 0; k < std::size(levels); ++k)
                {
                    const float left = x + static_cast<float>(k) * 18;
                    dl.fill({left, cy + levels[k], 20, 3}, ink);
                    if (k > 0)
                        dl.fill({left, cy + std::min(levels[k], levels[k - 1]), 3, std::abs(levels[k] - levels[k - 1])},
                                ink);
                }
            }
        }
    }

    void panelButton(DrawList& dl, const UiContext& ctx, int which, bool shown, bool configured = false) const
    {
        const bool z = which == Zularic;
        const auto r = z ? kZularicButton : kWoggleButton;
        const auto label = shown ? (configured ? "REMOVE" : "CLOSE") : (z ? "+ ZULARIC" : "+ WOGGLE");
        Button::draw(dl, ctx, r, {label, ButtonStyle::Plain, false, false, focus_ == which});
    }

    void buildKit(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWogglePanel, tk::radiusM);
        char title[64];
        std::snprintf(title, sizeof title, "KIT ROLE    /    %d LINKED", v.linked);
        dl.text(664, CapMid{kHeaderMid}, Align::Left, TextStyleId::BodyStrong, p.text1, title);
        if (open_.kit)
            Button::draw(dl, ctx, kWoggleButton, {"BACK", ButtonStyle::Plain});
        else
            panelButton(dl, ctx, Woggle, false);
        const auto hint = v.kit == 1 && v.roleName.empty() ? "Unknown sample. Choose a role or keep your cell."
                                                          : "AUTO reads names. Parts follow steps and mutes.";
        dl.text(664, CapMid{292}, Align::Left, TextStyleId::Label, p.text2, hint);
        if (const auto* spec = params::find("seq.gen.kit"))
            for (int i = 0; i < static_cast<int>(spec->enumLabels.size()); ++i)
                Button::draw(dl, ctx, kitChoice(i), {spec->enumLabels[static_cast<std::size_t>(i)],
                                                     i == v.kit ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kLinkKit, {"LINK ACTIVE GEN", ButtonStyle::Primary});
        Button::draw(dl, ctx, kUnlinkKit, {"UNLINK ALL", ButtonStyle::Plain});
    }

    void buildLibrary(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWogglePanel, tk::radiusM);
        if (v.kit)
            Button::draw(dl, ctx, sourceSwitch, {"USE ROLE BEAT", ButtonStyle::Plain});
        else
            dl.text(kWogglePanel.x + 16, CapMid{kHeaderMid}, Align::Left, TextStyleId::Label, p.text2,
                    "CHOOSE A RHYTHM");
        if (open_.browse)
            Button::draw(dl, ctx, kWoggleButton, {perform_ || v.kit ? "BACK" : "BACK TO WOGGLE", ButtonStyle::Plain});
        else
            panelButton(dl, ctx, Woggle, false);
        if (const auto* spec = params::find("seq.gen.cell"))
            for (int i = 0; i < static_cast<int>(spec->enumLabels.size()); ++i)
            {
                const auto tile = rhythmButton(i);
                const bool selected = i == v.cell;
                Button::draw(dl, ctx, tile, {spec->enumLabels[static_cast<std::size_t>(i)],
                                             selected ? ButtonStyle::Primary : ButtonStyle::Plain});
                const auto rhythm = params::genCellPreview(i);
                if (! rhythm.steps)
                    continue;

                // Keep the original BODY rhythm visible below the label, independent of the live part and patch.
                const auto ink = selected ? (p.driftos ? p.text1 : p.onAccent) : p.text2;
                const auto hitInk = theme::withOpacity(ink, selected ? 0.55f : 0.60f);
                const auto restInk = theme::withOpacity(ink, 0.20f);
                const float pitch = (tile.w - 28.0f) / static_cast<float>(rhythm.steps);
                const float top = tile.bottom() - 15.0f;
                for (int step = 0; step < rhythm.steps; ++step)
                {
                    const bool hit = (rhythm.hits & (1u << step)) != 0;
                    const float x = tile.x + 14.0f + pitch * static_cast<float>(step);
                    dl.fill({x, top + (hit ? 0.0f : 2.5f), pitch - 2.0f, hit ? 7.0f : 2.0f},
                            hit ? hitInk : restInk, 1.0f);
                }
            }
    }

    void buildAdjustments(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        const int values[] = {v.hits, v.length, v.rotate};
        for (int i = 0; i < 3; ++i)
        {
            const auto left = adjustButton(i, 0), right = adjustButton(i, 1);
            const float mid = (left.right() + right.x) * 0.5f;
            dl.text(mid, CapMid{left.y + 15}, Align::Centre, TextStyleId::Label, p.text2, kAdjustNames[i]);
            char text[12];
            std::snprintf(text, sizeof text, "%d", values[i]);
            dl.text(mid, CapMid{left.y + 50}, Align::Centre, TextStyleId::Value, p.text1,
                    i == 1 && v.length == 0 ? "LOOP" : text);
            for (int side = 0; side < 2; ++side)
            {
                const auto r = side == 0 ? left : right;
                const bool limit = side == 0 ? values[i] <= 0 : values[i] >= (i == 2 ? 31 : 32);
                const auto ink = limit ? p.text3 : p.text1;
                draw::controlFace(dl, p, r, limit ? p.surface1 : p.surface2, tk::radiusS);
                const float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
                dl.fill({x - 11, y - 1.5f, 22, 3}, ink);
                if (side == 1)
                    dl.fill({x - 1.5f, y - 11, 3, 22}, ink);
            }
        }
    }

    void buildCellPicker(DrawList& dl, const UiContext& ctx, const GenerateView& v, bool showLibrary) const
    {
        const auto& p = ctx.palette;
        if (showLibrary)
            Button::draw(dl, ctx, kLibraryButton, {"LIBRARY", ButtonStyle::Plain});
        else
            dl.text(kWheelPanel.x + 16, CapMid{kHeaderMid}, Align::Left, TextStyleId::Label, p.text2, "ZULARIC");
        const float mid = (kPrevArrow.right() + kNextArrow.x) * 0.5f;
        for (int side = 0; side < 2; ++side)
        {
            const auto r = side == 0 ? kPrevArrow : kNextArrow;
            const bool held = pressed_ == (side == 0 ? kPrevCell : kNextCell);
            draw::controlFace(dl, p, r, held ? p.surface3 : p.surface2, tk::radiusS);
            glyph::draw(dl, side == 0 ? glyph::Kind::ArrowLeft : glyph::Kind::ArrowRight, r.x + r.w * 0.5f - 12,
                        kHeaderMid - 12, 24, p.accent);
        }
        const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, v.cellName,
                                    kNextArrow.x - kPrevArrow.right() - 8);
        dl.text(mid, CapMid{kHeaderMid}, Align::Centre, style, p.text1, v.cellName);
    }

    void buildWheelModule(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                          std::uint32_t liveInk, Panels open) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWheelPanel, tk::radiusM);
        if (open.zularic)
            buildCellPicker(dl, ctx, v, open.woggle || perform_ || v.kit);
        else
            dl.text(kWheelPanel.x + 18, CapMid{kHeaderMid}, Align::Left, TextStyleId::BodyStrong, p.text1, "EUCLIDEAN");
        if (perform_)
            Button::draw(dl, ctx, kZularicButton, {listening_ ? "POCKET" : "LISTEN", ButtonStyle::Plain});
        else if (open.zularic || open.woggle)
            panelButton(dl, ctx, Zularic, open.zularic, v.hasZularic());
        Button::draw(dl, ctx, kKitButton, {v.kit == 1 ? "AUTO" : "KIT",
                                              v.kit || open_.kit ? ButtonStyle::Primary : ButtonStyle::Plain});
        draw::hline(dl, kWheelPanel.x + 12, kWheelPanel.right() - 12, 272, p.border);

        // Subtle crosshairs & concentric orbits
        const auto hair = theme::withOpacity(p.border, 0.55f);
        draw::hline(dl, kWheelCx - kWheelOuterR - 6, kWheelCx + kWheelOuterR + 6, kWheelCy, hair);
        draw::vline(dl, kWheelCx, kWheelCy - kWheelOuterR - 6, kWheelCy + kWheelOuterR + 6, hair);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelOuterR, 1.5f, p.borderStrong);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelInnerR, 1.0f, p.border);
        // 12 o'clock step-1 downbeat tick
        dl.fill({kWheelCx - 2, kWheelCy - kWheelOuterR - 14, 4, 8}, p.accent, 1);

        const int n = std::clamp(v.wheelSteps, 1, GenerateView::kMaxWheelSteps);
        // The polygon, playhead and both rings use the same directions until the wheel size changes.
        if (wheelSize_ != n)
        {
            wheelSize_ = n;
            for (int i = 0; i < n; ++i)
            {
                const float a = -kHalfPi + kTwoPi * static_cast<float>(i) / static_cast<float>(n);
                directions_[static_cast<std::size_t>(i)] = {std::cos(a), std::sin(a)};
            }
        }
        const auto posOf = [this](int idx, float radius, float& outX, float& outY) noexcept {
            const auto& dir = directions_[static_cast<std::size_t>(idx)];
            outX = kWheelCx + dir.x * radius;
            outY = kWheelCy + dir.y * radius;
        };

        // Euclidean polygon connecting active hits of the current part (or routed output in GATE)
        const std::uint32_t polyMask = v.route == 1 ? v.wheelOut : v.partMasks[static_cast<std::size_t>(v.part & 3)];
        std::array<float, GenerateView::kMaxWheelSteps> px {}, py {};
        int pCount = 0;
        for (int i = 0; i < n; ++i)
            if (((polyMask >> i) & 1u) != 0)
            {
                posOf(i, kWheelOuterR, px[static_cast<std::size_t>(pCount)], py[static_cast<std::size_t>(pCount)]);
                ++pCount;
            }
        const std::uint32_t polyInk = theme::withOpacity(liveInk, v.enabled ? 0.72f : 0.32f);
        if (pCount >= 2)
        {
            for (int k = 0; k < pCount; ++k)
            {
                const int next = (k + 1) % pCount;
                drawLine(dl, px[static_cast<std::size_t>(k)], py[static_cast<std::size_t>(k)],
                         px[static_cast<std::size_t>(next)], py[static_cast<std::size_t>(next)], 2.2f, polyInk);
            }
        }
        else if (pCount == 1)
            drawLine(dl, kWheelCx, kWheelCy, px[0], py[0], 2.0f, polyInk);

        // Live playhead spoke from center hub to active node
        if (v.wheelPlayIndex >= 0 && v.wheelPlayIndex < n)
        {
            float sx = 0, sy = 0, ex = 0, ey = 0;
            posOf(v.wheelPlayIndex, kWheelHubR + 2, sx, sy);
            posOf(v.wheelPlayIndex, kWheelOuterR, ex, ey);
            drawLine(dl, sx, sy, ex, ey, 2.0f, theme::withOpacity(p.playhead, 0.75f));
        }

        // Inner orbit: stored step-sequencer triggers
        for (int i = 0; i < n; ++i)
        {
            const bool st = ((v.wheelStored >> i) & 1u) != 0;
            if (! st)
                continue;
            float ix = 0, iy = 0;
            posOf(i, kWheelInnerR, ix, iy);
            const bool gated = ((v.wheelGated >> i) & 1u) != 0;
            if (gated)
                drawCircleStroke(dl, ix, iy, 4.0f, 1.5f, p.warn);
            else
                drawCircleFill(dl, ix, iy, 4.0f, p.text2);
        }

        // Outer orbit: Euclidean / output step nodes
        for (int i = 0; i < n; ++i)
        {
            float nx = 0, ny = 0;
            posOf(i, kWheelOuterR, nx, ny);
            const bool hit = ((v.wheelOut >> i) & 1u) != 0;
            const bool baseHit = ((v.basePartMask >> i) & 1u) != 0;
            const bool gated = ((v.wheelGated >> i) & 1u) != 0;
            const bool burst = v.wheelBurst[static_cast<std::size_t>(i)] >= 2;
            const bool play = i == v.wheelPlayIndex;

            if (baseHit && ! hit)
                drawCircleStroke(dl, nx, ny, 6.0f, 1.0f, theme::withOpacity(p.text3, 0.65f));
            if (hit)
            {
                const int vel = v.wheelVel[static_cast<std::size_t>(i)];
                const float nr = 6.5f + 3.5f * (static_cast<float>(std::clamp(vel, 40, 127) - 40) / 87.0f);
                drawCircleFill(dl, nx, ny, nr, liveInk);
                if (burst)
                {
                    drawCircleStroke(dl, nx, ny, nr + 3.0f, 1.5f, p.mod);
                    drawCircleFill(dl, nx, ny, 2.5f, p.onAccent);
                }
            }
            else if (gated)
            {
                drawCircleFill(dl, nx, ny, 5.0f, p.bg);
                drawCircleStroke(dl, nx, ny, 5.0f, 1.5f, p.warn);
            }
            else
            {
                drawCircleFill(dl, nx, ny, 3.8f, p.surface2);
                drawCircleStroke(dl, nx, ny, 3.8f, 1.0f, p.borderStrong);
            }
            if (play)
                drawCircleStroke(dl, nx, ny, 12.5f, 2.0f, p.playhead);
        }

        // Interactive Center Hub
        drawCircleFill(dl, kWheelCx, kWheelCy, kWheelHubR, p.surface2);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelHubR, v.enabled ? 2.0f : 1.5f,
                         v.enabled ? trackInk : p.borderStrong);
        char hub[24];
        if (v.cellName == "RANDOM")
            std::snprintf(hub, sizeof hub, "%d%%", 100 * v.liveHits / std::max(1, v.effectiveLength));
        else if (v.effectiveLength > n && v.part == 0)
            std::snprintf(hub, sizeof hub, "%d/%d", v.liveHits, v.effectiveLength);
        else
            std::snprintf(hub, sizeof hub, "%d/%d", std::popcount(v.partMasks[static_cast<std::size_t>(v.part & 3)]),
                          n);
        const auto hubStyle = fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label}, hub, 2 * kWheelHubR - 8);
        dl.text(kWheelCx, CapMid{kWheelCy - 7}, Align::Centre, hubStyle, v.enabled ? p.text1 : p.text3, hub);
        dl.text(kWheelCx, CapMid{kWheelCy + 14}, Align::Centre, TextStyleId::Caption, v.enabled ? trackInk : p.warn,
                v.enabled ? (! open.zularic           ? "HITS"
                             : v.cellName == "RANDOM" ? "ODDS"
                                                      : kPartLabels[v.part & 3])
                          : "OFF");

        if (! open.zularic)
        {
            buildAdjustments(dl, ctx, v);
            return;
        }
        // Zularic 4-Part Family Matrix (BODY / ECHO / GHOST / HALF)
        for (int pt = 0; pt < 4; ++pt)
        {
            const RectF r = partRowRect(pt);
            const bool sel = pt == (v.part & 3);
            draw::controlFace(dl, p, r, sel ? p.accentWeak : p.surface2, tk::radiusS, sel);
            if (sel)
                dl.fill({r.x, r.y + 4, 4, r.h - 8}, liveInk, 1);
            const std::uint32_t mask = v.partMasks[static_cast<std::size_t>(pt)];
            const int count = std::popcount(mask);
            dl.text(r.x + 14, CapMid {r.y + 16}, Align::Left, TextStyleId::Label, sel ? p.text1 : p.text2,
                    kPartLabels[pt]);
            char cnt[24];
            std::snprintf(cnt, sizeof cnt, "%d HIT%s", count, count == 1 ? "" : "S");
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::Caption, sel ? liveInk : p.text3,
                    cnt);

            // Mini pulse strip for this Zularic part
            const float sx0 = r.x + 12, sw = r.w - 24, sy = r.y + 32, sh = 18;
            const float cellPitch = sw / static_cast<float>(n);
            const float cellW = std::max(2.0f, cellPitch - (n > 20 ? 1.5f : 2.5f));
            for (int i = 0; i < n; ++i)
            {
                const bool on = ((mask >> i) & 1u) != 0;
                const bool beat = (i % 4) == 0;
                const RectF c {sx0 + cellPitch * static_cast<float>(i), sy, cellW, sh};
                if (on)
                    dl.fill(c, sel ? liveInk : theme::withOpacity(p.text2, 0.70f), 1.5f);
                else
                    dl.fill({c.x, c.y + sh * 0.35f, c.w, sh * 0.3f}, beat ? p.borderStrong : p.border, 1.0f);
                if (i == v.wheelPlayIndex)
                    dl.fill({c.x, c.y - 3, c.w, 2}, p.playhead);
            }
        }
    }

    void buildPatchBridge(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        const float y = 376.0f;
        const float alpha = v.enabled ? (0.25f + 0.75f * static_cast<float>(v.woggle) / 100.0f) : 0.20f;
        const std::uint32_t ink = theme::withOpacity(v.woggle > 0 ? p.mod : liveInk, alpha);
        // Line from Wogglebug (x=648) into Euclidean wheel (x=628)
        dl.fill({628, y - 1.5f, 20, 3}, ink);
        drawCircleFill(dl, 646, y, 4.0f, ink);
        // Tiny leftward arrow head at x=628
        dl.fill({628, y - 4, 3, 8}, ink, 1);
        dl.fill({631, y - 2.5f, 2, 5}, ink);
    }

    // WOGGLE's destinations as jacks: a cable from the scope lights each one patched, with what it carries now.
    void buildPatch(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        const bool patched[kJacks] = {v.toHits, v.toRotate, v.toSlide};
        const int moves[kJacks] = {v.hitDelta, v.rotDelta, v.liveSlide};
        const float alpha = v.enabled ? (0.35f + 0.65f * static_cast<float>(v.woggle) / 100.0f) : 0.20f;
        const std::uint32_t cable = theme::withOpacity(v.woggle > 0 ? p.mod : liveInk, alpha);
        for (int i = 0; i < kJacks; ++i)
        {
            const RectF r = jackRect(i);
            if (i == 0 && v.fixedRhythm())
            {
                dl.text(r.x + r.w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Label, p.text3,
                        "PRESET COUNT");
                continue;
            }
            const bool on = patched[i];
            draw::controlFace(dl, p, r, pressed_ == kPressedJack + i ? p.surface3 : (on ? p.accentWeak : p.surface2),
                              tk::radiusS, on);
            const float cy = r.y + r.h * 0.5f, jx = r.x + 20.0f;
            if (on)
            {
                dl.fill({kScope.right(), cy - 1.5f, jx - kScope.right(), 3}, cable);
                drawCircleFill(dl, jx, cy, 6.0f, liveInk);
            }
            drawCircleStroke(dl, jx, cy, 9.0f, 2.0f, on ? liveInk : p.borderStrong);
            const float room = r.right() - (r.x + 36) - (i < 2 ? 40.0f : 6.0f); // HITS, ROTATE keep room for the amount
            dl.text(r.x + 36, CapMid {cy}, Align::Left,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, kJackNames[i], room),
                    on ? p.text1 : p.text3, kJackNames[i]);
            if (on && i < 2)
            {
                char amount[12];
                std::snprintf(amount, sizeof amount, "%+d", moves[i]);
                dl.text(r.right() - 10, CapMid {cy}, Align::Right, TextStyleId::Caption,
                        moves[i] != 0 ? p.mod : p.text3, amount);
            }
        }
        // SLIDE lands on the grid or off it.
        draw::controlFace(dl, p, kSlideModeBtn, pressed_ == kPressedSlideMode ? p.surface3 : p.surface2, tk::radiusS);
        const auto mode = kSlideNames[v.slide == 1 ? 1 : 0];
        const auto modeStyle =
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, mode, kSlideModeBtn.w - 8);
        dl.text(kSlideModeBtn.x + kSlideModeBtn.w * 0.5f, CapMid {kSlideModeBtn.y + kSlideModeBtn.h * 0.5f},
                Align::Centre, modeStyle, v.toSlide ? p.text1 : p.text3, mode);
    }

    // GROOVE shows the range in the actual output row, after routing, conditions and probability.
    void buildGroove(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        const auto row = [&](int i, std::string_view text, std::uint32_t ink) {
            const auto r = jackRect(i);
            dl.text(r.x + jackRect(0).w * 0.5f, CapMid{r.y + r.h * 0.5f}, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, text, 160), ink, text);
        };
        if (! v.hasWoggle())
        {
            row(0, "TURN KNOB 5", p.accent);
            row(1, "Add accents", p.text1);
            row(2, "and timing", p.text1);
            return;
        }
        if (v.output.none() || v.frozen)
        {
            row(1, v.frozen ? "FROZEN" : "NO HITS", p.text2);
            return;
        }
        int low = 127, high = 0, early = 0, late = 0;
        for (std::size_t i = 0; i < v.stepVel.size(); ++i)
            if (v.output[i])
            {
                low = std::min<int>(low, v.stepVel[i]);
                high = std::max<int>(high, v.stepVel[i]);
                early = std::max<int>(early, -v.stepTiming[i]);
                late = std::max<int>(late, v.stepTiming[i]);
            }
        char text[32];
        std::snprintf(text, sizeof text, "VEL %d-%d", low, high);
        row(0, text, p.text1);
        std::snprintf(text, sizeof text, "EARLY %.1f%%", 100.0 * early / GenerateView::kDriftUnits);
        row(1, text, early ? p.mod : p.text3);
        std::snprintf(text, sizeof text, "LATE %.1f%%", 100.0 * late / GenerateView::kDriftUnits);
        row(2, text, late ? p.mod : p.text3);
    }

    void buildWoggleModule(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                           std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWogglePanel, tk::radiusM);

        dl.text(kWogglePanel.x + 16, CapMid{kHeaderMid}, Align::Left, TextStyleId::BodyStrong, p.text1, "WOGGLE");
        drawPillBar(dl, ctx, kWoggleMode, kWoggleModes, v.groove ? 1 : 0, false, p.accent);
        panelButton(dl, ctx, Woggle, true, v.hasWoggle());

        // Oscilloscope plot well
        dl.fill(kScope, p.bg, tk::radiusS);
        dl.stroke(kScope, p.border, 1, tk::radiusS);
        const float midY = kScope.y + kScope.h * 0.5f;
        const float ampY = (kScope.h - 64.0f) * 0.5f;
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY, p.borderStrong);
        const auto subGrid = theme::withOpacity(p.border, 0.45f);
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY - ampY * 0.5f, subGrid);
        draw::hline(dl, kScope.x + 4, kScope.right() - 4, midY + ampY * 0.5f, subGrid);

        constexpr int N = GenerateView::kTraceSamples;
        const float dx = (kScope.w - 16.0f) / static_cast<float>(N - 1);
        const float x0 = kScope.x + 8.0f;
        const auto rawInk = liveInk == p.accent ? p.text2 : p.accent;
        // The woggled trace at WOGGLE's depth; DRIFT's voltage gets its own trace, at DRIFT's.
        const float depthScale = std::clamp(static_cast<float>(v.woggle) / 100.0f, 0.0f, 1.0f);
        const auto yOf = [midY, ampY, depthScale](int val) noexcept {
            const float norm = std::clamp(static_cast<float>(val) / 1000.0f, -1.0f, 1.0f);
            return midY - norm * ampY * depthScale;
        };

        // Clock edge grid lines + top clock LEDs + burst ticks along bottom
        for (int i = 0; i < N; ++i)
        {
            const float x = x0 + dx * static_cast<float>(i);
            if (v.traceTick[static_cast<std::size_t>(i)] != 0)
            {
                draw::vline(dl, x, kScope.y + 12, kScope.bottom() - 14, subGrid);
                dl.fill({x - 2, kScope.y + 4, 4, 4}, theme::withOpacity(rawInk, 0.85f), 2);
            }
            if (v.traceBurst[static_cast<std::size_t>(i)] >= 2)
                dl.fill({x - 1.5f, kScope.bottom() - 12, 3, 9}, p.mod, 1);
        }

        // Rolls use the stepped source even at zero WOGGLE depth.
        const auto rawY = [midY, ampY](int val) { return midY - ampY * static_cast<float>(val) / 1000.0f; };
        const std::uint32_t stepInk = theme::withOpacity(rawInk, v.enabled ? 0.80f : 0.40f);
        for (int i = 0; i + 1 < N; ++i)
        {
            const float xa = x0 + dx * static_cast<float>(i);
            const float xb = x0 + dx * static_cast<float>(i + 1);
            const float ya = rawY(v.traceStepped[static_cast<std::size_t>(i)]);
            const float yb = rawY(v.traceStepped[static_cast<std::size_t>(i + 1)]);
            dl.fill({xa, ya - 0.75f, xb - xa + 1.0f, 1.5f}, stepInk);
            if (std::abs(yb - ya) > 0.5f)
                dl.fill({xb - 0.75f, std::min(ya, yb), 1.5f, std::abs(yb - ya)}, stepInk);
        }

        // Woggled / Slewed CV trace (track color + subtle wash)
        const std::uint32_t washInk = theme::withOpacity(liveInk, v.enabled ? 0.14f : 0.06f);
        for (int i = 0; i + 1 < N; ++i)
        {
            const float xa = x0 + dx * static_cast<float>(i);
            const float xb = x0 + dx * static_cast<float>(i + 1);
            const float ya = yOf(v.traceWoggled[static_cast<std::size_t>(i)]);
            const float yb = yOf(v.traceWoggled[static_cast<std::size_t>(i + 1)]);
            const float ym = (ya + yb) * 0.5f;
            dl.fill({xa, std::min(ym, midY), xb - xa, std::abs(midY - ym)}, washInk);
            drawLine(dl, xa, ya, xb, yb, 2.4f, liveInk);
        }

        // DRIFT's voltage, the one that times the steps (driftWave), at DRIFT's depth
        if (v.drift > 0)
        {
            const float driftScale = static_cast<float>(v.drift) / 100.0f;
            const std::uint32_t driftInk = theme::withOpacity(p.text1, v.enabled ? 0.85f : 0.40f);
            for (int i = 0; i + 1 < N; ++i)
            {
                const float xa = x0 + dx * static_cast<float>(i);
                const float xb = x0 + dx * static_cast<float>(i + 1);
                const auto yOfDrift = [&](int at) {
                    const auto val = static_cast<float>(v.traceDrift[static_cast<std::size_t>(at)]);
                    return midY - ampY * driftScale * val / 1000.0f;
                };
                const float ya = yOfDrift(i), yb = yOfDrift(i + 1);
                drawLine(dl, xa, ya, xb, yb, 1.6f, driftInk);
            }
        }

        // Live playhead cursor on scope
        if (v.tracePlayX >= 0.0f)
        {
            const float px = x0 + (kScope.w - 16.0f) * std::clamp(v.tracePlayX, 0.0f, 1.0f);
            const float py = v.input == 1 ? rawY(v.liveStepped) : yOf(v.liveWoggled);
            dl.fill({px - 0.5f, kScope.y + 4, 1.5f, kScope.h - 8}, theme::withOpacity(p.playhead, 0.65f));
            drawCircleFill(dl, px, py, 5.0f, p.playhead);
        }

        // Scope legend with color swatches. The trace patched as INPUT is underlined.
        const bool stepped = v.input == 1;
        dl.fill({kScope.x + 10, kScope.y + 18, 6, 6}, rawInk, 3);
        dl.text(kScope.x + 22, CapMid{kScope.y + 21}, Align::Left, TextStyleId::Caption, rawInk, "STEPPED");
        dl.fill({kScope.x + 102, kScope.y + 18, 6, 6}, liveInk, 3);
        dl.text(kScope.x + 114, CapMid {kScope.y + 21}, Align::Left, TextStyleId::Caption, liveInk, "WOGGLED");
        dl.fill({kScope.x + (stepped ? 10.0f : 102.0f), kScope.y + 30, 76, 2}, stepped ? rawInk : liveInk, 1);
        if (v.drift > 0)
        {
            dl.fill({kScope.x + 202, kScope.y + 18, 6, 6}, p.text1, 3);
            dl.text(kScope.x + 214, CapMid {kScope.y + 21}, Align::Left, TextStyleId::Caption, p.text1, "DRIFT");
        }
        if (! v.groove && v.toSlide)
        {
            char text[24];
            slideText(text, sizeof text, "SLIDE ", v.liveSlide, v.slide);
            dl.text(kScope.x + 10, CapMid{kScope.bottom() - 14}, Align::Left, TextStyleId::Caption, p.mod, text);
        }
        if (v.drift > 0)
        {
            char text[24];
            std::snprintf(text, sizeof text, "DRIFT %+.2f", static_cast<double>(v.liveDrift) / GenerateView::kDriftUnits);
            dl.text(kScope.x + 142, CapMid{kScope.bottom() - 14}, Align::Left, TextStyleId::Caption, p.text1, text);
        }
        char winLbl[20];
        if (v.traceWindowSteps >= base::kStepsPerBar && v.traceWindowSteps % base::kStepsPerBar == 0)
            std::snprintf(winLbl, sizeof winLbl, "%d BAR%s", v.traceWindowSteps / base::kStepsPerBar,
                          v.traceWindowSteps == base::kStepsPerBar ? "" : "S");
        else
            std::snprintf(winLbl, sizeof winLbl, "%d STEPS", v.traceWindowSteps);
        dl.text(kScope.right() - 10, CapMid {kScope.bottom() - 14}, Align::Right, TextStyleId::Caption, p.text3,
                winLbl);

        if (v.groove)
            buildGroove(dl, ctx, v);
        else
            buildPatch(dl, ctx, v, liveInk);

        // 4 Telemetry Tiles
        // Tile 0: WOGGLE depth and PATCH velocity
        {
            const RectF r = telemetryRect(0);
            draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
            dl.text(r.x + 10, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text2, "WOGGLE");
            char pct[24];
            std::snprintf(pct, sizeof pct, "%d%%", v.woggle);
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::ValueS,
                    v.woggle > 0 ? p.text1 : p.text3, pct);
            const RectF bar {r.x + 10, r.y + 36, r.w - 20, 10};
            dl.fill(bar, p.bg, 2);
            if (v.woggle > 0)
                dl.fill({bar.x, bar.y, bar.w * static_cast<float>(v.woggle) / 100.0f, bar.h}, liveInk, 2);
            char live[24];
            if (v.groove || v.woggle == 0)
                std::snprintf(live, sizeof live, "KNOB 5");
            else
                std::snprintf(live, sizeof live, "VEL %d", v.liveVelocity);
            dl.text(r.x + 10, CapMid {r.bottom() - 16}, Align::Left, TextStyleId::Caption,
                    v.woggle > 0 ? p.mod : p.text3, live);
        }
        // Tile 1: INPUT, tap to feed the destinations the woggled or the stepped trace. SMOOTH and DISTURB shape the
        // woggled one.
        {
            const RectF r = telemetryRect(1);
            draw::controlFace(dl, p, r, pressed_ == kPressedInput ? p.surface3 : p.surface2, tk::radiusS);
            dl.text(r.x + 10, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text2, "INPUT");
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::Caption, p.text3, "TAP");
            const auto name = kInputNames[stepped ? 1 : 0];
            dl.text(r.x + 10, CapMid {r.y + 44}, Align::Left,
                    fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Label}, name, r.w - 20),
                    stepped ? rawInk : liveInk, name);
            char shape[32];
            std::snprintf(shape, sizeof shape, "SM %d%%  DS %d%%", v.smooth, v.disturb);
            dl.text(r.x + 10, CapMid {r.bottom() - 16}, Align::Left, TextStyleId::Caption,
                    stepped ? p.text3 : p.text2, shape);
        }
        // Tile 2: tap for quarter turns, dial the exact amount on the strip.
        {
            const RectF r = telemetryRect(2);
            draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
            const float mid = r.x + r.w * 0.5f;
            dl.text(mid, CapMid{r.y + 16}, Align::Centre, TextStyleId::Caption, p.text2, "FUNKY ROLL");
            char pct[24];
            std::snprintf(pct, sizeof pct, "%d%%", v.burst);
            dl.text(mid, CapMid{r.y + 43}, Align::Centre, TextStyleId::ValueS, v.burst > 0 ? p.mod : p.text3, pct);
            char sub[24];
            if (v.legacyBurst)
                std::snprintf(sub, sizeof sub, "LEGACY");
            else if (v.burst == 0)
                std::snprintf(sub, sizeof sub, "TAP +25%%");
            else if (v.route == 1 || v.frozen)
                std::snprintf(sub, sizeof sub, "%s", v.frozen ? "FROZEN" : "GATE OFF");
            else
                std::snprintf(sub, sizeof sub, "%d ROLL%s", v.rollCount, v.rollCount == 1 ? "" : "S");
            dl.text(mid, CapMid{r.bottom() - 16}, Align::Centre, TextStyleId::Caption,
                    v.rollCount > 0 ? p.mod : p.text3, sub);
        }
        // Tile 3: SEED / CLOCK (tappable to cycle SEED)
        {
            const RectF r = telemetryRect(3);
            const RectF cr = clockRect();
            const RectF sr{r.x, r.y, r.w, cr.y - r.y - 2};
            draw::controlFace(dl, p, sr, pressed_ == kPressedSeed ? p.surface3 : p.surface2, tk::radiusS);
            draw::controlFace(dl, p, cr, pressed_ == kPressedClock ? p.surface3 : p.surface2, tk::radiusS);
            const CapMid mid{sr.y + sr.h * 0.5f};
            dl.text(sr.x + 10, mid, Align::Left, TextStyleId::Caption, p.text2, "SEED");
            char sd[24];
            if (v.seed == 0)
                std::snprintf(sd, sizeof sd, "LINK");
            else
                std::snprintf(sd, sizeof sd, "S%02d", v.seed);
            dl.text(sr.right() - 10, mid, Align::Right, TextStyleId::ValueS, v.seed == 0 ? trackInk : p.text1, sd);
            char clk[24];
            if (v.clock == 1)
                freeText(clk, sizeof clk, v.freeRate);
            else
                std::snprintf(clk, sizeof clk, "CLK %s", kRateNames[std::clamp(v.rate, 0, 5)]);
            dl.text(cr.x + cr.w * 0.5f, CapMid{cr.y + cr.h * 0.5f}, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, clk, cr.w - 12), p.text1, clk);
        }
    }

    void buildStepStrip(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t,
                        std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kStepPanel, tk::radiusM);

        const int bar = shownBar();
        const int first = bar * base::kStepsPerBar;
        const int bars = base::barCount(v.patternLength);

        // Left bar tag + legend
        draw::controlFace(dl, p, kBarTag, pressed_ == kPressedBar ? p.surface3 : p.surface2, tk::radiusS);
        char barTxt[32];
        if (bars > 1)
            std::snprintf(barTxt, sizeof barTxt, "BAR %d/%d", bar + 1, bars);
        else
            std::snprintf(barTxt, sizeof barTxt, "BAR 1");
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid {kBarTag.y + 14}, Align::Centre, TextStyleId::Caption, p.text1,
                barTxt);
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid {kBarTag.y + 34}, Align::Centre, TextStyleId::Caption, p.text3,
                "STORED");
        dl.text(kBarTag.x + kBarTag.w * 0.5f, CapMid{kBarTag.y + 52}, Align::Centre, TextStyleId::Caption, liveInk,
                v.outputLabel());

        // 16 step columns
        for (int i = 0; i < base::kStepsPerBar; ++i)
        {
            const int s = first + i;
            const auto su = static_cast<std::size_t>(std::clamp(s, 0, base::kStepsPerPattern - 1));
            const RectF r = stepCellRect(i);
            const bool inside = v.editable(s);
            const bool st = inside && v.stored[su];
            const bool out = inside && v.output[su];
            const bool gated = inside && v.gated[su];
            const int vel = inside ? v.stepVel[su] : 0;
            const int burst = inside ? v.stepBurst[su] : 0;
            const bool playing = v.playStep > 0 && v.playStep - 1 == s;
            const bool beat = (i % 4) == 0;

            if (! inside)
            {
                char label[8];
                std::snprintf(label, sizeof label, "%d", i + 1);
                dl.text(r.x + r.w * 0.5f, CapMid{r.y + 32}, Align::Centre, TextStyleId::Caption,
                        theme::withOpacity(p.text3, 0.50f), label);
                continue;
            }
            dl.fill(r, p.bg, tk::radiusXs);
            if (playing)
                dl.stroke(r, p.playhead, 2.0f, tk::radiusXs);
            else
                dl.stroke(r, beat ? p.borderStrong : p.border, 1.0f, tk::radiusXs);

            const auto bit = 1 << ((s - v.loopStart) % base::kStepsPerBar);
            if (perform_ && ((v.pins | v.rests) & bit))
                dl.fill({r.x + 4, r.y + 1, r.w - 8, 4}, (v.pins & bit) ? p.accent : p.warn, 2);
            // Step number + burst badge
            char num[8];
            std::snprintf(num, sizeof num, "%d", i + 1);
            dl.text(r.x + 6, CapMid{r.y + 11}, Align::Left, TextStyleId::Caption, beat ? p.text1 : p.text3, num);
            if (burst >= 2)
            {
                char bx[8];
                std::snprintf(bx, sizeof bx, "\xC3\x97%d", burst);
                dl.text(r.right() - 5, CapMid {r.y + 11}, Align::Right, TextStyleId::Caption, p.mod, bx);
            }

            // Middle slot: STORED pattern trigger
            const RectF stBox {r.x + 5, r.y + 22, r.w - 10, 14};
            dl.fill(stBox, st && ! v.param[su] ? p.text2 : p.surface2, 2);
            if (v.param[su])
            {
                dl.stroke(stBox, p.text2, 1.0f, 2);
                drawCircleFill(dl, r.x + r.w * 0.5f, stBox.y + 7, 3, p.text2);
            }
            if (v.added[su] || gated)
            {
                // Keep both digits of the step number and the full repeat count clear.
                const float x = r.x + (v.param[su] ? 16.0f : r.w * 0.5f);
                const float y = stBox.y + stBox.h * 0.5f;
                if (gated && ! v.param[su])
                    dl.fill({x - 8, y - 5, 16, 10}, p.bg, 2);
                dl.fill({x - 5, y - 1, 10, 2}, gated ? p.warn : p.accent);
                if (! gated)
                    dl.fill({x - 1, y - 5, 2, 10}, p.accent);
            }

            // Bottom slot: ROUTED OUTPUT hit (velocity-scaled height)
            const RectF outBox {r.x + 5, r.y + 40, r.w - 10, 18};
            dl.fill(outBox, p.surface2, 2);
            if (out)
            {
                const float frac = 0.15f + 0.85f * static_cast<float>(vel) / 127.0f;
                const float fh = outBox.h * frac;
                dl.fill({outBox.x, outBox.bottom() - fh, outBox.w, fh}, liveInk, 2);
                if (v.groove && v.stepTiming[su] != 0)
                {
                    // Centre is on time. A white tick shows the direction and size of the generator's timing.
                    const float mid = outBox.x + outBox.w * 0.5f;
                    const float shift = static_cast<float>(v.stepTiming[su]) / GenerateView::kDriftUnits;
                    const float dx = std::clamp(shift * outBox.w * 3.0f, -23.0f, 23.0f);
                    dl.fill({mid - 1, outBox.y + 3, 2, 12}, p.bg, 1);
                    dl.fill({mid + dx - 2, outBox.y + 3, 4, 12}, p.text1, 1);
                }
                if (burst >= 2)
                    dl.fill({outBox.x, outBox.y, outBox.w, 3}, p.mod, 1);
            }
            else if (gated)
            {
                dl.stroke(outBox, p.warn, 1.5f, 2);
                draw::hline(dl, outBox.x + 8, outBox.right() - 8, outBox.y + outBox.h * 0.5f, p.warn);
            }
        }
    }

    void rotateWheel(float x, float y, int current)
    {
        const float dx = x - kWheelCx, dy = y - kWheelCy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= kWheelHubR + 4.0f || dist > kWheelOuterR + 18.0f)
            return;
        float angle = std::atan2(dy, dx) + kHalfPi;
        if (angle < 0.0f)
            angle += kTwoPi;
        const int step = static_cast<int>(std::lround(angle / kTwoPi * static_cast<float>(dragSteps_))) % dragSteps_;
        if (step != current)
            setParam("seq.gen.rotate", static_cast<float>(step));
    }

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp || e.value == touch::kDown)
        {
            if (! latch_ && (gesture_ || ribbon_))
                stopGesture();
            drag_ = -1;
        }
        if (e.value == touch::kDrag && drag_ >= 0)
        {
            dragPerformance(x, y);
            return true;
        }
        if (e.value == touch::kDrag && dragSteps_ != 0)
        {
            const auto v = currentControls();
            if (dragScope_ != host_->state().patternTrackScope() || dragProject_ != v.projectGeneration)
                dragSteps_ = 0;
            else
                rotateWheel(x, y, v.rotate);
            return true;
        }
        if (e.value == touch::kUp || e.value == touch::kDown)
        {
            dragSteps_ = 0;
            pressed_ = -1;
        }
        if (e.value == touch::kUp)
            return true;
        if (e.value != touch::kDown)
            return false;

        // Top bar
        if (perform_ && contains(catchButton, x, y))
        {
            stopGesture();
            open_.kit = open_.browse = false;
            bank_ = (host_->state().selectedTrack - 1) / 8;
            sendLive(3, 0);
            return true;
        }
        if (perform_ && contains(fillButton, x, y))
        {
            sendLive(2, 0);
            return true;
        }
        if (perform_ && contains(kRouteSeg, x, y))
            return true;
        if (perform_ && currentControls().performance == 3 && (contains(kActiveBtn, x, y) || contains(kWriteBtn, x, y)))
            return true;
        if (contains(kActiveBtn, x, y))
        {
            pressed_ = Active;
            focus_ = Active;
            setParam("seq.gen.on", currentControls().enabled ? 0.0f : 1.0f);
            return true;
        }
        if (const int seg = segmentAt(kRouteSeg, 3, x, y); seg >= 0)
        {
            focus_ = Route;
            setParam("seq.gen.route", static_cast<float>(seg));
            return true;
        }
        if (contains(kWriteBtn, x, y))
        {
            const auto values = currentControls();
            if (! values.enabled || (perform_ && (values.performance || gesture_ || ribbon_)))
                return true;
            pressed_ = Write;
            focus_ = Write;
            writeSteps(values);
            return true;
        }
        if (const int seg = segmentAt(kModeSeg, 2, x, y); seg >= 0)
        {
            focus_ = Step;
            if (seg == 0)
                host_->open("track.sequence");
            else
            {
                cancelInlineEdit();
                if (currentControls().performance == 3)
                    sendLive(3, 0);
                perform_ = ! perform_;
                page_ = 0;
                listening_ = open_.kit = open_.browse = false;
            }
            return true;
        }

        const auto v = currentControls();
        const auto open = panels(v);
        if (perform_ && ! open_.kit && ! open.browse && touchPerformance(v, x, y))
            return true;
        if (perform_ && (open_.kit || open.browse) && contains(kZularicButton, x, y))
        {
            open_.kit = open_.browse = false;
            return touchPerformance(v, x, y);
        }
        if (perform_ && (open_.kit || open.browse) && y >= kBarTag.y)
            return touchPerformance(v, x, y);
        if (contains(kKitButton, x, y))
        {
            open_.kit = ! open_.kit;
            open_.browse = false;
            return true;
        }
        if ((open_.kit || (v.kit && ! v.kitCell && ! open.woggle && ! open.browse && ! perform_)) &&
            contains(kWogglePanel, x, y))
        {
            if (contains(kWoggleButton, x, y))
            {
                if (open_.kit)
                    open_.kit = false;
                else
                    togglePanel(Woggle, v);
                return true;
            }
            if (contains(kLinkKit, x, y) || contains(kUnlinkKit, x, y))
            {
                host_->command({"seq.gen.linkKit", host_->state().selectedTrack - 1,
                                contains(kLinkKit, x, y) ? 1 : 0, 0});
                return true;
            }
            if (const auto* roles = params::find("seq.gen.kit"))
                for (int i = 0; i < static_cast<int>(roles->enumLabels.size()); ++i)
                    if (contains(kitChoice(i), x, y))
                    {
                        setParam("seq.gen.kit", static_cast<float>(i));
                        open_.kit = false;
                        return true;
                    }
            return true;
        }
        if (! open.zularic && ! open.woggle)
        {
            for (int i = 0; i < 2; ++i)
                if (contains(addCard(i), x, y))
                {
                    togglePanel(i == 0 ? Zularic : Woggle, v);
                    return true;
                }
        }
        else if (contains(kZularicButton, x, y) || contains(kWoggleButton, x, y))
        {
            togglePanel(contains(kZularicButton, x, y) ? Zularic : Woggle, v);
            return true;
        }

        if (open.zularic && (open.woggle || perform_ || v.kit) && contains(kLibraryButton, x, y))
        {
            open_.kit = false;
            open_.browse = ! open_.browse;
            return true;
        }
        if (open.browse && contains(kWoggleButton, x, y))
        {
            open_.browse = false;
            return true;
        }
        if (v.kit && ! open.woggle && contains(sourceSwitch, x, y))
        {
            setParam("seq.gen.kitCell", 0);
            open_.browse = false;
            return true;
        }
        if (! open.zularic)
        {
            for (int row = 0; row < 3; ++row)
                for (int side = 0; side < 2; ++side)
                    if (contains(adjustButton(row, side), x, y))
                    {
                        const auto key = kAdjustKeys[row];
                        if (const auto* spec = host_->values().spec(key))
                        {
                            const auto value = host_->values().get(key, host_->state().trackScope());
                            const float next = spec->step(value, side == 0 ? -1 : 1, false);
                            if (next != value)
                                setParam(key, next);
                        }
                        return true;
                    }
        }
        else if (! open.woggle)
        {
            if (const auto* spec = params::find("seq.gen.cell"))
                for (int i = 0; i < static_cast<int>(spec->enumLabels.size()); ++i)
                    if (contains(rhythmButton(i), x, y))
                    {
                        if (v.kit)
                            editGen(host_->state().selectedTrack, 0, i);
                        else
                            setParam("seq.gen.cell", static_cast<float>(i));
                        open_.browse = false;
                        return true;
                    }
        }

        // The arrows and knob 1 operate the same CELL parameter.
        const bool prev = contains(kPrevArrow, x, y);
        if (open.zularic && (prev || contains(kNextArrow, x, y)))
        {
            const auto key = v.kit && ! v.kitCell && ! perform_ ? "seq.gen.kit" : "seq.gen.cell";
            const auto* spec = params::find(key);
            if (spec == nullptr || spec->enumLabels.empty())
                return false;
            pressed_ = prev ? kPrevCell : kNextCell;
            const int count = static_cast<int>(spec->enumLabels.size());
            const int cell =
                static_cast<int>(std::lround(trackParam(*host_, key, host_->state().selectedTrack, 0)));
            const int next = (cell + (prev ? count - 1 : 1)) % count;
            if (perform_ && v.kit)
                editGen(host_->state().selectedTrack, 0, v.kitCell ? next : prev ? count - 1 : 0);
            else
                setParam(key, static_cast<float>(next));
            return true;
        }

        // Only a touch that starts on the ring owns rotation. Keep its scale for the whole gesture.
        const float dx = x - kWheelCx, dy = y - kWheelCy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= kWheelHubR + 4.0f)
        {
            setParam("seq.gen.on", v.enabled ? 0.0f : 1.0f);
            return true;
        }
        if (dist <= kWheelOuterR + 18.0f && contains(kWheelPanel, x, y))
        {
            const int steps = v.effectiveLength > GenerateView::kMaxWheelSteps ? currentView().wheelSteps
                                                                             : v.effectiveLength;
            dragSteps_ = std::clamp(steps, 1, GenerateView::kMaxWheelSteps);
            dragScope_ = host_->state().patternTrackScope();
            dragProject_ = v.projectGeneration;
            rotateWheel(x, y, v.rotate);
            return true;
        }

        // Zularic 4-part matrix rows
        for (int pt = 0; pt < 4; ++pt)
            if (open.zularic && contains(partRowRect(pt), x, y))
            {
                setParam("seq.gen.part", static_cast<float>(pt));
                return true;
            }

        if (open.woggle && contains(telemetryRect(2), x, y))
        {
            open_.woggle = true;
            setParam("seq.gen.roll", static_cast<float>((v.burst / 25 + 1) % 5 * 25));
            return true;
        }
        // Tile 3's lower line switches the woggle's clock: SYNC (RATE) <-> FREE (FREE RATE)
        if (open.woggle && contains(clockRect(), x, y))
        {
            pressed_ = kPressedClock;
            setParam("seq.gen.clock", v.clock == 1 ? 0.0f : 1.0f);
            return true;
        }
        // Wogglebug SEED tile tap cycles LINK -> 1..16 -> LINK
        if (open.woggle && contains(telemetryRect(3), x, y))
        {
            pressed_ = kPressedSeed;
            setParam("seq.gen.seed", static_cast<float>((v.seed + 1) % 17));
            return true;
        }
        // WOGGLE's patch: a jack toggles its destination, the switch beside SLIDE its GRID / FREE, tile 1 the INPUT.
        if (open.woggle)
        {
            if (const int mode = segmentAt(kWoggleMode, 2, x, y); mode >= 0)
            {
                if ((mode == 1) != v.groove)
                {
                    if (v.fixed && ! mode)
                        editGen(host_->state().selectedTrack, 1, 2);
                    else
                        setParam("seq.gen.groove", static_cast<float>(mode));
                }
                return true;
            }
            const bool patched[kJacks] = {v.toHits, v.toRotate, v.toSlide};
            for (int i = 0; i < kJacks; ++i)
                if (! v.groove && (i != 0 || ! v.fixedRhythm()) && contains(jackRect(i), x, y))
                {
                    pressed_ = kPressedJack + i;
                    setParam(kJackKeys[i], patched[i] ? 0.0f : 1.0f);
                    return true;
                }
            if (! v.groove && contains(kSlideModeBtn, x, y))
            {
                pressed_ = kPressedSlideMode;
                setParam("seq.gen.slide", v.slide == 1 ? 0.0f : 1.0f);
                return true;
            }
            if (contains(telemetryRect(1), x, y))
            {
                pressed_ = kPressedInput;
                setParam("seq.gen.input", v.input == 1 ? 0.0f : 1.0f);
                return true;
            }
        }

        // Bottom strip: BAR tag cycles bars
        if (contains(kBarTag, x, y))
        {
            pressed_ = kPressedBar;
            const int bars = base::barCount(v.patternLength);
            host_->state().bars.setCount(bars);
            if (bars > 1)
                host_->state().bars.select((shownBar() + 1) % bars);
            return true;
        }

        // Bottom strip: tap only steps in the played loop to toggle stored trigger
        const int first = shownBar() * base::kStepsPerBar;
        for (int i = 0; i < base::kStepsPerBar; ++i)
            if (contains(stepCellRect(i), x, y))
            {
                const int s = first + i;
                if (v.editable(s))
                    host_->command({"seq.toggleStep", host_->state().selectedTrack - 1, s, 0});
                return true;
            }

        return false;
    }

    static constexpr RectF pages{648, 218, 616, 52}, modes{648, 278, 616, 52};
    static constexpr RectF pad{654, 340, 604, 194}, sourceSwitch{658, 220, 232, 48};
    static constexpr RectF catchButton{208, 152, 160, 56}, fillButton{374, 152, 110, 56};
    static constexpr RectF pageRow(int i) { return {652, 336 + 52.0f * static_cast<float>(i), 608, 48}; }
    static constexpr RectF kitRow(int i) { return {18, 275 + 45.0f * static_cast<float>(i), 1244, 43}; }
    static constexpr std::string_view pageNames[] = {"PART", "KIT", "PHRASE", "PATCH", "JAM"};
    static constexpr std::string_view modeNames[] = {"FIXED", "REACT", "EVOLVE"};
    static constexpr std::string_view shapeNames[] = {"BODY", "ANSWER", "BREAK", "FILL"};
    static constexpr std::string_view relations[] = {"AUTO", "WITH", "ANSWER", "AVOID"};
    static constexpr std::string_view jams[] = {"STRIP BACK", "LAY BACK", "TRADE HITS", "TURNAROUND"};
    static constexpr std::string_view depthKeys[] = {"seq.gen.hitDepth", "seq.gen.turnDepth", "seq.gen.slideDepth",
                                                     "seq.gen.accentDepth"};
    static constexpr std::string_view depthNames[] = {"HITS", "ROTATE", "SLIDE", "ACCENT"};
    bool perform_ = false, listening_ = false, latch_ = false;
    int page_ = 0, bank_ = 0, phraseBar_ = 3, gesture_ = 0, ribbon_ = 0;
    static constexpr int kRollStrip = 6;
    int drag_ = -1;

    bool sendLive(int action, int value) { return host_ && host_->command({"seq.gen.perform", action, value, 0}); }
    void stopGesture()
    {
        if (gesture_ && sendLive(0, 0))
            gesture_ = 0;
        if (ribbon_ && sendLive(1, 0))
            ribbon_ = 0;
    }
    void cancelInlineEdit() override
    {
        drag_ = -1;
        dragSteps_ = 0;
        stopGesture();
    }
    bool mayLeave(std::string_view) override
    {
        cancelInlineEdit();
        if (host_ && currentControls().performance == 3)
            sendLive(3, 0);
        return true;
    }
    void editGen(int track, int action, int value) { host_->command({"seq.gen.edit", track - 1, action, value}); }
    void showKitRows(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto* view = host_->viewAs<GenerateKitView>("generate.kit");
        constexpr std::string_view banks[] = {"1 - 8", "9 - 16"};
        drawPillBar(dl, ctx, {20, 218, 210, 52}, banks, bank_, false, p.accent);
        dl.text(250, CapMid{244}, Align::Left, TextStyleId::Label, p.text1,
                view && view->played ? "LAST BAR  /  MUTE + CHANCE" : "SOURCE  /  MUTE + CHANCE");
        if (! view)
            return;
        for (int r = 0; r < 8; ++r)
        {
            const auto row = kitRow(r);
            const auto i = static_cast<std::size_t>(bank_ * 8 + r);
            const int t = static_cast<int>(i) + 1;
            const auto ink = padInk(*host_, t);
            const bool chosen = host_->state().selectedTrack == t;
            dl.fill(row, chosen ? p.surface3 : p.surface1, 4);
            Button::draw(dl, ctx, {20, row.y, 72, row.h},
                         {view->muted[i] ? "OFF" : "M", view->muted[i] ? ButtonStyle::Primary : ButtonStyle::Plain});
            char text[40];
            const auto name = view->names[i];
            std::snprintf(text, sizeof text, "%02d %.*s", t, static_cast<int>(name.size()), name.data());
            dl.text(100, CapMid{row.y + 21}, Align::Left, TextStyleId::Label, ink, text);
            dl.text(282, CapMid{row.y + 21}, Align::Centre, TextStyleId::Caption, p.text2,
                    view->enabled[i] ? "GEN" : "STEP");
            for (int s = 0; s < base::kStepsPerBar; ++s)
            {
                const float x = 320 + 51.0f * static_cast<float>(s);
                const bool hit = (view->notes[i] & (1u << s)) != 0;
                dl.fill({x, row.y + 4, 47, 35}, hit ? ink : s % 4 == 0 ? p.surface3 : p.bg, 3);
                if (view->rolls[i] & (1u << s))
                    dl.fill({x + 5, row.y + 29, 37, 6}, p.bg, 2);
            }
            std::snprintf(text, sizeof text, "%d%%", view->chance[i]);
            dl.fill({1140, row.y + 36, 1.16f * static_cast<float>(view->chance[i]), 4}, ink);
            dl.text(1198, CapMid{row.y + 18}, Align::Centre, TextStyleId::Label, p.text1, text);
        }
    }
    void performancePanel(DrawList& dl, const UiContext& ctx, const GenerateView& v) const
    {
        const auto& p = ctx.palette;
        if (v.performance == 3)
            dl.text(950, CapMid{244}, Align::Centre, TextStyleId::Label, p.accent, "HELD  /  MUTES LIVE");
        else
            drawPillBar(dl, ctx, pages, pageNames, page_, false, p.accent);
        if (page_ == 1 || v.performance == 3)
        {
            showKitRows(dl, ctx);
            return;
        }
        drawPillBar(dl, ctx, modes, modeNames, v.fixed ? 0 : v.groove ? 1 : 2, false, v.groove ? p.accent : p.warn);
        const auto bar = [&](int i, std::string_view label, int value, bool active = true)
        {
            const auto r = pageRow(i);
            dl.fill(r, p.surface1, 4);
            if (value > 0)
                dl.fill({r.x + 168, r.y + 7, static_cast<float>(value) * 3.45f, 34}, active ? p.accent : p.surface3, 3);
            dl.text(r.x + 12, CapMid{r.y + 24}, Align::Left, TextStyleId::Label, active ? p.text1 : p.text2, label);
            char text[12];
            std::snprintf(text, sizeof text, "%d%%", value);
            dl.text(1246, CapMid{r.y + 24}, Align::Right, TextStyleId::Label, p.text1, text);
        };
        if (page_ == 0 && ! listening_)
        {
            dl.fill(pad, p.bg, 6);
            for (int i = 1; i < 8; ++i)
                draw::vline(dl, pad.x + pad.w * static_cast<float>(i) / 8, pad.y, pad.bottom(),
                            i == 4 ? p.borderStrong : p.border);
            for (int i = 1; i < 4; ++i)
                draw::hline(dl, pad.x, pad.right(), pad.y + pad.h * static_cast<float>(i) / 4, p.border);
            const float x = pad.x + 10 + (pad.w - 20) * static_cast<float>(v.pocket + 24) / 48;
            const float y = pad.y + 10 + (pad.h - 20) * static_cast<float>(100 - v.activity) / 100;
            draw::vline(dl, x, pad.y, pad.bottom(), p.accent);
            draw::hline(dl, pad.x, pad.right(), y, p.accent);
            dl.fill({x - 9, y - 9, 18, 18}, p.accent, 9);
            char text[64];
            std::snprintf(text, sizeof text, "ACTIVITY %d%%    /    POCKET %+d ms", v.activity, v.pocket);
            dl.text(956, CapMid{364}, Align::Centre, TextStyleId::Label, p.text1, text);
            dl.text(668, CapMid{510}, Align::Left, TextStyleId::Label, p.text2, "PUSH");
            dl.text(1244, CapMid{510}, Align::Right, TextStyleId::Label, p.text2, "LATE");
            dl.text(956, CapMid{510}, Align::Centre, TextStyleId::Caption, p.text2, "TAP STEP  /  PIN, REST, AUTO");
        }
        else if (page_ == 0)
        {
            for (int i = 0; i < base::kTracks; ++i)
            {
                const auto r = pageRow(i / 8);
                char number[8];
                std::snprintf(number, sizeof number, "%02d", i + 1);
                Button::draw(dl, ctx, {r.x + static_cast<float>(i % 8) * 76, r.y, 72, r.h},
                             {number, v.listen == i + 1 ? ButtonStyle::Primary : ButtonStyle::Plain});
            }
            drawPillBar(dl, ctx, pageRow(2), relations, v.relation, false, p.accent);
            if (v.listen)
            {
                const auto r = pageRow(3);
                Button::draw(dl, ctx, {r.x, r.y, 155, r.h},
                             {trackFlag(*host_, "track.mute", v.listen) ? "UNMUTE" : "MUTE", ButtonStyle::Plain});
                const float chance = trackParam(*host_, "seq.probability", v.listen, 100);
                dl.fill({r.x + 168, r.y, chance * 4.4f, r.h}, p.surface3, 4);
                char text[32];
                std::snprintf(text, sizeof text, "T%02d  CHANCE  %d%%", v.listen, static_cast<int>(chance));
                dl.text(1040, CapMid{r.y + 24}, Align::Centre, TextStyleId::Label, p.text1, text);
            }
            else
                dl.text(956, CapMid{516}, Align::Centre, TextStyleId::Label, p.text2, "CHOOSE A PROGRAMMED TRACK");
        }
        else if (page_ == 2)
        {
            for (int i = 0; i < 4; ++i)
            {
                const float x = 652 + 152.0f * static_cast<float>(i);
                const auto label = shapeNames[(v.phrase >> (2 * i)) & 3];
                Button::draw(dl, ctx, {x, 338, 148, 76},
                             {label, i == phraseBar_ ? ButtonStyle::Primary : ButtonStyle::Plain});
                if (! v.groove && v.currentBar == i)
                    dl.fill({x, 414, 148, 5}, p.warn);
            }
            drawPillBar(dl, ctx, pageRow(2), shapeNames, (v.phrase >> (2 * phraseBar_)) & 3, false, p.accent);
            bar(3, "BALANCE", v.balance);
        }
        else if (page_ == 3)
        {
            const int values[] = {v.hitDepth, v.turnDepth, v.slideDepth, v.accentDepth};
            const bool enabled[] = {v.toHits, v.toRotate, v.toSlide, true};
            for (int i = 0; i < 4; ++i)
                bar(i, depthNames[i], values[i], i == 3 || (enabled[i] && ! v.groove));
        }
        else
        {
            constexpr std::string_view holds[] = {"HOLD", "LATCH"};
            drawPillBar(dl, ctx, pageRow(0), holds, latch_ ? 1 : 0, false, p.accent);
            for (int i = 0; i < 4; ++i)
            {
                const auto row = pageRow(1 + i / 2);
                Button::draw(dl, ctx, {row.x + 304.0f * static_cast<float>(i % 2), row.y, 300, row.h},
                             {jams[i], gesture_ == i + 1 ? ButtonStyle::Primary : ButtonStyle::Plain});
            }
            bar(3, "ROLL", ribbon_);
        }
    }
    void dragPerformance(float x, float y)
    {
        if (dragScope_ != host_->state().patternTrackScope() || dragProject_ != currentControls().projectGeneration)
        {
            cancelInlineEdit();
            return;
        }
        const auto percent = [](float f) { return std::round(std::clamp(f, 0.0f, 1.0f) * 100); };
        const float value = percent((x - 820) / 345);
        if (drag_ == 0)
        {
            setParam("seq.gen.pocket", std::round(std::clamp((x - pad.x - 10) / (pad.w - 20), 0.0f, 1.0f) * 48 - 24));
            setParam("seq.gen.activity", percent((pad.bottom() - 10 - y) / (pad.h - 20)));
        }
        else if (drag_ >= 1 && drag_ <= 4)
            setParam(depthKeys[drag_ - 1], value);
        else if (drag_ == 5)
            setParam("seq.gen.balance", value);
        else if (drag_ == kRollStrip)
        {
            const int next = static_cast<int>(value);
            if (next != ribbon_ && sendLive(1, next))
                ribbon_ = next;
        }
        else if (drag_ == 7)
        {
            const int lead = currentControls().listen;
            if (lead)
                setTrackParam(*host_, "seq.probability", lead, percent((x - 820) / 440));
        }
        else if (drag_ >= 8 && drag_ < 24)
            setTrackParam(*host_, "seq.probability", drag_ - 7, percent((x - 1140) / 116));
    }

    bool touchPerformance(const GenerateControls& v, float x, float y)
    {
        const int track = host_->state().selectedTrack;
        const auto start = [&](int which)
        {
            drag_ = which;
            dragScope_ = host_->state().patternTrackScope();
            dragProject_ = v.projectGeneration;
            dragPerformance(x, y);
        };
        if (const int page = segmentAt(pages, 5, x, y); page >= 0 && v.performance != 3)
        {
            stopGesture();
            page_ = page;
            listening_ = false;
            if (page == 1)
                bank_ = (track - 1) / 8;
            return true;
        }
        if (page_ == 1 || v.performance == 3)
        {
            const int bank = segmentAt({20, 218, 210, 52}, 2, x, y);
            if (bank >= 0)
                bank_ = bank;
            for (int r = 0; r < 8; ++r)
            {
                if (! contains(kitRow(r), x, y))
                    continue;
                const int t = bank_ * 8 + r + 1;
                if (x < 96)
                    setTrackParam(*host_, "track.mute", t, trackFlag(*host_, "track.mute", t) ? 0.0f : 1.0f);
                else if (x < 320)
                    host_->selectTrack(t);
                else if (v.performance == 3)
                    return true;
                else if (x >= 1140)
                    start(7 + t);
                else if (x < 1136)
                {
                    const int step = static_cast<int>((x - 320) / 51);
                    if (trackFlag(*host_, "seq.gen.on", t))
                        editGen(t, 2, step);
                    else
                        host_->command({"seq.toggleStep", t - 1, step, 0});
                }
                break;
            }
            return true;
        }
        if (const int mode = segmentAt(modes, 3, x, y); mode >= 0)
        {
            editGen(track, 1, mode);
            return true;
        }
        if (contains(kZularicButton, x, y))
        {
            stopGesture();
            listening_ = page_ != 0 || ! listening_;
            page_ = 0;
            return true;
        }
        if (contains(kWogglePanel, x, y))
        {
            const int row = std::clamp(static_cast<int>((y - 336) / 52), 0, 3);
            const auto rect = pageRow(row);
            if (page_ == 0 && ! listening_ && contains(pad, x, y))
                start(0);
            else if (page_ == 0 && listening_ && contains(rect, x, y))
            {
                if (row < 2)
                {
                    const int lead = 1 + row * 8 + segmentAt(rect, 8, x, y);
                    if (lead != track)
                        setParam("seq.gen.listen", static_cast<float>(lead));
                }
                else if (row == 2)
                {
                    const int mode = segmentAt(rect, 4, x, y);
                    if (mode && (! v.listen || trackFlag(*host_, "seq.gen.on", v.listen)))
                        host_->showToast("Choose a track playing steps");
                    else
                    {
                        setParam("seq.gen.relation", static_cast<float>(mode));
                        if (mode && v.fixed)
                            editGen(track, 1, 1);
                    }
                }
                else if (v.listen && x < 810)
                    setTrackParam(*host_, "track.mute", v.listen,
                                  trackFlag(*host_, "track.mute", v.listen) ? 0.0f : 1.0f);
                else if (v.listen)
                    start(7);
            }
            else if (page_ == 2 && x >= 652 && x < 1260)
            {
                const int i = static_cast<int>((x - 652) / 152);
                if (y >= 338 && y < 416)
                    phraseBar_ = i;
                else if (row == 2 && contains(rect, x, y))
                    editGen(track, 3, (v.phrase & ~(3 << (2 * phraseBar_))) | (i << (2 * phraseBar_)));
                else if (row == 3 && contains(rect, x, y))
                    start(5);
            }
            else if (page_ == 3 && contains(rect, x, y))
            {
                if (row < 3 && x < 816)
                {
                    const bool on[] = {v.toHits, v.toRotate, v.toSlide};
                    setParam(kJackKeys[row], on[row] ? 0.0f : 1.0f);
                }
                else
                    start(row + 1);
            }
            else if (page_ == 4 && contains(rect, x, y))
            {
                if (! row)
                {
                    stopGesture();
                    latch_ = x >= 956;
                }
                else if (row == 3)
                    start(kRollStrip);
                else
                {
                    const int id = 1 + (row - 1) * 2 + (x >= 956 ? 1 : 0);
                    const int next = gesture_ == id && latch_ ? 0 : id;
                    if (sendLive(0, next))
                        gesture_ = next;
                }
            }
            return true;
        }
        for (int i = 0; i < base::kStepsPerBar; ++i)
            if (contains(stepCellRect(i), x, y))
            {
                const int step = shownBar() * 16 + i;
                if (v.editable(step))
                    editGen(track, 2, (step - v.loopStart) % 16);
                return true;
            }
        return false;
    }

    ScreenHost* host_;
    struct Direction
    {
        float x, y;
    };
    mutable std::array<Direction, GenerateView::kMaxWheelSteps> directions_{};
    mutable int wheelSize_ = 0;
    mutable int drawnBar_ = 0;
    mutable bool drawnPlaying_ = false;
    int dragSteps_ = 0;
    std::uint16_t dragScope_ = 0;
    std::uint64_t dragProject_ = 0;
    mutable Panels open_;
    mutable int scope_ = -1;
    mutable std::uint64_t project_ = 0;
    int focus_ = Active;
    int pressed_ = -1;
};

std::unique_ptr<Widget> makeGenerateBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<GenerateBody>(a);
}
} // namespace

void registerGenerate(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("GenerateBody", &makeGenerateBody);
    screens.add(ScreenSpec{.id = "track.generate",
                           .title = "GENERATE",
                           .parent = "track.sequence",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "GenerateBody",
                           .strip = generateStrip(RhythmPage::Plain, false)});
}
} // namespace gui::screens
