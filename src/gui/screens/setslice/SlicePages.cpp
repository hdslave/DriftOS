#include "gui/screens/setslice/SlicePages.h"

#include "gui/screens/ampenvelope/Mode2000View.h"

#include "gui/core/Feeds.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gui::screens::slice
{
namespace tk = ::gui::tokens;

int View::sliceAt(std::int64_t frame) const noexcept
{
    const auto after = std::upper_bound(starts.begin(), starts.end(), frame) - starts.begin();
    return std::max(0, static_cast<int>(after) - 1);
}

// ---- Sound ----
void Sound::press(ScreenHost& host, const View& v, int slice)
{
    wantMs_ = untilMs_ = -1;
    sounding_ = host.command({"slice.play", v.track, slice, 1});
}

void Sound::strike(ScreenHost& host, const View& v, double nowMs)
{
    press(host, v, v.selected);
    heardMs_ = nowMs;
    untilMs_ = nowMs + kHearMs;
}

void Sound::release(ScreenHost& host)
{
    wantMs_ = untilMs_ = -1;
    if (std::exchange(sounding_, false))
        host.command({"slice.play", 0, 0, 0});
}

void Sound::tick(ScreenHost& host, const View& v, bool listen, double nowMs)
{
    if (wantMs_ >= 0 && nowMs >= wantMs_)
    {
        wantMs_ = -1;
        if (listen && ! host.state().playing && v.shows == Shows::Slices) // no extra hits in a pattern that plays
            strike(host, v, nowMs);
    }
    if (untilMs_ >= 0 && nowMs >= untilMs_)
        release(host);
}

// ---- Desk ----
View Desk::view() const
{
    View v;
    v.track = (host.state().selectedTrack - 1) & (base::kTracks - 1);
    const int track = v.track + 1;
    if (trackMode(host, track) != 0)
    {
        v.shows = Shows::OtherTrack;
        return v;
    }
    const auto* s = host.viewAs<SliceView>("slices");
    v.scene = s != nullptr ? s->scene : 0;
    v.sample = sampleOf(host, track);
    if (v.sample.empty() || s == nullptr || s->starts.empty())
    {
        const bool named = s != nullptr && ! s->pads.empty() && ! s->pads[static_cast<std::size_t>(v.track)].empty;
        v.shows = ! named ? Shows::NoSample : s->loading ? Shows::Loading : Shows::Missing;
        return v;
    }
    v.shows = Shows::Slices;
    v.slices = s;
    v.frames = v.sample.frames;
    v.rate = v.sample.sampleRate > 0 ? v.sample.sampleRate : base::kEngineRate;
    v.starts = s->starts.first(std::min<std::size_t>(s->starts.size(), base::kSlices));
    auto& at = place();
    if (std::exchange(at.frames, v.frames) != v.frames) // a line and a zoom made for another sample
    {
        at.line = -1;
        at.zoom = 1;
        at.centre = 0.5;
    }
    v.selected = std::clamp(at.slice, 0, v.count() - 1);
    if (v.selected < v.bank() || v.selected >= v.bank() + kBank) // an UNDO or another scene brought other slices to the pads
    {
        at.slice = v.selected = std::min(v.bank() + v.selected % kBank, v.count() - 1);
        at.line = -1;
    }
    if (amp2000::on(host, track))
        v.silent = amp2000::silentSlices([&](std::string_view id, float fallback) { return trackParam(host, id, track, fallback); },
                                         v.sample, v.starts, v.slices->pitchCents);
    return v;
}

std::function<bool()> sameScene(ScreenHost& h)
{
    const auto scene = [&h] {
        const auto* s = h.viewAs<SliceView>("slices");
        return s != nullptr ? s->scene : 0;
    };
    return [&h, scene, asked = scene()] {
        if (scene() == asked)
            return true;
        h.showToast("Another scene is on now. Nothing was replaced");
        return false;
    };
}

void Desk::followPads() const
{
    const auto* s = host.viewAs<SliceView>("slices");
    auto& at = place();
    if (s == nullptr || s->hitSerial == 0 || std::exchange(at.seenHit, s->hitSerial) == s->hitSerial)
        return;
    if (s->lastPadSlice >= 0)
    {
        at.slice = s->lastPadSlice;
        at.line = -1;
    }
}

void Desk::select(const View& v, int slice, std::int64_t line) const
{
    auto& at = place();
    at.slice = std::clamp(slice, 0, v.count() - 1);
    at.line = line;
    if (at.slice < v.bank() || at.slice >= v.bank() + kBank)
        host.command({"slice.area", v.track, std::min(at.slice / kBank * kBank / v.slices->areaStride, v.slices->lastArea)});
}

void Desk::nextBank(const View& v) const
{
    const int next = v.bank() + kBank;
    select(v, next < v.count() ? next : 0);
}

bool Desk::zeroSnap() const { return trackFlag(host, "wave.zeroSnap", host.state().selectedTrack); }

int Desk::stretch() const
{
    return static_cast<int>(std::lround(trackParam(host, "playback.stretch", host.state().selectedTrack)));
}

// ---- drawing ----
void drawFitted(DrawList& dl, const UiContext& ctx, float cx, float cy, float room, std::initializer_list<TextStyleId> styles,
                std::uint32_t ink, std::string_view text)
{
    const auto style = fitStyle(ctx.measure, styles, text, room);
    char clipped[96];
    dl.text(cx, CapMid {cy}, Align::Centre, style, ink,
            TrackTile::middleTruncate(text, room, style, ctx.measure, clipped, sizeof clipped));
}

void drawKey(DrawList& dl, const UiContext& ctx, RectF r, const KeyLook& k)
{
    const auto& p = ctx.palette;
    const bool filled = k.primary && ! k.disabled && ! k.pressed;
    draw::controlFace(dl, p, r, k.disabled ? p.surface1 : k.pressed ? p.surface3 : filled ? p.accent : p.surface2, tk::radiusS);
    if (k.lamp >= 0)
        draw::toggleLamp(dl, p, {r.x + 16, r.y + 8, r.w - 32, 4}, k.lamp > 0, p.accent, k.disabled);
    const float top = k.lamp >= 0 && r.h < 80 ? r.y + 12 : r.y, cx = r.x + r.w / 2, cy = (top + r.bottom()) / 2, room = r.w - 16;
    const auto ink = k.disabled ? p.text3 : filled ? p.onAccent : p.text1;
    const float up = k.hint.empty() ? 0.0f : k.hint2.empty() ? 11.0f : 22.0f;
    drawFitted(dl, ctx, cx, cy - up, room, {TextStyleId::ValueS, TextStyleId::BodyStrong, TextStyleId::Label}, ink, k.label);
    float y = cy - up + 26;
    for (const auto hint : {k.hint, k.hint2})
        if (! hint.empty())
        {
            drawFitted(dl, ctx, cx, y, room, {TextStyleId::Body, TextStyleId::Label},
                       k.disabled ? p.text3 : filled ? p.onAccent : p.text2, hint);
            y += 22;
        }
}

void drawChoice(DrawList& dl, const UiContext& ctx, RectF r, std::span<const std::string_view> items, int selected, bool disabled)
{
    static constexpr std::array<std::string_view, 3> kBlank {}; // the faces; the legends are larger than the widget's
    Segmented::draw(dl, ctx, r, {.items = std::span(kBlank).first(items.size()), .selected = selected,
                                 .disabledMask = disabled ? 0xFFu : 0u});
    const auto& p = ctx.palette;
    const float w = r.w / static_cast<float>(items.size());
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        const bool on = static_cast<int>(i) == selected;
        drawFitted(dl, ctx, r.x + w * (static_cast<float>(i) + 0.5f), r.y + r.h / 2 + 2, w - 16,
                   {TextStyleId::ValueS, TextStyleId::BodyStrong, TextStyleId::Label},
                   disabled ? p.text3 : ! on ? p.text2 : p.noir ? p.bg : p.text1, items[i]);
    }
}

WaveformModel waveModel(const Desk& desk, const View& v)
{
    WaveformModel m;
    m.overview = v.sample.overview;
    m.frames = m.end = v.frames;
    m.colour = padInk(desk.host, v.track + 1);
    const float at = desk.host.feeds().position(v.track + 1);
    if (at >= 0)
        m.play = static_cast<std::int64_t>(at * static_cast<float>(v.frames));
    return m;
}

void drawWave(DrawList& dl, const UiContext& ctx, RectF r, const WaveformModel& m, const View& v, float numberY)
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, r, tk::radiusM);
    const auto plot = plotOf(r);
    const float y0 = r.y + 4, y1 = r.bottom() - 4, cy = r.y + r.h / 2;
    const auto x = [&](std::int64_t f) { return WaveformEditor::xOf(m, plot, f); };
    const auto shown = [&](float at) { return at >= plot.x - 1 && at <= plot.right() + 1; };
    const bool one = v.selected >= 0;
    const float a = one ? std::max(plot.x, x(v.start(v.selected))) : 0, b = one ? std::min(plot.right(), x(v.end(v.selected))) : 0;
    if (b > a)
        dl.fill({a, y0, b - a, y1 - y0}, theme::withOpacity(p.accent, 0.24f));
    const auto colour = p.classic ? p.accent : m.colour;
    const double from = WaveformEditor::windowStart(m);
    WaveformEditor::drawColumns(dl, *m.overview, from, from + WaveformEditor::windowLength(m), static_cast<int>(plot.w / 3), plot.x,
                                3, p.driftos ? 3.0f : 1.8f, cy, (y1 - y0) / 2 * 0.92f, 0, v.frames, colour, WaveLook::of(ctx, 0.012f));
    draw::hline(dl, plot.x, plot.right(), cy, p.border);
    constexpr float kNumberH = 26;
    const auto number = [&](int k, float line, float y, bool selected) {
        ShortText text;
        text.format("%d", k + 1);
        const float w = (ctx.measure ? ctx.measure(TextStyleId::ValueS, text.view()) : 24.0f) + 12;
        const bool silent = ((v.silent >> k) & 1u) != 0;
        const float left = line + 4 + w <= plot.right() ? line + 4 : line - 4 - w; // beside its line, at the end before it
        if (selected) // the wave may have its color
            dl.fill({left - 2, y - 2, w + 4, kNumberH + 4}, p.bg, tk::radiusS);
        dl.fill({left, y, w, kNumberH}, selected ? p.accent : theme::withOpacity(p.bg, 0.72f), tk::radiusXs);
        dl.text(left + w / 2, CapMid {y + kNumberH / 2}, Align::Centre, TextStyleId::ValueS,
                selected ? p.onAccent : silent ? p.warn : p.text1, text.view());
    };
    constexpr float kRoom = 44; // a number and its margins
    for (int k = 0; k < v.count(); ++k)
    {
        const float left = x(v.start(k));
        if (! shown(left))
            continue;
        const bool edge = one && (k == v.selected || k == v.selected + 1);
        dl.fill({left - (edge ? 1.5f : 0.5f), y0, edge ? 3.0f : 1.0f, y1 - y0}, edge ? p.accent : p.text2);
        if (k != v.selected && x(v.end(k)) - left >= kRoom)
            number(k, left, y0 + 2, false);
    }
    if (b > a)
        number(v.selected, a, numberY, true);
    if (m.play >= 0)
        if (const float at = x(m.play); shown(at))
            dl.fill({at - 1, y0, 2, y1 - y0}, p.playhead);
}

ShortText pitchText(int cents)
{
    ShortText text;
    if (cents % 100 == 0)
        text.format("%s%d", cents > 0 ? "+" : "", cents / 100);
    else
        text.format("%+.2f", cents / 100.0);
    return text;
}

ShortText levelText(int tenths)
{
    ShortText text;
    text.format("%s%.1f dB", tenths > 0 ? "+" : "", tenths / 10.0);
    return text;
}
} // namespace gui::screens::slice
