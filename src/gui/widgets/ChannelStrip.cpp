#include "gui/widgets/ChannelStrip.h"

#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Noir.h"
#include "gui/widgets/LiveMarks.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/MotionBadge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kPi = 3.14159265f;

void midiReadout(DrawList& dl, float cx, float cy, std::uint32_t ink, MidiMeter activity)
{
    char values[24];
    std::snprintf(values, sizeof(values), "%d/%d", activity.velocity, activity.notes);
    dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Caption, ink, values);
}
} // namespace

void ChannelStrip::drawClassic(DrawList& dl, const UiContext& ctx, const ChannelStripModel& m, Layer layer)
{
    const auto& p = ctx.palette;
    const auto layout = ChannelStrip::mixerLayout(m.track, true, m.showHold);
    const auto& r = layout.strip;
    const auto well = classicWell(m.track, m.showHold);
    const float cx = well.x + well.w / 2;
    const auto colour = (p.bg & 0xff000000u) | (m.colour & 0x00ffffffu);
    const auto mixInk = [](std::uint32_t base, std::uint32_t tint, float amount)
    { return (base & 0xff000000u) | (theme::mix(base, tint, amount) & 0x00ffffffu); };
    const auto mutedFace = p.driftos ? mixInk(p.bg, p.surface1, 0.55f) : p.surface1;
    auto face = m.mute ? mutedFace : p.bg;
    auto pad = m.mute ? (p.driftos ? p.surface1 : p.border) : (m.hasContent ? colour : p.text3);
    std::uint32_t washedColour = 0;
    auto numberInk = m.mute ? (p.driftos ? p.text3 : p.text2) : p.onAccent;
    auto ringWell = m.mute ? theme::withOpacity(p.surface3, p.driftos ? 0.45f : 0.6f) : p.surface3;
    auto dialInk = m.mute ? p.text3 : p.text1;
    auto label = m.mute && p.driftos ? p.text3 : p.text2;
    if (p.outlined) // LIGHT: same wide mixer states, on the cooler, white surfaces.
    {
        pad = m.hasContent ? colour : p.surface3;
        numberInk = p.text1;
        ringWell = p.border;
        if (m.mute)
        {
            face = mixInk(p.bg, p.surface3, 0.75f);
            pad = m.solo ? p.text1 : p.borderStrong;
            numberInk = m.solo ? colour : p.onAccent; // a muted solo still identifies its track
            ringWell = mixInk(p.bg, p.border, 0.65f);
            dialInk = p.text3;
            label = p.text3;
        }
        else if (m.solo)
        {
            face = mixInk(p.surface2, colour, 0.35f);
            pad = colour;
            dialInk = m.colourDim;
            ringWell = mixInk(p.border, colour, 0.35f);
            label = m.colourDim;
        }
        else if (m.otherSolo)
        {
            // Wash the chip towards grey, not black: a subdued channel remains identifiable on LIGHT.
            washedColour = mixInk(colour, p.bg, 0.88f);
            pad = washedColour;
            numberInk = p.text2;
            ringWell = mixInk(p.bg, p.border, 0.65f);
            dialInk = p.text3;
            label = p.text3;
        }
    }
    else if (m.solo)
    {
        const auto bright = mixInk(colour, p.playhead, 0.24f);
        if (m.mute)
            numberInk = bright;
        else
        {
            pad = dialInk = bright;
            face = mixInk(p.bg, colour, 0.14f);
            ringWell = mixInk(p.surface3, colour, 0.40f);
            label = mixInk(p.text2, bright, 0.65f);
        }
    }
    else if (m.otherSolo)
    {
        if (! (p.driftos && m.mute))
            washedColour = mixInk(colour, mixInk(p.text3, p.text1, 0.20f), 0.82f);
        if (! m.mute && m.hasContent)
            pad = washedColour;
        dialInk = p.text3;
    }
    constexpr float px = touch::kToCanvas;
    const bool classic = p.classic && ! p.driftos;
    const RectF chip{well.x, layout.mute.y + 3 * px, well.w, 24 * px};
    // The 35-pixel touch strip is half a pixel off the meter's axis. On SP-16 CLASSIC leave one clear
    // pixel on both sides and below the key, then one for the frame, clear of the raised track tab.
    const RectF frame = classic ? RectF{chip.x - 2 * px, r.y, chip.w + 4 * px, chip.bottom() + 2 * px - r.y} : r;
    if (layer == Layer::UnderGlass)
    {
        const auto body = glassFace(m.track);
        if (! m.mute && ! m.solo)
            face = m.selected ? p.accentWeak : theme::withOpacity(p.surface1, 0.72f);
        dl.fill(body, face, theme::cloud::bankRadius);
        dl.fill(well, m.mute ? p.bg : (m.otherSolo ? p.surface1 : p.surface2), 12);
        if (m.selected && ! m.mute)
            dl.fill(well, theme::withOpacity(p.accentWeak, 0.42f), 12);
        // Preserve the muted and solo colours. A little frost behind the
        // dark figures keeps even the orange channel legible under blue sky.
        if (! m.mute && ! m.otherSolo)
            pad = mixInk(pad, p.surface1, 0.17f);
        dl.fill(chip, pad, 15);
        return;
    }
    if (p.cloudPop && ! m.mute && ! m.solo && ! m.otherSolo)
    {
        ringWell = mixInk(p.surface2, p.border, 0.35f);
        dialInk = p.accent;
    }
    else if (! p.cloudPop && (m.mute || m.solo))
    {
        if (classic)
            dl.fill({frame.x + px, frame.y + px, frame.w - 2 * px, frame.h - 2 * px}, face, tk::radiusS - px / 2);
        else
            dl.fill(r, face);
    }
    // Keep selection outside the meter and mute/solo pad. LIGHT already outlines its meters in grey.
    if (m.selected && p.cloudPop)
    {
        const auto body = glassFace(m.track);
        dl.stroke({body.x + px, body.y + px, body.w - 2 * px, body.h - 2 * px}, p.accent,
                  2 * px, theme::cloud::bankRadius - px);
    }
    else if (m.selected)
    {
        const auto ink = theme::withOpacity(p.outlined ? p.accent : p.text1, p.outlined || classic ? 0.5f : 0.3f);
        dl.stroke({frame.x + px / 2, frame.y + px / 2, frame.w - px, frame.h - px}, ink, px, p.noir ? 0 : tk::radiusS);
    }
    if (! m.midi || m.showMidiSend)
    {
        constexpr float radius = kClassicSendRadius, cy = kClassicSendY;
        if (p.cloudPop)
            dl.fill({cx - radius, cy - radius, 2 * radius, 2 * radius}, p.surface1, radius);
        dl.stroke({cx - radius, cy - radius, 2 * radius, 2 * radius}, ringWell, 3.2f, radius);
        if (!p.cloudPop)
            dl.fill({cx - 12.8f, cy + 9.6f, 25.6f, 8}, face);
        constexpr float start = 0.75f * kPi;
        const float pos = (0.75f + 1.5f * std::clamp(m.send01, 0.0f, 1.0f)) * kPi;
        if (pos - start > 0.02f)
            ChannelStrip::arc(dl, cx, cy, radius, start, pos, 3.2f, dialInk);
        if (p.noir)
            dl.fill({cx - 2.4f, cy - 2.4f, 4.8f, 4.8f}, dialInk, 2.4f);
        else
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::ValueS, label, "S");
    }

    // PAN grows left or right from centre. Keep the centre reference visible when panned.
    const auto pan = classicPanTrack(well);
    const float panX = cx + std::clamp(m.pan, -1.0f, 1.0f) * pan.w / 2;
    dl.fill(pan, mixInk(ringWell, label, 0.28f), 1.6f);
    dl.fill({cx - 0.8f, pan.y - 1.6f, 1.6f, 6.4f}, label);
    if (panX != cx)
        dl.fill({std::min(cx, panX), pan.y, std::abs(panX - cx), pan.h}, dialInk);
    dl.fill({panX - 1.6f, pan.y - 3.2f, 3.2f, 9.6f}, dialInk);
    if (! m.outAssign.empty() && m.outAssign != "--")
        dl.text(cx, CapMid{244.8f}, Align::Centre, TextStyleId::Caption, label, m.outAssign);

    MeterModel level;
    level.trackColours = true;
    for (int ch = 0; ch < 2; ++ch)
    {
        level.db[ch] = m.mute ? -120.0f : m.levelDb[ch];
        level.peakDb[ch] = m.mute ? -120.0f : m.peakDb[ch];
    }
    level.dim = m.mute || m.otherSolo;
    level.volume01 = m.volume01;
    level.armed = m.selected && m.variant == ChannelStripModel::Variant::Mixer;
    const auto bars = Meter::classicTrackBars(well);
    if (m.midi && m.variant == ChannelStripModel::Variant::Mixer)
    {
        if (p.outlined && ! p.cloudPop)
            draw::controlFace(dl, p, well, m.mute ? p.bg : (m.otherSolo ? p.surface1 : p.surface2), 2);
        else if (! p.outlined)
            dl.fill(well, p.noir ? p.bg : (m.mute ? mutedFace : p.surface1), p.driftos ? tk::radiusS : 2);
        Meter::drawMidiActivity(dl, ctx, bars, m.activity, true);
        const float inset = Meter::kClassicFaderInset;
        // The selected MIDI strip's fader line in the accent, like an audio strip's armed fader (Meter::armed).
        dl.fill({cx - 19.2f, well.bottom() - inset - m.volume01 * (well.h - 2 * inset) - 1, 38.4f, 2},
                level.armed ? p.accent : label);
    }
    else
        Meter::drawClassicMixerBars(dl, ctx, well, bars, level, washedColour);

    const float readoutY = well.y - 12.8f;
    if (m.showHold && m.midi)
        midiReadout(dl, cx, readoutY, label, m.activity);
    else if (m.showHold)
        Meter::peakReadout(dl, ctx, cx, readoutY, classic ? well.w : r.w - 6, m.holdDb, level.dim);

    // The number's touch target remains the whole column under the meter (numberHit).
    if (p.noir)
    {
        const bool lit = (m.selected && ! m.otherSolo) || m.solo;
        pad = lit ? p.text1 : p.bg;
        numberInk = lit ? p.bg : (m.mute || m.otherSolo || ! m.hasContent ? p.text3 : p.text1);
    }
    if (! p.cloudPop)
        dl.fill(chip, pad, p.noir ? 0 : (p.driftos ? tk::radiusS : 3));
    if (m.otherSolo && ! m.mute)
        dl.stroke({chip.x + 0.8f, chip.y + 0.8f, chip.w - 1.6f, chip.h - 1.6f}, p.playhead, 1.6f,
                  p.cloudPop ? 14 : p.noir ? 0 : (p.driftos ? tk::radiusS - 0.8f : 2));
    char number[4];
    std::snprintf(number, sizeof number, p.noir ? "%02d" : "%d", m.track);
    if (p.cloudPop)
        dl.text(cx, CapMid{chip.y + chip.h / 2}, Align::Centre, TextStyleId::ValueS, numberInk, number);
    else if (p.noir)
        noir::trackNumber(dl, cx, chip.y + chip.h / 2, number, numberInk, m.mute);
    else
    {
        auto numberChip = chip;
        if (classic && m.variant == ChannelStripModel::Variant::Mixer)
            numberChip.x -= 0.4f; // bias the pen by a quarter pixel before glyphs snap to the display
        draw::classicTrackNumber(dl, numberChip, numberInk, number);
    }
    live::channelStrip(dl, ctx, m, true);
    if (m.motion != 0)
        MotionBadge::draw(dl, ctx, motionBadge(m.track, true, m.showHold), static_cast<MotionMark>(m.motion));
}
void ChannelStrip::arc(DrawList& dl, float cx, float cy, float r, float a0, float a1, float width, std::uint32_t c)
{
    if (a1 < a0)
        std::swap(a0, a1);
    const float len = (a1 - a0) * r, h = width * 0.5f;
    const int n = std::max(1, static_cast<int>(std::ceil(len / 1.5f)));
    for (int i = 0; i <= n; ++i)
    {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(n);
        dl.fill({cx + r * std::cos(a) - h, cy + r * std::sin(a) - h, width, width}, c, h);
    }
}

void ChannelStrip::miniRing(DrawList& dl, const UiContext& ctx, float cx, float cy, float v, bool bipolar,
                            std::uint32_t colour, std::string_view letter, bool dim)
{
    const auto& p = ctx.palette;
    constexpr float r = 12;
    dl.fill({cx - r, cy - r, 2 * r, 2 * r}, p.surface3, r);
    const float a0 = kPi * 0.75f, a1 = kPi * 2.25f;
    const float st = bipolar ? kPi * 1.5f : a0, en = a0 + (a1 - a0) * std::clamp(v, 0.0f, 1.0f);
    if (std::fabs(en - st) > 0.02f)
        arc(dl, cx, cy, r, st, en, 3, dim ? theme::withOpacity(colour, 0.4f) : colour);
    dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Caption, dim ? p.text3 : p.text2, letter);
}

void ChannelStrip::draw(DrawList& dl, const UiContext& ctx, const ChannelStripModel& m)
{
    const auto& p = ctx.palette;
    const auto r = rect(m.track);
    const float x = r.x, cx = x + kW / 2;
    const bool output = m.variant == ChannelStripModel::Variant::Output;
    const bool assigned = m.outAssign != "--" && ! m.outAssign.empty();
    const auto usbInk = m.usbAbsent ? p.warn : p.accent;
    if (output)
    {
        dl.fill({x, 152, kW, 28}, m.usbOut ? p.accentWeak : p.surface2, tk::radiusXs);
        dl.text(cx, CapMid{166}, Align::Centre, p.driftos ? TextStyleId::BodyStrong : TextStyleId::Caption,
                m.usbOut ? usbInk : (assigned ? p.text1 : p.text3), m.outAssign);
    }
    else
        dl.text(cx, 162, Align::Centre, TextStyleId::Caption, m.usbOut ? usbInk : (assigned ? p.text2 : p.text3),
                m.outAssign);
    const bool dim = m.mute;
    if (! output && (! m.midi || m.showMidiSend))
        miniRing(dl, ctx, cx, 192, m.send01, false, m.colour, "S", dim);
    miniRing(dl, ctx, cx, 228, 0.5f + 0.5f * std::clamp(m.pan, -1.0f, 1.0f), true, m.colour, "P", dim);
    if (! output)
    {
        const struct
        {
            std::string_view label;
            bool on;
            std::uint32_t c;
            float y;
        } toggles[] = {{"MUTE", m.mute, p.accent, 252}, {"SOLO", m.solo, p.warn, 300}};
        for (const auto& t : toggles)
        {
            if (p.outlined)
                draw::controlFace(dl, p, {x, t.y, kW, 44}, p.surface2, tk::radiusS);
            else
                dl.fill({x, t.y, kW, 44}, p.surface2, tk::radiusS);
            draw::toggleLamp(dl, p, {x + 8, t.y + 6, kW - 16, 3}, t.on, t.c);
            dl.text(cx, t.y + 26, Align::Centre, p.driftos ? TextStyleId::Label : TextStyleId::Caption,
                    t.on ? p.text1 : p.text2, t.label);
        }
    }
    MeterModel mm;
    mm.trackColours = true;
    for (int ch = 0; ch < 2; ++ch)
    {
        mm.db[ch] = m.mute ? -120.0f : m.levelDb[ch];
        mm.peakDb[ch] = m.mute ? -120.0f : m.peakDb[ch];
    }
    mm.faderDb = m.faderDb;
    mm.dim = dim || m.otherSolo;
    mm.markerOver = true;
    mm.topDb = kMeterTopDb;
    if (m.midi && m.variant == ChannelStripModel::Variant::Mixer)
    {
        const auto area = meterRect(m.track, m.showHold);
        Meter::drawMidiActivity(dl, ctx, {cx - 10, area.y, 20, area.h}, m.activity, true);
        dl.fill({cx - 15, area.bottom() - m.volume01 * (area.h - 2) - 2, 30, 2}, p.text2);
    }
    else
        Meter::drawBars(dl, ctx, x + (kW - kBarsW) / 2, m.showHold ? kMeterTopHold : kMeterTop, kMeterBottom, 10, mm);
    if (m.showHold)
    {
        const auto rr = readoutRect(m.track);
        if (m.midi)
            midiReadout(dl, cx, rr.y + rr.h / 2, p.text2, m.activity);
        else
            Meter::peakReadout(dl, ctx, cx, rr.y + rr.h / 2 - 1, kW - 12, m.holdDb, dim);
    }

    const auto chip = m.hasContent ? m.colour : m.colourDim;
    const float chipR = x + kW - 4;
    dl.fill({x + 4, 572, kW - 8, 32}, m.mute ? theme::withOpacity(chip, 0.45f) : chip, tk::radiusXs);
    char number[4];
    std::snprintf(number, sizeof number, "%d", m.track);
    dl.text(cx, CapMid{588}, Align::Centre, TextStyleId::BodyStrong,
            theme::trackLabelInk(p, ! m.hasContent && ! (p.outlined && m.mute)), number);
    if (m.mute) // 10 lpx ✕ mute glyph on the chip
    {
        glyph::line(dl, chipR - 10, 576, chipR - 2, 584, 1.5f, p.text1);
        glyph::line(dl, chipR - 2, 576, chipR - 10, 584, 1.5f, p.text1);
    }
    if (m.motion != 0)
        MotionBadge::draw(dl, ctx, motionBadge(m.track, false, m.showHold), static_cast<MotionMark>(m.motion));
    if (m.selected) // one thin outline inside the strip (1 device px at x0.625): no ring over the neighbours
        dl.stroke({x + 0.8f, r.y + 0.8f, kW - 1.6f, r.h - 1.6f}, p.outlined ? m.colourDim : m.colour, 1.6f, tk::radiusS);
    live::channelStrip(dl, ctx, m, false);
}
} // namespace gui
