#include "gui/widgets/Meter.h"

#include "gui/core/UiState.h"
#include "gui/theme/ClassicMixer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr double kClipLatchMs = EngineFeeds::kClipLatchMs;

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

// --- drawing ---------------------------------------------------------------------------------------------------------
void Meter::drawBars(DrawList& dl, const UiContext& ctx, float x, float top, float bottom, float pitch,
                     const MeterModel& m)
{
    const auto& p = ctx.palette;
    const float op = m.dim ? 0.4f : 1.0f;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float bx = x + pitch * static_cast<float>(ch);
        dl.fill({bx, top, 8, bottom - top}, p.surface3, 2);
        const float db = std::clamp(m.db[ch], -120.0f, m.topDb);
        if (db > -119.0f)
        {
            const float y = meterY(db, top, bottom, m.topDb), yMid = meterY(-6.0f, top, bottom, m.topDb),
                        yHigh = meterY(-1.0f, top, bottom, m.topDb);
            const float lowTop = std::max(y, yMid);
            dl.fill({bx, lowTop, 8, bottom - lowTop}, theme::withOpacity(p.meterLow, op), 2);
            if (y < yMid)
                dl.fill({bx, std::max(y, yHigh), 8, yMid - std::max(y, yHigh)}, theme::withOpacity(p.meterMid, op));
            if (y < yHigh)
                dl.fill({bx, y, 8, yHigh - y}, theme::withOpacity(p.meterHigh, op));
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
        dl.text(right, meterY(l.db, top, bottom), Align::Right, TextStyleId::Caption, ctx.palette.text3, l.text);
    dl.text(right, bottom + 6, Align::Right, TextStyleId::Caption, ctx.palette.text3, "\xE2\x88\x92\xE2\x88\x9E");
}
} // namespace

void Meter::drawColumn(DrawList& dl, const UiContext& ctx, float x, const MeterModel& m, float centre)
{
    const float cx = x + centre;
    dl.text(cx, 160, Align::Centre, TextStyleId::Caption, ctx.palette.text2, m.caption);
    if (m.scale)
        drawScale(dl, ctx, x + kColScaleR, kBusTop, kBusBottom);
    auto mm = m;
    mm.markerOver = true;
    drawBars(dl, ctx, cx - 9, kBusTop, kBusBottom, 10, mm);
}

void Meter::drawClassicMixerBars(DrawList& dl, const UiContext& ctx, RectF well, const MeterModel& m,
                                 std::uint32_t washedColour)
{
    static const MeterRamp classicRamp(theme::classicMixer), hdslaveRamp(tk::hdslave);
    const auto& p = ctx.palette;
    const auto& ramp = p.hdslave ? hdslaveRamp : classicRamp;
    constexpr float pixel = 1.6f; // one pixel on the 800-wide display
    constexpr float gap = 2 * pixel, pointerW = 4 * pixel;
    const float top = well.y + kClassicPadding, bottom = well.bottom() - kClassicPadding;
    const float barW = (well.w - 2 * kClassicPadding - 2 * gap - pointerW) / 2;
    const auto rampRow = [&](float y)
    { return std::clamp(static_cast<int>((y - top) / (bottom - top) * 255), 0, 255); };
    const auto tint = theme::withOpacity(p.playhead, m.dim ? 0.4f : 1.0f);
    const bool mutedPanel = p.hdslave && m.dim && washedColour == 0;
    const auto mutedFace = (p.bg & 0xff000000u) | (theme::mix(p.bg, p.surface1, 0.55f) & 0xffffffu);
    dl.fill(well, mutedPanel ? mutedFace : p.surface1, 2);
    for (int ch = 0; ch < 2; ++ch)
    {
        const float x = well.x + kClassicPadding + ch * (barW + gap);
        const RectF lane{x, top, barW, bottom - top};
        dl.fill(lane, mutedPanel ? p.surface1 : p.surface3);
        if (washedColour)
            dl.fill(lane, theme::withOpacity(washedColour, 0.16f));
        if (m.db[ch] > -55)
        {
            const float y = mixerLevelY(m.db[ch], top, bottom);
            const RectF lit{x, y, barW, bottom - y};
            if (washedColour)
                dl.fill(lit, washedColour);
            else
                dl.image(lit, ramp.tails[rampRow(y)], tint);
        }
        if (m.peakDb[ch] > -55)
        {
            const float y = std::min(mixerLevelY(m.peakDb[ch], top, bottom), bottom - pixel);
            const auto ink = washedColour ? washedColour : (tint & 0xff000000u) | (ramp.colours[rampRow(y)] & 0xffffffu);
            dl.fill({x, y, barW, pixel}, ink);
        }
        if (m.clip[ch])
            dl.fill({x, top, barW, pixel}, p.meterHigh);
    }
    const float travel = well.h - 2 * kClassicFaderInset;
    const float y = well.bottom() - kClassicFaderInset - std::clamp(m.volume01, 0.0f, 1.0f) * travel;
    const float pointerX = well.right() - kClassicPadding - pointerW;
    for (int i = 0; i < 4; ++i)
    {
        const float halfH = (i + 0.5f) * pixel;
        dl.fill({pointerX + i * pixel, y - halfH, pixel, 2 * halfH}, mutedPanel ? p.border : (m.dim ? p.text3 : p.text1));
    }
}

void Meter::drawClassicBusPair(DrawList& dl, const UiContext& ctx, const MeterModel& send, const MeterModel& master)
{
    constexpr RectF sendWell{1148.8f, 217.6f, 32, 393.6f}, masterWell{1219.2f, 217.6f, 32, 393.6f};
    for (int i = 0; i < 2; ++i)
    {
        const auto& well = i == 0 ? sendWell : masterWell;
        dl.text(well.x + well.w / 2, 182, Align::Centre, TextStyleId::Body, ctx.palette.text2, i == 0 ? "SEND" : "MASTER");
        drawClassicMixerBars(dl, ctx, well, i == 0 ? send : master);
    }
    for (const int db : {3, 0, -10, -20, -30, -40, -50})
    {
        char text[8];
        std::snprintf(text, sizeof text, "%d", db);
        const auto y = mixerLevelY(static_cast<float>(db), masterWell.y + kClassicPadding,
                                masterWell.bottom() - kClassicPadding);
        dl.text(masterWell.x - 8, y, Align::Right, TextStyleId::ValueS, ctx.palette.text2, text);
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
        drawBars(dl, ctx, cx - 9, kBusTop, kBusBottom, 10, m);
    }
}

MeterModel Meter::bus(std::string_view binds, const EngineFeeds* feeds, const UiState* state, double nowMs) noexcept
{
    static const EngineFeeds silent{};
    const auto& f = feeds != nullptr ? *feeds : silent;
    const bool send = binds == "send";
    const auto& l = send ? f.send() : f.master();
    MeterModel m;
    m.caption = send ? std::string_view("SEND") : std::string_view("MASTER");
    for (int ch = 0; ch < 2; ++ch)
    {
        m.db[ch] = l.db[ch];
        m.peakDb[ch] = l.peakDb[ch];
        m.clip[ch] = nowMs - l.clipAtMs[ch] < kClipLatchMs;
    }
    m.faderDb = 0;
    if (! send && state != nullptr)
        m.faderDb = state->masterGain > 0 ? 20.0f * std::log10(state->masterGain) : -120.0f;
    return m;
}

void Meter::build(DrawList& dl, const UiContext& ctx) const
{
    const auto m = bus(binds_, feeds_, state_, ctx.nowMs);
    if (ctx.palette.classic && column_.x == 1176) // lint-ok: the right meter column (layout::bodyRects meterR)
    {
        // The Classic geometry's master meter: the stock display's taller bars with a dB scale on their left.
        constexpr float top = 221, bottom = 606;
        const float x = column_.x;
        dl.text(x + 38, 183, Align::Centre, TextStyleId::ValueS, ctx.palette.text2, m.caption);
        for (const int db : {3, 0, -10, -20, -30, -40, -50})
        {
            char label[8];
            std::snprintf(label, sizeof label, "%d", db);
            const float y = meterY(static_cast<float>(db), top, bottom, m.topDb);
            dl.text(x + 25, y, Align::Right, TextStyleId::Body, ctx.palette.text2, label);
            dl.fill({x + 29, y, 5, 1}, ctx.palette.borderStrong);
        }
        drawBars(dl, ctx, x + 38, top, bottom, 16, m);
        return;
    }
    drawColumn(dl, ctx, column_.x, m, kColMid);
}

bool Meter::dirty(double nowMs) const
{
    if (feeds_ == nullptr)
        return false;
    const auto& l = binds_ == "send" ? feeds_->send() : feeds_->master();
    return l.db[0] > -120.0f || l.db[1] > -120.0f || nowMs - l.peakAtMs[0] < tk::motionPeakHoldMs + 20 ||
           nowMs - l.clipAtMs[0] < kClipLatchMs + 20 || nowMs - l.clipAtMs[1] < kClipLatchMs + 20;
}

} // namespace gui
