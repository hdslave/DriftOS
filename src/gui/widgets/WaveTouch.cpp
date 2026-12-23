#include "gui/widgets/WaveTouch.h"

#include "base/ZeroCrossing.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;

bool hasSamples(const WaveOverview* o) noexcept
{
    return o != nullptr && o->data != nullptr && o->channels > 0 && o->frames > 1;
}
// The signal ZERO SNAP looks at: the channels' sum, as the slice edits read a stereo buffer.
auto signalOf(const WaveOverview& o) noexcept
{
    return [&o](std::int64_t i) { return o.channels > 1 ? o.sample(0, i) + o.sample(1, i) : o.sample(0, i); };
}
} // namespace

// --- WaveView --------------------------------------------------------------------------------------------------------
double WaveView::maxZoom(std::int64_t frames, float plotW) noexcept
{
    return std::max(1.0, static_cast<double>(frames) / static_cast<double>(std::max(1.0f, plotW)));
}

void WaveView::keepInside() noexcept
{
    const double half = 0.5 / std::max(1.0, zoomX);
    centre = std::clamp(centre, half, 1.0 - half);
}

void WaveView::zoomOn(double factor, std::int64_t frame, std::int64_t frames, float plotW) noexcept
{
    if (frames <= 0)
        return;
    keepInside();
    zoomX = std::clamp(zoomX * factor, 1.0, maxZoom(frames, plotW));
    if (frame >= 0)
        centre = static_cast<double>(frame) / static_cast<double>(frames);
    keepInside();
}

void WaveView::zoomAbout(double factor, double frame, std::int64_t frames, float plotW) noexcept
{
    if (frames <= 0)
        return;
    const double at = std::clamp(frame / static_cast<double>(frames), 0.0, 1.0), before = zoomX;
    keepInside();
    zoomX = std::clamp(zoomX * factor, 1.0, maxZoom(frames, plotW));
    centre = at + (centre - at) * before / zoomX;
    keepInside();
}

void WaveView::show(double from, double to, std::int64_t frames, float plotW) noexcept
{
    if (frames <= 0 || to <= from)
        return;
    zoomX = std::clamp(static_cast<double>(frames) / ((to - from) * 1.1), 1.0, maxZoom(frames, plotW));
    centre = (from + to) / 2 / static_cast<double>(frames);
    keepInside();
}

void WaveView::pan(float dx, float plotW) noexcept
{
    keepInside();
    centre -= static_cast<double>(dx / std::max(1.0f, plotW)) / std::max(1.0, zoomX);
    keepInside();
}

// --- WaveTouch -------------------------------------------------------------------------------------------------------
void WaveTouch::down(float x, float y, double nowMs, std::span<const Line> lines, bool pans) noexcept
{
    state_ = State::Press;
    downX_ = x_ = x;
    downY_ = y_ = y;
    downMs_ = nowMs;
    pans_ = pans;
    grip_ = moved_ = false;
    line_ = {};
    for (const auto& l : lines) // the nearest one in reach
        if (l.takes(x) && (line_.id < 0 || std::fabs(l.x - x) < std::fabs(line_.x - x)))
            line_ = l;
    lineX_ = line_.x;
}

void WaveTouch::grip(float x, float y, double nowMs, const Line& line) noexcept
{
    down(x, y, nowMs, {}, false);
    state_ = State::Line;
    grip_ = true;
    line_ = line;
    lineX_ = line.x;
    restX_ = x;
}

bool WaveTouch::tick(double nowMs) noexcept
{
    if (! waiting() || nowMs - downMs_ < kHoldMs)
        return false;
    state_ = State::Line; // the drift of the wait does not move the line
    restX_ = x_;
    return true;
}

WaveTouch::Out WaveTouch::drag(float x, float y, double nowMs, bool fine) noexcept
{
    float dx = x - x_;
    if (state_ == State::Press)
    {
        const float sideways = std::fabs(x - downX_);
        if (line_.id >= 0)
        {
            if (! tick(nowMs) && sideways > kSlop)
            {
                state_ = State::Line;
                moved_ = true;
                dx = x - downX_; // the travel that took it counts
            }
        }
        else if (pans_ && sideways > kSlop)
            state_ = State::Pan;
    }
    x_ = x;
    y_ = y;
    switch (state_)
    {
    case State::Line:
        if (! moved_)
        {
            const float by = x - restX_;
            if (std::fabs(by) <= (grip_ ? kSlop : kSettle))
                return {};
            moved_ = true;
            dx = grip_ ? by : by - std::copysign(kSettle, by); // a line the finger waited on follows without a jump
        }
        lineX_ += fine ? dx / 8 : dx;
        return {Act::Move, line_.id, lineX_, y, dx};
    case State::Pan: return {Act::Pan, -1, x, y, dx};
    default: return {};
    }
}

WaveTouch::Out WaveTouch::up(double nowMs) noexcept
{
    // The lift's own position is not used: the panel's last reading moves as the pressure goes.
    const auto was = state_ == State::Line && ! moved_ ? State::Press : state_; // it only rested there: a slow tap
    state_ = State::Idle;
    switch (was)
    {
    case State::Line: return {Act::Release, line_.id, lineX_, y_, 0};
    case State::Press:
    {
        const bool twice = nowMs - tapMs_ <= kDoubleMs && std::fabs(downX_ - tapX_) <= kSlop;
        tapMs_ = twice ? -1e9 : nowMs;
        tapX_ = downX_;
        return {twice ? Act::DoubleTap : Act::Tap, line_.id, downX_, downY_, 0};
    }
    default: return {};
    }
}

int WaveTouch::towardsEdge(RectF plot) const noexcept
{
    constexpr float kCarried = 8; // less is the finger settling
    if (state_ != State::Line)
        return 0;
    const float by = lineX_ - line_.x;
    return by < -kCarried && lineX_ < plot.x + kEdge ? -1 : by > kCarried && lineX_ > plot.right() - kEdge ? 1 : 0;
}

// --- OverviewTouch ---------------------------------------------------------------------------------------------------
bool OverviewTouch::down(RectF strip, float x, float y, WaveView& view) noexcept
{
    part_ = Part::None;
    if (! contains(strip, x, y))
        return false;
    x0_ = strip.x + 24; // the strip's plot (WaveformEditor::drawOverview)
    w_ = std::max(1.0f, strip.w - 48);
    view.keepInside();
    const double half = 0.5 / std::max(1.0, view.zoomX);
    const float a = x0_ + w_ * static_cast<float>(view.centre - half), b = x0_ + w_ * static_cast<float>(view.centre + half);
    const float inside = std::min(kEnd, (b - a) / 4); // a short window keeps its middle for moving it
    const double at = static_cast<double>((x - x0_) / w_);
    if (x >= a - kEnd && x <= a + inside)
    {
        part_ = Part::Left;
        grab_ = view.centre - half - at;
    }
    else if (x >= b - inside && x <= b + kEnd)
    {
        part_ = Part::Right;
        grab_ = view.centre + half - at;
    }
    else
    {
        part_ = Part::Window;
        if (x < a || x > b) // off the window: it comes to the finger
            view.centre = at;
        view.keepInside();
        grab_ = view.centre - at;
    }
    return true;
}

void OverviewTouch::drag(float x, WaveView& view, std::int64_t frames, float plotW) noexcept
{
    const double at = static_cast<double>((x - x0_) / w_) + grab_;
    if (part_ == Part::Window)
        view.centre = at;
    else if (part_ != Part::None)
    {
        const double half = 0.5 / std::max(1.0, view.zoomX), least = 1.0 / WaveView::maxZoom(frames, plotW);
        double a = view.centre - half, b = view.centre + half;
        if (part_ == Part::Left)
            a = std::clamp(at, 0.0, std::max(0.0, b - least));
        else
            b = std::clamp(at, std::min(1.0, a + least), 1.0);
        view.zoomX = 1.0 / std::max(least, b - a);
        view.centre = (a + b) / 2;
    }
    view.keepInside();
}

// --- ZERO SNAP -------------------------------------------------------------------------------------------------------
std::int64_t zeroNear(const WaveOverview* o, double rate, std::int64_t frame) noexcept
{
    if (! hasSamples(o) || frame <= 0 || frame >= o->frames) // the sample's own ends stay
        return frame;
    return base::zero::nearest(o->frames, frame, base::zero::frames(base::zero::kNearMs, rate), signalOf(*o));
}

std::int64_t zeroNext(const WaveOverview* o, double rate, std::int64_t target, bool up) noexcept
{
    if (! hasSamples(o) || target <= 0 || target >= o->frames)
        return target;
    return base::zero::next(o->frames, target, up, base::zero::frames(base::zero::kNextMs, rate), signalOf(*o));
}

bool onZero(const WaveOverview* o, std::int64_t frame) noexcept
{
    return hasSamples(o) && frame >= 0 && frame < o->frames && base::zero::isCrossing(frame, signalOf(*o));
}

void drawLoupe(DrawList& dl, const UiContext& ctx, RectF editor, const WaveformModel& m, std::int64_t frame, float lineX)
{
    if (! hasSamples(m.overview))
        return;
    const auto& p = ctx.palette;
    constexpr float kW = 256, kH = 128, kLabelH = 24;
    const bool right = lineX < editor.x + editor.w / 2; // the side the finger is not on
    const RectF box {right ? editor.right() - kW - 12 : editor.x + 12, editor.y + 12, kW, kH};
    dl.fill(box, p.surface1, tk::radiusM);
    dl.stroke(box, p.accent, 2, tk::radiusM);
    constexpr int kColumns = static_cast<int>(kW - 16) / 2; // two frames a column
    const auto from = frame - kColumns, to = frame + kColumns;
    const auto first = std::clamp<std::int64_t>(from, 0, m.overview->frames);
    const auto last = std::clamp<std::int64_t>(to, first, m.overview->frames);
    float peak = 0.02f; // quiet passages are drawn up to fifty times larger: the crossing is what matters here
    for (int c = 0; c < m.overview->channels; ++c)
        for (auto i = first; i < last; ++i)
            peak = std::max(peak, std::fabs(m.overview->sample(c, i)));
    const float plotH = kH - kLabelH, cy = box.y + plotH / 2 + 4, cx = box.x + kW / 2;
    if (last > first)
    {
        const float x = box.x + 8 + static_cast<float>(first - from);
        const int columns = std::max(1, static_cast<int>(last - first) / 2);
        WaveformEditor::drawColumns(dl, *m.overview, static_cast<double>(first), static_cast<double>(last), columns, x, 2,
                                    2, cy, (plotH / 2 - 8) / peak, 0, m.frames, p.classic ? p.accent : m.colour,
                                    WaveLook::of(ctx, 0));
    }
    draw::hline(dl, box.x + 8, box.right() - 8, cy, p.text3);
    dl.fill({cx - 1, box.y + 6, 2, plotH - 4}, p.text1);
    const bool zero = onZero(m.overview, frame);
    dl.text(cx, box.bottom() - kLabelH / 2, Align::Centre, TextStyleId::Label, zero ? p.play : p.text2,
            zero ? "AT ZERO" : "OFF ZERO");
}
} // namespace gui
