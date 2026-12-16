// MASTER METER (screen `mixer.meter`, parent MIXER: a tap on MIXER's MASTER meter opens it). Template Full, context bar
// menu. Knob strip MASTER METER: TARGET, TP CEILING, HISTORY, RANGE, PEAK HOLD, MEASURE (MasterMeterParams.h); SHIFT
// page MASTER · FILTER: MASTER volume and the analog filter's ACTIVE, DRIVE and HP CUTOFF. Reads view "meter.master"
// (MasterMeterView.h); while it is open it sends `meter.keepAlive` (the engine measures only then).
//
// Body (canvas lpx; content y 152–632), the big picture first, every reading to one decimal:
//   HEADLINE y 152–236   five compact tiles, a bar down each one's edge in its reading's zone: INTEGRATED (the
//                        largest; its distance to TARGET and ON / ABOVE / BELOW TARGET), SHORT TERM and MOMENTARY
//                        (each with its maximum; warn above TARGET + 1 LU), LOUDNESS RANGE (with PLR) and TRUE PEAK
//                        MAX (its HEADROOM to TP CEILING, or how far OVER it)
//   LEVELS   x 16–676    the signal chain left to right, vertical meters on one dBFS scale (+3 down to RANGE: −60 …
//                        −24 dB): PRE FILTER, what the analog filter does to the level, POST FILTER, what MAIN OUT's
//                        stage does (output trim, MAIN OUT level, mute-all), OUTPUT. A channel is two bars, its peak's
//                        slim one (the held peak a line over it) beside its RMS's wide one, both in one gradient that
//                        reaches red at TP CEILING; the scale see-through over them; L and R light red when they clip;
//                        below, the highest sample since RESET (MAX, red from TP CEILING) and the RMS; OVERS; PHASE
//                        (the output's correlation, +1 … −1) as a vertical meter
//   HISTORY  x 688–1264  over HISTORY's width, scrolling, on a LUFS scale around TARGET (+9 … −27 LU): SHORT TERM as
//                        the average line, MOMENTARY as the range around it, both where they were measured
//                        (MasterMeterGraph.h); SHORT TERM's distribution since RESET on the left, MOMENTARY now as a
//                        bar on the right; the state, the program time, RESET and PAUSE. The loudness gradient: green
//                        on TARGET, toward orange over it, toward the accent under it
// The colours are the signal's: lanes, grids and TARGET's band are neutral, and only TP CEILING's hairline is red.
// Everything glides between the engine's readings at the display's rate (MasterMeterMotion.h); the colours are
// MasterMeterRamp.h's.
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/MasterMeterGraph.h"
#include "gui/screens/mixer/MasterMeterMotion.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterRamp.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace gui::screens
{
namespace
{
using View = MasterMeterView;
constexpr float kNone = View::kNone;

// HEADLINE
constexpr float kTileY = 152, kTileH = 84, kTileGap = 10;
constexpr float kHeroW = 300, kTileW = (1248 - kHeroW - 4 * kTileGap) / 4;
// LEVELS
constexpr RectF kLevels {16, 246, 660, 386};
constexpr float kPeakKeyX = 284, kRmsKeyX = 356;
constexpr float kHeadY = 264;                                      // the panels' first row
constexpr float kScaleRight = 56;                                  // the dB labels' right edge
// Everything that moves sits on multiples of 8 lpx: whole pixels on the panel (5) and on the canvas, so a moving edge
// is soft only where it moves.
constexpr float kGroupX0 = 68, kGroupW = 128, kStageW = 80;         // a pair of bars, then the stage before the next
constexpr float kBarInset = 4, kBarW = 56, kBarGap = 8;             // a pair's channels, and in each, outside in:
constexpr float kPeakW = 12.8f, kPeakGap = 3.2f;                    // the slim peak bar, then RMS's wide one
constexpr float kNameY = 289, kCapY = 301, kCapH = 14;              // the pair's name; L / R (the clip lamps)
constexpr float kBarTop = 320, kBarBottom = 568, kMaxY = 592, kRmsY = 614;
constexpr float kTopDb = 3.0f;                                      // the scale's top (+3 dBFS: overs show)
constexpr float kCorrX = 624, kCorrW = 24, kPhaseCaution = 0.2f;    // PHASE reads red below −0.2
// HISTORY
constexpr RectF kHistory {688, 246, 576, 334};
constexpr float kDistX0 = 696, kDistW = 40, kPlotX0 = 744, kPlotX1 = 1184, kNowX = 1192, kNowW = 16;
constexpr float kPlotTop = 280, kPlotBottom = 536;
constexpr float kAboveTargetLu = 9, kBelowTargetLu = 27; // the graph's span around TARGET (the EBU +9 scale's)
constexpr RectF kReset {1016, 588, 118, 44}, kPause {1146, 588, 118, 44};
constexpr float kAverageLine = 3.2f;                                // SHORT TERM's line: two pixels on the panel
constexpr std::uint32_t kBandAlpha = 0x12, kTargetAlpha = 0x58;     // TARGET ± 1 LU and TARGET, neutral
constexpr double kKeepAliveMs = 250;

// `c` at alpha `a`, scaled by c's own alpha: a faded palette (a screen fading in) fades every ink drawn from it.
std::uint32_t withAlpha(std::uint32_t c, std::uint32_t a) noexcept
{
    return ((a * (c >> 24) + 127) / 255) << 24 | (c & 0x00FFFFFFu);
}

// The page's colours: three gradients (MasterMeterRamp.h), each one ink to the next without a step.
//   LEVEL (dBFS): the skin's meter colours (the ones MIXER's meters use). Deep green at the scale's bottom, green at
//   20 dB under TP CEILING, yellow at 7 dB under it, orange between (about −6 dBFS at the knob's −1.0, MIXER's line),
//   red at TP CEILING and above. A bar is sample peaks and a true peak is never lower, so full red is always a
//   true-peak over.
//   LOUDNESS (LUFS against TARGET): the accent from 10 LU under, green on TARGET ± 1 LU, orange 3.5 LU over and toward
//   red above that.
//   PHASE: green from +0.36 up, yellow at 0, red from −0.36 down.
constexpr float kYellowUnder = 7.0f, kGreenUnder = 20.0f; // dB under TP CEILING
float fadeOf(const tokens::Palette& p) noexcept
{
    return static_cast<float>(p.text1 >> 24) / 255.0f;
}
constexpr std::uint32_t kOpaque = 0xFFFFFFFFu; // an image as it is
std::uint32_t opacityOf(const tokens::Palette& p) noexcept
{
    return theme::withOpacity(kOpaque, fadeOf(p));
}
// One surface pixel in canvas lpx.
float pixelOf(const UiContext& ctx) noexcept
{
    return 1.0f / std::max(ctx.textScale, 0.25f);
}
float snapped(float v, float px) noexcept
{
    return std::round(v / px) * px;
}
std::uint32_t momentaryInk(const tokens::Palette& p) noexcept
{
    return withAlpha(p.text1, 0x48u);
}
// An empty lane: a neutral well a little off the panel's face.
std::uint32_t laneInk(const tokens::Palette& p) noexcept
{
    const auto face = draw::plotPanelInk(p);
    return (face & 0xFF000000u) | (theme::mix(face, p.surface3, p.outlined ? 0.45f : 0.6f) & 0x00FFFFFFu);
}
// The lit part of a column from `y` down to the lane's bottom. An image covers whole pixels, so it starts at the next
// one and the part pixel above it is a fill: the edge moves by fractions of a pixel.
void litColumn(DrawList& dl, float px, RectF lane, float y, const MasterMeterRamp& ramp, float fade)
{
    y = std::max(y, lane.y);
    if (lane.bottom() - y < 0.02f * px)
        return;
    const auto at = [&](float v) { return (v - lane.y) / lane.h; };
    const float whole = std::min(std::ceil(y / px - 0.01f) * px, lane.bottom());
    if (whole - y > 0.01f * px)
        dl.fill({lane.x, y, lane.w, whole - y}, theme::withOpacity(ramp.litInk(at(y)), fade));
    if (lane.bottom() > whole)
        dl.image({lane.x, whole, lane.w, lane.bottom() - whole}, ramp.lit(at(whole)),
                 theme::withOpacity(kOpaque, fade));
}
bool none(float v) noexcept
{
    return v <= kNone + 1;
}
// One decimal with a true minus sign ("−12.8"); `plus` writes "+0.8" for a positive value; −0.04 prints 0.0.
void number(char* buf, std::size_t n, float v, bool plus = false)
{
    const float r = std::round(v * 10.0f) / 10.0f;
    if (r < 0.0f)
        std::snprintf(buf, n, "\xE2\x88\x92%.1f", static_cast<double>(-r));
    else
        std::snprintf(buf, n, plus && r > 0.0f ? "+%.1f" : "%.1f", static_cast<double>(r));
}
// A level in dB: "--" before anything was measured, "−∞" for silence while measuring.
void level(char* buf, std::size_t n, float v, bool live)
{
    if (none(v))
        std::snprintf(buf, n, "%s", live ? "\xE2\x88\x92\xE2\x88\x9E" : "--");
    else
        number(buf, n, v);
}
float capHeight(TextStyleId s) noexcept
{
    return 0.72f * theme::textStyle(s).size;
}
// A number and its unit on one baseline.
void valueUnit(DrawList& dl, const UiContext& ctx, float x, float cy, TextStyleId style, std::uint32_t ink,
               std::string_view text, std::string_view unit, std::uint32_t unitInk)
{
    dl.text(x, CapMid {cy}, Align::Left, style, ink, text);
    const float w = ctx.measure(style, text);
    const float unitCy = cy + (capHeight(style) - capHeight(TextStyleId::Label)) / 2;
    dl.text(x + w + 8, CapMid {unitCy}, Align::Left, TextStyleId::Label, unitInk, unit);
}

// What the page reads besides the view: the knobs.
struct Settings
{
    float target = -14, ceiling = -1, window = 60, bottomDb = -60;
    float signature = 0; // changes when any knob does
};
// A loudness against TARGET: green within ± 1 LU, orange above, the accent below.
std::uint32_t zoneInk(const tokens::Palette& p, float lufs, const Settings& s) noexcept
{
    return lufs > s.target + 1.0f ? p.warn : lufs >= s.target - 1.0f ? p.play : p.accent;
}

Settings settingsOf(ScreenHost* host) noexcept
{
    Settings s;
    const float t = meterValue(host, "meter.target"), c = meterValue(host, "meter.ceiling"),
                w = meterValue(host, "meter.time"), r = meterValue(host, "meter.range");
    s.target = t;
    s.ceiling = meterCeilingDb(c);
    s.window = meterTimeSeconds(w);
    s.bottomDb = -meterRangeDb(r);
    s.signature = t * 1.0f + c * 101.0f + w * 10007.0f + r * 1000003.0f;
    return s;
}

class MasterMeterPage final : public Widget
{
public:
    explicit MasterMeterPage(const BodyArgs& a) noexcept : host_(a.host), bounds_(a.bounds) {}
    RectF bounds() const noexcept override { return bounds_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        keepAlive(ctx.nowMs);
        const View* v = host_ != nullptr ? host_->viewAs<View>(kMasterMeterView) : nullptr;
        static const View kEmpty {};
        const View& view = v != nullptr ? *v : kEmpty;
        const auto s = settingsOf(host_);
        drawnSerial_ = view.serial;
        drawnSettings_ = s.signature;
        motion_.step(view, ctx.nowMs);
        setRamps(ctx.palette, s);
        headline(dl, ctx, view, s);
        levels(dl, ctx, view, s);
        history(dl, ctx, view, s);
        footer(dl, ctx, view);
    }

    bool dirty(double nowMs) const override
    {
        keepAlive(nowMs);
        const View* v = host_ != nullptr ? host_->viewAs<View>(kMasterMeterView) : nullptr;
        return (v != nullptr && v->serial != drawnSerial_) || motion_.moving() ||
               settingsOf(host_).signature != drawnSettings_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        const char* id = contains(kReset, x, y) ? "meter.reset" : contains(kPause, x, y) ? "meter.pause" : nullptr;
        if (id == nullptr)
            return false;
        host_->command({id});
        return true;
    }

private:
    void keepAlive(double nowMs) const
    {
        if (host_ == nullptr || nowMs - keptAliveMs_ < kKeepAliveMs)
            return;
        keptAliveMs_ = nowMs;
        host_->command({"meter.keepAlive"});
    }

    // ---- HEADLINE ----------------------------------------------------------------------------------------------
    struct Tile
    {
        std::string_view caption, aside;
        const char* value;
        std::string_view unit;
        std::uint32_t ink;
        const char* status;
        std::uint32_t statusInk;
        std::uint32_t rail = 0; // the reading's zone, a bar down the tile's left edge (0: none)
    };
    static void tile(DrawList& dl, const UiContext& ctx, RectF r, const Tile& t, bool hero)
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, r, tokens::radiusM);
        if (hero)
            dl.fill(r, withAlpha(p.text1, 0x0Cu), tokens::radiusM);
        if (t.rail != 0)
            dl.fill({r.x + 5, r.y + 12, 4, r.h - 24}, t.rail, 2);
        dl.text(r.x + 16, CapMid {r.y + 15}, Align::Left, TextStyleId::Label, hero ? p.text1 : p.text2, t.caption);
        if (! t.aside.empty())
            dl.text(r.right() - 16, CapMid {r.y + 15}, Align::Right, TextStyleId::Label, p.text3, t.aside);
        valueUnit(dl, ctx, r.x + 16, r.y + (hero ? 42 : 43), hero ? TextStyleId::ValueL : TextStyleId::Value, t.ink,
                  t.value, t.unit, p.text2);
        if (t.status != nullptr && t.status[0] != '\0')
            dl.text(r.x + 16, CapMid {r.y + 71}, Align::Left, hero ? TextStyleId::BodyStrong : TextStyleId::Label,
                    t.statusInk, t.status);
    }

    static void headline(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s)
    {
        const auto& p = ctx.palette;
        char value[5][24], status[5][64], aside[1][40];
        // INTEGRATED and its distance to TARGET.
        auto integratedInk = p.text1, integratedStatusInk = p.text2;
        status[0][0] = '\0';
        if (none(v.integrated))
            std::snprintf(value[0], sizeof value[0], "--");
        else
        {
            number(value[0], sizeof value[0], v.integrated);
            const float d = v.integrated - s.target;
            char dl1[24];
            number(dl1, sizeof dl1, d, true);
            const bool on = std::abs(d) <= 1.0f;
            std::snprintf(status[0], sizeof status[0], "%s LU  %s", dl1,
                          on ? "ON TARGET" : (d > 0 ? "ABOVE TARGET" : "BELOW TARGET"));
            integratedStatusInk = on ? p.play : (d > 0 ? p.warn : p.text1);
        }
        const long target = std::lround(s.target); // whole LU (the knob's steps)
        if (target < 0)
            std::snprintf(aside[0], sizeof aside[0], "TARGET \xE2\x88\x92%ld", -target);
        else
            std::snprintf(aside[0], sizeof aside[0], "TARGET %ld", target);
        // SHORT TERM and MOMENTARY with their maxima: warn above TARGET's band.
        const auto loudness = [&](int i, float now, float max) {
            if (none(now))
                std::snprintf(value[i], sizeof value[i], "--");
            else
                number(value[i], sizeof value[i], now);
            char m[24];
            if (none(max))
                std::snprintf(status[i], sizeof status[i], "MAX --");
            else
            {
                number(m, sizeof m, max);
                std::snprintf(status[i], sizeof status[i], "MAX %s", m);
            }
        };
        loudness(1, v.shortTerm, v.shortTermMax);
        loudness(2, v.momentary, v.momentaryMax);
        const auto loudInk = [&](float now) { return none(now) ? p.text3 : now > s.target + 1.0f ? p.warn : p.text1; };
        // LOUDNESS RANGE and PLR.
        const float plr = ! none(v.truePeakMaxDb) && ! none(v.integrated) ? v.truePeakMaxDb - v.integrated : kNone;
        if (v.rangeValid)
            number(value[3], sizeof value[3], v.range);
        else
            std::snprintf(value[3], sizeof value[3], "--");
        if (none(plr))
            std::snprintf(status[3], sizeof status[3], "PLR --");
        else
        {
            char t[24];
            number(t, sizeof t, plr);
            std::snprintf(status[3], sizeof status[3], "PLR %s LU", t);
        }
        // TRUE PEAK MAX against TP CEILING.
        auto tpInk = p.text1, tpStatusInk = p.text2;
        status[4][0] = '\0';
        if (none(v.truePeakMaxDb))
        {
            std::snprintf(value[4], sizeof value[4], "%s", v.live ? "\xE2\x88\x92\xE2\x88\x9E" : "--");
            tpInk = p.text3;
        }
        else
        {
            number(value[4], sizeof value[4], v.truePeakMaxDb);
            const float over = v.truePeakMaxDb - s.ceiling;
            char t[24];
            number(t, sizeof t, std::abs(over));
            if (over > 0.0f)
            {
                std::snprintf(status[4], sizeof status[4], "OVER BY %s dB", t);
                tpInk = tpStatusInk = p.rec;
            }
            else
            {
                std::snprintf(status[4], sizeof status[4], "HEADROOM %s dB", t);
                tpStatusInk = p.play;
            }
        }

        float x = 16;
        const auto next = [&](float w) {
            const RectF r {x, kTileY, w, kTileH};
            x += w + kTileGap;
            return r;
        };
        const auto rail = [&](float lufs) { return none(lufs) ? 0u : zoneInk(p, lufs, s); };
        tile(dl, ctx, next(kHeroW),
             {"INTEGRATED", aside[0], value[0], "LUFS", none(v.integrated) ? p.text3 : integratedInk, status[0],
              integratedStatusInk, rail(v.integrated)},
             true);
        tile(dl, ctx, next(kTileW),
             {"SHORT TERM", "3 S", value[1], "LUFS", loudInk(v.shortTerm), status[1], p.text2, rail(v.shortTerm)},
             false);
        tile(dl, ctx, next(kTileW),
             {"MOMENTARY", "0.4 S", value[2], "LUFS", loudInk(v.momentary), status[2], p.text2, rail(v.momentary)},
             false);
        tile(dl, ctx, next(kTileW),
             {"LOUDNESS RANGE", "", value[3], "LU", v.rangeValid ? p.text1 : p.text3, status[3], p.text2}, false);
        tile(dl, ctx, next(kTileW),
             {"TRUE PEAK MAX", "", value[4], "dBTP", tpInk, status[4], tpStatusInk,
              none(v.truePeakMaxDb) ? 0u : tpStatusInk},
             false);
    }

    // ---- LEVELS ------------------------------------------------------------------------------------------------
    static float groupX(int i) noexcept { return kGroupX0 + static_cast<float>(i) * (kGroupW + kStageW); }
    static float yOf(float db, float bottom) noexcept
    {
        const float t = std::clamp((db - bottom) / (kTopDb - bottom), 0.0f, 1.0f);
        return kBarBottom - t * (kBarBottom - kBarTop);
    }

    static float levelT(float db, float bottomDb) noexcept { return (kTopDb - db) / (kTopDb - bottomDb); }
    void setRamps(const tokens::Palette& p, const Settings& s) const
    {
        using Stop = MasterMeterRamp::Stop;
        const auto& m = p.customTrackColours ? (p.driftos ? tokens::driftos : theme::classicMixer)
                                             : (p.outlined ? tokens::lightContrast : tokens::dark);
        const float deep = p.outlined ? 0.8f : 0.6f; // the scale's far end
        const auto level = [&](float db) { return levelT(db, s.bottomDb); };
        const auto yellow = blendInk(m.meterMid, m.meterHigh, 0.1f);
        levels_.set(std::array {Stop {0.0f, m.meterHigh}, Stop {level(s.ceiling), m.meterHigh},
                                Stop {level(s.ceiling - kYellowUnder), yellow},
                                Stop {level(std::max(s.ceiling - kGreenUnder, s.bottomDb + 3)), m.meterLow},
                                Stop {1.0f, shadeInk(m.meterLow, deep, 0.85f)}});
        const auto lu = [](float over) { return (kAboveTargetLu - over) / (kAboveTargetLu + kBelowTargetLu); };
        loudness_.set(std::array {Stop {0.0f, blendInk(p.warn, p.rec, 0.7f)}, Stop {lu(3.5f), p.warn},
                                  Stop {lu(1.0f), p.play}, Stop {lu(-1.0f), p.play}, Stop {lu(-10.0f), p.accent},
                                  Stop {1.0f, shadeInk(p.accent, deep, 0.8f)}});
        phase_.set(std::array {Stop {0.0f, m.meterLow}, Stop {0.32f, m.meterLow}, Stop {0.5f, yellow},
                               Stop {0.68f, m.meterHigh}, Stop {1.0f, m.meterHigh}});
    }

    void levels(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), fade = fadeOf(p);
        draw::plotPanel(dl, p, kLevels, tokens::radiusM);
        dl.text(kLevels.x + 12, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, "LEVELS");
        dl.text(kLevels.x + 12 + ctx.measure(TextStyleId::Label, "LEVELS") + 10, CapMid {kHeadY}, Align::Left,
                TextStyleId::Label, p.text3, "dBFS");
        const auto key = [&](float x, RectF swatch, std::string_view name) {
            dl.fill({x, kHeadY - swatch.h / 2, swatch.w, swatch.h}, p.text3);
            dl.text(x + swatch.w + 8, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, name);
        };
        key(kPeakKeyX, {0, 0, 3.2f, 12}, "PEAK");
        key(kRmsKeyX, {0, 0, 11.2f, 12}, "RMS");
        char t[40];
        std::snprintf(t, sizeof t, "OVERS %u", static_cast<unsigned>(v.overs));
        dl.text(kLevels.right() - 10, CapMid {kHeadY}, Align::Right, TextStyleId::Label, v.overs != 0 ? p.rec : p.text2,
                t);

        // The scale: a tick every 6 dB (3 dB at RANGE 24 dB), labelled every 12 dB at RANGE 60 dB, else at every one.
        const float range = -s.bottomDb, step = range > 30 ? 6.0f : 3.0f, labelStep = range > 50 ? 12.0f : step;
        for (float db = 0; db >= s.bottomDb - 0.01f; db -= step)
        {
            const float y = yOf(db, s.bottomDb);
            const long whole = std::lround(db);
            const bool label = whole % std::lround(labelStep) == 0;
            const float len = label ? 7.0f : 4.0f;
            dl.fill({kGroupX0 - 3 - len, snapped(y - px / 2, px), len, px}, label ? p.text3 : p.borderStrong);
            if (! label)
                continue;
            if (whole < 0)
                std::snprintf(t, sizeof t, "\xE2\x88\x92%ld", -whole);
            else
                std::snprintf(t, sizeof t, "0");
            dl.text(kScaleRight, CapMid {y}, Align::Right, TextStyleId::Label, whole == 0 ? p.text1 : p.text3, t);
        }
        dl.text(kLevels.x + 12, CapMid {kMaxY}, Align::Left, TextStyleId::Label, p.text3, "MAX");
        dl.text(kLevels.x + 12, CapMid {kRmsY}, Align::Left, TextStyleId::Label, p.text3, "RMS");

        static constexpr std::string_view kNames[] = {"PRE FILTER", "POST FILTER", "OUTPUT"};
        for (int i = 0; i < View::kTaps; ++i)
            tapGroup(dl, ctx, v, s, i, kNames[i]);

        // The bars, a pass a layer. An empty lane is neutral: whatever has a colour is the signal, but for TP CEILING's
        // hairline, which the peak bar runs up against.
        const auto bars = [&](auto&& draw) {
            for (int i = 0; i < View::kTaps; ++i)
                for (int c = 0; c < 2; ++c)
                    draw(peakLane(i, c, px), rmsLane(i, c, px), motion_.tap(i), c);
        };
        const float ceilingY = snapped(yOf(s.ceiling, s.bottomDb) - px / 2, px);
        bars([&](RectF peak, RectF rms, const auto&, int) {
            dl.fill(peak, laneInk(p));
            dl.fill(rms, laneInk(p));
            dl.fill({peak.x, ceilingY, peak.w, px}, theme::withOpacity(levels_.litInk(0.0f), fade));
        });
        bars([&](RectF peak, RectF rms, const auto& tap, int c) {
            litColumn(dl, px, peak, yOf(tap.peakDb[c], s.bottomDb), levels_, fade);
            litColumn(dl, px, rms, yOf(tap.rmsDb[c], s.bottomDb), levels_, fade);
        });
        // The scale's labelled lines over the bars, see-through: the level reads off the bar without cutting it.
        for (float db = 0; db > s.bottomDb + 0.01f; db -= labelStep)
        {
            const float y = snapped(yOf(db, s.bottomDb) - px / 2, px);
            bars([&](RectF peak, RectF rms, const auto&, int) {
                dl.fill({peak.x, y, peak.w, px}, withAlpha(p.bg, 0x38u));
                dl.fill({rms.x, y, rms.w, px}, withAlpha(p.bg, 0x38u));
            });
        }
        bars([&](RectF peak, RectF, const auto& tap, int c) {
            if (tap.holdDb[c] > s.bottomDb)
                dl.fill({peak.x, std::min(yOf(tap.holdDb[c], s.bottomDb), peak.bottom() - px) - px, peak.w, 2 * px},
                        theme::withOpacity(levels_.litInk(levelT(tap.holdDb[c], s.bottomDb)), fade));
        });
        stages(dl, ctx, motion_.readouts());
        correlation(dl, ctx, motion_.readouts());
    }

    static float barX(int i, int c) noexcept
    {
        return groupX(i) + kBarInset + static_cast<float>(c) * (kBarW + kBarGap);
    }
    // A channel's two bars on whole pixels, the peak's at the pair's outer edge.
    static RectF peakLane(int i, int c, float px) noexcept
    {
        const float w = snapped(kPeakW, px);
        return {c == 0 ? barX(i, c) : barX(i, c) + kBarW - w, kBarTop, w, kBarBottom - kBarTop};
    }
    static RectF rmsLane(int i, int c, float px) noexcept
    {
        const float by = snapped(kPeakW, px) + snapped(kPeakGap, px);
        return {c == 0 ? barX(i, c) + by : barX(i, c), kBarTop, kBarW - by, kBarBottom - kBarTop};
    }

    // A pair's name, its clip lamps and its readouts: MAX as it is, RMS as it is refreshed to be read.
    void tapGroup(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s, int i,
                  std::string_view name) const
    {
        const auto& p = ctx.palette;
        const auto& tap = v.taps[static_cast<std::size_t>(i)];
        const float x = groupX(i), mid = x + kGroupW / 2;
        const auto nameStyle = fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label}, name,
                                        kGroupW + kStageW - 12);
        dl.text(mid, CapMid {kNameY}, Align::Centre, nameStyle, p.text1, name);
        for (int c = 0; c < 2; ++c)
        {
            const float bx = barX(i, c);
            // The channel's letter is its clip lamp: on red until the hold runs out, or RESET.
            const RectF cap {bx, kCapY, kBarW, kCapH};
            if (tap.clip[c])
                dl.fill(cap, p.rec, 2);
            dl.text(cap.x + cap.w / 2, CapMid {cap.y + cap.h / 2}, Align::Centre, TextStyleId::Label,
                    tap.clip[c] ? p.text1 : p.text3, c == 0 ? "L" : "R");
        }
        // MAX since RESET (the louder channel) and the RMS of both channels.
        const float max = std::max(tap.maxDb[0], tap.maxDb[1]);
        char t[24];
        if (none(max))
            std::snprintf(t, sizeof t, "--");
        else
            number(t, sizeof t, max);
        const auto maxInk = none(max) ? p.text3 : max >= s.ceiling ? p.rec : p.text1; // red as the bars are
        dl.text(mid, CapMid {kMaxY}, Align::Centre, TextStyleId::ValueS, maxInk, t);
        float rms = kNone;
        const auto& read = motion_.readouts().taps[static_cast<std::size_t>(i)];
        if (! none(read.rmsDb[0]) || ! none(read.rmsDb[1]))
        {
            const auto power = [](float db) { return none(db) ? 0.0f : std::pow(10.0f, db / 10.0f); };
            rms = 10.0f * std::log10(0.5f * (power(read.rmsDb[0]) + power(read.rmsDb[1])));
        }
        level(t, sizeof t, rms, v.live);
        dl.text(mid, CapMid {kRmsY}, Align::Centre, TextStyleId::ValueS, none(rms) ? p.text3 : p.text1, t);
    }

    // Between the pairs: what the analog filter and MAIN OUT's stage do to the level, and the signal's way.
    static void stage(DrawList& dl, const UiContext& ctx, int after, std::string_view line1, std::string_view line2,
                      std::string_view value, std::uint32_t ink)
    {
        const auto& p = ctx.palette;
        const float x0 = groupX(after) + kGroupW, x1 = groupX(after + 1), mid = (x0 + x1) / 2;
        const float cy = (kBarTop + kBarBottom) / 2;
        dl.text(mid, CapMid {cy - 32}, Align::Centre, TextStyleId::Caption, p.text3, line1);
        dl.text(mid, CapMid {cy - 16}, Align::Centre, TextStyleId::Caption, p.text3, line2);
        const auto style = fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label}, value, x1 - x0 - 8);
        dl.text(mid, CapMid {cy + 10}, Align::Centre, style, ink, value);
        draw::hline(dl, x0 + 10, x1 - 16, cy + 34, p.borderStrong);
        dl.text(x1 - 8, CapMid {cy + 34}, Align::Right, TextStyleId::Label, p.borderStrong, "\xE2\x96\xB8");
    }
    static void stages(DrawList& dl, const UiContext& ctx, const View& v)
    {
        const auto& p = ctx.palette;
        char t[40];
        auto ink = p.text1;
        switch (v.filter)
        {
        case View::Filter::Off:
            std::snprintf(t, sizeof t, "OFF");
            ink = p.text3;
            break;
        case View::Filter::Out12: std::snprintf(t, sizeof t, "OUT 1-2"); break;
        case View::Filter::Track: std::snprintf(t, sizeof t, "TRACK %d", v.filterTrack); break;
        case View::Filter::Master:
            if (v.filterDeltaValid)
            {
                number(t, sizeof t - 4, v.filterDeltaDb, true);
                std::strcat(t, " dB");
            }
            else
            {
                std::snprintf(t, sizeof t, "--");
                ink = p.text3;
            }
            break;
        }
        stage(dl, ctx, 0, "ANALOG", "FILTER", t, ink);
        ink = p.text1;
        const bool postAudible = ! none(v.taps[1].rmsDb[0]) && v.taps[1].rmsDb[0] > -80.0f;
        if (v.outputDeltaValid)
        {
            number(t, sizeof t - 4, v.outputDeltaDb, true);
            std::strcat(t, " dB");
            ink = std::abs(v.outputDeltaDb) >= 0.05f ? p.text1 : p.text2;
        }
        else if (v.live && postAudible && none(v.taps[2].rmsDb[0]) && none(v.taps[2].rmsDb[1]))
        {
            std::snprintf(t, sizeof t, "SILENT");
            ink = p.warn;
        }
        else
        {
            std::snprintf(t, sizeof t, "--");
            ink = p.text3;
        }
        stage(dl, ctx, 1, "MAIN OUT", "STAGE", t, ink);
    }

    // PHASE: the output's correlation, +1 at the top (mono), 0 (wide), −1 at the bottom (out of phase). The bar from 0
    // and its mark take the gradient's ink where they stand.
    void correlation(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), fade = fadeOf(p);
        const RectF well {kCorrX, kBarTop, kCorrW, kBarBottom - kBarTop};
        dl.text(well.x + well.w / 2 + 4, CapMid {kNameY}, Align::Centre, TextStyleId::Label, p.text1, "PHASE");
        const float mid = well.y + well.h / 2, half = well.h / 2 - 2 * px;
        dl.fill(well, laneInk(p));
        const float lx = well.right() + 6;
        dl.text(lx, CapMid {well.y + 6}, Align::Left, TextStyleId::Label, p.text3, "+1");
        dl.text(lx, CapMid {mid}, Align::Left, TextStyleId::Label, p.text3, "0");
        dl.text(lx, CapMid {well.bottom() - 6}, Align::Left, TextStyleId::Label, p.text3, "\xE2\x88\x92" "1");
        char t[40];
        auto ink = p.text3;
        if (v.correlationValid)
        {
            const float y = mid - motion_.correlation() * half, at = (y - well.y) / well.h;
            dl.fill({well.x, std::min(mid, y), well.w, std::abs(y - mid)},
                    theme::withOpacity(phase_.litInk(at), fade));
            dl.fill({well.x, y - 1.5f * px, well.w, 3 * px}, theme::withOpacity(phase_.litInk(at), fade));
            const float r = std::round(std::clamp(v.correlation, -1.0f, 1.0f) * 100.0f) / 100.0f;
            if (r < 0)
                std::snprintf(t, sizeof t, "\xE2\x88\x92%.2f", static_cast<double>(-r));
            else
                std::snprintf(t, sizeof t, r > 0 ? "+%.2f" : "%.2f", static_cast<double>(r));
            ink = v.correlation < -kPhaseCaution ? p.rec : p.text1;
        }
        else
            std::snprintf(t, sizeof t, "--");
        dl.fill({well.x, snapped(mid - px / 2, px), well.w, px}, withAlpha(p.text1, 0x70u));
        dl.text(well.x + well.w / 2 + 4, CapMid {kMaxY}, Align::Centre, TextStyleId::ValueS, ink, t);
    }

    // ---- HISTORY -----------------------------------------------------------------------------------------------
    static float lufsY(float lufs, const Settings& s) noexcept
    {
        const float top = s.target + kAboveTargetLu, bottom = s.target - kBelowTargetLu;
        const float t = (top - std::clamp(lufs, bottom, top)) / (top - bottom);
        return kPlotTop + t * (kPlotBottom - kPlotTop);
    }

    static float loudnessT(float y) noexcept { return (y - kPlotTop) / (kPlotBottom - kPlotTop); }
    void history(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        draw::plotPanel(dl, p, kHistory, tokens::radiusM);
        // The legend, each as it is drawn.
        float x = kHistory.x + 14;
        const float ly = kHeadY;
        dl.fill({x, ly - kAverageLine / 2, 18, kAverageLine}, p.play, kAverageLine / 2);
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "SHORT TERM");
        x += ctx.measure(TextStyleId::Label, "SHORT TERM") + 20;
        dl.fill({x, ly - 5, 18, 10}, momentaryInk(p), 2);
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "MOMENTARY");
        x += ctx.measure(TextStyleId::Label, "MOMENTARY") + 20;
        dl.fill({x, ly - 5, 18, 10}, withAlpha(p.text1, kBandAlpha), 2);
        dl.fill({x, snapped(ly - px / 2, px), 18, px}, withAlpha(p.text1, kTargetAlpha));
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "TARGET \xC2\xB1" "1 LU");
        dl.text(kHistory.right() - 10, CapMid {ly}, Align::Right, TextStyleId::Label, p.text3, "LUFS");

        // A column a surface pixel, at the motion's NOW edge. The scroll in quarters of a column: finer does not show,
        // and a slow graph is not drawn anew for nothing.
        const float width = kPlotX1 - kPlotX0, column = px * std::ceil(width / px / MasterMeterGraph::kMaxColumns);
        const int columns = static_cast<int>(std::lround(width / column));
        const double window = std::max(1.0, static_cast<double>(s.window) * 10), part = window / columns / 4;
        graph_.set(v, std::floor(motion_.scroll() / part) * part, window, columns);
        area(dl, p, s, column);
        // The grid every 6 LU from TARGET, labelled; TARGET's band and line. All neutral: the colours are the signal's.
        const float bottom = s.target - kBelowTargetLu;
        char t[40];
        for (float l = s.target + 6; l >= bottom - 0.01f; l -= 6)
        {
            const float y = lufsY(l, s);
            const bool isTarget = std::abs(l - s.target) < 0.01f;
            if (! isTarget)
                dl.fill({kPlotX0, snapped(y - px / 2, px), width, px}, withAlpha(p.border, 0x78u));
            number(t, sizeof t, l);
            const auto len = std::strlen(t);
            if (len > 2 && t[len - 2] == '.')
                t[len - 2] = '\0'; // whole LU: no decimal
            dl.text(kHistory.right() - 10, CapMid {y}, Align::Right, TextStyleId::Label,
                    isTarget ? p.text1 : p.text3, t);
        }
        const float bandTop = lufsY(s.target + 1, s), bandBottom = lufsY(s.target - 1, s);
        dl.fill({kPlotX0, bandTop, width, bandBottom - bandTop}, withAlpha(p.text1, kBandAlpha));
        dl.fill({kPlotX0, snapped(lufsY(s.target, s) - px / 2, px), width, px}, withAlpha(p.text1, kTargetAlpha));

        timeAxis(dl, ctx, s);
        distribution(dl, ctx, v, s);
        momentaryRange(dl, p, s, px, column);
        averageLine(dl, p, s, px, column);
        nowBar(dl, ctx, v, s);
    }

    static void timeAxis(DrawList& dl, const UiContext& ctx, const Settings& s)
    {
        const auto& p = ctx.palette;
        const float w = s.window;
        const float step = w >= 300 ? 60.0f : w >= 120 ? 30.0f : w >= 60 ? 10.0f : w >= 30 ? 5.0f : 2.0f;
        char t[40];
        for (float ago = 0; ago <= w + 0.01f; ago += step)
        {
            const float x = kPlotX1 - (kPlotX1 - kPlotX0) * ago / std::max(1.0f, w);
            const long whole = std::lround(ago);
            if (whole == 0)
                std::snprintf(t, sizeof t, "NOW");
            else if (whole % 60 == 0)
                std::snprintf(t, sizeof t, "\xE2\x88\x92%ldm", whole / 60);
            else
                std::snprintf(t, sizeof t, "\xE2\x88\x92%lds", whole);
            const auto align = whole == 0 ? Align::Right : (x <= kPlotX0 + 1 ? Align::Left : Align::Centre);
            dl.text(align == Align::Right ? x + 2 : x, CapMid {kPlotBottom + 16}, align, TextStyleId::Label, p.text3,
                    t);
            draw::vline(dl, x, kPlotTop, kPlotBottom, withAlpha(p.border, 0x50u));
        }
    }

    void distribution(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s) const
    {
        if (v.distributionMax == 0)
            return;
        const auto& p = ctx.palette;
        const float top = s.target + kAboveTargetLu, bottom = s.target - kBelowTargetLu;
        for (int b = 0; b < View::kDistributionBins; ++b)
        {
            const auto n = v.distribution[static_cast<std::size_t>(b)];
            const float lo = View::kDistributionLow + static_cast<float>(b);
            if (n == 0 || lo + 1 <= bottom || lo >= top)
                continue;
            const float y0 = lufsY(lo + 1, s), y1 = lufsY(lo, s);
            const float w = std::max(2.0f, kDistW * static_cast<float>(n) / static_cast<float>(v.distributionMax));
            dl.fill({kDistX0 + kDistW - w, y0, w, std::max(1.0f, y1 - y0 - 1)},
                    theme::withOpacity(loudness_.litInk(loudnessT((y0 + y1) / 2)), 0.8f * fadeOf(p)));
        }
    }

    // Under SHORT TERM the loudness gradient, fading downward: one picture of it, covered above the line with the
    // panel's own ink.
    void area(DrawList& dl, const tokens::Palette& p, const Settings& s, float column) const
    {
        const int begin = graph_.begin(), end = graph_.columns();
        if (begin >= end)
            return;
        const float x0 = kPlotX0 + column * static_cast<float>(begin);
        dl.image({x0, kPlotTop, kPlotX1 - x0, kPlotBottom - kPlotTop}, loudness_.area(), opacityOf(p));
        const auto cover = draw::plotPanelInk(p);
        const auto y = [&](int c) { return lufsY(0.5f * (graph_.average(c) + graph_.average(c + 1)), s); };
        for (int c = begin; c < end;)
        {
            const float top = y(c);
            int next = c + 1;
            while (next < end && std::abs(y(next) - top) < 0.01f)
                ++next;
            dl.fill({kPlotX0 + column * static_cast<float>(c), kPlotTop, column * static_cast<float>(next - c),
                     top - kPlotTop},
                    cover);
            c = next;
        }
    }
    // MOMENTARY: in each column all it passed through, at least a hairline.
    void momentaryRange(DrawList& dl, const tokens::Palette& p, const Settings& s, float px, float column) const
    {
        const auto ink = momentaryInk(p);
        for (int c = graph_.begin(); c < graph_.columns(); ++c)
        {
            const float top = lufsY(graph_.high(c), s) - px / 2, bottom = lufsY(graph_.low(c), s) + px / 2;
            if (top < kPlotBottom - px)
                dl.fill({kPlotX0 + column * static_cast<float>(c), top, column, std::min(bottom, kPlotBottom) - top},
                        ink);
        }
    }
    // SHORT TERM: a line of one thickness however steep it runs. Where a column's stretch is taller than a pixel, its
    // two slanted ends are laid at half strength, which is what they cover.
    void averageLine(DrawList& dl, const tokens::Palette& p, const Settings& s, float px, float column) const
    {
        const float fade = fadeOf(p);
        for (int c = graph_.begin(); c < graph_.columns(); ++c)
        {
            const float l = lufsY(graph_.average(c), s), r = lufsY(graph_.average(c + 1), s);
            if (std::min(l, r) >= kPlotBottom - 0.01f)
                continue;
            const float mid = 0.5f * (l + r), slant = 0.5f * std::abs(r - l), slope = 2 * slant / column;
            const float half = 0.5f * kAverageLine * std::sqrt(1.0f + std::min(slope * slope, 16.0f));
            const auto ink = theme::withOpacity(loudness_.litInk(loudnessT(mid)), fade);
            const auto lay = [&](float top, float bottom, std::uint32_t argb) {
                bottom = std::min(bottom, kPlotBottom);
                if (bottom > top)
                    dl.fill({kPlotX0 + column * static_cast<float>(c), top, column, bottom - top}, argb);
            };
            if (slant < 0.5f * px || slant > half) // level, or all but upright
            {
                const float reach = slant < 0.5f * px ? half : slant + 0.5f * kAverageLine;
                lay(mid - reach, mid + reach, ink);
                continue;
            }
            const auto end = theme::withOpacity(ink, 0.5f);
            lay(mid - half - slant, mid - half + slant, end);
            lay(mid - half + slant, mid + half - slant, ink);
            lay(mid + half - slant, mid + half + slant, end);
        }
    }

    // MOMENTARY now, at the graph's NOW edge on its scale and in its gradient, with SHORT TERM's mark.
    void nowBar(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), fade = fadeOf(p);
        const RectF well {kNowX, kPlotTop, kNowW, kPlotBottom - kPlotTop};
        dl.fill(well, laneInk(p));
        litColumn(dl, px, well, lufsY(motion_.momentary(), s), loudness_, fade);
        if (! none(v.shortTerm) && motion_.shortTerm() > s.target - kBelowTargetLu)
            dl.fill({well.x - 3, lufsY(motion_.shortTerm(), s) - px, well.w + 6, 2 * px}, p.text1);
        const float ty = snapped(lufsY(s.target, s) - px / 2, px);
        dl.fill({well.x - 4, ty, 4, px}, withAlpha(p.text1, kTargetAlpha));
        dl.fill({well.right(), ty, 4, px}, withAlpha(p.text1, kTargetAlpha));
    }

    // ---- FOOTER: the state, RESET, PAUSE ----------------------------------------------------------------------
    static void footer(DrawList& dl, const UiContext& ctx, const View& v)
    {
        const auto& p = ctx.palette;
        const char* state = ! v.live              ? "STARTING"
                            : v.paused            ? "PAUSED"
                            : ! v.accumulating    ? "WAITING FOR PLAY"
                                                  : "MEASURING";
        const auto ink = ! v.live ? p.text3 : v.paused ? p.text2 : ! v.accumulating ? p.warn : p.play;
        const long total = static_cast<long>(v.programSeconds);
        char t[64];
        if (total >= 3600)
            std::snprintf(t, sizeof t, "%ld:%02ld:%02ld", total / 3600, (total / 60) % 60, total % 60);
        else
            std::snprintf(t, sizeof t, "%02ld:%02ld", total / 60, total % 60);
        const float cy = kReset.y + kReset.h / 2;
        dl.fill({kHistory.x + 14, cy - 5, 10, 10}, ink, 5);
        dl.text(kHistory.x + 32, CapMid {cy}, Align::Left, TextStyleId::BodyStrong, ink, state);
        const float x = kHistory.x + 32 + ctx.measure(TextStyleId::BodyStrong, state) + 14;
        dl.text(x, CapMid {cy}, Align::Left, TextStyleId::ValueS, p.text1, t);
        Button::draw(dl, ctx, kReset, {"RESET"});
        Button::draw(dl, ctx, kPause, {"PAUSE", v.paused ? ButtonStyle::Primary : ButtonStyle::Plain});
    }

    ScreenHost* host_ = nullptr;
    RectF bounds_ {};
    mutable std::uint64_t drawnSerial_ = ~0ull;
    mutable float drawnSettings_ = -1;
    mutable double keptAliveMs_ = -1e18;
    mutable MasterMeterMotion motion_;
    mutable MasterMeterRamp levels_, loudness_, phase_;
    mutable MasterMeterGraph graph_;
};

std::unique_ptr<Widget> makeMasterMeterPage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MasterMeterPage>(a);
}

constexpr StripSpec kMeterStrip {
    .tab = "MASTER METER",
    .columns = {"meter.target", "meter.ceiling", "meter.time", "meter.range", "meter.hold", "meter.measure"},
    .shiftColumns = {"project.masterVolume", "afs.active", "afs.drive", "afs.hpCutoff"},
    .shiftTab = "MASTER \xC2\xB7 FILTER"};
} // namespace

void registerMasterMeter(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("MasterMeterPage", &makeMasterMeterPage);
    screens.add(ScreenSpec {.id = "mixer.meter",
                            .title = "MASTER METER",
                            .parent = "mixer",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "MasterMeterPage",
                            .strip = kMeterStrip});
}
} // namespace gui::screens
