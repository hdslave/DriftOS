#include "gui/screens/xyfx/XyPadSurface.h"

#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace tk = ::gui::tokens;

namespace
{
constexpr float kBall = 15; // the radius of the marble, and of a small pad's marker
constexpr double kTrailMs = 450;
constexpr std::uint64_t kPadTickMs = 40, kPulseTicks = 40;

std::uint64_t padTick(double nowMs) noexcept
{
    return static_cast<std::uint64_t>(std::max(0.0, nowMs)) / kPadTickMs;
}
} // namespace

XyPadSurface::XyPadSurface(ScreenHost* host, const XyKeys& keys, RectF area) noexcept
    : host_(host), keys_(keys), area_(area)
{
}

RectF XyPadSurface::travel() const noexcept
{
    return {area_.x + kBall, area_.y + kBall, area_.w - 2 * kBall, area_.h - 2 * kBall};
}

// ---- its values ----

void XyPadSurface::toggle(std::string_view key)
{
    const bool on = get(key) < 0.5f;
    set(key, on ? 1.0f : 0.0f);
    if (key == keys_.hold && ! on)
        latched_ = false;
}

int XyPadSurface::effect() const { return std::max(0, static_cast<int>(std::lround(get(keys_.effect)))); }

const XyFxEffectInfo* XyPadSurface::info() const
{
    const auto* v = view();
    const int e = effect();
    return v != nullptr && e < static_cast<int>(v->effects.size()) ? &v->effects[static_cast<std::size_t>(e)] : nullptr;
}

int XyPadSurface::knobX() const
{
    const int k = static_cast<int>(std::lround(get(keys_.xParam)));
    const auto* e = info();
    return k == -1 ? (e != nullptr ? e->kx : 0) : std::max(k, kXyAxisOff); // kXyAxisOff: OFF
}

int XyPadSurface::knobY() const
{
    const int k = static_cast<int>(std::lround(get(keys_.yParam)));
    const auto* e = info();
    return k == -1 ? (e != nullptr ? e->ky : 1) : std::max(k, kXyAxisOff);
}

std::string_view XyPadSurface::knobLabel(int k) const
{
    if (k == kXyAxisOff)
        return "OFF";
    const auto* e = info();
    const bool has = e != nullptr && k >= 0 && k < static_cast<int>(e->knobs.size());
    const auto l = has ? e->knobs[static_cast<std::size_t>(k)] : std::string_view {};
    return l.empty() ? std::string_view("--") : l;
}

std::string_view XyPadSurface::knobText(int k, float v, int slot) const
{
    if (k == kXyAxisOff)
        return "--"; // the axis moves nothing
    auto& buf = text_[static_cast<std::size_t>(slot & 1)];
    const auto* vw = view();
    int n = 0;
    if (vw != nullptr && vw->format)
        n = vw->format(effect(), k, v, buf.data(), static_cast<int>(buf.size()));
    else
        n = std::snprintf(buf.data(), buf.size(), "%ld %%", std::lround(v * 100.0f));
    return {buf.data(), static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(buf.size()) - 1))};
}

// ---- the finger ----

void XyPadSurface::press(float x, float y, double nowMs, double sampleMs)
{
    touching_ = true;
    latched_ = false;
    strokePoints_ = 0;
    moveTo(x, y, nowMs, sampleMs); // the position first: the touch then plays it, not the last one
    set(keys_.touch, 1.0f);
}

void XyPadSurface::drag(float x, float y, double nowMs, double sampleMs)
{
    if (touching_)
        moveTo(x, y, nowMs, sampleMs);
}

void XyPadSurface::addTrail(float x, float y, double nowMs) const
{
    trail_[trailAt_] = {x, y, nowMs};
    trailAt_ = (trailAt_ + 1) % trail_.size();
    lastMoveMs_ = nowMs;
}

void XyPadSurface::moveTo(float x, float y, double nowMs, double sampleMs)
{
    const auto area = small() || get(keys_.marble) >= 0.5f ? travel() : area_;
    const float fx = std::clamp((x - area.x) / area.w, 0.0f, 1.0f);
    const float fy = std::clamp(1.0f - (y - area.y) / area.h, 0.0f, 1.0f);
    set(keys_.x, fx);
    set(keys_.y, fy);
    addTrail(fx, fy, nowMs);
    stroke_[strokePoints_ % stroke_.size()] = {fx, fy, sampleMs};
    ++strokePoints_;
}

void XyPadSurface::release(double liftMs)
{
    if (! touching_)
        return;
    touching_ = false;
    set(keys_.touch, 0.0f);
    latched_ = get(keys_.hold) >= 0.5f;
    // A navigation or popup release has no lift sample and never throws.
    if (liftMs < 0 || get(keys_.marble) < 0.5f)
        return;
    const auto* v = view();
    if (v == nullptr || ! v->fling)
        return;
    // Measure just the end of this stroke, using input timestamps even
    // when several samples arrive in one UI frame. A pause catches it.
    const auto recent = [&](std::size_t n) -> const TrailPoint& {
        return stroke_[(strokePoints_ - n) % stroke_.size()];
    };
    const auto& end = recent(1);
    const double pause = liftMs - end.ms;
    if (pause < 0.0)
        return;
    // Keep the same speed and direction as DECK for every flick the original window recognises.
    // Only the master can look farther back when dense samples hide a flick inside the tap slop.
    constexpr std::size_t kOriginalSamples = 16;
    const auto count = std::min(strokePoints_, stroke_.size());
    const auto area = travel();
    const auto distanceFrom = [&](const TrailPoint& p) {
        return std::hypot((end.x - p.x) * area.w, (end.y - p.y) * area.h);
    };
    std::size_t n = 1;
    while (n < count && end.ms - recent(n + 1).ms <= 85.0)
    {
        if (n == kOriginalSamples && (keys_.view != kXyFxKeys.view || distanceFrom(recent(n)) > kTapSlop))
            break;
        ++n;
    }
    const auto& start = recent(n);
    const float dx = end.x - start.x, dy = end.y - start.y;
    const float distance = distanceFrom(start);
    if (distance <= kTapSlop || pause >= 95.0)
    {
        if (base::xy::gravity(get(keys_.gravity)) == base::xy::Gravity::On)
            v->fling(0, 0); // drop from rest, ignoring lift wobble
        return;
    }
    // Cap the vector in screen space so even a fast diagonal keeps its angle.
    // Ease into a gentle roll just beyond the panel's tap slop.
    const float rate = 1000.0f / static_cast<float>(std::max(16.0, end.ms - start.ms));
    const float coast = static_cast<float>(std::min(1.0, (95.0 - pause) / 70.0));
    const float strength = std::min(1.0f, (distance - kTapSlop) / kTapSlop);
    const float scale = std::min(rate, 2000.0f / distance) * coast * strength;
    v->fling(dx * scale, dy * scale);
}

// ---- the picture ----

int XyPadSurface::pulse(double nowMs, bool plays) const
{
    if (! plays)
        return 0;
    if (host_->state().reduceMotion)
        return 6;
    const auto step = padTick(nowMs) % kPulseTicks;
    return 1 + static_cast<int>(std::min(step, kPulseTicks - step) / 2);
}

std::uint64_t XyPadSurface::trailTick(double nowMs) const
{
    return nowMs - lastMoveMs_ < kTrailMs ? padTick(nowMs) : noTrail;
}

bool XyPadSurface::dirty(double nowMs, bool plays) const
{
    return get(keys_.x) != drawnX_ || get(keys_.y) != drawnY_ || pulse(nowMs, plays) != drawnPulse_ ||
           trailTick(nowMs) != drawnTrailTick_;
}

void XyPadSurface::draw(DrawList& dl, const UiContext& ctx, bool plays) const
{
    const auto& p = ctx.palette;
    const float x = get(keys_.x), y = get(keys_.y);
    const bool marble = get(keys_.marble) >= 0.5f;
    if (marble && ! touching_ && drawnX_ >= 0 && (drawnX_ != x || drawnY_ != y) && ! host_->state().reduceMotion)
        addTrail(x, y, ctx.nowMs);
    drawnX_ = x;
    drawnY_ = y;
    drawnPulse_ = pulse(ctx.nowMs, plays);
    drawnTrailTick_ = trailTick(ctx.nowMs);
    const bool on = drawnPulse_ != 0;
    const float glow = static_cast<float>(drawnPulse_) * 0.01f;
    dl.fill(area_, p.surface1, tk::radiusM);
    dl.stroke(area_, on ? p.accent : p.border, 1, tk::radiusM);
    for (int i = 1; i < 8; ++i)
    {
        const float gx = area_.x + area_.w * static_cast<float>(i) / 8;
        const float gy = area_.y + area_.h * static_cast<float>(i) / 8;
        const auto c = i == 4 ? p.borderStrong : p.border;
        draw::vline(dl, gx, area_.y + 1, area_.y + area_.h - 1, c);
        draw::hline(dl, area_.x + 1, area_.x + area_.w - 1, gy, c);
    }
    char yName[48], xName[48];
    const auto ly = knobLabel(knobY()), lx = knobLabel(knobX());
    std::snprintf(yName, sizeof yName, "Y \xC2\xB7 %.*s", static_cast<int>(ly.size()), ly.data());
    std::snprintf(xName, sizeof xName, "X \xC2\xB7 %.*s", static_cast<int>(lx.size()), lx.data());
    dl.text(area_.x + 16, area_.y + 22, Align::Left, TextStyleId::Caption, p.text2, yName);
    dl.text(area_.x + area_.w - 16, area_.y + area_.h - 20, Align::Right, TextStyleId::Caption, p.text2, xName);
    if (const auto* e = info(); e != nullptr && e->hasReverse && knobY() == 1) // LOOPER: Y on DIRECTION
    {
        const float cy = area_.y + area_.h / 2;
        dl.text(area_.x + area_.w - 16, cy - 14, Align::Right, TextStyleId::Caption, p.warn, "\xE2\x86\x91 REVERSE");
        dl.text(area_.x + area_.w - 16, cy + 14, Align::Right, TextStyleId::Caption, p.text3, "\xE2\x86\x93 FORWARD");
    }

    const auto area = small() || marble ? travel() : area_;
    for (const auto& t : trail_) // the fading trail of the finger
    {
        const double age = ctx.nowMs - t.ms;
        if (t.ms < 0 || age < 0 || age > kTrailMs)
            continue;
        const float a = 1.0f - static_cast<float>(age / kTrailMs), r = 3 + 6 * a;
        const float tx = area.x + t.x * area.w, ty = area.y + (1 - t.y) * area.h;
        dl.fill({tx - r, ty - r, 2 * r, 2 * r}, theme::withOpacity(p.accent, 0.5f * a), r);
    }
    const float fx = area.x + x * area.w, fy = area.y + (1 - y) * area.h;
    const auto ink = on ? p.accent : p.text3;
    dl.fill({area_.x + 1, fy - 0.5f, area_.w - 2, 1}, theme::withOpacity(ink, 0.35f));
    dl.fill({fx - 0.5f, area_.y + 1, 1, area_.h - 2}, theme::withOpacity(ink, 0.35f));
    if (on)
    {
        // Pulse only this small fill. Changing the outline would invalidate the whole pad on each tick.
        const float r = marble ? 26.0f : 44.0f;
        const float cx = std::clamp(fx, area_.x + r, area_.x + area_.w - r);
        const float cy = std::clamp(fy, area_.y + r, area_.y + area_.h - r);
        dl.fill({cx - r, cy - r, 2 * r, 2 * r}, theme::withOpacity(p.accent, 0.07f + glow), r);
    }
    if (marble)
    {
        dl.fill({fx - kBall, fy - kBall, 2 * kBall, 2 * kBall}, ink, kBall);
        dl.fill({fx - 14, fy - 14, 25, 25}, theme::withOpacity(p.playhead, 0.22f), 12.5f);
        dl.fill({fx - 9, fy - 10, 9, 9}, theme::withOpacity(p.playhead, 0.85f), 4.5f);
    }
    else
    {
        const float ring = small() ? kBall : 30.0f, dot = small() ? 6.0f : 9.0f;
        dl.stroke({fx - ring, fy - ring, 2 * ring, 2 * ring}, ink, 2, ring);
        dl.fill({fx - dot, fy - dot, 2 * dot, 2 * dot}, ink, dot);
    }
    // Leave a free throw unobstructed. Both fixed readouts follow it.
    if (on && (! marble || touching_))
    {
        char tag[48];
        const auto a = knobText(knobX(), x, 0), b = knobText(knobY(), y, 1);
        std::snprintf(tag, sizeof tag, "%.*s \xC2\xB7 %.*s", static_cast<int>(a.size()), a.data(),
                      static_cast<int>(b.size()), b.data());
        const float w = ctx.measure ? ctx.measure(TextStyleId::Label, tag) + 24 : 148;
        float tx = fx + 40, ty = fy - 52;
        if (tx + w > area_.right() - 8)
            tx = fx - 40 - w;
        tx = std::max(tx, area_.x + 8); // a small pad has no room for it beside the finger
        if (ty < area_.y + 8)
            ty = fy + 22;
        dl.fill({tx, ty, w, 30}, p.surface3, tk::radiusS);
        dl.text(tx + w / 2, CapMid{ty + 15}, Align::Centre, TextStyleId::Label, p.text1, tag);
    }
}
} // namespace gui::screens
