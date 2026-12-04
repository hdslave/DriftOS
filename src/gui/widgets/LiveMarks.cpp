#include "gui/widgets/LiveMarks.h"

#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <cmath>

namespace gui::live
{
namespace
{
constexpr float kPi = 3.14159265f;
float angle(float v) noexcept { return (0.75f + 1.5f * std::clamp(v, 0.0f, 1.0f)) * kPi; }
} // namespace

std::uint32_t ink(const tokens::Palette& p, bool grey) noexcept
{
    return grey ? p.text3 : p.accent;
}

void trackMark(DrawList& dl, const tokens::Palette& p, float tx, float tw, float ty, float t, float heard, bool grey)
{
    const float a = tx + tw * std::clamp(t, 0.0f, 1.0f), b = tx + tw * std::clamp(heard, 0.0f, 1.0f);
    if (std::fabs(b - a) < 1.0f)
        return;
    const auto c = ink(p, grey);
    dl.fill({std::min(a, b), ty, std::fabs(b - a), 2}, theme::withOpacity(c, 0.6f), 1);
    dl.fill({b - 2, ty - 5, 4, 12}, c, 2);
}

void dot(DrawList& dl, const tokens::Palette& p, float x, float y, float size)
{
    const float halo = size + 6, rim = size + 2;
    dl.fill({x - halo / 2, y - halo / 2, halo, halo}, theme::withOpacity(p.accent, 0.35f), halo / 2);
    dl.fill({x - rim / 2, y - rim / 2, rim, rim}, p.bg, rim / 2); // a 1 lpx rim: the dot reads on a same-hue arc
    dl.fill({x - size / 2, y - size / 2, size, size}, p.accent, size / 2);
}

void arcDot(DrawList& dl, const tokens::Palette& p, float cx, float cy, float r, float set, float heard, float size)
{
    const float a = angle(heard);
    if (std::fabs(a - angle(set)) * r < 1.5f)
        return;
    dot(dl, p, cx + r * std::cos(a), cy + r * std::sin(a), size);
}

void faderMark(DrawList& dl, const tokens::Palette& p, float x, float w, float ySet, float yHeard)
{
    if (std::fabs(yHeard - ySet) < 1.0f)
        return;
    const float cx = x + w / 2;
    dl.fill({cx - 1, std::min(ySet, yHeard), 2, std::fabs(yHeard - ySet)}, theme::withOpacity(p.accent, 0.6f), 1);
    dl.fill({x - 2, yHeard - 2.5f, w + 4, 5}, p.bg, 1.5f);
    dl.fill({x - 1, yHeard - 1.5f, w + 2, 3}, p.accent, 1.0f);
}

void channelStrip(DrawList& dl, const UiContext& ctx, const ChannelStripModel& m, bool classic)
{
    if (! m.hasLive || m.midi)
        return;
    const auto& p = ctx.palette;
    const bool output = m.variant == ChannelStripModel::Variant::Output;
    if (classic)
    {
        const auto layout = ChannelStrip::mixerLayout(m.track, true, m.showHold);
        const float cx = layout.strip.x + layout.strip.w / 2;
        constexpr float r = 13.4f;
        arcDot(dl, p, cx, 193.6f, r, m.send01, m.liveSend01, 6);
        arcDot(dl, p, cx, 235.2f, r, 0.5f + 0.5f * m.pan, 0.5f + 0.5f * m.livePan, 6);
        // The well and the fader pointer of Meter::drawClassicMixerBars: the mark spans the two bars, left of the
        // pointer (6.4 lpx).
        const RectF well {layout.strip.x + 4.8f, layout.meter.y, 44.8f, layout.meter.h};
        const float inset = Meter::kClassicFaderInset, travel = well.h - 2 * inset, pad = Meter::kClassicPadding;
        const auto y = [&](float v) { return well.bottom() - inset - std::clamp(v, 0.0f, 1.0f) * travel; };
        faderMark(dl, p, well.x + pad, well.w - 2 * pad - 6.4f, y(m.volume01), y(m.liveVolume01));
        return;
    }
    const auto r = ChannelStrip::rect(m.track);
    const float cx = r.x + ChannelStrip::kW / 2;
    if (! output)
        arcDot(dl, p, cx, 192, 12, m.send01, m.liveSend01, 6);
    arcDot(dl, p, cx, 228, 12, 0.5f + 0.5f * std::clamp(m.pan, -1.0f, 1.0f),
           0.5f + 0.5f * std::clamp(m.livePan, -1.0f, 1.0f), 6);
    const float top = m.showHold ? ChannelStrip::kMeterTopHold : ChannelStrip::kMeterTop;
    const auto y = [&](float db) { return meterY(db, top, ChannelStrip::kMeterBottom, ChannelStrip::kMeterTopDb); };
    faderMark(dl, p, r.x + (ChannelStrip::kW - ChannelStrip::kBarsW) / 2, ChannelStrip::kBarsW, y(m.faderDb),
              y(m.liveFaderDb));
}
} // namespace gui::live
