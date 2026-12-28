#include "gui/screens/effects/StockTouch.h"

#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/ParamColumn.h"
#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
// Only the LEVEL gesture uses this scale. Give 1:1 to 6:1 a constant 60% of the travel,
// then accelerate smoothly to 30:1. The inverse lets a new stroke pick up any existing setting.
constexpr float kKnee = 0.6f, kCommon = 5, kSpan = 29;
constexpr float kSlope = kCommon / kKnee;
constexpr float kBend = (kSpan - kSlope) / ((1 - kKnee) * (1 - kKnee));

float ratioPosition(float value)
{
    const float delta = kSpan * value - kCommon;
    if (delta <= 0)
        return kSpan * value / kSlope;
    return kKnee + 2 * delta / (kSlope + std::sqrt(kSlope * kSlope + 4 * kBend * delta));
}

float ratioValue(float position)
{
    const float tail = std::max(0.0f, position - kKnee);
    return (kSlope * position + kBend * tail * tail) / kSpan;
}

// At half time duckShape is 1 / (1 + 10^curve). Its reachable height runs from 1/11 to 10/11.
// Express travel towards a more positive curve, which is up on attack and down on release.
constexpr float kBendSpan = 9.0f / 11;
float bendPosition(float value)
{
    return (10.0f / 11 - fxvis::duckShape(0.5f, 2 * value - 1)) / kBendSpan;
}

float bendValue(float position)
{
    const float phase = 10.0f / 11 - position * kBendSpan;
    return 0.5f * (1 + std::log10((1 - phase) / phase));
}
} // namespace

void StockTouch::bind(const FxSlotView& slot, RectF plot)
{
    *this = {};
    plot_ = plot;
    const auto id = slot.effect;
    // A view only routes the next gesture. Never write the preset when changing views.
    if (id == "lofi")
    {
        views_[0] = {1, 2, "CRUSH", Plot::Crush};
        views_[1] = {3, 4, "FILTER", Plot::Filter};
    }
    else if (id == "eq2")
    {
        views_[0] = {1, 2, "BAND 1"};
        views_[1] = {4, 5, "BAND 2"};
    }
    else if (id == "distortion")
    {
        views_[0] = {0, 4, "DRIVE", Plot::Drive};
        views_[1] = {1, 2, "BAND", Plot::Band};
    }
    else if (id == "compressor")
    {
        views_[0] = {0, 3, "LEVEL"};
        views_[1] = {1, 2, "TIMING", Plot::Timing};
    }
    else if (id == "reverb")
    {
        views_[0] = {2, 3, "TAIL"};
        views_[1] = {0, 1, "SPACE", Plot::Space};
    }
    else if (id == "delay" || id == "delayBus")
    {
        views_[0] = {0, 1, "ECHO"};
        views_[1] = {2, 5, "TONE", Plot::Tone};
    }
    else if (id == "filter")
        views_[0] = {0, 2};
    else if (id == "ducker")
    {
        // Tap either end of the recovery curve to choose the horizontal axis.
        views_[0] = {2, 5, {}, Plot::Duck};
        views_[1] = {0, 5, {}, Plot::Duck};
    }
    // Modulation effects default to rate and width.
}

bool StockTouch::owns(std::string_view key) const
{
    return active() && ! key.empty() && (key == drag_.key[0].view() || key == drag_.key[1].view());
}

// EffectPanel ends the stroke on every slot rebind (including track, scene, SYNC, effect and bypass).
bool StockTouch::current(ScreenHost& host) const
{
    const auto& state = host.state();
    return ! host.popupOpen() && state.popupSerial == drag_.popup && state.pattern == drag_.pattern &&
           state.shift == drag_.shift && state.heldPatternSteps() == drag_.steps;
}

bool StockTouch::down(ScreenHost& host, const FxSlotView& slot, bool shifted, float x, float y, RectF eqMeter)
{
    end();
    const auto& state = host.state();
    Stroke stroke;
    stroke.qMeter = slot.effect == "eq2" && contains(eqMeter, x, y);
    if (stroke.qMeter)
        stroke.rangeX = qRail(eqMeter).w;
    else if (! contains(plot_, x, y))
        return false;
    stroke.rangeY = plot_.h - 32;
    stroke.ratio = slot.effect == "compressor" && view_ == 0 && ! shifted;
    if (stroke.ratio)
        stroke.rangeX = 1024; // 640 panel pixels, 384 for the first five ratio units.
    const auto plot = picture();
    const auto grab = [&](int i, float cx, float cy, float travel)
    {
        const float dx = x - cx, dy = y - cy;
        if (dx * dx + dy * dy <= 44 * 44)
        {
            stroke.horizontalHandle = i;
            stroke.rangeX = travel;
        }
    };
    if (plot == Plot::Timing)
    {
        stroke.rangeX = 1024;
        stroke.rangeY = plot_.h - 16;
        const fxvis::TimingPoints points(plot_, handleValues_[0], handleValues_[1]);
        for (int i = 0; i < 2; ++i)
            grab(i, points.x[i], points.y[i], points.travel[i]);
    }
    if (plot == Plot::Band)
    {
        // On the background, right and up both narrow the passband.
        stroke.downIncreases = true;
        const fxvis::BandPlot band(plot_);
        for (int i = 0; i < 2; ++i)
            grab(i, band.x(handleValues_[i]), band.y(i), band.travel());
    }
    bool mixOnly = false;
    if (plot == Plot::Tone)
    {
        const fxvis::TonePlot t(plot_);
        mixOnly = x >= t.split;
        const float dx = x - t.x(t.cut(toneCutoff_)), dy = y - t.y();
        if (dx * dx + dy * dy <= 44 * 44)
        {
            stroke.toneHandle = true;
            stroke.rangeX = t.x(t.cut(1)) - t.x(t.cut(0));
        }
    }
    if (plot == Plot::Duck)
    {
        float nearest = 44 * 44;
        int handle = -1;
        for (int i = 0; i < 4; ++i)
        {
            const float dx = x - duckX_[i], dy = y - duckY_[i];
            if (dx * dx + dy * dy <= nearest)
            {
                nearest = dx * dx + dy * dy;
                handle = i;
            }
        }
        stroke.rangeY = plot_.h - 40;
        stroke.downIncreases = true;
        if (handle >= 2)
        {
            stroke.bend = handle == 2 ? 1 : 3;
            stroke.downIncreases = stroke.bend == 3;
            // Follow the drawn point, but keep fine control when the envelope is shallow or flat.
            stroke.rangeY = std::max(112.0f, (duckY_[1] - duckY_[0]) * kBendSpan);
        }
        else if (handle >= 0)
        {
            view_ = handle;
            stroke.rangeX = handle == 1 ? fxvis::kAttackTravel : fxvis::kReleaseTravel;
        }
    }
    const auto& columns = shifted ? slot.shiftColumns : slot.columns;
    const auto scope = state.trackScope();
    float markerX = 0, markerY = 0;
    const int first = stroke.bend >= 0 || mixOnly ? 1 : 0;
    const int last = stroke.horizontalHandle >= 0 || stroke.toneHandle || stroke.qMeter ? 0 : 1;
    const int binding[] = {stroke.qMeter ? qColumn() : stroke.horizontalHandle == 1 ? vertical() : horizontal(),
                           stroke.bend >= 0 ? stroke.bend : vertical()};
    for (int axis = first; axis <= last; ++axis)
    {
        const auto key = columns[binding[axis]];
        if (key.empty())
            return false;
        const auto* spec = host.values().spec(key);
        if (! spec || (state.stepHeld && ! spec->lockable))
            return true;
        stroke.key[axis].set(key);
        float v = host.values().get(key, scope);
        if (state.stepHeld)
            host.values().lockOf(key, scope, state.heldPatternStep(), v);
        stroke.start[axis] = v;
        const bool release = stroke.horizontalHandle == 1 || axis == 1;
        stroke.position[axis] = stroke.toneHandle ? fxvis::TonePlot::position(v) :
                                plot == Plot::Timing ? fxvis::TimingPoints::position(v, release) :
                                plot == Plot::Band ? fxvis::BandPlot::position(v) :
                                stroke.ratio && axis == 0 ? ratioPosition(v) :
                                stroke.bend >= 0 ? bendPosition(v) : v;
        if (axis == 0 && (plot == Plot::Crush || plot == Plot::Filter))
            markerX = plot_.x + 20 + spec->normalised(v) * (plot_.w - 40);
        else if (plot == Plot::Crush)
            markerY = plot_.y + 16 + (1 - spec->normalised(v)) * (plot_.h - 32);
    }
    if (host.mapParameter(columns[binding[first]], scope))
        return true;
    stroke.shift = state.shift;
    stroke.popup = state.popupSerial;
    stroke.pattern = state.pattern;
    stroke.steps = state.heldPatternSteps();
    stroke.origin = {x, stroke.downIncreases ? y : -y};
    // Follow a finger placed on the pad handle at 1:1. Elsewhere use a shorter relative sweep.
    if (plot == Plot::Crush && std::abs(x - markerX) <= 40 && std::abs(y - markerY) <= 40)
        stroke.rangeX = plot_.w - 40;
    if (plot == Plot::Filter && std::abs(x - markerX) <= 40)
        stroke.rangeX = plot_.w - 48;
    stroke.gesture = ParamSource::nextGesture();
    drag_ = stroke;
    return true;
}

bool StockTouch::move(ScreenHost& host, float x, float y)
{
    if (! current(host))
    {
        end();
        return false;
    }
    auto& state = host.state();
    auto& values = host.values();
    const auto scope = state.trackScope();
    const auto plot = picture();
    const float point[] = {x, drag_.downIncreases ? y : -y};
    const float range[] = {drag_.rangeX, drag_.rangeY};
    std::array<ParamSource::ParamEdit, 2> params{};
    std::size_t n = 0;
    for (int axis = 0; axis < 2; ++axis)
    {
        const auto key = drag_.key[axis].view();
        if (key.empty())
            continue;
        // Take up five panel pixels of slop once per axis. Only the moving axis starts editing.
        auto& origin = drag_.origin[axis];
        const float distance = point[axis] - origin;
        if (! drag_.engaged[axis])
        {
            if (std::abs(distance) <= 8)
                continue;
            origin += std::copysign(8.0f, distance);
            drag_.engaged[axis] = true;
        }
        const auto* spec = values.spec(key);
        if (! spec)
            continue;
        const float start = drag_.start[axis];
        const bool ratio = drag_.ratio && axis == 0, bend = drag_.bend >= 0;
        const bool release = drag_.horizontalHandle == 1 || axis == 1;
        const float initial = drag_.position[axis];
        const float scale = (spec->maxValue - spec->minValue) / range[axis];
        const float raw = initial + (point[axis] - origin) * scale;
        const float position = std::clamp(raw, spec->minValue, spec->maxValue);
        // Rebase in finger coordinates, including on the nonlinear scales.
        if (raw != position && scale > 0)
            origin = point[axis] - (position - initial) / scale;
        const float next = position == initial ? start :
                           drag_.toneHandle ? fxvis::TonePlot::value(position) :
                           plot == Plot::Timing ? fxvis::TimingPoints::value(position, release) :
                           plot == Plot::Band ? fxvis::BandPlot::value(position) :
                           ratio ? ratioValue(position) : bend ? bendValue(position) : position;
        const float target =
            next == start || spec->fineStep <= 0
                ? next
                : spec->clamp(spec->minValue + std::round((next - spec->minValue) / spec->fineStep) * spec->fineStep);
        if (target == start && ! drag_.moved[axis])
            continue;
        if (state.stepHeld ? spec->lockable : values.get(key, scope) != target)
            params[n++] = {key, target};
        drag_.moved[axis] |= target != start;
    }
    if (n && state.stepHeld)
    {
        // Ordinary drags need only two edits. Expand them to step locks only while steps are held.
        std::array<ParamSource::LockEdit, 2 * base::kStepsPerPattern> locks{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const auto& edit = params[i];
            for (int step = 0; step < base::kStepsPerPattern; ++step)
                if (drag_.steps[step])
                {
                    float old = 0;
                    if (! values.lockOf(edit.key, scope, step + 1, old) || old != edit.value)
                        locks[count++] = {edit.key, step + 1, edit.value};
                }
        }
        if (count)
        {
            values.setLocks(scope, {locks.data(), count}, drag_.gesture);
            state.markStepKeysEdited();
        }
    }
    else if (n)
        values.setParams(scope, {params.data(), n}, drag_.gesture);
    return true;
}

namespace
{
void direction(DrawList& dl, float x, float y, bool vertical, std::uint32_t colour)
{
    const auto line = [&](float a, float b, float c, float d)
    {
        if (vertical)
            glyph::line(dl, x + b, y + a, x + d, y + c, 2.5f, colour);
        else
            glyph::line(dl, x + a, y + b, x + c, y + d, 2.5f, colour);
    };
    line(-8, 0, 8, 0);
    for (const float side : {-1.0f, 1.0f})
    {
        line(8 * side, 0, 3 * side, -5);
        line(8 * side, 0, 3 * side, 5);
    }
}

} // namespace

void StockTouch::drawXY(DrawList& dl, const UiContext& ctx, float u, float v, std::uint32_t ink)
{
    const auto plot = picture();
    const auto r = plot_;
    if (plot == Plot::Timing || plot == Plot::Band)
    {
        handleValues_ = {u, v};
        if (plot == Plot::Timing)
            fxvis::drawTiming(dl, ctx, r, fxvis::TimingPoints(r, u, v), drag_.horizontalHandle, ink);
        else
            fxvis::drawBand(dl, ctx, r, u, v, drag_.horizontalHandle, ink);
        return;
    }
    if (plot == Plot::Tone)
    {
        toneCutoff_ = u;
        fxvis::drawTone(dl, ctx, r, u, v, ink, drag_.toneHandle);
        return;
    }
    const auto& p = ctx.palette;
    const float x0 = r.x + 20, y0 = r.y + 16, w = r.w - 40, h = r.h - 32;
    const float x = x0 + (drag_.ratio ? ratioPosition(u) : u) * w, y = y0 + (1 - v) * h;
    if (plot == Plot::Crush)
    {
        fxvis::drawCrush(dl, ctx, r, u, v, ink);
        // Preserve direct pickup without drawing grid lines through the waveform.
        const float rad = active() ? 15 : 11;
        const RectF face{x - rad, y - rad, rad * 2, rad * 2};
        dl.fill(face, p.bg, 4);
        dl.stroke(face, ink, 3, 4);
        dl.fill({x - 4, y - 4, 8, 8}, p.text1, 2);
        return;
    }
    // Edge ticks keep the response curve unobscured during the sweep.
    dl.fill({x - 14, r.y + 3, 28, 6}, p.accent, 3);
    dl.fill({r.x + 3, y - 12, 6, 24}, p.mod, 3);
}

void StockTouch::drawDuck(DrawList& dl, const UiContext& ctx, const fxvis::VisualModel& m)
{
    const fxvis::DuckPoints d(plot_, m);
    const float depth = d.floor - d.top;
    duckX_ = {d.release, d.attack, (fxvis::kDuckStart + d.attack) / 2, (d.attack + d.release) / 2};
    duckY_ = {d.top, d.floor, d.top + depth * fxvis::duckShape(0.5f, m.attackCurve),
              d.floor - depth * fxvis::duckShape(0.5f, m.releaseCurve)};
    const auto& p = ctx.palette;
    for (int i = 2; i < 4; ++i)
    {
        const bool hot = drag_.bend == (i == 2 ? 1 : 3);
        const float x = duckX_[i], y = duckY_[i], r = hot ? 18 : 15;
        const RectF face{x - r, y - r, 2 * r, 2 * r};
        dl.fill(face, hot ? p.mod : p.bg, 8);
        dl.stroke(face, p.mod, hot ? 3 : 2, 8);
        direction(dl, x, y, true, hot ? p.bg : p.mod);
    }
    for (int i = 0; i < 2; ++i)
    {
        const bool selected = drag_.bend < 0 && i == view_;
        const float r = selected && active() ? 19 : 16;
        const float x = duckX_[i], y = duckY_[i];
        const RectF face{x - r, y - r, 2 * r, 2 * r};
        dl.fill(face, selected ? p.accent : p.surface2, r);
        dl.stroke(face, p.accent, 2, r);
        dl.text(x, CapMid{y}, Align::Centre, TextStyleId::Label, selected ? p.onAccent : p.text1, i ? "A" : "R");
    }
}

void StockTouch::drawSwitch(DrawList& dl, const UiContext& ctx, RectF r) const
{
    const auto& p = ctx.palette;
    // Keep the full control row for touch pickup, with a smaller face inside it.
    r.y += 4;
    r.h -= 8;
    dl.fill(r, p.bg, 9);
    dl.stroke(r, p.borderStrong, 2, 9);
    const float half = r.w / 2;
    for (int i = 0; i < 2; ++i)
    {
        const float x = r.x + half * static_cast<float>(i);
        if (view_ == i)
            dl.fill({x + 3, r.y + 3, half - 6, r.h - 6}, p.accent, 7);
        dl.text(x + half / 2, CapMid{r.y + r.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                view_ == i ? p.onAccent : p.text2, views_[i].name);
    }
}

void StockTouch::drawEqQ(DrawList& dl, const UiContext& ctx, RectF r, float q) const
{
    const auto& p = ctx.palette;
    const auto rail = qRail(r);
    const float cy = rail.y + rail.h / 2, x = rail.x + rail.w * std::clamp(q, 0.0f, 1.0f);
    dl.fill({r.x, r.y + 4, r.w, r.h - 8}, p.surface2, 9);
    dl.text(r.x + 24, CapMid{cy}, Align::Centre, TextStyleId::BodyStrong, p.text1, "Q");
    for (int i = 0; i <= 10; ++i)
    {
        const float tick = rail.x + rail.w * static_cast<float>(i) / 10;
        const float len = i % 5 == 0 ? 10 : 6;
        fxvis::vline(dl, tick, cy - len, cy + len, p.borderStrong, 2);
    }
    dl.fill(rail, p.borderStrong, 3);
    dl.fill({rail.x, rail.y, x - rail.x, rail.h}, p.accent, 3);
    const float radius = editingQ() ? 14 : 10;
    dl.fill({x - radius, cy - radius, 2 * radius, 2 * radius}, p.accent, radius);
    dl.fill({x - 4, cy - 4, 8, 8}, p.onAccent, 4);
}

void StockTouch::drawAxes(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float y = plot_.bottom() + 16;
    const auto mark = [&](int column, bool vertical, std::uint32_t colour, std::uint32_t text)
    {
        const float cx = ParamColumn::readoutCentre(column, p);
        dl.fill({cx - 34, y - 12, 68, 24}, colour, 5);
        direction(dl, cx - 12, y, vertical, text);
        dl.text(cx + 11, CapMid{y}, Align::Centre, TextStyleId::Label, text, vertical ? "Y" : "X");
    };
    if (drag_.horizontalHandle >= 0)
    {
        if (drag_.horizontalHandle == 0)
            mark(horizontal(), false, p.accent, p.onAccent);
        else
            mark(vertical(), false, p.mod, p.bg);
        return;
    }
    if (! active() || ! drag_.key[0].view().empty())
        mark(editingQ() ? qColumn() : horizontal(), false, p.accent, p.onAccent);
    if (! active() || ! drag_.key[1].view().empty())
        mark(drag_.bend >= 0 ? drag_.bend : vertical(), true, p.mod, p.bg);
}

} // namespace gui::screens
