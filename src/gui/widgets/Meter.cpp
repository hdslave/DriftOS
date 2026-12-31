#include "gui/widgets/Meter.h"

#include "gui/core/Layout.h"
#include "gui/core/UiState.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr double kClipLatchMs = EngineFeeds::kClipLatchMs;

bool clipped(const EngineFeeds::Level& level, int channel, double nowMs) noexcept
{
    return nowMs - level.clipAtMs[channel] < kClipLatchMs;
}

// Immutable cropped views keep a given dB level the same colour as the meter rises or falls.
struct MeterRamp
{
    std::array<std::uint32_t, 256> colours {};
    std::array<Image, 256> tails {};
    explicit MeterRamp(const tk::Palette& p)
    {
        constexpr float yellow = 0.34f;
        for (std::size_t row = 0; row < colours.size(); ++row)
        {
            const float t = static_cast<float>(row) / 255;
            colours[row] = t < yellow ? theme::mix(p.meterHigh, p.meterMid, t / yellow)
                                      : theme::mix(p.meterMid, p.meterLow, (t - yellow) / (1 - yellow));
            tails[row] = {colours.data() + row, 1, static_cast<std::uint16_t>(colours.size() - row), 1, 0, {}};
        }
    }
};

float mixerLevelY(float db, float top, float bottom) noexcept
{
    const float zero = top + 0.09f * (bottom - top);
    return db > 0 ? zero - (zero - top) * std::min(db / 3, 1.0f)
                  : zero + (bottom - zero) * std::clamp(-db / 55, 0.0f, 1.0f);
}
} // namespace

float meterY(float db, float top, float bottom, float topDb) noexcept
{
    const float span = bottom - top - 12.0f;
    if (db <= -50.0f)
        return bottom - 12.0f + std::min(12.0f, (-50.0f - db) * 0.4f);
    return top + (topDb - std::min(db, topDb)) * span / (topDb + 50.0f);
}

std::uint32_t Meter::trackLevelColour(const tk::Palette& p, float db) noexcept
{
    if (p.outlined || p.noir) // Light skins and NOIR have their own meter inks at all three levels.
        return db >= kRedDb ? p.meterHigh : (db >= kOrangeDb ? p.meterMid : p.meterLow);
    if (db >= kRedDb)
        return theme::mix(0xffec6b65u, p.meterHigh, 0.25f);
    if (db >= kOrangeDb)
        return theme::mix(0xffefa251u, p.meterMid, 0.2f);
    return theme::mix(0xff57c58bu, p.meterLow, 0.25f);
}

// --- drawing ---------------------------------------------------------------------------------------------------------
void Meter::drawMidiActivity(DrawList& dl, const UiContext& ctx, RectF r, MidiMeter m, bool vertical)
{
    const auto& p = ctx.palette;
    const auto velocityInk = trackLevelColour(p, m.velocity >= 120 ? kRedDb : m.velocity >= 100 ? kOrangeDb : -18);
    const auto noteInk = m.hanging ? p.rec : p.accent;
    const auto bar = [&](int lane, float from, float to, std::uint32_t ink) {
        if (to <= from)
            return;
        if (vertical)
            dl.fill({r.x + static_cast<float>(lane) * r.w * 0.55f, r.bottom() - to * r.h,
                     r.w * 0.45f, (to - from) * r.h}, ink);
        else
            dl.fill({r.x + from * r.w, r.y + static_cast<float>(lane) * r.h * 0.65f,
                     (to - from) * r.w, 0.35f * r.h}, ink);
    };
    bar(0, 0, 1, p.surface3);
    bar(1, 0, 1, p.surface3);
    bar(0, 0, static_cast<float>(m.velocity) / 127.0f, velocityInk);
    constexpr int segments = 8;
    for (int i = 0; i < std::min(m.notes, segments); ++i)
        bar(1, static_cast<float>(i) / segments, (static_cast<float>(i) + 0.88f) / segments, noteInk);
}

void Meter::drawBars(DrawList& dl, const UiContext& ctx, float x, float top, float bottom, float pitch,
                     const MeterModel& m, bool endMarks)
{
    const auto& p = ctx.palette;
    const float op = m.dim ? 0.4f : 1.0f;
    const auto low = m.trackColours ? trackLevelColour(p, -18.0f) : p.meterLow;
    const auto mid = m.trackColours ? trackLevelColour(p, kOrangeDb) : p.meterMid;
    const auto high = m.trackColours ? trackLevelColour(p, kRedDb) : p.meterHigh;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float bx = x + pitch * static_cast<float>(ch);
        if (p.cloudPop)
        {
            // Keep the narrow stereo rails legible over both the clouds and grass.
            constexpr float px = theme::cloud::px;
            dl.fill({bx, top, 8, bottom - top}, p.surface2, 4);
            dl.stroke({bx + px / 2, top + px / 2, 8 - px, bottom - top - px}, p.border, px, 4 - px / 2);
        }
        else if (p.outlined)
            draw::controlFace(dl, p, {bx, top, 8, bottom - top}, p.surface2, 2);
        else
            dl.fill({bx, top, 8, bottom - top}, p.surface3, 2);
        const float db = std::clamp(m.db[ch], -120.0f, m.topDb);
        if (db > -119.0f)
        {
            const float y = meterY(db, top, bottom, m.topDb), yMid = meterY(kOrangeDb, top, bottom, m.topDb),
                        yHigh = meterY(kRedDb, top, bottom, m.topDb);
            const float lowTop = std::max(y, yMid);
            dl.fill({bx, lowTop, 8, bottom - lowTop}, theme::withOpacity(low, op), 2);
            if (y < yMid)
                dl.fill({bx, std::max(y, yHigh), 8, yMid - std::max(y, yHigh)}, theme::withOpacity(mid, op));
            if (y < yHigh)
                dl.fill({bx, y, 8, yHigh - y}, theme::withOpacity(high, op));
        }
        if (endMarks)
        {
            constexpr float markH = 1.6f; // one native display pixel
            dl.fill({bx, top, 8, markH}, p.playhead);
            dl.fill({bx, bottom - markH, 8, markH}, p.playhead);
        }
        if (m.peakDb[ch] > -50.0f)
            dl.fill({bx, meterY(m.peakDb[ch], top, bottom, m.topDb) - 1, 8, 2}, theme::withOpacity(p.text1, op));
        if (m.clip[ch])
            dl.fill({bx, top, 8, 4}, p.meterHigh, 2);
    }
    if (m.faderDb > -119.0f && m.markerOver) // a 3 lpx cap 4 lpx wider than the bars each side, outlined in bg
    {
        const float fy = meterY(m.faderDb, top, bottom, m.topDb), w = pitch + 8 + 8;
        dl.fill({x - 4, fy - 2.5f, w + 2, 5}, p.bg, 1.5f);
        dl.fill({x - 3, fy - 1.5f, w, 3}, theme::withOpacity(p.text1, m.dim ? 0.6f : 1.0f), 1.0f);
    }
    else if (m.faderDb > -119.0f) // left-pointing triangle 10 × 12 right of the bars
    {
        const float fy = meterY(m.faderDb, top, bottom, m.topDb), fx = x + pitch + 8 + (pitch - 8);
        for (int k = 0; k < 6; ++k) // lint-ok: the triangle's six rows, not a count
        {
            const float w = 10.0f * static_cast<float>(k + 1) / 6.0f;
            dl.fill({fx + 10 - w, fy - 6 + static_cast<float>(k), w, 1}, p.text1);
            dl.fill({fx + 10 - w, fy + 5 - static_cast<float>(k), w, 1}, p.text1);
        }
    }
}

namespace
{
void drawScale(DrawList& dl, const UiContext& ctx, float right, float top, float bottom)
{
    static constexpr struct
    {
        float db;
        const char* text;
    } labels[] = {{3, "3"}, {0, "0"}, {-10, "-10"}, {-20, "-20"}, {-30, "-30"}, {-40, "-40"}, {-50, "-50"}};
    for (const auto& l : labels)
        dl.text(right, CapMid{meterY(l.db, top, bottom)}, Align::Right, TextStyleId::Caption, ctx.palette.text3,
                l.text);
    dl.text(right, bottom + 6, Align::Right, TextStyleId::Caption, ctx.palette.text3, "\xE2\x88\x92\xE2\x88\x9E");
}
} // namespace

void Meter::drawColumn(DrawList& dl, const UiContext& ctx, float x, const MeterModel& m, float centre, float bottom)
{
    const float cx = x + centre;
    dl.text(cx, 160, Align::Centre, TextStyleId::Caption, ctx.palette.text2, m.caption);
    if (m.scale)
        drawScale(dl, ctx, x + kColScaleR, kBusTop, bottom);
    auto mm = m;
    mm.markerOver = true;
    drawBars(dl, ctx, cx - 9, kBusTop, bottom, 10, mm);
}

void Meter::drawClassicMixerBars(DrawList& dl, const UiContext& ctx, RectF well, RectF bars, const MeterModel& m,
                                 std::uint32_t washedColour)
{
    static const MeterRamp classicRamp(theme::classicMixer), driftosRamp(tk::driftos), lightRamp(tk::lightContrast),
        darkRamp(tk::dark), noirRamp(tk::noir), cloudRamp(tk::cloudPop);
    const auto& p = ctx.palette;
    const auto& ramp = p.noir       ? noirRamp
                       : p.driftos  ? driftosRamp
                       : p.classic  ? classicRamp
                       : p.cloudPop ? cloudRamp
                       : p.outlined ? lightRamp
                                    : darkRamp;
    constexpr float pixel = 1.6f; // one pixel on the 800-wide display
    constexpr float gap = 2 * pixel, pointerW = 4 * pixel;
    if (p.noir && m.trackColours)
    {
        // Bring the stereo pair together on the strip axis. Keep the full fader hit area and travel.
        bars.w = 8 * pixel;
        bars.x = well.x + (well.w - bars.w) / 2;
    }
    const float top = bars.y, bottom = bars.bottom();
    const float barW = (bars.w - gap) / 2;
    const auto rampRow = [&](float y)
    { return std::clamp(static_cast<int>((y - top) / (bottom - top) * 255), 0, 255); };
    const auto tint = theme::withOpacity(p.playhead, m.dim ? 0.4f : 1.0f);
    const bool mutedPanel = (p.driftos || p.outlined) && m.dim && washedColour == 0;
    const auto mutedFace = (p.bg & 0xff000000u) | (theme::mix(p.bg, p.surface1, 0.55f) & 0xffffffu);
    if (p.cloudPop)
    {
        // ChannelStrip already laid the track wells beneath the glass.
        if (! m.trackColours)
            dl.fill(well, mutedPanel ? p.bg : (m.dim ? p.surface1 : p.surface2), 12);
    }
    else if (p.outlined)
        draw::controlFace(dl, p, well, mutedPanel ? p.bg : (m.dim ? p.surface1 : p.surface2), 2);
    else
        dl.fill(well, p.noir ? p.bg : (mutedPanel ? mutedFace : p.surface1), p.driftos ? tk::radiusS : 2);
    // The wide audio channels have space for a dB scale on the left, opposite the fader pointer.
    if (! (p.noir && m.trackColours) && bars.x - well.x >= 5 * pixel)
        for (const int db : {0, -10, -20, -30, -40, -50})
        {
            const float y = mixerLevelY(static_cast<float>(db), top, bottom);
            dl.fill({well.x + pixel, y, (db == 0 ? 4 : 2) * pixel, pixel},
                    m.dim ? p.border : (db == 0 ? p.text3 : p.borderStrong));
        }
    for (int ch = 0; ch < 2; ++ch)
    {
        const float x = bars.x + ch * (barW + gap);
        const RectF lane{x, top, barW, bottom - top};
        if (p.cloudPop)
            dl.fill(lane, theme::withOpacity(p.border, m.dim ? 0.15f : 0.33f), barW / 2);
        else
            dl.fill(lane, p.outlined && m.dim ? p.bg : (mutedPanel ? p.surface1 : p.surface3));
        if (washedColour)
            dl.fill(lane, theme::withOpacity(washedColour, 0.16f));
        if (m.db[ch] > -55)
        {
            const float y = mixerLevelY(m.db[ch], top, bottom);
            const RectF lit{x, y, barW, bottom - y};
            if (m.trackColours)
            {
                const float orange = mixerLevelY(kOrangeDb, top, bottom);
                const float red = mixerLevelY(kRedDb, top, bottom);
                const auto zone = [&](float a, float b, float db)
                {
                    const float start = std::max(y, a);
                    if (start < b)
                        dl.fill({x, start, barW, b - start},
                                theme::withOpacity(trackLevelColour(p, db), m.dim ? 0.4f : 1.0f));
                };
                zone(orange, bottom, -18.0f);
                zone(red, orange, kOrangeDb);
                zone(top, red, kRedDb);
            }
            else if (washedColour)
                dl.fill(lit, washedColour);
            else
                dl.image(lit, ramp.tails[rampRow(y)], tint);
        }
        if (m.peakDb[ch] > -55)
        {
            const float y = std::min(mixerLevelY(m.peakDb[ch], top, bottom), bottom - pixel);
            const auto ink = m.trackColours
                                 ? theme::withOpacity(trackLevelColour(p, m.peakDb[ch]), m.dim ? 0.4f : 1.0f)
                                 : (washedColour ? washedColour :
                                                   (tint & 0xff000000u) | (ramp.colours[rampRow(y)] & 0xffffffu));
            dl.fill({x, y, barW, pixel}, ink);
        }
        if (m.clip[ch])
            dl.fill({x, top, barW, pixel}, p.meterHigh);
    }
    const float travel = well.h - 2 * kClassicFaderInset;
    const float y = well.bottom() - kClassicFaderInset - std::clamp(m.volume01, 0.0f, 1.0f) * travel;
    const float pointerX = std::max(bars.right() + pixel, well.right() - kClassicPadding - pointerW);
    // The armed fader (MIXER's selected strip, the one a touch and drag moves): an accent line across the bars at the
    // fader's level and an accent pointer, in every theme, so the strip that a second touch adjusts stands out.
    if (p.noir && m.trackColours)
    {
        // A short floating fader cap, with a keyline so the mark stays visible over a high level.
        const float width = (m.armed ? 24 : 14) * pixel;
        const float x = well.x + (well.w - width) / 2;
        dl.fill({x, y - 1.5f * pixel, width, 3 * pixel}, p.bg);
        dl.fill({x, y - pixel / 2, width, pixel}, m.armed ? p.accent : (m.dim ? p.text3 : p.text2));
        return;
    }
    if (m.armed)
        dl.fill({bars.x, y - pixel / 2, pointerX - bars.x, pixel}, p.accent);
    const auto pointerInk = m.armed ? p.accent : (mutedPanel ? p.border : (m.dim ? p.text3 : p.text1));
    for (int i = 0; i < 4; ++i)
    {
        const float halfH = (i + 0.5f) * pixel;
        dl.fill({pointerX + i * pixel, y - halfH, pixel, 2 * halfH}, pointerInk);
    }
}

void Meter::drawClassicBusPair(DrawList& dl, const UiContext& ctx, const MeterModel& send, const MeterModel& master)
{
    constexpr float top = 217.6f, height = layout::stripY - 12.8f - top;
    constexpr RectF sendWell{1148.8f, top, 32, height}, masterWell{1219.2f, top, 32, height};
    for (int i = 0; i < 2; ++i)
    {
        const auto& well = i == 0 ? sendWell : masterWell;
        if (ctx.palette.cloudPop)
            dl.text(well.x + well.w / 2, CapMid{182}, Align::Centre, TextStyleId::Label, ctx.palette.text2,
                    i == 0 ? "Send" : "Master");
        else
            dl.text(well.x + well.w / 2, 182, Align::Centre, TextStyleId::Body, ctx.palette.text2,
                    i == 0 ? "SEND" : "MASTER");
        const auto& meter = i == 0 ? send : master;
        if (meter.showHold)
            peakReadout(dl, ctx, well.x + well.w / 2, 203, 60, meter.holdDb, false);
        // The narrower buses reserve six pixels on the right only for the arrow and its gap.
        const RectF bars{well.x + kClassicPadding, well.y + kClassicPadding,
                         well.w - 2 * kClassicPadding - 9.6f, well.h - 2 * kClassicPadding};
        drawClassicMixerBars(dl, ctx, well, bars, meter);
    }
    for (const int db : {3, 0, -10, -20, -30, -40, -50})
    {
        char text[8];
        std::snprintf(text, sizeof text, "%d", db);
        const auto y = mixerLevelY(static_cast<float>(db), masterWell.y + kClassicPadding,
                                masterWell.bottom() - kClassicPadding);
        dl.text(masterWell.x - 8, CapMid{y + 0.8f}, Align::Right, TextStyleId::ValueS, ctx.palette.text2, text);
        dl.fill({masterWell.x - 6.4f, y, 3.2f, 1.6f}, ctx.palette.borderStrong);
    }
}

void Meter::drawBusPair(DrawList& dl, const UiContext& ctx, std::string_view leftCaption, const MeterModel& left,
                        std::string_view rightCaption, const MeterModel& right)
{
    const struct
    {
        std::string_view caption;
        const MeterModel& m;
    } cols[] = {{leftCaption, left}, {rightCaption, right}};
    // Captions centred over their bars at y 160; when the two would meet (MASTER is wider than its 48 lpx column), on
    // two lines instead (y 156 and 174, above the bars' top at 184).
    const auto w = [&ctx](std::string_view s) { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 0.0f; };
    const bool sideBySide = (w(leftCaption) + w(rightCaption)) / 2 + 6 <= kBusPitch;
    for (int i = 0; i < 2; ++i)
    {
        const float cx = kBusX + kBusPitch * static_cast<float>(i) + kBusW / 2;
        const float y = sideBySide ? 160.0f : (i == 0 ? 156.0f : 174.0f);
        dl.text(cx, y, Align::Centre, TextStyleId::Caption, ctx.palette.text2, cols[i].caption);
        auto m = cols[i].m;
        m.markerOver = true;
        drawBars(dl, ctx, cx - 9, m.showHold ? kBusTopHold : kBusTop, kBusBottom, 10, m);
        if (m.showHold)
        {
            const auto r = busReadoutRect(i);
            peakReadout(dl, ctx, cx, r.y + r.h / 2, r.w - 4, m.holdDb, false);
        }
    }
}

RectF Meter::busReadoutRect(int column) noexcept
{
    return {kBusX + kBusPitch * static_cast<float>(column & 1), 186, kBusW, 16}; // under the two-line captions (174)
}

namespace
{
// A level with one decimal that changes while it is watched. The caption's figures differ in width, so a number centred
// as a whole moves sideways with every change. Here each figure has a cell of its own, counted from a point that stays
// where it is. The cells are whole panel pixels, and the point lies so that numbers with one and with two figures before
// it are equally far off the centre.
void steadyLevel(DrawList& dl, float cx, float cy, bool mono, std::uint32_t ink, std::string_view text)
{
    constexpr float px = 1.6f; // canvas units per pixel on the SP-16
    const float figure = (mono ? 5 : 6) * px, point = (mono ? 5 : 3) * px, sign = 5 * px;
    const auto dot = text.find('.');
    if (dot == std::string_view::npos) // "nan", "inf": a level that is no number
        return dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Caption, ink, text);
    const float x = cx + (sign + 0.5f * figure - point) / 2; // the point's left edge
    const auto draw = [&](float centre, std::size_t at)
    { dl.text(centre, CapMid{cy}, Align::Centre, TextStyleId::Caption, ink, text.substr(at, 1)); };
    draw(x - figure * static_cast<float>(dot - 1) - sign / 2, 0);
    for (std::size_t i = 1; i < dot; ++i)
        draw(x - figure * (static_cast<float>(dot - i) - 0.5f), i);
    draw(x + point / 2, dot);
    draw(x + point + figure / 2, dot + 1);
}
} // namespace

void Meter::peakReadout(DrawList& dl, const UiContext& ctx, float cx, float cy, float w, float holdDb, bool dim)
{
    const auto& p = ctx.palette;
    char text[16]; // lint-ok: a text buffer
    std::uint32_t ink = dim ? p.text3 : p.text2;
    if (holdDb <= -60.0f)
    {
        if (p.noir)
            return; // A silent channel has no peak label.
        return dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Caption, p.text3, "-\xE2\x88\x9E"); // -∞
    }
    if (holdDb >= 0.0f)
    {
        std::snprintf(text, sizeof text, "+%.1f", static_cast<double>(holdDb));
        dl.fill({cx - w / 2, cy - 8, w, 16}, dim ? theme::withOpacity(p.rec, 0.4f) : p.rec, tk::radiusXs);
        ink = p.onAccent;
    }
    else
    {
        std::snprintf(text, sizeof text, "%.1f", static_cast<double>(holdDb)); // −0.04 reads "-0.0": below 0 dBFS
        if (holdDb > -3.0f && ! dim)
            ink = p.warn;
    }
    steadyLevel(dl, cx, cy, p.noir, ink, text);
}

MeterModel Meter::bus(std::string_view binds, const EngineFeeds* feeds, const UiState* state, double nowMs) noexcept
{
    static const EngineFeeds silent{};
    const auto& f = feeds != nullptr ? *feeds : silent;
    const bool send = binds == "send";
    const bool xy = binds == "xy";
    const auto& l = xy ? f.xy() : (send ? f.send() : (binds == "phones" ? f.phones() : f.master()));
    MeterModel m;
    m.caption = xy ? kXyOutputLabels[f.xyOutput()] : (send ? "SEND" : "MASTER");
    for (int ch = 0; ch < 2; ++ch)
    {
        m.db[ch] = l.db[ch];
        m.peakDb[ch] = l.peakDb[ch];
        m.clip[ch] = clipped(l, ch, nowMs);
    }
    m.holdDb = l.holdDb;
    m.faderDb = 0;
    if (xy && (f.xyOutput() != 0 || ! f.xyAvailable(0)))
        m.faderDb = -120.0f;
    else if (! send && state != nullptr)
        m.faderDb = state->masterGain > 0 ? 20.0f * std::log10(state->masterGain) : -120.0f;
    return m;
}

void Meter::build(DrawList& dl, const UiContext& ctx) const
{
    const auto m = bus(binds_, feeds_, state_, ctx.nowMs);
    if (binds_ == "xy" && feeds_ != nullptr)
    {
        drawnXyOutput_ = feeds_->xyOutput();
        drawnXyAvailable_ = feeds_->xyAvailable(drawnXyOutput_);
    }
    redraw_.record(m);
    if (column_.x == 1176) // lint-ok: the right meter column (layout::bodyRects meterR)
    {
        // The master meter uses the full height with a dB scale on the left.
        const bool glass = ctx.palette.cloudPop && theme::cloud::padGrid(ctx.focus.screen);
        constexpr auto panel = theme::cloud::master;
        const float top = glass ? panel.y + 64 : 221;
        const float bottom = glass ? panel.bottom() - 22 : layout::contentBottom - 2;
        const float x = glass ? panel.x + 14 : column_.x;
        dl.text(glass ? panel.x + panel.w / 2 : x + 38, glass ? panel.y + 31 : 183,
                Align::Centre, TextStyleId::ValueS, ctx.palette.text2,
                glass && m.caption == "MASTER" ? "Master" : m.caption);
        for (const int db : {3, 0, -10, -20, -30, -40, -50})
        {
            char label[8];
            std::snprintf(label, sizeof label, "%d", db);
            const float y = meterY(static_cast<float>(db), top, bottom, m.topDb);
            dl.text(x + 25, CapMid{y + 0.5f}, Align::Right, TextStyleId::Body, ctx.palette.text2, label);
            dl.fill({x + 29, y, 5, 1}, ctx.palette.borderStrong);
        }
        for (int db = -5; db > -50; db -= 10)
            dl.fill({x + 31, meterY(static_cast<float>(db), top, bottom, m.topDb), 3, 1.6f}, ctx.palette.borderStrong);
        const auto& p = ctx.palette;
        const bool endMarks = p.classic && ! p.driftos && ctx.focus.screen == "home" && binds_ == "master";
        drawBars(dl, ctx, x + 38, top, bottom, 16, m, endMarks);
        return;
    }
    drawColumn(dl, ctx, column_.x, m, kColMid, column_.bottom() - 2);
}

bool Meter::dirty(double nowMs) const
{
    if (feeds_ == nullptr)
        return false;
    if (binds_ == "xy")
        return drawnXyOutput_ != feeds_->xyOutput() || drawnXyAvailable_ != feeds_->xyAvailable(drawnXyOutput_) ||
               redraw_.dirty(feeds_->xy(), nowMs);
    return redraw_.dirty(binds_ == "send" ? feeds_->send() : feeds_->master(), nowMs);
}

bool MeterRedraw::dirty(const EngineFeeds::Level& level, double nowMs) const noexcept
{
    // Poll clears an expired peak during the last redraw, including after a delayed frame.
    return level.peakNeedsRedraw() || drawnClip_[0] != clipped(level, 0, nowMs) ||
           drawnClip_[1] != clipped(level, 1, nowMs);
}

} // namespace gui
