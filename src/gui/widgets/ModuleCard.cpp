#include "gui/widgets/ModuleCard.h"

#include "gui/widgets/EffectIcon.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Arc.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kPi = 3.14159265f;

void lfoPath(DrawList& dl, float x, float y, float w, float h, std::uint32_t c, int cycles)
{
    constexpr int n = 48;
    float px = x, py = y + h / 2;
    for (int i = 1; i <= n; ++i)
    {
        const float t = static_cast<float>(i) / n * static_cast<float>(cycles);
        const float nx = x + w * static_cast<float>(i) / n, ny = y + h / 2 - std::sin(2 * kPi * t) * h / 2;
        glyph::line(dl, px, py, nx, ny, 2, c);
        px = nx;
        py = ny;
    }
}

void keyboardThumb(DrawList& dl, const tk::Palette& p, float x, float y, float w, float h)
{
    const float kw = w / 7;
    for (int i = 0; i < 7; ++i)
        dl.fill({x + static_cast<float>(i) * kw + 1, y, kw - 2, h}, theme::withOpacity(p.text1, 0.92f), 2);
    for (int i : {0, 1, 3, 4, 5})
        dl.fill({x + static_cast<float>(i + 1) * kw - kw * 0.3f, y, kw * 0.6f, h * 0.6f}, p.surface3, 2);
}

// A 5-pin DIN socket centred on (cx, cy), `k` times the card's 30 lpx radius (a tile's is smaller), and its page.
void midiPort(DrawList& dl, const tk::Palette& p, float cx, float cy, int n, float k = 1)
{
    draw::arc(dl, cx, cy, 30 * k, 0, 2 * kPi, 2, p.text2);
    const float pin = std::max(4.0f, std::round(6 * k));
    for (int i = 0; i < 5; ++i)
    {
        const float a = kPi * (0.75f + static_cast<float>(i) * 0.375f);
        dl.fill({cx + 19 * k * std::cos(a) - pin / 2, cy + 19 * k * std::sin(a) - pin / 2, pin, pin}, p.text2, pin / 2);
    }
    dl.fill({cx - 6 * k, cy - 34 * k, 12 * k, 8 * k}, p.surface1);
    dl.fill({cx - 6 * k, cy - 31 * k, 12 * k, 2}, p.text2, 1);
    if (n > 0)
    {
        char t[12];
        std::snprintf(t, sizeof t, "%d", n);
        dl.text(cx, cy + 6 * k, Align::Centre, k < 1 ? TextStyleId::Caption : TextStyleId::ValueS, p.text1, t);
    }
}
// A PLUGIN card's instrument (the NOTE card keeps the keyboard), in its thumbnail `t` (drawn on a 92-unit-high grid
// scaled to t.h, every edge on a whole pixel): the plug symbol, one solid shape: two prongs, a body flat on top and
// round below, a short cord; in the track's colour, in text-3 with no plug-in loaded.
void instrumentThumb(DrawList& dl, const tk::Palette& p, RectF t, std::uint32_t colour, bool vacant)
{
    const float k = t.h / 92, y = std::round(t.y + 2 * k), cx = std::round(t.x + t.w / 2);
    const auto u = [k](float units) { return std::round(units * k); };
    const auto c = vacant ? p.text3 : colour;
    for (const float side : {-1.0f, 1.0f}) // the prongs
        dl.fill({cx + side * u(11) - u(3), y + u(8), u(6), u(24)}, c, u(3));
    const RectF body {cx - u(22), y + u(28), 2 * u(22), u(40)};
    dl.fill(body, c, u(22));                             // round below,
    dl.fill({body.x, body.y, body.w, u(20)}, c, u(3)); // flat on top
    dl.fill({cx - u(3), body.bottom() - u(2), u(6), y + u(88) - body.bottom() + u(2)}, c, u(3)); // the cord
}
} // namespace

void ModuleCard::dashedRect(DrawList& dl, RectF r, std::uint32_t c)
{
    for (float x = r.x + 8; x < r.right() - 8; x += 12)
    {
        dl.fill({x, r.y, std::min(6.0f, r.right() - 8 - x), 1}, c);
        dl.fill({x, r.bottom() - 1, std::min(6.0f, r.right() - 8 - x), 1}, c);
    }
    for (float y = r.y + 8; y < r.bottom() - 8; y += 12)
    {
        dl.fill({r.x, y, 1, std::min(6.0f, r.bottom() - 8 - y)}, c);
        dl.fill({r.right() - 1, y, 1, std::min(6.0f, r.bottom() - 8 - y)}, c);
    }
}

void ModuleCard::outline(DrawList& dl, const tk::Palette& p, RectF r, std::uint32_t colour, float radius)
{
    dl.stroke({r.x + 0.75f, r.y + 0.75f, r.w - 1.5f, r.h - 1.5f}, colour, 1.5f, p.classic && ! p.driftos ? 2 : radius);
}

void ModuleCard::emptyPlace(DrawList& dl, const UiContext& ctx, RectF r, float radius, bool strong)
{
    const auto& p = ctx.palette;
    if (p.cloudPop)
    {
        const float round = draw::cloudRadius(r, radius);
        dl.fill(r, theme::withOpacity(p.surface1, strong ? 0.57f : 0.25f), round);
        outline(dl, p, r, theme::withOpacity(p.borderStrong, strong ? 0.58f : 0.32f), round);
        return;
    }
    outline(dl, p, r, strong ? p.borderStrong : p.border, radius);
}

void ModuleCard::bypassBadge(DrawList& dl, const tk::Palette& p, RectF badge, bool compact)
{
    dl.fill(badge, p.warn, tk::radiusXs);
    dl.text(badge.x + badge.w / 2, CapMid{badge.y + badge.h / 2}, Align::Centre, TextStyleId::Caption, p.onAccent,
            compact ? std::string_view("BYP") : std::string_view("BYPASS"));
}

void ModuleCard::cornerTriangle(DrawList& dl, RectF r, std::uint32_t c)
{
    for (int k = 0; k < 10; ++k) // right angle at (right − 4, bottom − 4), legs 10
        dl.fill({r.right() - 4 - static_cast<float>(k + 1), r.bottom() - 14 + static_cast<float>(k),
                 static_cast<float>(k + 1), 1},
                c);
}

void ModuleCard::drawTitle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view title, std::size_t nameAt,
                           std::uint32_t ink)
{
    const auto style = controlLabelStyle(ctx, title, r.w);
    // A title is centred whenever it shows whole inside the card, an 8 lpx edge each side ("FX1 : TAPE ECHO").
    const float inset = ctx.palette.cloudPop ? 12 : tk::space[2];
    const float room = r.w - 2 * inset;
    const float y = ctx.palette.cloudPop ? r.y + 22 + capMidAboveCentre(style) : r.y + 22;
    if (nameAt == 0 || nameAt >= title.size() || ! ctx.measure || ctx.measure(style, title) <= room)
    {
        char fitted[96];
        title = TrackTile::middleTruncate(title, room, style, ctx.measure, fitted, sizeof fitted);
        dl.text(r.x + r.w / 2, y, Align::Centre, style, ink, title);
        return;
    }
    // Too wide: the slot's caption stays at the left edge, the name after it is a track name's marquee (TrackTile).
    const auto lead = title.substr(0, nameAt);
    const float x = r.x + inset, leadW = ctx.measure(style, lead);
    dl.text(x, y, Align::Left, style, ink, lead);
    TrackTile::drawName(dl, ctx, x + leadW, y, room - leadW, style, ink, title.substr(nameAt));
}

void ModuleCard::connector(DrawList& dl, const UiContext& ctx, int slot, bool compact)
{
    const auto r = rect(slot, compact);
    dl.fill({r.right(), kY + kThumbY + kThumbH / 2 - 1, gap(compact), 2}, ctx.palette.borderStrong, 1);
}

void ModuleCard::draw(DrawList& dl, const UiContext& ctx, const ModuleCardModel& m)
{
    const auto& p = ctx.palette;
    const auto r = m.at.w > 0 ? m.at : rect(m.slot, m.compact);
    const bool tile = r.h < kH;
    if (m.state == ModuleCardModel::State::Empty)
    {
        emptyPlace(dl, ctx, r, tk::radiusM);
        return;
    }
    const bool dis = m.state == ModuleCardModel::State::Disabled;
    draw::panelFace(dl, p, r, dis ? p.surface1 : p.surface2, tk::radiusM, m.state == ModuleCardModel::State::Focused);
    if (tile && p.cloudPop)
    {
        char title[96];
        const float room = r.w - 20;
        const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, m.title, room);
        dl.text(r.x + r.w / 2, CapMid{r.y + 15}, Align::Centre, style, dis ? p.text3 : p.text1,
                TrackTile::middleTruncate(m.title, room, style, ctx.measure, title, sizeof title));
    }
    else if (tile)
        dl.text(r.x + r.w / 2, r.y + 16, Align::Centre, TextStyleId::Label, dis ? p.text3 : p.text1, m.title);
    else
        drawTitle(dl, ctx, r, m.title, m.nameAt, dis ? p.text3 : p.text1);
    // The thumbnail's well: bg in the Classic geometry (DRIFTOS keeps surface-1 on its darker panel).
    const RectF t = thumb(r);
    if (p.cloudPop)
        dl.fill(t, theme::withOpacity(p.surface1, dis ? 0.38f : 0.78f), tile ? 7 : 12);
    else
        dl.fill(t, dis || (p.classic && ! p.driftos) ? p.bg : p.surface1, p.classic && ! p.driftos ? 2 : tk::radiusS);
    if (! dis)
        switch (m.thumb)
        {
        case ModuleCardModel::Thumb::Envelope:
        {
            auto e = m.envelope;
            e.colour = m.colour;
            EnvelopeEditor::drawThumb(dl, ctx, t, e);
            break;
        }
        case ModuleCardModel::Thumb::Effect: // the effect's own icon (UI-261, 48 lpx), ⊘ for NONE
        {
            const float cx = t.x + t.w / 2, cy = t.y + t.h / 2;
            if (! m.effect.empty() && m.effect != "none") // hardware feedback: the card kept ⊘ whatever the slot held
            {
                const auto ink = m.bypassed ? p.text3 : p.text2;
                if (m.motion != nullptr && ! m.bypassed) // a bypassed effect's icon stays still
                    EffectIcon::draw(dl, iconIdFor(m.effect), cx - 24, cy - 24, 48, ink, *m.motion);
                else
                    EffectIcon::draw(dl, iconIdFor(m.effect), cx - 24, cy - 24, 48, ink);
                break;
            }
            draw::arc(dl, cx, cy, 18, 0, 2 * kPi, 2, p.text2);
            glyph::line(dl, cx - 24 + 11.2f, cy - 24 + 36.8f, cx - 24 + 36.8f, cy - 24 + 11.2f, 2, p.text2);
            break;
        }
        case ModuleCardModel::Thumb::Lfo:
        {
            const float margin = std::min(14.0f, t.h / 5); // a tile's thumbnail is low
            lfoPath(dl, t.x + 10, t.y + margin, t.w - 20, t.h - 2 * margin, m.colour, 2);
            break;
        }
        case ModuleCardModel::Thumb::Keys:
            keyboardThumb(dl, p, t.x + 12, t.y + 14, t.w - 24, t.h - 28);
            break;
        case ModuleCardModel::Thumb::Port:
            midiPort(dl, p, t.x + t.w / 2, t.y + t.h / 2, m.port, tile ? std::min(1.0f, (t.h - 6) / 68) : 1.0f);
            break;
        case ModuleCardModel::Thumb::Instrument:
            instrumentThumb(dl, p, t, m.colour, m.vacant);
            break;
        case ModuleCardModel::Thumb::Mixer: // upright: L and R (or MIDI velocity and notes), bottom to top
        {
            const bool lying = t.h < t.w / 2; // on a low tile L over R, from left to right
            const RectF bars = lying ? RectF {t.x + 8, t.y + t.h / 2 - 8, t.w - 16, 16}
                                     : RectF {t.x + t.w / 2 - 13, t.y + 12, 26, t.h - 24};
            if (m.midiMixer)
            {
                Meter::drawMidiActivity(dl, ctx, bars, m.activity, ! lying);
                break;
            }
            const float barW = lying ? 6 : 10, h = lying ? bars.w : bars.h;
            const auto height = [h](float db) { return std::clamp(h * (db + 60.0f) / 60.0f, 0.0f, h); };
            const float orange = height(Meter::kOrangeDb), red = height(Meter::kRedDb);
            for (std::size_t channel = 0; channel < m.meterHalfDb.size(); ++channel)
            {
                const float at = static_cast<float>(channel) * ((lying ? bars.h : bars.w) - barW);
                const float fill = height(0.5f * static_cast<float>(m.meterHalfDb[channel]));
                const auto seg = [&](float from, float to, std::uint32_t ink, float radius) {
                    if (to > from)
                        dl.fill(lying ? RectF {bars.x + from, bars.y + at, to - from, barW}
                                      : RectF {bars.x + at, bars.bottom() - to, barW, to - from},
                                ink, radius);
                };
                seg(0, h, p.surface3, 2);
                seg(0, std::min(fill, orange), Meter::trackLevelColour(p, -18.0f), 2);
                seg(orange, std::min(fill, red), Meter::trackLevelColour(p, Meter::kOrangeDb), 0);
                seg(red, fill, Meter::trackLevelColour(p, Meter::kRedDb), 0);
            }
            break;
        }
        case ModuleCardModel::Thumb::None:
        case ModuleCardModel::Thumb::Wave:
            break;
        }
    // A frozen track still shows the recorded waveform when its instrument controls are disabled.
    if (m.thumb == ModuleCardModel::Thumb::Wave && m.wave != nullptr && m.waveTo > m.waveFrom)
    {
        const float half = (t.h - 12) / 2, cy = t.y + 6 + half;
        WaveformEditor::drawColumns(dl, *m.wave, m.waveFrom, m.waveTo, static_cast<int>((t.w - 12) / 2), t.x + 6,
                                    2, 1.2f, cy, half * 0.92f, static_cast<std::int64_t>(m.waveFrom),
                                    static_cast<std::int64_t>(m.waveTo), dis ? p.text3 : m.colour,
                                    WaveLook::of(ctx, 0.04f));
        draw::hline(dl, t.x + 6, t.right() - 6, cy, p.border);
        if (m.playhead >= 0)
            dl.fill({t.x + 6 + (t.w - 12) * std::min(1.0f, m.playhead) - 1, t.y + 4, 2, t.h - 8}, p.playhead);
    }
    if (m.bypassed)
    {
        dl.fill(t, theme::withOpacity(p.bg, 0.6f), tk::radiusS);
        // 6 lpx inside the thumbnail's corner; a tile's spans its thumbnail.
        const float bw = std::min(68.0f, t.w - 12);
        const RectF badge{t.right() - 6 - bw, t.bottom() - 28, bw, 22};
        bypassBadge(dl, p, badge, tile);
    }
    if (m.bypassable)
        outline(dl, p, {r.x - 4, r.y - 4, r.w + 8, r.h + 8}, p.warn, tk::radiusM + 4);
    if (m.state == ModuleCardModel::State::Focused)
    {
        draw::focusRing(dl, p, r, tk::radiusM);
        if (! p.classic && ! p.cloudPop)
            cornerTriangle(dl, r, p.accent);
    }
    if (m.locked)
        dl.fill({r.x + r.w - 14, r.y + 6, 8, 8}, p.mod, 2);
}
} // namespace gui
