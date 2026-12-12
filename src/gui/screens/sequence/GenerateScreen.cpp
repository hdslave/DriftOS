// GENERATE (model/Generative.h): dedicated alternate generative sequencer screen — a Zularic Repetitor Euclidean
// rhythm wheel driven by a clocked Wogglebug patched directly into the DriftOS step sequencer.
// Template full, context bar trackContext. Parent: track.sequence (or the caller screen when opened via SHIFT+HOLD).
//   - Top bar: ACTIVE (seq.gen.on) toggle lamp, ROUTE (PLAY / GATE / ADD), PART (BODY / ECHO / GHOST / HALF),
//     WRITE STEPS (seq.gen.print), and STEP | GENERATE mode switcher (one tap back to track.sequence).
//   - Left module (ZULARIC · the CELL's name): circular polygon wheel with inner stored-step orbit, live playhead
//   spoke,
//     interactive center hub (tap toggles ACTIVE), perimeter touch rotation, and 4-part Zularic family matrix (tap
//     any row to switch part).
//   - Right module (WOGGLEBUG · CLOCKED CV): dual oscilloscope trace (stepped S&H + slewed/disturbed CV), clock tick
//     LEDs, burst trigger markers, and 4 live telemetry tiles (tap SEED tile to cycle LINK / 1..16).
//   - Bottom strip: 16-step interaction bar comparing STORED triggers vs ROUTED OUTPUT per step; tap an active step to
//     toggle its stored trigger in the pattern (or use the physical step keys).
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

// Top control bar (y 152..200, h 48, 12 lpx gutters across 16..1264)
constexpr RectF kActiveBtn {16, 152, 180, 48};
constexpr RectF kRouteSeg {208, 152, 252, 48};
constexpr RectF kPartSeg {472, 152, 308, 48};
constexpr RectF kWriteBtn {792, 152, 200, 48};
constexpr RectF kModeSeg {1004, 152, 260, 48};

// Main twin instrument modules (y 212..540, h 328)
constexpr RectF kWheelPanel {16, 212, 612, 328};
constexpr RectF kCellPicker{128, 212, 232, 38};
constexpr RectF kWogglePanel {648, 212, 616, 328};
constexpr float kWheelCx = 196, kWheelCy = 392, kWheelOuterR = 112, kWheelInnerR = 76, kWheelHubR = 36;
constexpr RectF kPartMatrix {364, 256, 248, 268};
constexpr RectF partRowRect(int i) noexcept
{
    return {kPartMatrix.x, kPartMatrix.y + 68.0f * static_cast<float>(i), kPartMatrix.w, 60.0f};
}

constexpr RectF kScope {668, 252, 576, 172};
constexpr RectF telemetryRect(int i) noexcept
{
    return {668.0f + 146.0f * static_cast<float>(i), 436.0f, 138.0f, 88.0f};
}

// Bottom 16-step interaction strip (y 552..632, h 80)
constexpr RectF kStepPanel {16, 552, 1248, 80};
constexpr RectF kBarTag {24, 560, 84, 64};
constexpr float kStepX0 = 116, kStepPitch = 72, kStepW = 60;
constexpr RectF stepCellRect(int n) noexcept
{
    return {kStepX0 + kStepPitch * static_cast<float>(n), 560.0f, kStepW, 64.0f};
}

constexpr std::string_view kRouteLabels[3] = {"PLAY", "GATE", "ADD"};
constexpr std::string_view kPartLabels[4] = {"BODY", "ECHO", "GHOST", "HALF"};
constexpr std::string_view kModeLabels[2] = {"STEP", "GENERATE"};
constexpr const char* kRateNames[] = {"1/16", "1/8", "1/4", "1 BAR", "2 BARS", "4 BARS"};
constexpr int kPressedSeed = 10, kPressedBar = 11, kPrevCell = 12, kNextCell = 13;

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

class GenerateBody final : public Widget, public StripOwner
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
        buildWheelModule(dl, ctx, v, trackInk, liveInk);
        buildPatchBridge(dl, ctx, v, liveInk);
        buildWoggleModule(dl, ctx, v, trackInk, liveInk);
        buildStepStrip(dl, ctx, v, trackInk, liveInk);
    }

    bool dirty(double) const override { return host_ != nullptr && host_->state().playing; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, 4);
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

    // Preset rhythms have a fixed BODY. Leave the user's EUCLID/RANDOM settings intact.
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (host_ == nullptr || column > 1 || host_->state().shift)
            return;
        const auto* v = host_->viewAs<GenerateView>("generate");
        if (v != nullptr && v->fixedRhythm())
        {
            c.value = static_cast<float>(column == 0 ? v->liveHits : v->effectiveLength);
            c.readOnly = true;
            c.disabled = true;
            c.subReadout = "FIXED";
        }
    }

private:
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
            v.hits = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.hits", t, 4)));
            v.length = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.length", t, 16)));
            v.rotate = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rotate", t, 0)));
            v.part = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.part", t, 0))), 0, 3);
            v.woggle = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.woggle", t, 40)));
            v.rate = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.rate", t, 3))), 0, 5);
            v.smooth = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.smooth", t, 35)));
            v.disturb = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.disturb", t, 30)));
            v.burst = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.burst", t, 0)));
            v.route = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "seq.gen.route", t, 0))), 0, 2);
            v.seed = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.seed", t, 0)));
            v.cell = static_cast<int>(std::lround(trackParam(*host_, "seq.gen.cell", t, 0)));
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
        if (host_ != nullptr)
            host_->values().set(key, host_->state().trackScope(), value);
    }

    void toggleActive()
    {
        const auto v = currentView();
        setParam("seq.gen.on", v.enabled ? 0.0f : 1.0f);
    }

    void activateFocus()
    {
        const auto v = currentView();
        switch (focus_)
        {
        case 0: toggleActive(); break;
        case 1: setParam("seq.gen.route", static_cast<float>((v.route + 1) % 3)); break;
        case 2: setParam("seq.gen.part", static_cast<float>((v.part + 1) % 4)); break;
        case 3:
            if (v.enabled)
                host_->command({"seq.gen.print", host_->state().selectedTrack - 1, 0, 0});
            break;
        case 4: host_->open("track.sequence"); break;
        default: break;
        }
    }

    void buildTopBar(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk) const
    {
        const auto& p = ctx.palette;
        // 1. ACTIVE ON/OFF toggle button with lamp
        const bool on = v.enabled;
        draw::controlFace(dl, p, kActiveBtn, pressed_ == 0 ? p.surface3 : (on ? p.accentWeak : p.surface2), tk::radiusS,
                          on);
        if (on)
            dl.stroke({kActiveBtn.x + 1, kActiveBtn.y + 1, kActiveBtn.w - 2, kActiveBtn.h - 2}, trackInk, 2,
                      tk::radiusS);
        const RectF lamp {kActiveBtn.x + 16, kActiveBtn.y + 18, 22, 12};
        draw::toggleLamp(dl, p, lamp, on, trackInk);
        dl.text(kActiveBtn.x + 50, CapMid {kActiveBtn.y + kActiveBtn.h * 0.5f}, Align::Left, TextStyleId::Label,
                on ? p.text1 : p.text3, on ? "GEN ON" : "GEN OFF");
        if (focus_ == 0)
            draw::focusRing(dl, p, kActiveBtn, tk::radiusS);

        // 2. ROUTE (PLAY / GATE / ADD)
        drawPillBar(dl, ctx, kRouteSeg, kRouteLabels, v.route, focus_ == 1, on ? trackInk : p.surface3, on);

        // 3. PART (BODY / ECHO / GHOST / HALF)
        drawPillBar(dl, ctx, kPartSeg, kPartLabels, v.part, focus_ == 2, on ? p.accent : p.surface3, on);

        // Keep the edit range and the number of changed triggers visible before the tap.
        if (! on)
            Button::draw(dl, ctx, kWriteBtn, {"WRITE STEPS", ButtonStyle::Plain, true, false, focus_ == 3});
        else
        {
            draw::controlFace(dl, p, kWriteBtn, pressed_ == 3 ? p.surface3 : p.surface2, tk::radiusS);
            const float mid = kWriteBtn.x + kWriteBtn.w * 0.5f;
            dl.text(mid, CapMid{kWriteBtn.y + 14}, Align::Centre, TextStyleId::Label, p.text1, "WRITE STEPS");
            char range[48];
            std::snprintf(range, sizeof range, "%d-%d  +%d  -%d", v.loopStart + 1, v.loopStart + v.loopLength,
                          static_cast<int>(v.added.count()), static_cast<int>(v.gated.count()));
            dl.text(mid, CapMid{kWriteBtn.y + 34}, Align::Centre, TextStyleId::Caption,
                    v.gated.any() ? p.warn : p.text2, range);
            if (focus_ == 3)
                draw::focusRing(dl, p, kWriteBtn, tk::radiusS);
        }

        // 5. STEP | GENERATE mode switcher
        drawPillBar(dl, ctx, kModeSeg, kModeLabels, 1, focus_ == 4, p.accent);
    }

    void buildWheelModule(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                          std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWheelPanel, tk::radiusM);

        // Header line
        dl.text(kWheelPanel.x + 16, CapMid{kWheelPanel.y + 20}, Align::Left, TextStyleId::Label, p.text2, "ZULARIC");
        const float mid = kCellPicker.x + kCellPicker.w * 0.5f;
        for (int side = 0; side < 2; ++side)
        {
            const float x = side == 0 ? kCellPicker.x : kCellPicker.right() - 48;
            const bool held = pressed_ == (side == 0 ? kPrevCell : kNextCell);
            dl.fill({x, kCellPicker.y + 3, 48, kCellPicker.h - 6}, held ? p.surface3 : p.surface2, tk::radiusS);
            glyph::draw(dl, side == 0 ? glyph::Kind::ArrowLeft : glyph::Kind::ArrowRight, x + 14, kCellPicker.y + 9, 20,
                        p.accent);
        }
        const auto style =
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, v.cellName, kCellPicker.w - 104);
        dl.text(mid, CapMid{kWheelPanel.y + 20}, Align::Centre, style, p.text1, v.cellName);
        char hdr[48];
        if (v.fixedRhythm())
            std::snprintf(hdr, sizeof hdr, "FIXED %d/%d \xC2\xB7 ROT %d", v.liveHits, v.effectiveLength, v.liveRotate);
        else if (v.hitDelta != 0 || v.rotDelta != 0)
            std::snprintf(hdr, sizeof hdr, "%d\xE2\x86\x92%d / %d \xC2\xB7 ROT %+d", v.hits, v.liveHits,
                          v.effectiveLength, v.liveRotate);
        else
            std::snprintf(hdr, sizeof hdr, "%d / %d \xC2\xB7 ROT %d", v.hits, v.effectiveLength, v.rotate);
        dl.text(kWheelPanel.right() - 16, CapMid {kWheelPanel.y + 20}, Align::Right, TextStyleId::Caption,
                (v.hitDelta != 0 || v.rotDelta != 0) ? p.mod : p.text2, hdr);
        draw::hline(dl, kWheelPanel.x + 12, kWheelPanel.right() - 12, kWheelPanel.y + 38, p.border);

        // Subtle crosshairs & concentric orbits
        const auto hair = theme::withOpacity(p.border, 0.55f);
        draw::hline(dl, kWheelCx - kWheelOuterR - 6, kWheelCx + kWheelOuterR + 6, kWheelCy, hair);
        draw::vline(dl, kWheelCx, kWheelCy - kWheelOuterR - 6, kWheelCy + kWheelOuterR + 6, hair);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelOuterR, 1.5f, p.borderStrong);
        drawCircleStroke(dl, kWheelCx, kWheelCy, kWheelInnerR, 1.0f, p.border);
        // 12 o'clock step-1 downbeat tick
        dl.fill({kWheelCx - 2, kWheelCy - kWheelOuterR - 14, 4, 8}, p.accent, 1);

        const int n = std::clamp(v.wheelSteps, 1, GenerateView::kMaxWheelSteps);
        const auto posOf = [n](int idx, float radius, float& outX, float& outY) noexcept {
            const float a = -kHalfPi + kTwoPi * static_cast<float>(idx) / static_cast<float>(n);
            outX = kWheelCx + std::cos(a) * radius;
            outY = kWheelCy + std::sin(a) * radius;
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
        else
            std::snprintf(hub, sizeof hub, "%d/%d", std::popcount(v.partMasks[static_cast<std::size_t>(v.part & 3)]),
                          n);
        dl.text(kWheelCx, CapMid {kWheelCy - 7}, Align::Centre, TextStyleId::ValueS, v.enabled ? p.text1 : p.text3,
                hub);
        dl.text(kWheelCx, CapMid{kWheelCy + 14}, Align::Centre, TextStyleId::Caption, v.enabled ? trackInk : p.warn,
                v.enabled ? (v.cellName == "RANDOM" ? "ODDS" : kPartLabels[v.part & 3]) : "OFF");

        // Zularic 4-Part Family Matrix (BODY / ECHO / GHOST / HALF)
        for (int pt = 0; pt < 4; ++pt)
        {
            const RectF r = partRowRect(pt);
            const bool sel = pt == (v.part & 3);
            draw::controlFace(dl, p, r, sel ? p.accentWeak : p.surface2, tk::radiusS, sel);
            if (sel)
                dl.fill({r.x, r.y + 4, 4, r.h - 8}, liveInk, 1);
            const std::uint32_t mask = v.partMasks[static_cast<std::size_t>(pt)];
            int count = 0;
            for (int i = 0; i < n; ++i)
                count += ((mask >> i) & 1u) != 0 ? 1 : 0;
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

    void buildWoggleModule(DrawList& dl, const UiContext& ctx, const GenerateView& v, std::uint32_t trackInk,
                           std::uint32_t liveInk) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kWogglePanel, tk::radiusM);

        // Header
        dl.text(kWogglePanel.x + 16, CapMid {kWogglePanel.y + 20}, Align::Left, TextStyleId::Label, p.text2,
                "WOGGLEBUG \xC2\xB7 CLOCKED CV");
        char hdr[48];
        if (v.seed == 0)
            std::snprintf(hdr, sizeof hdr, "CLK %s \xC2\xB7 SEED LINK", kRateNames[std::clamp(v.rate, 0, 5)]);
        else
            std::snprintf(hdr, sizeof hdr, "CLK %s \xC2\xB7 SEED %02d", kRateNames[std::clamp(v.rate, 0, 5)], v.seed);
        dl.text(kWogglePanel.right() - 16, CapMid {kWogglePanel.y + 20}, Align::Right, TextStyleId::Caption, p.text2,
                hdr);
        draw::hline(dl, kWogglePanel.x + 12, kWogglePanel.right() - 12, kWogglePanel.y + 38, p.border);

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

        // The stepped source drives BURST independently of the WOGGLE depth.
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

        // Live playhead cursor on scope
        if (v.tracePlayX >= 0.0f)
        {
            const float px = x0 + (kScope.w - 16.0f) * std::clamp(v.tracePlayX, 0.0f, 1.0f);
            const float py = yOf(v.liveWoggled);
            dl.fill({px - 0.5f, kScope.y + 4, 1.5f, kScope.h - 8}, theme::withOpacity(p.playhead, 0.65f));
            drawCircleFill(dl, px, py, 5.0f, p.playhead);
        }

        // Scope legend with color swatches
        dl.fill({kScope.x + 10, kScope.y + 18, 6, 6}, rawInk, 3);
        dl.text(kScope.x + 22, CapMid{kScope.y + 21}, Align::Left, TextStyleId::Caption, rawInk, "STEPPED");
        dl.fill({kScope.x + 102, kScope.y + 18, 6, 6}, liveInk, 3);
        dl.text(kScope.x + 114, CapMid {kScope.y + 21}, Align::Left, TextStyleId::Caption, liveInk, "WOGGLED");
        char winLbl[20];
        if (v.traceWindowSteps >= base::kStepsPerBar && v.traceWindowSteps % base::kStepsPerBar == 0)
            std::snprintf(winLbl, sizeof winLbl, "%d BAR%s", v.traceWindowSteps / base::kStepsPerBar,
                          v.traceWindowSteps == base::kStepsPerBar ? "" : "S");
        else
            std::snprintf(winLbl, sizeof winLbl, "%d STEPS", v.traceWindowSteps);
        dl.text(kScope.right() - 10, CapMid {kScope.bottom() - 14}, Align::Right, TextStyleId::Caption, p.text3,
                winLbl);

        // 4 Telemetry Tiles
        // Tile 0: WOGGLE depth + live hit/rot delta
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
            char delta[32];
            std::snprintf(delta, sizeof delta, "H %+d  R %+d", v.hitDelta, v.rotDelta);
            dl.text(r.x + 10, CapMid {r.bottom() - 16}, Align::Left, TextStyleId::Caption,
                    (v.hitDelta != 0 || v.rotDelta != 0) ? p.mod : p.text3, delta);
        }
        // Tile 1: SMOOTH & DISTURB
        {
            const RectF r = telemetryRect(1);
            draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
            char sm[24], ds[24];
            std::snprintf(sm, sizeof sm, "%d%%", v.smooth);
            std::snprintf(ds, sizeof ds, "%d%%", v.disturb);
            dl.text(r.x + 10, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text2, "SMOOTH");
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::Caption, p.text1, sm);
            dl.fill({r.x + 10, r.y + 28, r.w - 20, 8}, p.bg, 2);
            dl.fill({r.x + 10, r.y + 28, (r.w - 20) * static_cast<float>(v.smooth) / 100.0f, 8}, liveInk, 2);

            dl.text(r.x + 10, CapMid {r.y + 54}, Align::Left, TextStyleId::Caption, p.text2, "DISTURB");
            dl.text(r.right() - 10, CapMid {r.y + 54}, Align::Right, TextStyleId::Caption, p.text1, ds);
            dl.fill({r.x + 10, r.y + 66, r.w - 20, 8}, p.bg, 2);
            dl.fill({r.x + 10, r.y + 66, (r.w - 20) * static_cast<float>(v.disturb) / 100.0f, 8}, p.mod, 2);
        }
        // Tile 2: BURST
        {
            const RectF r = telemetryRect(2);
            draw::controlFace(dl, p, r, p.surface2, tk::radiusS);
            dl.text(r.x + 10, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text2, "BURST");
            char pct[24];
            std::snprintf(pct, sizeof pct, "%d%%", v.burst);
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::ValueS,
                    v.burst > 0 ? p.mod : p.text3, pct);
            const RectF bar {r.x + 10, r.y + 36, r.w - 20, 10};
            dl.fill(bar, p.bg, 2);
            if (v.burst > 0)
                dl.fill({bar.x, bar.y, bar.w * static_cast<float>(v.burst) / 100.0f, bar.h}, p.mod, 2);
            char sub[24];
            if (v.liveBurst >= 2)
                std::snprintf(sub, sizeof sub, "RATCHET \xC3\x97%d", v.liveBurst);
            else if (v.burst > 0)
                std::snprintf(sub, sizeof sub, "ARMED");
            else
                std::snprintf(sub, sizeof sub, "OFF");
            dl.text(r.x + 10, CapMid {r.bottom() - 16}, Align::Left, TextStyleId::Caption,
                    v.liveBurst >= 2 ? p.mod : p.text3, sub);
        }
        // Tile 3: SEED / CLOCK (tappable to cycle SEED)
        {
            const RectF r = telemetryRect(3);
            draw::controlFace(dl, p, r, pressed_ == kPressedSeed ? p.surface3 : p.surface2, tk::radiusS);
            dl.text(r.x + 10, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text2, "SEED");
            dl.text(r.right() - 10, CapMid {r.y + 16}, Align::Right, TextStyleId::Caption, p.text3, "TAP");
            char sd[24];
            if (v.seed == 0)
                std::snprintf(sd, sizeof sd, "LINK");
            else
                std::snprintf(sd, sizeof sd, "S%02d", v.seed);
            dl.text(r.x + 10, CapMid {r.y + 44}, Align::Left, TextStyleId::ValueS,
                    v.seed == 0 ? trackInk : p.text1, sd);
            char clk[20];
            std::snprintf(clk, sizeof clk, "CLK %s", kRateNames[std::clamp(v.rate, 0, 5)]);
            dl.text(r.x + 10, CapMid {r.bottom() - 16}, Align::Left, TextStyleId::Caption, p.text2, clk);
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
                v.enabled ? "OUT" : "PREVIEW");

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
                const float x = r.x + (burst >= 2 ? 23.0f : r.w * 0.5f), y = r.y + 11;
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

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return false;

        // Top bar
        if (contains(kActiveBtn, x, y))
        {
            pressed_ = 0;
            focus_ = 0;
            toggleActive();
            return true;
        }
        if (const int seg = segmentAt(kRouteSeg, 3, x, y); seg >= 0)
        {
            focus_ = 1;
            setParam("seq.gen.route", static_cast<float>(seg));
            return true;
        }
        if (const int seg = segmentAt(kPartSeg, 4, x, y); seg >= 0)
        {
            focus_ = 2;
            setParam("seq.gen.part", static_cast<float>(seg));
            return true;
        }
        if (contains(kWriteBtn, x, y))
        {
            if (! currentView().enabled)
                return true;
            pressed_ = 3;
            focus_ = 3;
            host_->command({"seq.gen.print", host_->state().selectedTrack - 1, 0, 0});
            return true;
        }
        if (const int seg = segmentAt(kModeSeg, 2, x, y); seg >= 0)
        {
            focus_ = 4;
            if (seg == 0)
                host_->open("track.sequence");
            return true;
        }

        // The arrows and SHIFT knob 6 operate the same CELL parameter.
        if (contains(kCellPicker, x, y))
        {
            const auto* spec = params::find("seq.gen.cell");
            if (spec == nullptr || spec->enumLabels.empty())
                return false;
            const bool prev = x < kCellPicker.x + 48;
            if (! prev && x < kCellPicker.right() - 48)
                return false;
            pressed_ = prev ? kPrevCell : kNextCell;
            const int count = static_cast<int>(spec->enumLabels.size());
            const int cell =
                static_cast<int>(std::lround(trackParam(*host_, "seq.gen.cell", host_->state().selectedTrack, 0)));
            setParam("seq.gen.cell", static_cast<float>((cell + (prev ? count - 1 : 1)) % count));
            return true;
        }

        // Euclidean Wheel: tap center hub toggles ACTIVE; tap perimeter rotates pattern
        const float dx = x - kWheelCx, dy = y - kWheelCy;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= kWheelHubR + 4.0f)
        {
            toggleActive();
            return true;
        }
        if (dist <= kWheelOuterR + 18.0f && contains(kWheelPanel, x, y))
        {
            const auto v = currentView();
            const int n = std::clamp(v.wheelSteps, 1, GenerateView::kMaxWheelSteps);
            float angle = std::atan2(dy, dx) + kHalfPi;
            if (angle < 0.0f)
                angle += kTwoPi;
            const int step = static_cast<int>(std::lround(angle / kTwoPi * static_cast<float>(n))) % n;
            setParam("seq.gen.rotate", static_cast<float>(std::clamp(step, 0, 31)));
            return true;
        }

        // Zularic 4-part matrix rows
        for (int pt = 0; pt < 4; ++pt)
            if (contains(partRowRect(pt), x, y))
            {
                focus_ = 2;
                setParam("seq.gen.part", static_cast<float>(pt));
                return true;
            }

        // Wogglebug SEED tile tap cycles LINK -> 1..16 -> LINK
        if (contains(telemetryRect(3), x, y))
        {
            pressed_ = kPressedSeed;
            const auto v = currentView();
            setParam("seq.gen.seed", static_cast<float>((v.seed + 1) % 17));
            return true;
        }

        // Bottom strip: BAR tag cycles bars
        if (contains(kBarTag, x, y))
        {
            pressed_ = kPressedBar;
            const auto v = currentView();
            const int bars = base::barCount(v.patternLength);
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
                if (currentView().editable(s))
                    host_->command({"seq.toggleStep", host_->state().selectedTrack - 1, s, 0});
                return true;
            }

        return false;
    }

    ScreenHost* host_;
    int focus_ = 0;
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
    screens.add(ScreenSpec {.id = "track.generate",
                            .title = "GENERATE",
                            .parent = "track.sequence",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "GenerateBody",
                            .strip = {"GENERATE",
                                      {"seq.gen.hits", "seq.gen.length", "seq.gen.rotate", "seq.gen.part",
                                       "seq.gen.woggle", "seq.gen.rate"},
                                      1u << 4,
                                      {"seq.gen.smooth", "seq.gen.disturb", "seq.gen.burst", "seq.gen.route",
                                       "seq.gen.seed", "seq.gen.cell"},
                                      "GENERATE SHIFT"}});
}
} // namespace gui::screens
