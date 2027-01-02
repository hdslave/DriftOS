#include "gui/screens/trackmenu/DeckWave.h"

#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gui::screens
{
namespace tk = ::gui::tokens;
using metering::fadeOf;
using metering::opacityOf;

namespace
{
constexpr float px = DeckWave::kPixel;

// A mark `width` pixels wide around pixel `x` of `all`, with a pixel of the ground on both sides.
void mark(DrawList& dl, RectF in, int all, double x, int width, std::uint32_t ink, std::uint32_t ground)
{
    const double left = std::clamp(x - width / 2, 0.0, static_cast<double>(all - width));
    const float at = in.x + static_cast<float>(left) * px, w = static_cast<float>(width) * px;
    dl.fill({at - px, in.y, w + 2 * px, in.h}, ground);
    dl.fill({at, in.y, w, in.h}, ink);
}
} // namespace

DeckWave::DeckWave(ScreenHost* host, float x, float y, int width, int near) noexcept
    : host_(host), width_(width), rows_(near), near_ {x, y, static_cast<float>(width) * px, static_cast<float>(near) * px},
      whole_ {x, y + static_cast<float>(near + DeckPicture::kGap) * px, near_.w, DeckPicture::kWhole * px}
{
}

// ---- a finger ----

void DeckWave::hand(bool on) { host_->command({kDeckGrab, on ? 1 : 0}); }

// The finger has the song. `settled`: it follows from here on; else once the finger has moved on from `x`.
void DeckWave::take(float x, bool settled)
{
    grip_ = Grip::Hand;
    fromX_ = x;
    settled_ = settled;
    hand(true);
}

float DeckWave::aimAt(float x) const noexcept { return std::clamp((x - whole_.x) / whole_.w, 0.0f, 1.0f); }

void DeckWave::press(const DeckView& v, float x, float y, Grip grip, double nowMs)
{
    drop();
    grip_ = v.ready() ? grip : Grip::Rest;
    downMs_ = nowMs;
    fromX_ = x_ = x;
    fromY_ = y;
    settled_ = false;
    if (grip_ == Grip::Aim)
        aim_ = aimAt(x);
}

void DeckWave::tick(double nowMs)
{
    if (grip_ == Grip::Touch && nowMs - downMs_ >= kHoldMs)
        take(x_, false); // what it drifted until now does not move the song
}

void DeckWave::drag(const DeckView& v, float x, float y, double nowMs)
{
    tick(nowMs);
    x_ = x;
    const float by = x - fromX_;
    switch (grip_)
    {
    case Grip::Rest:
        if (v.ready() && touch::pastTap(by, y - fromY_))
            take(x, true); // from here on: the song does not jump by what a tap may wander
        break;
    case Grip::Touch:
        if (std::abs(by) >= kSetOff)
            take(x, true);
        break;
    case Grip::Hand:
        if (! settled_)
        {
            if (std::abs(by) < kSettle)
                break;
            settled_ = true;
            fromX_ += std::copysign(kSettle, by);
        }
        if (v.wave.perSecond > 0)
            host_->command({kDeckDrag, static_cast<int>(std::lround(static_cast<double>((fromX_ - x) / px) /
                                                                    v.wave.perSecond * kDeckDragSpan))});
        break;
    case Grip::Aim:
        settled_ = settled_ || touch::pastTap(by, 0) || (nowMs - downMs_ >= kHoldMs && std::abs(by) >= kSettle);
        if (settled_)
            aim_ = aimAt(x);
        break;
    case Grip::None: break;
    }
}

bool DeckWave::lift()
{
    const auto was = grip_;
    const float to = aim_;
    drop();
    if (was == Grip::Aim)
        host_->command({kDeckSeek, static_cast<int>(std::lround(to * static_cast<float>(kDeckSeekSpan)))});
    return was == Grip::Rest || was == Grip::Touch;
}

void DeckWave::drop()
{
    if (std::exchange(grip_, Grip::None) == Grip::Hand)
        hand(false);
    aim_ = -1;
}

double DeckWave::seconds(const DeckView& v) const noexcept
{
    return aim_ >= 0 ? static_cast<double>(aim_) * v.length : v.seconds;
}

// ---- the picture ----

bool DeckWave::dirty(const DeckView& v, double nowMs) const noexcept
{
    return v.ready() && (picture_ == nullptr || picture_->dirty(v, nowMs) || marksOf(v) != drawn_ ||
                         grip_ == Grip::Touch); // (tick)
}

void DeckWave::draw(DrawList& dl, const UiContext& ctx, const DeckView& v, std::uint32_t colour)
{
    const auto& p = ctx.palette;
    const auto ground = draw::plotPanelInk(p) | 0xFF000000u, ink = colour | 0xFF000000u;
    if (picture_ == nullptr)
        picture_ = std::make_unique<DeckPicture>(width_, rows_);
    picture_->update(v, ctx, {ground, theme::mix(ground, ink, 0.55f), ink, theme::mix(ink, p.text1, 0.75f)});
    dl.image(near_, picture_->near(), opacityOf(p));
    dl.image(whole_, picture_->whole(), opacityOf(p));
    drawn_ = marksOf(v);

    const auto fade = fadeOf(p);
    // The whole song: what has gone by is dimmed.
    const auto pixel = [&](double fraction) {
        return static_cast<int>(std::lround(std::clamp(fraction, 0.0, 1.0) * width_));
    };
    const int at = pixel(static_cast<double>(v.fraction()));
    if (at > 0)
        dl.fill({whole_.x, whole_.y, static_cast<float>(at) * px, whole_.h}, theme::withOpacity(ground, 0.6f * fade));
    loop(dl, ctx, v, ground);
    marks(dl, ctx, v);
    const auto groundInk = theme::withOpacity(ground, fade);
    mark(dl, near_, width_, picture_->playhead(), 2, p.playhead, groundInk);
    mark(dl, whole_, width_, at, 2, p.playhead, groundInk);
    if (aim_ >= 0)
        mark(dl, whole_, width_, pixel(static_cast<double>(aim_)), 2, p.accent, groundInk);
}

// The loop as a band between its two ends in both parts, grey once it is left (RELOOP starts it again); and where the
// song would be by now with SLIP.
void DeckWave::loop(DrawList& dl, const UiContext& ctx, const DeckView& v, std::uint32_t ground) const
{
    const auto& p = ctx.palette;
    const auto& l = v.loop;
    if (v.length <= 0 || v.wave.perSecond <= 0)
        return;
    const auto part = [&](RectF r, auto pixelAt) {
        const auto line = [&](double seconds, std::uint32_t ink) {
            if (const double x = pixelAt(seconds); x >= 0 && x < width_)
                mark(dl, r, width_, x, 2, ink, ground);
        };
        if (l.in >= 0)
        {
            const auto ink = l.active || l.pending() ? p.warn : p.text3;
            const double first = std::max(0.0, pixelAt(l.in));
            const double last = l.active ? std::min(static_cast<double>(width_), pixelAt(l.out)) : 0;
            if (last > first)
            {
                RectF band {r.x + static_cast<float>(first) * px, r.y, static_cast<float>(last - first) * px, r.h};
                dl.fill(band, theme::withOpacity(ink, 0.16f));
                band.h = 3 * px;
                dl.fill(band, ink);
            }
            line(l.in, ink);
            if (l.out > l.in)
                line(l.out, ink);
        }
        if (l.returning >= 0)
            line(l.returning, p.accent);
    };
    part(near_, [&](double t) { return picture_->pixelOf(v, t); });
    part(whole_, [&](double t) { return std::round(std::min(t / v.length, 1.0) * (width_ - 1)); });
}

// The beats at the edges of the near part, a bar's first one longer; CUE and the hot cues as lines with their names, and
// between the two parts at their places in the whole song.
void DeckWave::marks(DrawList& dl, const UiContext& ctx, const DeckView& v) const
{
    const auto& p = ctx.palette;
    constexpr double kClosest = 6; // pixels between two beats that are still shown
    const double left = v.seconds - picture_->playhead() / v.wave.perSecond, span = width_ / v.wave.perSecond;
    if (v.beat > 0 && v.beat * v.wave.perSecond >= kClosest)
        for (auto n = static_cast<std::int64_t>(std::floor((left - v.downbeat) / v.beat));; ++n)
        {
            const double t = v.downbeat + static_cast<double>(n) * v.beat;
            if (t > left + span + v.beat)
                break;
            const auto x = picture_->pixelOf(v, t);
            if (x < 0 || x >= width_ || t < 0 || t > v.length)
                continue;
            const bool bar = n % 4 == 0;
            const float w = bar ? 2 * px : px, h = (bar ? 12.0f : 6.0f) * px, at = near_.x + static_cast<float>(x) * px;
            const auto ink = bar ? p.text1 : p.text2;
            dl.fill({at, near_.y, std::min(w, near_.right() - at), h}, ink);
            dl.fill({at, near_.bottom() - h, std::min(w, near_.right() - at), h}, ink);
        }

    const auto place = [&](double t, std::string_view name, std::uint32_t ink, bool low) {
        if (t < 0)
            return;
        constexpr float w = 22, h = 20;
        if (const auto x = picture_->pixelOf(v, t); x > -14 && x < width_)
        {
            const float at = near_.x + static_cast<float>(x) * px, from = std::max(at, near_.x);
            if (x >= 0)
                dl.fill({at, near_.y, std::min(px, near_.right() - at), near_.h}, ink);
            if (const float room = std::min(at + w, near_.right()) - from; room >= w - 1) // whole, or not at all
            {
                const RectF chip {from, low ? near_.bottom() - h : near_.y, w, h};
                dl.fill(chip, ink);
                dl.text(chip.x + w / 2, CapMid {chip.y + h / 2}, Align::Centre, TextStyleId::Caption, theme::trackLabelInk(p), name);
            }
        }
        if (v.length > 0)
        {
            const float at = std::floor(static_cast<float>(t / v.length) * static_cast<float>(width_ - 2)) * px;
            dl.fill({whole_.x + at, whole_.y - (DeckPicture::kGap - 1) * px, 3 * px, (DeckPicture::kGap - 2) * px}, ink);
        }
    };
    place(v.cue, "C", p.warn, true);
    for (int i = 0; i < base::kPads; ++i)
    {
        const auto cue = v.hotCues[static_cast<std::size_t>(i)];
        if (cue < 0)
            continue;
        FixedText<4> name; // lint-ok: text size
        name.format("%d", i + 1);
        place(cue, name.view(), theme::trackColour(p, DeckView::colourOf(i)), false);
    }
}
} // namespace gui::screens
