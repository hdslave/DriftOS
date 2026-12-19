#include "gui/widgets/EnvelopeEditor.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "params/Display.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr int kMaxPoints = 128;

struct Pt
{
    float x, y;
};
struct Poly
{
    std::array<Pt, kMaxPoints> p{};
    int n = 0;
    void add(float x, float y) noexcept
    {
        if (n < kMaxPoints)
            p[static_cast<std::size_t>(n++)] = {x, y};
    }
};

float holdEnd(const EnvelopeModel& m) noexcept
{
    return std::max(m.attackS, m.holdS);
}

// 2000 MODE: straight lines between the trace's points (the engine's level is piecewise linear but for the shutdown's
// tail, which the trace draws through eight points), cut at the window's right edge, with DECAY / SUSTAIN's fall
// (`withDecay`) from the attack's end on, as the engine applies it. A note with no end known holds its last level.
template <typename WithDecay> Poly traced(const EnvelopeModel& m, RectF plot, float xa, WithDecay withDecay)
{
    Poly poly;
    const auto& t = m.trace;
    const float w = std::max(1e-4f, m.windowS), bottom = plot.bottom(), right = plot.right();
    const bool falls = m.decayS > 0 && m.sustainGain < 1.0f;
    const auto Y = [&](float level) { return bottom - plot.h * std::clamp(level, 0.0f, 1.0f); };
    const auto line = [&](float x0, float y0, float x1, float y1)
    {
        // Under DECAY / SUSTAIN's exponential fall a straight run needs points: one every 16 lpx, at most 12.
        const int steps = falls && x1 > xa ? std::clamp(static_cast<int>((x1 - x0) / 16), 1, 12) : 1;
        for (int k = 1; k <= steps; ++k)
        {
            const float f = static_cast<float>(k) / static_cast<float>(steps);
            const float x = std::lerp(x0, x1, f);
            poly.add(x, withDecay(x, std::lerp(y0, y1, f)));
        }
    };
    poly.add(plot.x, Y(t.level[0]));
    float px = plot.x, py = Y(t.level[0]);
    bool cut = false;
    for (int i = 1; i < t.n && ! cut; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        float s = t.s[at], level = t.level[at];
        if (s > w) // past the window: end the line on the right edge, at its level there
        {
            const float s0 = t.s[at - 1];
            level = std::lerp(t.level[at - 1], level, s > s0 ? (w - s0) / (s - s0) : 1.0f);
            s = w;
            cut = true;
        }
        const float x = plot.x + plot.w * s / w, y = Y(level);
        line(px, py, x, y);
        px = x;
        py = y;
    }
    if (cut)
        return poly;
    if (t.waits)
        line(px, py, right, py);
    else if (px < right)
        poly.add(right, bottom);
    return poly;
}

// The shape as a polyline in plot coordinates (x monotonic) inside `plot`, for the model's window.
Poly shape(const EnvelopeModel& m, RectF plot)
{
    Poly poly;
    const float w = std::max(1e-4f, m.windowS);
    auto X = [&](float s) { return plot.x + plot.w * std::min(1.0f, s / w); };
    const float top = plot.y, bottom = plot.bottom(), right = plot.right();
    const float xa = X(m.attackS);
    poly.add(plot.x, bottom);
    const auto withDecay = [&](float x, float y)
    {
        if (m.decayS <= 0 || m.sustainGain >= 1.0f)
            return y;
        const float seconds = std::max(0.0f, (x - xa) * w / plot.w);
        const float gain = m.sustainGain + (1.0f - m.sustainGain) * std::pow(0.001f, seconds / m.decayS);
        return bottom - (bottom - y) * gain;
    };
    if (m.trace.n > 0)
        return traced(m, plot, xa, withDecay);
    if (m.a == EnvCurve::Curve && xa - plot.x > 4) // bowed attack: fast rise (quadratic, control near the top-left)
        for (int i = 1; i <= 16; ++i) // lint-ok: curve segments
        {
            const float t = static_cast<float>(i) / 16;
            const float cx = plot.x + (xa - plot.x) * 0.1f, cy = top + (bottom - top) * 0.05f;
            poly.add((1 - t) * (1 - t) * plot.x + 2 * t * (1 - t) * cx + t * t * xa,
                     (1 - t) * (1 - t) * bottom + 2 * t * (1 - t) * cy + t * t * top);
        }
    else
        poly.add(xa, top);
    const auto addHold = [&](float from, float to)
    {
        if (m.decayS > 0 && m.sustainGain < 1.0f && to > from)
            for (int i = 1; i < 16; ++i) // lint-ok: curve segments, spaced for short decays
            {
                const float t = static_cast<float>(i) / 16.0f; // lint-ok: curve segments
                const float x = std::lerp(from, to, t * t);
                poly.add(x, withDecay(x, top));
            }
        poly.add(to, withDecay(to, top));
    };
    if (m.holdInf || holdEnd(m) >= w)
    {
        addHold(xa, right);
        return poly;
    }
    const float xh = X(holdEnd(m));
    addHold(xa, xh);
    if (m.releaseInf)
    {
        addHold(xh, right);
        return poly;
    }
    const float xr = X(holdEnd(m) + m.releaseS);
    if (m.modulation)
    {
        for (int i = 1; i <= 40; ++i)
        {
            const float t = static_cast<float>(i) / 40;
            poly.add(std::lerp(xh, xr, t), bottom - plot.h * std::pow(0.001f, t));
        }
    }
    else if (m.r == EnvCurve::Curve && xr - xh > 4) // kit mock: Q(xh + 60, bottom − 20) at a 585 lpx release
    {
        const float cx = xh + (xr - xh) * 0.103f, cy = bottom - (bottom - top) * 0.053f;
        for (int i = 1; i <= 40; ++i)
        {
            const float t = static_cast<float>(i) / 40;
            const float x = (1 - t) * (1 - t) * xh + 2 * t * (1 - t) * cx + t * t * xr;
            const float y = (1 - t) * (1 - t) * top + 2 * t * (1 - t) * cy + t * t * bottom;
            poly.add(x, withDecay(x, y));
        }
    }
    else if (m.decayS > 0 && xr > xh)
        for (int i = 1; i <= 24; ++i)
        {
            const float t = static_cast<float>(i) / 24.0f;
            const float x = std::lerp(xh, xr, t);
            poly.add(x, withDecay(x, std::lerp(top, bottom, t)));
        }
    else
        poly.add(xr, bottom);
    if (xr < right)
        poly.add(right, bottom);
    return poly;
}

void stroke(DrawList& dl, const Poly& poly, float width, std::uint32_t c)
{
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        glyph::line(dl, a.x, a.y, b.x, b.y, width, c);
    }
}

void dashed(DrawList& dl, const Poly& poly, float width, std::uint32_t c)
{
    constexpr float on = 6, off = 5;
    float phase = 0;
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        float s = 0;
        while (s < len)
        {
            const float cycle = std::fmod(phase + s, on + off);
            const float step = cycle < on ? std::min(on - cycle, len - s) : std::min(on + off - cycle, len - s);
            if (cycle < on)
            {
                const float t0 = s / len, t1 = (s + step) / len;
                glyph::line(dl, a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0, a.x + (b.x - a.x) * t1,
                            a.y + (b.y - a.y) * t1, width, c);
            }
            s += std::max(step, 0.5f);
        }
        phase += len;
    }
}

float yAt(const Poly& poly, float x) noexcept
{
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        if (x <= b.x)
            return b.x - a.x < 1e-3f ? b.y : a.y + (b.y - a.y) * (x - a.x) / (b.x - a.x);
    }
    return poly.p[static_cast<std::size_t>(poly.n - 1)].y;
}

// The TRACK MENU thumbnail's polyline: (x0, bottom) → (xa, top) → (xh, top) → (xr, bottom), or flat from xh to xr at
// `top` when RELEASE is INFINITY (`falls` false: the level stays where the release starts, as the engine holds it).
struct ThumbShape
{
    float x0, xa, xh, xr, top, bottom;
    bool falls;
};

ThumbShape thumbShape(RectF r, const EnvelopeModel& m) noexcept
{
    // kit_track env_thumb()'s proportions: the peak's corners in the first half (HOLD INFINITY at 55 %), the release in
    // the last 45 %. The x of a time is its place on the stage's own logarithmic range (model/EnvTime: the seconds are
    // exponential in the display index, so this is the knob's position): ATTACK and the end of HOLD share the attack
    // range, as HOLD counts from the trigger; RELEASE has its own. No corner depends on another stage through a fitted
    // window, so a detent moves only the corners its value moves, in the direction of the turn.
    namespace env = ::params::display::ampenv;
    const auto knob = [](float s, env::EnvStage stage)
    {
        if (! (s > 0))
            return 0.0f;
        const auto range = env::stageRange(stage);
        const float lo = static_cast<float>(range.minSeconds), hi = static_cast<float>(range.maxSeconds);
        return std::clamp(std::log(s / lo) / std::log(hi / lo), 0.0f, 1.0f);
    };
    ThumbShape t{};
    t.x0 = r.x + 14;
    t.top = r.y + 12;
    t.bottom = r.bottom() - 10;
    const float w = r.w - 28;
    t.xa = t.x0 + 0.5f * w * knob(m.attackS, env::EnvStage::Attack);
    t.xh = m.holdInf ? t.x0 + 0.55f * w : t.x0 + 0.5f * w * knob(holdEnd(m), env::EnvStage::Attack);
    t.falls = ! m.releaseInf;
    t.xr = t.falls ? t.xh + 0.45f * w * knob(m.releaseS, env::EnvStage::Release) : t.x0 + w;
    return t;
}

// `sub`: the sub-caption under the letter ("∞" at INFINITY, "END" for 2000 MODE's END), empty for none.
void handle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view letter, std::string_view sub, bool focused)
{
    const auto& p = ctx.palette;
    dl.fill(r, p.surface3, tk::radiusXs);
    if (! sub.empty())
        dl.text(r.x + 14, r.y + 11, Align::Centre, TextStyleId::Label, p.text1, letter);
    else
        dl.text(r.x + 14, CapMid{r.y + 14}, Align::Centre, TextStyleId::Label, p.text1, letter);
    if (! sub.empty())
        dl.text(r.x + 14, r.y + 22, Align::Centre, TextStyleId::Caption, p.text2, sub);
    if (focused)
        dl.stroke({r.x - 4, r.y - 4, 36, 36}, p.accent, tk::borderFocus, tk::radiusS);
}
} // namespace

float EnvelopeEditor::xOf(const EnvelopeModel& m, float s) noexcept
{
    return kPlot.x + kPlot.w * std::min(1.0f, s / std::max(1e-4f, m.windowS));
}

float EnvelopeEditor::fitWindow(const EnvelopeModel& m) noexcept
{
    float target;
    if (m.trace.n > 0 && ! m.trace.waits) // 2000 MODE: the note's whole sound, to its last point
        target = m.trace.s[static_cast<std::size_t>(m.trace.n - 1)] / 0.85f;
    else if (m.holdInf)
        target = std::max(m.attackS / 0.3f, 0.1f) * 1.0f;
    else if (m.releaseInf)
        target = holdEnd(m) / 0.55f;
    else
        target = (holdEnd(m) + m.releaseS) / 0.85f;
    target = std::max(target, 0.1f);
    if (m.holdInf && m.attackS < 0.03f && (m.trace.n == 0 || m.trace.waits))
        target = 1.0f; // the default rectangle: a 1 s window
    if (target < 1.0f)
        return std::ceil(target / 0.1f - 1e-3f) * 0.1f;
    if (target < 10.0f)
        return std::ceil(target - 1e-3f);
    return std::ceil(target / 5.0f - 1e-3f) * 5.0f;
}

RectF EnvelopeEditor::handleRect(const EnvelopeModel& m, int h) noexcept
{
    const float right = kPlot.right() - 56; // INFINITY handles sit at x 1176
    switch (h)
    {
    case 0:
        return {xOf(m, m.attackS) + 2, kPlot.y + 4, 28, 28};
    case 1:
    {
        const float left = (m.holdInf ? right : xOf(m, holdEnd(m))) - 14;
        const float attackLeft = xOf(m, m.attackS) + 2;
        // Keep both 28 lpx handles and their 12 lpx touch margins apart when the stages coincide.
        constexpr float touchWidth = 28 + 2 * kHandleMargin;
        const bool stacked = std::abs(left - attackLeft) < touchWidth;
        return {left, kPlot.y + 4 + (stacked ? touchWidth : 0), 28, 28};
    }
    default:
        if (m.releaseHandleS >= 0) // 2000 MODE's END: at the decay's start
            return {xOf(m, m.releaseHandleS) - 14, kPlot.bottom() - 32, 28, 28};
        return {(m.releaseInf || m.holdInf ? right : xOf(m, holdEnd(m) + m.releaseS)) - 14, kPlot.bottom() - 32, 28,
                28};
    }
}

void EnvelopeEditor::draw(DrawList& dl, const UiContext& ctx, const EnvelopeModel& m)
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, kPanel, tk::radiusM);
    const auto plot = kPlot;
    for (int k = 0; k < 6; ++k) // lint-ok: the six time ticks (five intervals)
    {
        const float xx = plot.x + plot.w * static_cast<float>(k) / 5;
        draw::vline(dl, xx, plot.y, plot.bottom(), p.border);
        char lab[24];
        const float s = m.windowS * static_cast<float>(k) / 5;
        if (k == 0)
            std::snprintf(lab, sizeof lab, "0");
        else if (m.sync) // UID-728: note values — sixteenths of a bar reduced (1/16, 1/4 …), then bars
        {
            const double steps = static_cast<double>(s) * static_cast<double>(m.bpm) / 15.0;
            if (steps >= 15.5)
            {
                const double bars = std::round(steps / 16.0 * 10.0) / 10.0;
                std::snprintf(lab, sizeof lab, "%g BAR%s", std::min(bars, 999.0), bars > 1.0 ? "S" : "");
            }
            else
            {
                int n = std::max(1, static_cast<int>(std::lround(steps))), d = 16;
                while (n % 2 == 0 && d > 1)
                    n /= 2, d /= 2;
                std::snprintf(lab, sizeof lab, "%d/%d", n, d);
            }
        }
        else if (m.windowS < 2.0f)
            std::snprintf(lab, sizeof lab, "%d ms", static_cast<int>(std::lround(s * 1000)));
        else
            std::snprintf(lab, sizeof lab, "%g s", static_cast<double>(std::round(s * 10) / 10));
        // The last label ends at the plot's edge: centred on its tick it ran past the panel's.
        dl.text(xx, plot.bottom() + 24, k == 5 ? Align::Right : Align::Centre, // lint-ok: the last of the six ticks
                p.driftos ? TextStyleId::Body : TextStyleId::Caption, p.driftos ? p.text2 : p.text3, lab);
    }
    draw::hline(dl, plot.x, plot.right(), plot.bottom(), p.borderStrong);
    char vel[8];
    if (m.modulation)
        std::snprintf(vel, sizeof vel, "%+d", m.velocity);
    else
        std::snprintf(vel, sizeof vel, "%d", m.velocity);
    dl.text(plot.x - 4, plot.y + 4, Align::Right, TextStyleId::Caption, p.text3, vel); // three figures in the gutter

    const auto poly = shape(m, plot);
    const auto fill = theme::withOpacity(m.colour, 0.12f);
    const float xEnd = poly.p[static_cast<std::size_t>(poly.n - 1)].x;
    for (float x = plot.x; x < xEnd; x += 2) // 12 % fill under the curve, 2 lpx columns
    {
        const float y = yAt(poly, x + 1);
        if (y < plot.bottom() - 0.5f)
            dl.fill({x, y, 2, plot.bottom() - y}, fill);
    }
    stroke(dl, poly, p.driftos ? 2.6f : 2.0f, m.colour);
    if (m.gate && ! m.holdInf) // GATE: dashed "pad release" marker at the end of hold
    {
        Poly marker;
        const float xh = xOf(m, holdEnd(m));
        marker.add(xh, plot.y);
        marker.add(xh, plot.bottom());
        dashed(dl, marker, 1, p.text3);
    }
    if (m.lockGhost != nullptr)
    {
        auto ghost = *m.lockGhost;
        ghost.windowS = m.windowS;
        dashed(dl, shape(ghost, plot), 1.5f, p.mod);
    }
    if (m.playheadS >= 0)
    {
        const float x = xOf(m, m.playheadS);
        const float y = yAt(poly, x);
        dl.fill({x - 7, y - 7, 14, 14}, p.playhead, 7);
    }
    if (m.silent2000 && ! m.silentText.empty()) // 2000 MODE: nothing sounds (the 30 ms rule)
        dl.text(plot.x + plot.w / 2, CapMid {plot.y + plot.h / 2}, Align::Centre, TextStyleId::Label, p.warn,
                m.silentText);
    constexpr std::string_view infinity = "\xE2\x88\x9E";
    handle(dl, ctx, handleRect(m, 0), "A", {}, m.activeHandle == 0);
    handle(dl, ctx, handleRect(m, 1), m.trace.n > 0 ? "M" : "H",
           m.holdInf ? (m.end2000 ? "END" : infinity) : std::string_view {},
           m.activeHandle == 1);
    handle(dl, ctx, handleRect(m, 2), m.modulation || m.trace.n > 0 ? "D" : "R",
           m.releaseInf ? infinity : std::string_view {},
           m.activeHandle == 2);
}

void EnvelopeEditor::drawThumb(DrawList& dl, const UiContext& ctx, RectF r, const EnvelopeModel& m)
{
    const auto t = thumbShape(r, m);
    if (m.silent2000) // 2000 MODE: the note plays nothing (the 30 ms rule): a flat line across, in the warning ink
    {
        Poly flat;
        flat.add(t.x0, t.bottom);
        flat.add(r.right() - 14, t.bottom);
        stroke(dl, flat, 2, ctx.palette.warn);
        return;
    }
    Poly poly;
    poly.add(t.x0, t.bottom);
    poly.add(t.xa, t.top);
    poly.add(t.xh, t.top);
    poly.add(t.xr, t.falls ? t.bottom : t.top);
    const auto fill = theme::withOpacity(m.colour, 0.12f);
    for (float x = t.x0; x < t.xr; x += 2)
    {
        const float y = yAt(poly, x + 1);
        dl.fill({x, y, 2, t.bottom - y}, fill);
    }
    stroke(dl, poly, 2, m.colour);
}
} // namespace gui
