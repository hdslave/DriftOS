#include "gui/widgets/RingView.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/WaveformEditor.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
using base::capture::LiveState;
constexpr float kPlotX = 336, kPlotW = 840, kNowX = kPlotX + 630, kPitch = 3, kTop = 160, kBottom = 504;
constexpr float kWaveCy = 332, kWaveHalf = 140 * 0.92f; // the mockup's waveform(): h − 80, scale 0.92
constexpr float kRegionY = 188, kRegionH = 288;

// A dashed rectangle outline (6 on, 4 off) of `w` lpx: DrawList has no dash, so short fills.
void dashedRect(DrawList& dl, RectF r, float w, std::uint32_t c)
{
    for (float x = r.x; x < r.right(); x += 10)
    {
        const float len = std::min(6.0f, r.right() - x);
        dl.fill({x, r.y - w / 2, len, w}, c);
        dl.fill({x, r.bottom() - w / 2, len, w}, c);
    }
    for (float y = r.y; y < r.bottom(); y += 10)
    {
        const float len = std::min(6.0f, r.bottom() - y);
        dl.fill({r.x - w / 2, y, w, len}, c);
        dl.fill({r.right() - w / 2, y, w, len}, c);
    }
}
} // namespace

double RingView::framesPerColumn() const noexcept
{
    const double bpm = feed_.bpm > 1 ? feed_.bpm : 120.0;
    const double bar = 4.0 * 60.0 / bpm * feed_.sampleRate;
    return 8.0 * bar / kColumns;
}

float RingView::xOf(std::int64_t frame) const noexcept
{
    return kNowX + static_cast<float>(static_cast<double>(frame - now_) / framesPerColumn()) * kPitch;
}

void RingView::reset() noexcept
{
    for (auto& c : cache_)
        c = Column {};
    done_ = -1;
    built_ = 0;
}

const RingView::Column* RingView::find(std::int64_t index) const noexcept
{
    if (index < 0)
        return nullptr;
    const auto& c = cache_[static_cast<std::size_t>(index % kCache)];
    return c.index == index ? &c : nullptr;
}

float RingView::peakAt(std::int64_t frame) const noexcept
{
    const auto* c = find(static_cast<std::int64_t>(std::floor(static_cast<double>(frame) / fpc_)));
    return c != nullptr ? std::max(c->hi, -c->lo) : -1.0f;
}

void RingView::fold(std::int64_t from, std::int64_t to) noexcept
{
    const auto* ring = feed_.ring;
    while (from < to)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(kChunk, to - from));
        if (! ring->read(from, n, l_.data(), r_.data()))
            return; // overwritten meanwhile (or not written): the next update starts again from the head
        int i = 0;
        while (i < n)
        {
            const std::int64_t f = from + i;
            const auto index = static_cast<std::int64_t>(std::floor(static_cast<double>(f) / fpc_));
            const auto next = static_cast<std::int64_t>(std::ceil(static_cast<double>(index + 1) * fpc_));
            const int end = static_cast<int>(std::min<std::int64_t>(n, std::max<std::int64_t>(i + 1, next - from)));
            auto& c = column(index);
            if (c.index != index)
                c = Column {index, 0, 0};
            float lo = c.lo, hi = c.hi, power = 0;
            for (int k = i; k < end; ++k)
            {
                const float l = l_[static_cast<std::size_t>(k)], r = r_[static_cast<std::size_t>(k)];
                lo = std::min({lo, l, r});
                hi = std::max({hi, l, r});
                power += (l * l + r * r) * 0.5f;
            }
            c.lo = lo;
            c.hi = hi;
            c.power += power;
            c.frames += end - i;
            ++built_;
            i = end;
        }
        from += n;
    }
}

void RingView::update() noexcept
{
    built_ = 0;
    const auto* ring = feed_.ring;
    if (ring == nullptr || ring->capacity() == 0)
        return;
    const double fpc = framesPerColumn();
    if (fpc != fpc_ || sourceStart_ != feed_.sourceStart)
    {
        reset(); // a tempo or SOURCE change: rebuild only the current input
        sourceStart_ = feed_.sourceStart;
        fpc_ = fpc;
    }
    if (! feed_.playing && done_ >= 0)
    {
        // Stopped: the view is frozen (sampling.md "Transport stopped"); the ring and the engine's boundary move on
        // together, so the pending take stays where it is against the frozen NOW.
        next_ = feed_.nextCompleted || feed_.nextAt < 0 ? feed_.nextAt : now_ + (feed_.nextAt - ring->head());
        return;
    }
    now_ = ring->head();
    next_ = feed_.nextAt;
    const auto window = static_cast<std::int64_t>(std::ceil(fpc_ * (kPast + 1)));
    std::int64_t from = std::max<std::int64_t>({done_, now_ - window, ring->oldest(), sourceStart_});
    if (from < 0)
        from = 0;
    fold(from, now_);
    done_ = now_;
}

void RingView::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, kRect, tk::radiusM);
    if (feed_.ring == nullptr || fpc_ <= 0)
        return;
    const double bar = fpc_ * kColumns / 8.0;
    // Bar lines (play 35 %) at the transport's bar starts, labelled by their distance from NOW.
    const double barPos = feed_.ppq / 4.0, frac = barPos - std::floor(barPos);
    const auto lastBar = now_ - static_cast<std::int64_t>(std::llround(frac * bar));
    const auto lineInk = theme::withOpacity(p.play, 0.35f);
    char label[8];
    for (int b = -7; b <= 2; ++b)
    {
        const float x = xOf(lastBar + static_cast<std::int64_t>(std::llround(b * bar)));
        if (x < kPlotX - 0.5f || x > kPlotX + kPlotW + 0.5f)
            continue;
        dl.fill({x - 0.5f, kTop, 1, kBottom - kTop}, lineInk);
        const bool atNow = std::fabs(x - kNowX) < 1.0f;
        const float barPx = static_cast<float>(bar / fpc_) * kPitch, d = (x - kNowX) / barPx;
        const int rel = d < 0 ? -static_cast<int>(std::ceil(-d - 0.01f)) : static_cast<int>(std::ceil(d - 0.01f));
        if (atNow || x + 30 > kPlotX + kPlotW)
            continue;
        std::snprintf(label, sizeof label, "%+d", rel);
        dl.text(x + 6, 172, Align::Left, TextStyleId::Caption, p.text3, label);
    }
    dl.text(kNowX + 6, 172, Align::Left, TextStyleId::Caption, p.text1, "NOW");
    // The input up to NOW: text-2 columns, the take's own columns in the track colour while it records.
    draw::hline(dl, kPlotX, kNowX, kWaveCy, p.border);
    const auto nowIndex = static_cast<std::int64_t>(std::floor(static_cast<double>(now_) / fpc_));
    const bool taking = feed_.state == static_cast<int>(LiveState::Recording) && feed_.takeLength > 0;
    const std::int64_t t0 = feed_.takeStart, t1 = feed_.takeStart + feed_.takeLength;
    const auto look = WaveLook::of(ctx, 0.012f);
    const auto fade = static_cast<float>(std::clamp((fpc_ - 4.0) / 12.0, 0.0, 1.0));
    for (std::int64_t k = nowIndex - kPast; k < nowIndex; ++k)
    {
        const auto* c = find(k);
        if (c == nullptr)
            continue;
        const float x = xOf(static_cast<std::int64_t>((static_cast<double>(k) + 0.5) * fpc_));
        if (x < kPlotX || x > kNowX)
            continue;
        const auto mid = static_cast<std::int64_t>((static_cast<double>(k) + 0.5) * fpc_);
        const auto ink = taking && mid >= t0 && mid < t1 ? feed_.colour : p.text2;
        float hi = std::min(1.0f, c->hi), lo = std::max(-1.0f, c->lo);
        if (look.style == WaveStyle::TwoTone) // WAVEFORM STYLE TWO TONE (WaveformEditor.h WaveLook)
        {
            if ((hi - lo) * 0.5f < look.minHalf)
            {
                const float m = (hi + lo) * 0.5f;
                lo = m - look.minHalf;
                hi = m + look.minHalf;
            }
            std::uint32_t muted = 0, strong = 0;
            waveTones(ink, look.lightPlot, muted, strong);
            const float rms = c->frames > 0 ? std::sqrt(c->power / static_cast<float>(c->frames)) * fade : 0.0f;
            const float top = kWaveCy - hi * kWaveHalf, bottom = kWaveCy - lo * kWaveHalf;
            const float cTop = std::max(top, kWaveCy - rms * kWaveHalf);
            const float cBottom = std::min(bottom, kWaveCy + rms * kWaveHalf);
            if (cTop > top || cBottom < bottom)
                dl.fill({x - kPitch / 2, top, kPitch, bottom - top}, muted);
            if (cBottom > cTop)
                dl.fill({x - kPitch / 2, cTop, kPitch, cBottom - cTop}, strong);
            continue;
        }
        const float top = kWaveCy - hi * kWaveHalf, bottom = kWaveCy - lo * kWaveHalf;
        dl.fill({x - 0.9f, top, 1.8f, std::max(1.0f, bottom - top)}, ink);
    }
    // Show what REC can grab, what is recording, or the loop. Both ends come from the engine's window.
    const auto state = static_cast<LiveState>(feed_.state);
    const bool showNext = state == LiveState::Armed || state == LiveState::Idle ||
                          (feed_.retro && feed_.nextCompleted && state != LiveState::Recording);
    std::int64_t r0 = -1, r1 = -1;
    if (showNext)
    {
        if (feed_.nextLength > 0 && feed_.nextAt >= 0)
        {
            r0 = feed_.retro ? next_ - feed_.nextLength : next_;
            r1 = r0 + feed_.nextLength;
        }
    }
    else if (feed_.takeLength > 0)
    {
        r0 = t0;
        r1 = t1;
    }
    if (r1 > r0)
    {
        const float x0 = std::max(kPlotX, xOf(r0)), x1 = std::min(kPlotX + kPlotW, xOf(r1));
        if (x1 > x0)
        {
            const RectF region {x0, kRegionY, x1 - x0, kRegionH};
            const bool looping = ! showNext && (state == LiveState::Looping || state == LiveState::LoopPending);
            dl.fill(region, theme::withOpacity(looping ? feed_.colour : p.rec, 0.12f));
            if (! looping)
                dashedRect(dl, region, 1.5f, p.rec);
            if (showNext)
            {
                char cap[24];
                const auto bars = static_cast<double>(feed_.nextBars);
                std::snprintf(cap, sizeof cap, bars < 1 ? "%.2g BAR" : (bars == 1 ? "%.0f BAR" : "%.0f BARS"), bars);
                dl.text(x0 + (x1 - x0) / 2, kWaveCy, Align::Centre, TextStyleId::Label, p.text2, cap);
            }
        }
    }
    dl.fill({kNowX - 1, kTop, 2, kBottom - kTop}, p.playhead);
    if (feed_.retro) // the mode, while it is on (bottom left, clear of the bar labels and the take region)
    {
        constexpr RectF tag {kPlotX + 8, kRegionY + kRegionH + 4, 64, 22};
        dl.fill(tag, p.accentWeak, tk::radiusXs); // the source tags' look (gui/popups/SourceButton.h)
        dl.text(tag.x + tag.w / 2, CapMid {tag.y + tag.h / 2}, Align::Centre, TextStyleId::Caption, p.accent, "RETRO");
    }
    // The chip right of NOW (countdown, state).
    char chip[40];
    chip[0] = 0;
    if (state == LiveState::Armed || state == LiveState::Idle)
    {
        // Stopped at the top, the boundary is PLAY's first frame (RETRO: the window is the REC LENGTH before PLAY).
        // Paused mid-pattern or counting in (PPQ < 0), it is ahead of the frozen NOW: the distance, as while playing.
        const double away = static_cast<double>(std::max<std::int64_t>(next_ - now_, 0)) / bar;
        const double shown = std::round(away * 10.0) / 10.0; // as %.1f prints it
        if (! feed_.nextCompleted && ! feed_.playing && (feed_.nextAt < 0 || (feed_.ppq >= 0.0 && away < 1.0 / 32.0)))
            std::snprintf(chip, sizeof chip, feed_.retro ? "ENDS WITH PLAY" : "STARTS WITH PLAY");
        else if (! feed_.nextCompleted && state == LiveState::Armed && feed_.nextAt >= 0)
            std::snprintf(chip, sizeof chip, shown > 1.0 ? "REC IN %.1f BARS" : "REC IN %.1f BAR", away);
    }
    else if (state == LiveState::Recording && feed_.takeLength > 0)
    {
        // In the take's own bars (the engine's: its tempo, a halved 8 BARS), not the view's; MANUAL: so far.
        const auto elapsed = static_cast<double>(std::clamp<std::int64_t>(now_ - t0, 0, feed_.takeLength));
        // BAR up to one, BARS above (the take's length; MANUAL: the bars so far, as printed).
        if (feed_.takeBars > 0)
            std::snprintf(chip, sizeof chip,
                          feed_.takeBars > 1.0f ? "\xE2\x97\x8F REC %.1f / %g BARS" : "\xE2\x97\x8F REC %.1f / %g BAR",
                          elapsed / static_cast<double>(feed_.takeLength) * static_cast<double>(feed_.takeBars),
                          static_cast<double>(feed_.takeBars));
        else
            std::snprintf(chip, sizeof chip,
                          std::round(elapsed / bar * 10.0) > 10.0 ? "\xE2\x97\x8F REC %.1f BARS"
                                                                  : "\xE2\x97\x8F REC %.1f BAR",
                          elapsed / bar);
    }
    if (chip[0] != 0)
    {
        dl.fill({kNowX + 12, 440, 184, 28}, p.surface3, tk::radiusS);
        dl.text(kNowX + 24, 454, Align::Left, TextStyleId::Label, p.rec, chip);
    }
}

void TakeStrip::draw(DrawList& dl, const UiContext& ctx, const TakeStripModel& m)
{
    const auto& p = ctx.palette;
    auto r = kRect;
    if (! m.name.empty())
        r.w = kRename.x - r.x - 8;
    draw::plotPanel(dl, p, r, tk::radiusS);
    dl.text(r.x + 16, r.y + 18, Align::Left, TextStyleId::Caption, p.text3, "LAST TAKE");
    if (! m.name.empty())
    {
        char fit[256];
        const auto name = TrackTile::middleTruncate(m.name, r.w - 300, TextStyleId::Label, ctx.measure, fit, sizeof fit);
        dl.text(r.x + 136, r.y + 18, Align::Left, TextStyleId::Label, p.text1, name);
        dl.text(r.right() - 16, r.y + 18, Align::Right, TextStyleId::Caption, p.text2, m.caption);
    }
    if (! m.hasTake)
        return;
    const float x0 = r.x + 24, w = r.w - 48;
    const float tx = x0 + w * static_cast<float>(std::clamp(m.take0, 0.0, 1.0));
    const float tw = std::max(4.0f, w * static_cast<float>(std::clamp(m.take1, 0.0, 1.0) - std::clamp(m.take0, 0.0, 1.0)));
    dl.fill({tx, r.y + 28, tw, 28}, theme::withOpacity(m.colour, 0.35f), tk::radiusXs);
    const float nx = tx + w * static_cast<float>(m.nudge);
    dl.stroke({nx, r.y + 28, tw, 28}, p.text1, 2, tk::radiusXs);
    if (m.name.empty())
        dl.text(tx + tw + 20, r.y + 42, Align::Left, TextStyleId::Caption, p.text2, m.caption);
}
} // namespace gui
