// MASTER METER (screen `mixer.meter`, parent MIXER: a tap on MIXER's MASTER meter opens it). Template Full, context bar
// menu. Knob strip MASTER METER: TARGET, TP CEILING, HISTORY, RANGE, PEAK HOLD, MEASURE (MasterMeterParams.h); SHIFT
// page MASTER · FILTER: MASTER volume and the analog filter's ACTIVE, DRIVE and HP CUTOFF. Reads view "meter.master"
// (MasterMeterView.h); while it is open it sends `meter.keepAlive` (the engine measures only then).
//
// Body (canvas lpx; content y 152–632), the big picture first, every reading to one decimal:
//   HEADLINE y 152–236   five compact tiles: INTEGRATED (the largest; its distance to TARGET and ON / ABOVE / BELOW
//                        TARGET), SHORT TERM and MOMENTARY (each with its maximum; warn above TARGET + 1 LU), LOUDNESS
//                        RANGE (with PLR) and TRUE PEAK MAX (its HEADROOM to TP CEILING, or how far OVER it)
//   LEVELS   x 16–676    the signal chain left to right, vertical meters on one dBFS scale (+3 down to RANGE: −60 …
//                        −24 dB): PRE FILTER, what the analog filter does to the level, POST FILTER, what MAIN OUT's
//                        stage does (output trim, MAIN OUT level, mute-all), OUTPUT. Each a stereo pair of bars in
//                        MIXER's meter colours by dB (RMS solid, peak lighter, the held peak a line) under L / R caps
//                        that are the clip lamps; below them its highest sample since RESET (MAX) and its RMS; the TP
//                        CEILING as a line; OVERS; PHASE (the output's correlation, +1 … −1) as a vertical meter
//   HISTORY  x 688–1264  SHORT TERM as an area and MOMENTARY as a line over HISTORY's width, on a LUFS scale around
//                        TARGET (+9 … −27 LU): TARGET ± 1 LU in green, louder in orange; SHORT TERM's distribution
//                        since RESET on the left, MOMENTARY now as a bar on the right; the state, the program time,
//                        RESET and PAUSE
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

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
constexpr float kHeadY = 264;                                      // the panels' first row
constexpr float kScaleRight = 60;                                  // the dB labels' right edge
constexpr float kGroupX0 = 70, kGroupW = 124, kStageW = 86;         // a pair of bars, then the stage before the next
constexpr float kBarInset = 3, kBarW = 56, kBarGap = 6;             // the bars in a pair
constexpr float kNameY = 288, kCapY = 300, kCapH = 16;              // the pair's name; L / R caps (the clip lamps)
constexpr float kBarTop = 320, kBarBottom = 578, kMaxY = 598, kRmsY = 620;
constexpr float kTopDb = 3.0f;                                      // the scale's top (+3 dBFS: overs show)
constexpr float kCorrX = 626, kCorrW = 20;
// HISTORY
constexpr RectF kHistory {688, 246, 576, 334};
constexpr float kDistX0 = 696, kDistW = 40, kPlotX0 = 742, kPlotX1 = 1180, kNowX = 1190, kNowW = 16;
constexpr float kPlotTop = 284, kPlotBottom = 540;
constexpr float kAboveTargetLu = 9, kBelowTargetLu = 27; // the graph's span around TARGET (the EBU +9 scale's)
constexpr float kColumnW = 2;
constexpr RectF kReset {1016, 588, 118, 44}, kPause {1146, 588, 118, 44};
constexpr double kKeepAliveMs = 250;

std::uint32_t withAlpha(std::uint32_t c, std::uint32_t a) noexcept
{
    return (c & 0x00FFFFFFu) | (a << 24);
}
// The level bars' colours by dB, MIXER's zones blended: meterLow up to −12 dB, to meterMid at −6 dB (Meter::kOrangeDb),
// to meterHigh at −1 dB (kRedDb). One ramp a scale (+3 dB at the top, −RANGE at the bottom), drawn as MIXER's meters
// draw theirs: a one-pixel column of it stretched over the lit part of a bar, one draw a bar.
struct LevelRamp
{
    std::uint32_t low = 0, mid = 0, high = 0;
    float bottomDb = 0;
    std::array<std::uint32_t, 256> colours {};
    std::array<Image, 256> tails {};
};
const LevelRamp& levelRamp(const tokens::Palette& p, float bottomDb)
{
    // The meter colours MIXER uses for the skin (Meter.cpp's ramps come from the same palettes).
    const auto& src = p.customTrackColours ? (p.driftos ? tokens::driftos : theme::classicMixer)
                                           : (p.outlined ? tokens::lightContrast : tokens::dark);
    static std::vector<std::unique_ptr<LevelRamp>> ramps; // kept: a frame's images point into them (skins × RANGEs)
    for (const auto& r : ramps)
        if (r->low == src.meterLow && r->mid == src.meterMid && r->high == src.meterHigh && r->bottomDb == bottomDb)
            return *r;
    auto r = std::make_unique<LevelRamp>();
    r->low = src.meterLow;
    r->mid = src.meterMid;
    r->high = src.meterHigh;
    r->bottomDb = bottomDb;
    const auto n = r->colours.size();
    for (std::size_t row = 0; row < n; ++row)
    {
        const float db = kTopDb - (kTopDb - bottomDb) * static_cast<float>(row) / static_cast<float>(n - 1);
        constexpr float green = -12.0f, red = Meter::kRedDb, orange = Meter::kOrangeDb;
        r->colours[row] = db >= red      ? r->high
                          : db >= orange ? theme::mix(r->mid, r->high, (db - orange) / (red - orange))
                          : db >= green  ? theme::mix(r->low, r->mid, (db - green) / (orange - green))
                                           : r->low;
        r->tails[row] = {r->colours.data() + row, 1, static_cast<std::uint16_t>(n - row), 1, 0, {}};
    }
    ramps.push_back(std::move(r));
    return *ramps.back();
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
        headline(dl, ctx, view, s);
        levels(dl, ctx, view, s);
        history(dl, ctx, view, s);
        footer(dl, ctx, view);
    }

    bool dirty(double nowMs) const override
    {
        keepAlive(nowMs);
        const View* v = host_ != nullptr ? host_->viewAs<View>(kMasterMeterView) : nullptr;
        return (v != nullptr && v->serial != drawnSerial_) || settingsOf(host_).signature != drawnSettings_;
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
    };
    static void tile(DrawList& dl, const UiContext& ctx, RectF r, const Tile& t, bool hero)
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, r, tokens::radiusM);
        if (hero)
            dl.fill(r, withAlpha(p.accent, 0x30u), tokens::radiusM);
        dl.text(r.x + 16, CapMid {r.y + 16}, Align::Left, TextStyleId::Label, hero ? p.text1 : p.text2, t.caption);
        if (! t.aside.empty())
            dl.text(r.right() - 16, CapMid {r.y + 16}, Align::Right, TextStyleId::Label, p.text3, t.aside);
        valueUnit(dl, ctx, r.x + 16, r.y + 45, hero ? TextStyleId::ValueL : TextStyleId::Value, t.ink,
                  t.value, t.unit, p.text2);
        if (t.status != nullptr && t.status[0] != '\0')
            dl.text(r.x + 16, CapMid {r.y + 70}, Align::Left, hero ? TextStyleId::BodyStrong : TextStyleId::Label,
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
        tile(dl, ctx, next(kHeroW),
             {"INTEGRATED", aside[0], value[0], "LUFS", none(v.integrated) ? p.text3 : integratedInk, status[0],
              integratedStatusInk},
             true);
        tile(dl, ctx, next(kTileW),
             {"SHORT TERM", "3 S", value[1], "LUFS", loudInk(v.shortTerm), status[1], p.text2}, false);
        tile(dl, ctx, next(kTileW),
             {"MOMENTARY", "0.4 S", value[2], "LUFS", loudInk(v.momentary), status[2], p.text2}, false);
        tile(dl, ctx, next(kTileW),
             {"LOUDNESS RANGE", "", value[3], "LU", v.rangeValid ? p.text1 : p.text3, status[3], p.text2}, false);
        tile(dl, ctx, next(kTileW), {"TRUE PEAK MAX", "", value[4], "dBTP", tpInk, status[4], tpStatusInk}, false);
    }

    // ---- LEVELS ------------------------------------------------------------------------------------------------
    static float groupX(int i) noexcept { return kGroupX0 + static_cast<float>(i) * (kGroupW + kStageW); }
    static float yOf(float db, float bottom) noexcept
    {
        const float t = std::clamp((db - bottom) / (kTopDb - bottom), 0.0f, 1.0f);
        return kBarBottom - t * (kBarBottom - kBarTop);
    }

    static void levels(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s)
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kLevels, tokens::radiusM);
        dl.text(kLevels.x + 12, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, "LEVELS");
        dl.text(kLevels.x + 12 + ctx.measure(TextStyleId::Label, "LEVELS") + 10, CapMid {kHeadY}, Align::Left,
                TextStyleId::Label, p.text3, "dBFS");
        char t[40];
        std::snprintf(t, sizeof t, "OVERS %u", static_cast<unsigned>(v.overs));
        dl.text(kLevels.right() - 10, CapMid {kHeadY}, Align::Right, TextStyleId::Label, v.overs != 0 ? p.rec : p.text2,
                t);

        // The scale: a line every 6 dB (3 dB at RANGE 24 dB) behind each pair of bars, a label every 12 dB at RANGE
        // 60 dB, else on every line.
        const float range = -s.bottomDb, step = range > 30 ? 6.0f : 3.0f, labelStep = range > 50 ? 12.0f : step;
        for (float db = 0; db >= s.bottomDb - 0.01f; db -= step)
        {
            const float y = yOf(db, s.bottomDb);
            const long whole = std::lround(db);
            for (int i = 0; i < View::kTaps; ++i)
                draw::hline(dl, groupX(i), groupX(i) + kGroupW, y, withAlpha(p.border, whole == 0 ? 0xFFu : 0x70u));
            if (whole % std::lround(labelStep) != 0)
                continue;
            draw::hline(dl, kScaleRight + 2, kGroupX0 - 2, y, p.borderStrong);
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
        stages(dl, ctx, v);
        // TP CEILING across every pair (the bars are sample peaks: the true peak can be higher).
        const float cy = yOf(s.ceiling, s.bottomDb);
        for (int i = 0; i < View::kTaps; ++i)
            dl.fill({groupX(i) - 3, cy - 1, kGroupW + 6, 2}, withAlpha(p.warn, 0xD0u));
        correlation(dl, ctx, v);
    }

    static void bar(DrawList& dl, const UiContext& ctx, RectF lane, const Settings& s, float rmsDb, float peakDb,
                    float holdDb)
    {
        const auto& p = ctx.palette;
        const auto& ramp = levelRamp(p, s.bottomDb);
        dl.fill(lane, p.surface3, 2);
        const auto row = [&](float y) noexcept {
            const auto last = static_cast<float>(ramp.colours.size() - 1);
            return static_cast<std::size_t>(std::clamp((y - kBarTop) / (kBarBottom - kBarTop) * last, 0.0f, last));
        };
        // The ramp from `db` down: the peak lighter, RMS over it solid.
        const auto lit = [&](float db, std::uint32_t tint) {
            const float y = yOf(db, s.bottomDb);
            if (lane.bottom() - y > 0.5f)
                dl.image({lane.x, y, lane.w, lane.bottom() - y}, ramp.tails[row(y)], tint);
        };
        if (! none(peakDb) && peakDb > s.bottomDb)
            lit(peakDb, 0x99FFFFFFu);
        if (! none(rmsDb) && rmsDb > s.bottomDb)
            lit(rmsDb, 0xFFFFFFFFu);
        if (! none(holdDb) && holdDb > s.bottomDb)
        {
            const float y = yOf(holdDb, s.bottomDb);
            dl.fill({lane.x, y - 1, lane.w, 2}, ramp.colours[row(y)] | 0xFF000000u);
        }
    }

    static void tapGroup(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s, int i,
                         std::string_view name)
    {
        const auto& p = ctx.palette;
        const auto& tap = v.taps[static_cast<std::size_t>(i)];
        const float x = groupX(i), mid = x + kGroupW / 2;
        const auto nameStyle = fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label}, name,
                                        kGroupW + kStageW - 12);
        dl.text(mid, CapMid {kNameY}, Align::Centre, nameStyle, p.text1, name);
        for (int c = 0; c < 2; ++c)
        {
            const float bx = x + kBarInset + static_cast<float>(c) * (kBarW + kBarGap);
            // The cap names the channel and is the clip lamp (red until the hold runs out, or RESET).
            const RectF cap {bx, kCapY, kBarW, kCapH};
            dl.fill(cap, tap.clip[c] ? p.rec : withAlpha(p.border, 0xA0u), 2);
            dl.text(cap.x + cap.w / 2, CapMid {cap.y + cap.h / 2}, Align::Centre, TextStyleId::Label,
                    tap.clip[c] ? p.text1 : p.text2, c == 0 ? "L" : "R");
            bar(dl, ctx, {bx, kBarTop, kBarW, kBarBottom - kBarTop}, s, tap.rmsDb[c], tap.peakDb[c], tap.holdDb[c]);
        }
        // MAX since RESET (the louder channel) and the RMS of both channels.
        const float max = std::max(tap.maxDb[0], tap.maxDb[1]);
        char t[24];
        if (none(max))
            std::snprintf(t, sizeof t, "--");
        else
            number(t, sizeof t, max);
        const auto maxInk = none(max) ? p.text3 : max >= 0.0f ? p.rec : max > s.ceiling ? p.warn : p.text1;
        dl.text(mid, CapMid {kMaxY}, Align::Centre, TextStyleId::ValueS, maxInk, t);
        float rms = kNone;
        if (! none(tap.rmsDb[0]) || ! none(tap.rmsDb[1]))
        {
            const auto power = [](float db) { return none(db) ? 0.0f : std::pow(10.0f, db / 10.0f); };
            rms = 10.0f * std::log10(0.5f * (power(tap.rmsDb[0]) + power(tap.rmsDb[1])));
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
        dl.text(mid, CapMid {cy - 34}, Align::Centre, TextStyleId::Label, p.text3, line1);
        dl.text(mid, CapMid {cy - 15}, Align::Centre, TextStyleId::Label, p.text3, line2);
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

    // PHASE: the output's correlation, +1 at the top (mono), 0 (wide), −1 at the bottom (out of phase).
    static void correlation(DrawList& dl, const UiContext& ctx, const View& v)
    {
        const auto& p = ctx.palette;
        const RectF well {kCorrX, kBarTop, kCorrW, kBarBottom - kBarTop};
        dl.text(well.x + well.w / 2 + 4, CapMid {kNameY}, Align::Centre, TextStyleId::Label, p.text1, "PHASE");
        dl.fill(well, p.surface3, 2);
        const float mid = well.y + well.h / 2;
        dl.fill({well.x, mid - 1, well.w, 2}, p.borderStrong);
        const float lx = well.right() + 6;
        dl.text(lx, CapMid {well.y + 6}, Align::Left, TextStyleId::Label, p.text3, "+1");
        dl.text(lx, CapMid {mid}, Align::Left, TextStyleId::Label, p.text3, "0");
        dl.text(lx, CapMid {well.bottom() - 6}, Align::Left, TextStyleId::Label, p.text3, "\xE2\x88\x92" "1");
        char t[40];
        if (v.correlationValid)
        {
            const float c = std::clamp(v.correlation, -1.0f, 1.0f);
            const float y = mid - c * (well.h / 2 - 3);
            const auto ink = c < -0.2f ? p.rec : c < 0.2f ? p.warn : p.meterLow;
            dl.fill({well.x + 4, std::min(mid, y), well.w - 8, std::abs(y - mid)}, withAlpha(ink, 0x90u));
            dl.fill({well.x, y - 2, well.w, 4}, ink, 1);
            const float r = std::round(c * 100.0f) / 100.0f;
            if (r < 0)
                std::snprintf(t, sizeof t, "\xE2\x88\x92%.2f", static_cast<double>(-r));
            else
                std::snprintf(t, sizeof t, r > 0 ? "+%.2f" : "%.2f", static_cast<double>(r));
        }
        else
            std::snprintf(t, sizeof t, "--");
        dl.text(well.x + well.w / 2 + 4, CapMid {kMaxY}, Align::Centre, TextStyleId::ValueS,
                v.correlationValid ? p.text1 : p.text3, t);
    }

    // ---- HISTORY -----------------------------------------------------------------------------------------------
    static float lufsY(float lufs, const Settings& s) noexcept
    {
        const float top = s.target + kAboveTargetLu, bottom = s.target - kBelowTargetLu;
        const float t = (top - std::clamp(lufs, bottom, top)) / (top - bottom);
        return kPlotTop + t * (kPlotBottom - kPlotTop);
    }

    static void history(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s)
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kHistory, tokens::radiusM);
        // The legend.
        float x = kHistory.x + 14;
        const float ly = kHeadY;
        dl.fill({x, ly - 5, 18, 10}, withAlpha(p.accent, 0xB0u), 2);
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "SHORT TERM");
        x += ctx.measure(TextStyleId::Label, "SHORT TERM") + 20;
        dl.fill({x, ly - 1, 18, 2}, withAlpha(p.text1, 0xB0u));
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "MOMENTARY");
        x += ctx.measure(TextStyleId::Label, "MOMENTARY") + 20;
        dl.fill({x, ly - 5, 18, 10}, withAlpha(p.play, 0x70u), 2);
        x += 26;
        dl.text(x, CapMid {ly}, Align::Left, TextStyleId::Label, p.text2, "TARGET \xC2\xB1" "1 LU");
        dl.text(kHistory.right() - 10, CapMid {ly}, Align::Right, TextStyleId::Label, p.text3, "LUFS");

        // The grid every 6 LU from TARGET, labelled; TARGET's band and line.
        const float bottom = s.target - kBelowTargetLu;
        char t[40];
        for (float l = s.target + 6; l >= bottom - 0.01f; l -= 6)
        {
            const float y = lufsY(l, s);
            const bool isTarget = std::abs(l - s.target) < 0.01f;
            draw::hline(dl, kPlotX0, kPlotX1, y, withAlpha(p.border, isTarget ? 0x00u : 0x90u));
            number(t, sizeof t, l);
            const auto len = std::strlen(t);
            if (len > 2 && t[len - 2] == '.')
                t[len - 2] = '\0'; // whole LU: no decimal
            dl.text(kHistory.right() - 10, CapMid {y}, Align::Right, TextStyleId::Label,
                    isTarget ? p.play : p.text3, t);
        }
        const float bandTop = lufsY(s.target + 1, s), bandBottom = lufsY(s.target - 1, s);
        dl.fill({kPlotX0, bandTop, kPlotX1 - kPlotX0, bandBottom - bandTop}, withAlpha(p.play, 0x30u));
        const float targetY = lufsY(s.target, s);
        dl.fill({kPlotX0, targetY - 1, kPlotX1 - kPlotX0, 2}, withAlpha(p.play, 0xC0u));

        distribution(dl, ctx, v, s);
        curves(dl, ctx, v, s, bandTop);
        nowBar(dl, ctx, v, s);
        timeAxis(dl, ctx, s);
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

    static void distribution(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s)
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
                    withAlpha(zoneInk(p, lo + 0.5f, s), 0xC0u));
        }
    }

    static void curves(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s, float bandTop)
    {
        if (v.historyCount <= 0 || v.historyMomentary == nullptr || v.historyShortTerm == nullptr ||
            v.historyCapacity <= 0)
            return;
        const auto& p = ctx.palette;
        const float bottom = s.target - kBelowTargetLu;
        const int columns = static_cast<int>((kPlotX1 - kPlotX0) / kColumnW);
        const float window = std::max(1.0f, s.window * 10); // 100 ms steps across the graph
        const auto at = [&v](int age) noexcept { // age 1 = the newest step
            return ((v.historyHead - age) % v.historyCapacity + v.historyCapacity) % v.historyCapacity;
        };
        float prevY = -1;
        for (int c = 0; c < columns; ++c)
        {
            // The steps [s0, s1) from the window's left edge (age = window − step); a column shows their loudest.
            const int s0 = static_cast<int>(std::floor(static_cast<float>(c) * window / static_cast<float>(columns)));
            const int s1 = std::max(
                s0 + 1, static_cast<int>(std::floor(static_cast<float>(c + 1) * window / static_cast<float>(columns))));
            float m = kNone, st = kNone;
            bool any = false;
            for (int step = s0; step < s1; ++step)
            {
                const int age = static_cast<int>(window) - step;
                if (age < 1 || age > v.historyCount)
                    continue;
                const auto i = static_cast<std::size_t>(at(age));
                m = std::max(m, v.historyMomentary[i]);
                st = std::max(st, v.historyShortTerm[i]);
                any = true;
            }
            if (! any)
            {
                prevY = -1;
                continue;
            }
            const float x = kPlotX0 + kColumnW * static_cast<float>(c);
            if (st > bottom)
            {
                const float y = lufsY(st, s);
                dl.fill({x, y, kColumnW, kPlotBottom - y}, withAlpha(p.accent, 0x50u));
                if (y < bandTop) // above TARGET + 1 LU
                    dl.fill({x, y, kColumnW, bandTop - y}, withAlpha(p.warn, 0x80u));
                dl.fill({x, y, kColumnW, 2}, zoneInk(p, st, s));
            }
            if (m > bottom)
            {
                const float y = lufsY(m, s);
                const float y0 = prevY < 0 ? y : std::min(y, prevY), y1 = prevY < 0 ? y : std::max(y, prevY);
                dl.fill({x, y0 - 0.8f, kColumnW, y1 - y0 + 1.6f}, withAlpha(p.text1, 0xB0u));
                prevY = y;
            }
            else
                prevY = -1;
        }
    }

    // MOMENTARY now, at the graph's NOW edge on its scale, with SHORT TERM's mark.
    static void nowBar(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s)
    {
        const auto& p = ctx.palette;
        const RectF well {kNowX, kPlotTop, kNowW, kPlotBottom - kPlotTop};
        dl.fill(well, p.surface3, 2);
        const float bottom = s.target - kBelowTargetLu;
        if (! none(v.momentary) && v.momentary > bottom)
        {
            const float y = lufsY(v.momentary, s);
            dl.fill({well.x, y, well.w, well.bottom() - y}, zoneInk(p, v.momentary, s), 2);
        }
        if (! none(v.shortTerm) && v.shortTerm > bottom)
            dl.fill({well.x - 3, lufsY(v.shortTerm, s) - 1, well.w + 6, 2}, p.text1);
        const float ty = lufsY(s.target, s);
        dl.fill({well.x - 3, ty - 1, 3, 2}, p.play);
        dl.fill({well.right(), ty - 1, 3, 2}, p.play);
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
