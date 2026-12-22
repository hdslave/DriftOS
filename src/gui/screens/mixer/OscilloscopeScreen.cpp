// OSCILLOSCOPE (screen `mixer.scope`, opened by a touch on STEREO IMAGE's vectorscope; its back arrow goes back there).
// Template Full, context bar menu. Knob strip OSCILLOSCOPE: INPUT 1 (METER's own choice), INPUT 2, VIEW, TIME, GAIN,
// TRIGGER, with CHANNEL on its SHIFT page; in PHASE and XY, where a time and a trigger mean nothing, TRAIL and CHANNEL stand
// in their places. XY adds FLIP X and FLIP Y on SHIFT. Reads "meter.scope" (ScopeView.h); while open it sends
// `meter.keepScope`. A touch on the picture holds it, another lets it run: `meter.holdScope`.
//
// Body (canvas lpx; content y 152–632), one panel with the picture over all of it and the readings lightly at its edges:
//   WAVE     a lane each for the two traces: INPUT 1's left over its right, or INPUT 1 over INPUT 2
//   OVERLAY  both in one lane, the first on top
//            ten divisions across TIME; the rise the picture stands on at the first (its trace's mark over it), or NOW
//            at the right edge while it rolls; a line either side of zero at a whole 6 dB, named in dBFS; each trace's
//            peak over the last second
//   PHASE    an oscilloscope's X-Y: the first across, the second up, drawn by one beam (ScopeRing.h): a line in phase,
//            a ring at 90°, the line the other way when opposite. Beside it the correlation of all of it and of four
//            bands, and three readings: PHASE, the angle at the strongest frequency they share; OFFSET, how much later
//            the second is; SUM, what the two add up to
//   XY       a clean square with a common scale and no overlays on the trace
// Both lanes have one GAIN, so that their heights compare. The first trace has its track's colour or the accent, the
// second its track's, or the text's where that is too near the first's.
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/MasterMeterMotion.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/MasterMeterRamp.h"
#include "gui/screens/mixer/ScopeRing.h"
#include "gui/screens/mixer/ScopeTrace.h"
#include "gui/screens/mixer/ScopeView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gui::screens
{
namespace
{
using namespace metering;
using View = ScopeView;

constexpr RectF kPanel {16, 152, 1248, 480};
// WAVE, OVERLAY: whole pixels on the panel (5 for 8 lpx): 750 columns, ten divisions of 75, two lanes of 125. The
// levels' names stand to its right.
constexpr RectF kPlot {28.8f, 184, 1200, 400};
constexpr float kEdge = 1256; // the right-hand readings' edge
constexpr float kHeadRow = 168, kTimeRow = 604, kLine = 3.2f; // a trace is two pixels on the panel
constexpr int kDivisions = 10;
constexpr float kAutoReach = 0.85f, kLeastGainDb = -12.0f, kMostGainDb = 36.0f; // AUTO turns down louder ones too
// PHASE
constexpr RectF kRing {40, 168, ScopeRing::kSide, ScopeRing::kSide};
constexpr RectF kFlipX {944, 552, 144, 60}, kFlipY {1104, 552, 144, 60};
constexpr float kBandX = 608, kBandStep = 88, kBandW = 32, kBandTop = 248, kBandBottom = 520;
constexpr float kReadX = 1240; // the readings' right edge
constexpr double kReadoutMs = 200.0;

struct Settings
{
    ScopeMode mode = ScopeMode::Wave;
    double seconds = 0.02;
    float gainDb = kZoomAuto, trailSeconds = 0.08f;
    int trigger = 0;
    bool flipX = false, flipY = false;
    bool operator==(const Settings&) const = default;
};
Settings settingsOf(ScreenHost* host) noexcept
{
    const float v = meterValue(host, "meter.scopeView"), t = meterValue(host, "meter.scopeTime"),
                g = meterValue(host, "meter.scopeGain"), r = meterValue(host, "meter.scopeTrigger"),
                l = meterValue(host, "meter.scopeTrail");
    const auto mode = scopeMode(v);
    return {mode, scopeSeconds(t), scopeGainDb(g), scopeTrailSeconds(l), scopeTrigger(r),
            mode == ScopeMode::XY && meterValue(host, "meter.scopeFlipX") >= 0.5f,
            mode == ScopeMode::XY && meterValue(host, "meter.scopeFlipY") >= 0.5f};
}

constexpr StripSpec kScopeStrip {
    .tab = "OSCILLOSCOPE",
    .columns = {"meter.scope1", "meter.scope2", "meter.scopeView", "meter.scopeTime", "meter.scopeGain",
                "meter.scopeTrigger"},
    .shiftColumns = {"meter.scopeChannel"},
    .shiftTab = "SCOPE \xC2\xB7 SHIFT"};
constexpr StripSpec kPhaseStrip {
    .tab = "OSCILLOSCOPE",
    .columns = {"meter.scope1", "meter.scope2", "meter.scopeView", "meter.scopeTrail", "meter.scopeGain",
                "meter.scopeChannel"}};
constexpr StripSpec kXYStrip {.tab = kPhaseStrip.tab,
                              .columns = kPhaseStrip.columns,
                              .shiftColumns = {"meter.scopeFlipX", "meter.scopeFlipY"},
                              .shiftTab = "XY"};

class OscilloscopePage final : public Widget, public StripOwner
{
public:
    explicit OscilloscopePage(const BodyArgs& a) noexcept : host_(a.host), bounds_(a.bounds) {}
    RectF bounds() const noexcept override { return bounds_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        keepAlive(ctx.nowMs);
        const View* v = view();
        static const View kEmpty {};
        const View& now = v != nullptr ? *v : kEmpty;
        const auto s = settingsOf(host_);
        const double sinceMs = ctx.nowMs - steppedMs_;
        const double elapsed = std::clamp(sinceMs, 0.0, MasterMeterMotion::kStallMs);
        const bool frozenArt = s.mode == ScopeMode::XY && now.held;
        const bool snap = now.first != take_ || s.mode != drawnSettings_.mode ||
                          (! frozenArt && sinceMs > MasterMeterMotion::kStallMs);
        steppedMs_ = ctx.nowMs;
        take_ = now.first;
        drawnSerial_ = now.serial;
        moving_ = false;
        if (sinceMs > 0.0 && sinceMs <= MasterMeterMotion::kStallMs)
            lastFrameSeconds_ = static_cast<float>(sinceMs * 0.001);
        if (snap || ctx.nowMs - readMs_ >= kReadoutMs || now.held != read_.held || now.live != read_.live)
        {
            read_ = now;
            readMs_ = ctx.nowMs;
        }
        draw::plotPanel(dl, ctx.palette, kPanel, tokens::radiusM);
        const auto seconds = static_cast<float>(elapsed * 0.001);
        // 1 FRAME: the measured display frame interval, so the last frame fades below a display level
        // (1/256) just as the next one is drawn. Before the first measured frame, assume 60 Hz.
        const auto trail = s.trailSeconds > kScopeTrailFrame
                               ? s.trailSeconds
                               : (lastFrameSeconds_ > 0.0f ? lastFrameSeconds_ : static_cast<float>(1.0 / 60.0));
        if (s.mode == ScopeMode::Phase || s.mode == ScopeMode::XY)
            phase(dl, ctx, now, s, seconds, trail, snap);
        else
            wave(dl, ctx, now, s, seconds, snap);
        drawnSettings_ = s;
    }

    bool dirty(double nowMs) const override
    {
        keepAlive(nowMs);
        const View* v = view();
        return (v != nullptr && v->serial != drawnSerial_) || moving_ || settingsOf(host_) != drawnSettings_;
    }

    const StripSpec* contextualStrip() const override
    {
        const auto mode = scopeMode(meterValue(host_, "meter.scopeView"));
        if (mode == ScopeMode::XY)
            return &kXYStrip;
        return mode == ScopeMode::Phase ? &kPhaseStrip : nullptr;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value != touch::kDown ||
            ! contains(kPanel, touch::x(e), touch::y(e)))
            return false;
        if (scopeMode(meterValue(host_, "meter.scopeView")) == ScopeMode::XY)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (contains(kFlipX, x, y) || contains(kFlipY, x, y))
            {
                const auto key = contains(kFlipX, x, y) ? "meter.scopeFlipX" : "meter.scopeFlipY";
                host_->values().set(key, 0, meterValue(host_, key) >= 0.5f ? 0.0f : 1.0f);
                return true;
            }
        }
        host_->command({"meter.holdScope"});
        return true;
    }

private:
    const View* view() const { return host_ != nullptr ? host_->viewAs<View>(kScopeView) : nullptr; }
    void keepAlive(double nowMs) const
    {
        if (host_ == nullptr || nowMs - keptAliveMs_ < kKeepAliveMs)
            return;
        keptAliveMs_ = nowMs;
        host_->command({"meter.keepScope"});
    }

    // ---- shared ------------------------------------------------------------------------------------------------
    static std::uint32_t gridAlpha(const tokens::Palette& p) noexcept { return p.outlined ? 0x34u : 0x58u; }
    std::uint32_t traceInk(const tokens::Palette& p, const View& v, int trace) const
    {
        const auto own = [&](int t) -> std::uint32_t
        {
            const auto& s = v.traces[static_cast<std::size_t>(t)];
            if (s.signal != MeterSignal::Track)
                return 0u;
            const auto ink = signalInk(host_, p, s.signal, s.track);
            // On a light panel deeper, or a yellow track's line would be lost.
            return p.outlined ? (ink & 0xFF000000u) | (theme::mix(ink, p.text1, 0.35f) & 0x00FFFFFFu) : ink;
        };
        const auto first = own(0) != 0 ? own(0) : p.accent;
        if (trace == 0)
            return first;
        const auto second = v.paired ? own(1) : 0u;
        return second != 0 && apart(first, second) ? second : p.text1;
    }
    // Two inks that are told apart where their lines cross: not neighbours as red and orange are.
    static bool apart(std::uint32_t a, std::uint32_t b) noexcept
    {
        int sum = 0;
        for (const int shift : {0, 8, 16})
            sum += std::abs(static_cast<int>(a >> shift & 255u) - static_cast<int>(b >> shift & 255u));
        return sum > 140;
    }
    // "1  TRACK 3 · L", or the one input's "MAIN OUT · L".
    static void traceName(char* buf, std::size_t n, const View& v, int trace)
    {
        const auto& t = v.traces[static_cast<std::size_t>(trace)];
        const auto name = meterSignalName(t.signal, t.track);
        const char* side = t.side == View::Side::Left    ? " \xC2\xB7 L"
                           : t.side == View::Side::Right ? " \xC2\xB7 R"
                                                         : "";
        if (v.paired)
            std::snprintf(buf, n, "%d  %.*s%s", trace + 1, static_cast<int>(name.size()), name.data(), side);
        else
            std::snprintf(buf, n, "%.*s%s", static_cast<int>(name.size()), name.data(), side);
    }
    struct Gain
    {
        float db = 0.0f, reach = 0.0f;
        float linear() const noexcept { return std::pow(10.0f, db / 20.0f); }
    };
    // A gain on its way: to GAIN, or AUTO: the peaks reach `full` of the way to the edge; back at once from a louder
    // one, forward slowly.
    void glideGain(Gain& g, const Settings& s, float peak, float full, float seconds, bool snap) const
    {
        if (s.gainDb != kZoomAuto)
        {
            g.db = snap ? s.gainDb : g.db + (s.gainDb - g.db) * (1.0f - std::exp(-12.0f * seconds));
            moving_ = moving_ || std::abs(s.gainDb - g.db) > 0.02f;
            return;
        }
        if (peak <= 0.0f)
            return;
        g.reach = snap ? peak : std::max(peak, g.reach * std::exp(-0.6f * seconds));
        const float aim = std::clamp(20.0f * std::log10(full / std::max(g.reach, 1e-4f)), kLeastGainDb, kMostGainDb);
        g.db = snap || aim < g.db ? aim : g.db + (aim - g.db) * (1.0f - std::exp(-3.0f * seconds));
    }
    static void gainText(char* buf, std::size_t n, float db)
    {
        const int gain = static_cast<int>(std::lround(db));
        if (gain < 0)
            std::snprintf(buf, n, "\xE2\x88\x92%d dB", -gain);
        else
            std::snprintf(buf, n, "%s%d dB", gain > 0 ? "+" : "", gain);
    }

    // ---- WAVE, OVERLAY -----------------------------------------------------------------------------------------
    void wave(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s, float seconds, bool snap) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        const int columns = std::min(static_cast<int>(std::lround(kPlot.w / px)), ScopeTrace::kMaxColumns);
        trace_.step(v, {s.seconds, columns, s.trigger});
        auto& gain = gains_[0]; // one for both lanes
        glideGain(gain, s, trace_.peak(), kAutoReach, seconds, snap);
        const bool overlay = s.mode == ScopeMode::Overlay;
        const auto lane = [&](int t) -> RectF {
            constexpr float half = kPlot.h / 2;
            return overlay ? kPlot : RectF {kPlot.x, kPlot.y + static_cast<float>(t) * half, kPlot.w, half};
        };
        times(dl, ctx, s);
        for (int t = 0; t < (overlay ? 1 : View::kTraces); ++t)
            levels(dl, p, lane(t), gain, px);
        for (int t = View::kTraces - 1; t >= 0; --t) // the first on top
            curve(dl, lane(t), t, traceInk(p, v, t), gain.linear(), px, kPlot.w / static_cast<float>(columns));
        // The trigger's mark: over its lane, pointing at the rise.
        if (trace_.triggered())
        {
            const auto r = lane(s.trigger);
            const float x = snapped(kPlot.x + kPlot.w * ScopeTrace::kTriggerAt - px / 2, px), y = snapped(r.y, px);
            for (int k = 0; k < 5; ++k)
                dl.fill({x - static_cast<float>(4 - k) * px, y + static_cast<float>(k) * px,
                         static_cast<float>(2 * (4 - k) + 1) * px, px},
                        traceInk(p, v, s.trigger));
        }
        for (int t = 0; t < View::kTraces; ++t)
            caption(dl, ctx, v, t, kPlot.x + (overlay && t == 1 ? 340.0f : 0.0f),
                    overlay || t == 0 ? kHeadRow : lane(1).y + 14);
        char text[24];
        gainText(text, sizeof text, gain.db);
        dl.text(kEdge, CapMid {kHeadRow}, Align::Right, TextStyleId::Label, p.text3, text);
        const char* state = v.held                 ? "HOLD"
                            : ! v.live             ? ""
                            : trace_.rolling()     ? "ROLLING"
                            : s.trigger < 0        ? "FREE"
                            : ! trace_.triggered() ? "NO TRIGGER"
                                                   : "";
        dl.text(kEdge - 92, CapMid {kHeadRow}, Align::Right, TextStyleId::Label, v.held ? p.warn : p.text3,
                state);
    }

    // A trace's name in its ink and its peak.
    void caption(DrawList& dl, const UiContext& ctx, const View& v, int trace, float x, float y) const
    {
        const auto& p = ctx.palette;
        char t[48];
        traceName(t, sizeof t, v, trace);
        dl.text(x, CapMid {y}, Align::Left, TextStyleId::Label, traceInk(p, v, trace), t);
        x += ctx.measure(TextStyleId::Label, t) + 16;
        const float peak = read_.traces[static_cast<std::size_t>(trace)].peakDb;
        level(t, sizeof t, peak, read_.live);
        dl.text(x, CapMid {y}, Align::Left, TextStyleId::Label, ! none(peak) && peak >= 0.0f ? p.rec : p.text2, t);
        x += ctx.measure(TextStyleId::Label, t) + 5;
        dl.text(x, CapMid {y}, Align::Left, TextStyleId::Label, p.text3, "dBFS");
    }

    // The divisions, every other one named: from the trigger on, or back from NOW.
    void times(DrawList& dl, const UiContext& ctx, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        const double division = 1000.0 * s.seconds / kDivisions;
        char t[32];
        for (int d = 0; d <= kDivisions; ++d)
        {
            const float x = kPlot.x + kPlot.w * static_cast<float>(d) / kDivisions;
            const bool zero = trace_.rolling() ? d == kDivisions : d == 1;
            dl.fill({snapped(x - px / 2, px), kPlot.y, px, kPlot.h},
                    withAlpha(p.border, zero ? 2 * gridAlpha(p) : gridAlpha(p)));
            const int from = trace_.rolling() ? d - kDivisions : d - 1;
            if (from % 2 != 0 || (! trace_.rolling() && from < 0) || (trace_.rolling() && d == 0))
                continue;
            const long ms = std::lround(from * division);
            if (trace_.rolling() && from == 0)
                std::snprintf(t, sizeof t, "NOW");
            else if (ms < 0)
                std::snprintf(t, sizeof t, "\xE2\x88\x92%ld ms", -ms);
            else
                std::snprintf(t, sizeof t, ms == 0 ? "0" : "%ld ms", ms);
            dl.text(x, CapMid {kTimeRow}, d == kDivisions ? Align::Right : Align::Centre, TextStyleId::Caption, p.text3,
                    t);
        }
    }

    // Zero, and the highest whole 6 dB inside the lane on either side of it (a tall lane: the next one too).
    static void levels(DrawList& dl, const tokens::Palette& p, RectF lane, const Gain& g, float px)
    {
        const float mid = lane.y + lane.h / 2, gain = g.linear();
        dl.fill({lane.x, snapped(mid - px / 2, px), lane.w, px}, withAlpha(p.text1, 0x38u));
        float db = std::min(-6.0f * std::ceil((g.db + 0.5f) / 6.0f), 0.0f);
        char t[24];
        for (int n = lane.h > 300 ? 2 : 1; n > 0; --n, db -= 6)
        {
            const float away = std::pow(10.0f, db / 20.0f) * gain * lane.h / 2;
            for (const float y : {mid - away, mid + away})
                dl.fill({lane.x, snapped(y - px / 2, px), lane.w, px}, withAlpha(p.border, gridAlpha(p)));
            std::snprintf(t, sizeof t, db < 0 ? "\xE2\x88\x92%ld" : "%ld", std::lround(std::abs(db)));
            dl.text(kEdge, CapMid {mid - away}, Align::Right, TextStyleId::Caption, p.text3, t);
        }
    }

    void curve(DrawList& dl, RectF lane, int trace, std::uint32_t ink, float gain, float px, float column) const
    {
        const float mid = lane.y + lane.h / 2, scale = gain * lane.h / 2;
        const auto y = [&](float x) { return std::clamp(mid - x * scale, lane.y, lane.bottom()); };
        for (int c = trace_.begin(); c < trace_.end();)
        {
            const auto& k = trace_.at(trace, c);
            const float x = lane.x + column * static_cast<float>(c);
            const float from = y(k.from), to = y(k.to), top = y(k.high), bottom = y(k.low);
            if (bottom - top < 0.04f * px) // level for a while: one rectangle
            {
                int next = c + 1;
                while (next < trace_.end() && std::abs(y(trace_.at(trace, next).high) - top) < 0.04f * px &&
                       std::abs(y(trace_.at(trace, next).low) - top) < 0.04f * px)
                    ++next;
                dl.fill({x, top - kLine / 2, column * static_cast<float>(next - c), kLine}, ink);
                c = next;
                continue;
            }
            // A slope is a slanted line; a column with a peak in it is all that it passed through.
            if (std::min(from, to) - top < 0.5f * px && bottom - std::max(from, to) < 0.5f * px)
                lineColumn(dl, px, x, column, from, to, kLine, lane.y, lane.bottom(), ink);
            else
                dl.fill({x, top - kLine / 2, column, bottom - top + kLine}, ink);
            ++c;
        }
    }

    // ---- PHASE -------------------------------------------------------------------------------------------------
    void phase(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s, float seconds,
               float trailSeconds, bool snap) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        const auto opaque = [](std::uint32_t c) { return c | 0xFF000000u; };
        const auto face = opaque(draw::plotPanelInk(p));
        const bool xy = s.mode == ScopeMode::XY;
        ring_.setup({face, theme::mix(face, opaque(p.text3), p.outlined ? 0.75f : 0.60f), opaque(p.accent), p.outlined, xy},
                    1.0f / px);
        if (snap)
            ring_.clear();
        else if (xy)
            ring_.mirror(s.flipX != drawnSettings_.flipX, s.flipY != drawnSettings_.flipY);
        // PHASE normalises each input for comparing angles. XY preserves their amplitude ratio.
        const auto peaks = ring_.take(v, trailSeconds);
        if (xy)
        {
            if (ring_.fresh() || ! v.held)
                glideGain(gains_[0], s, std::max(peaks.x, peaks.y), 0.95f, seconds, snap);
            gains_[1] = gains_[0];
        }
        else
        {
            glideGain(gains_[0], s, peaks.x, ScopeRing::kReach, seconds, snap);
            glideGain(gains_[1], s, peaks.y, ScopeRing::kReach, seconds, snap);
        }
        if (ring_.fresh() || ! v.held) // held, the light stays as it is
        {
            const float x = gains_[0].linear(), y = gains_[1].linear();
            ring_.draw(v, {s.flipX ? -x : x, s.flipY ? -y : y}, seconds, trailSeconds);
        }
        moving_ = moving_ || (ring_.glowing() && ! v.held);
        if (xy)
        {
            constexpr float side = ScopeRing::kArtSide;
            dl.image({kPanel.x + (kPanel.w - side) / 2, kPanel.y, side, side}, ring_.image(), opacityOf(p));
            Button::draw(dl, ctx, kFlipX, {"FLIP X", s.flipX ? ButtonStyle::Primary : ButtonStyle::Plain});
            Button::draw(dl, ctx, kFlipY, {"FLIP Y", s.flipY ? ButtonStyle::Primary : ButtonStyle::Plain});
            if (v.held)
                dl.text(kRing.x, CapMid {kTimeRow}, Align::Left, TextStyleId::Label, p.warn, "HOLD");
            return;
        }
        setPhaseRamp(ramp_, p);
        dl.image(kRing, ring_.image(), opacityOf(p));
        // Across and up, named at the axes' ends.
        axisName(dl, ctx, v, 0, kRing.right(), kTimeRow, Align::Right);
        axisName(dl, ctx, v, 1, kRing.right() + 12, kRing.y + 8, Align::Left);
        if (v.held)
            dl.text(kRing.x, CapMid {kTimeRow}, Align::Left, TextStyleId::Label, p.warn, "HOLD");
        bands(dl, ctx, v, seconds, snap);
        readings(dl, ctx);
    }
    // A trace's name in its ink, its gain after it.
    void axisName(DrawList& dl, const UiContext& ctx, const View& v, int trace, float x, float y, Align align) const
    {
        const auto& p = ctx.palette;
        char name[48], gain[24];
        traceName(name, sizeof name, v, trace);
        gainText(gain, sizeof gain, gains_[static_cast<std::size_t>(trace)].db);
        const float gap = 12, w = ctx.measure(TextStyleId::Label, name) + gap + ctx.measure(TextStyleId::Label, gain);
        const float left = align == Align::Right ? x - w : x;
        dl.text(left, CapMid {y}, Align::Left, TextStyleId::Label, traceInk(p, v, trace), name);
        dl.text(left + w, CapMid {y}, Align::Right, TextStyleId::Label, p.text3, gain);
    }

    void bands(DrawList& dl, const UiContext& ctx, const View& v, float seconds, bool snap) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), mid = (kBandTop + kBandBottom) / 2, scaleX = kBandX - 10;
        static constexpr const char* kNames[StereoImageView::kSignals][2] = {
            {"ALL", ""},
            {"LOW", "< 150"},
            {"LOW MID", "150 \xE2\x80\x93 1k"},
            {"HIGH MID", "1k \xE2\x80\x93 5k"},
            {"HIGH", "> 5k"}};
        dl.text(kBandX - 44, CapMid {kBandTop - 24}, Align::Left, TextStyleId::Label, p.text3, "CORRELATION");
        dl.text(scaleX, CapMid {kBandTop + 6}, Align::Right, TextStyleId::Label, p.text3, "+1");
        dl.text(scaleX, CapMid {mid}, Align::Right, TextStyleId::Label, p.text3, "0");
        dl.text(scaleX, CapMid {kBandBottom - 6}, Align::Right, TextStyleId::Label, p.text3, "\xE2\x88\x92" "1");
        for (int i = 0; i < StereoImageView::kSignals; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            auto& g = bands_[at];
            const float target = v.correlated[at] ? v.correlation[at] : 0.0f;
            if (snap)
                g.snap(target);
            else
                g.step(target, MasterMeterMotion::kPhaseRate, seconds);
            moving_ = moving_ || std::abs(g.at - target) > 0.002f;
            const RectF lane {kBandX + static_cast<float>(i) * kBandStep, kBandTop, kBandW, kBandBottom - kBandTop};
            phaseColumn(dl, p, px, lane, g.at, read_.correlated[at], ramp_);
            const float cx = lane.x + lane.w / 2;
            char t[24];
            std::snprintf(t, sizeof t, "--");
            if (read_.correlated[at])
                correlationText(t, sizeof t, read_.correlation[at]);
            dl.text(cx, CapMid {kBandBottom + 18}, Align::Centre, TextStyleId::Label,
                    ! read_.correlated[at]                   ? p.text3
                    : read_.correlation[at] < kPhaseCaution ? p.rec
                                                            : p.text1,
                    t);
            dl.text(cx, CapMid {kBandBottom + 44}, Align::Centre, TextStyleId::Caption, i == 0 ? p.text1 : p.text2,
                    kNames[i][0]);
            dl.text(cx, CapMid {kBandBottom + 61}, Align::Centre, TextStyleId::Caption, p.text3, kNames[i][1]);
        }
    }

    void readings(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const View& v = read_;
        const char* second = v.paired ? "2" : "R";
        const auto reading = [&](float y, const char* name, bool valid, const char* value, const char* status,
                                 std::uint32_t statusInk)
        {
            dl.text(kReadX, CapMid {y}, Align::Right, TextStyleId::Label, p.text3, name);
            dl.text(kReadX, CapMid {y + 30}, Align::Right, TextStyleId::Value, valid ? p.text1 : p.text3,
                    valid ? value : "--");
            if (valid)
                dl.text(kReadX, CapMid {y + 60}, Align::Right, TextStyleId::Label, statusInk, status);
        };
        char name[32] = "PHASE", value[24], status[32];
        // PHASE: the angle the ring shows, at the frequency it is of.
        const long degrees = std::lround(std::abs(v.phaseDegrees));
        if (v.phaseValid)
            std::snprintf(name, sizeof name, "PHASE AT %ld Hz", std::lround(std::clamp(v.phaseHz, 0.0f, 99999.0f)));
        std::snprintf(value, sizeof value, "%ld\xC2\xB0", degrees);
        std::snprintf(status, sizeof status, "%s %s", second, v.phaseDegrees > 0 ? "BEHIND" : "AHEAD");
        reading(192, name, v.phaseValid, value, degrees == 0 ? "IN PHASE" : degrees == 180 ? "OPPOSITE" : status,
                degrees <= 60 ? p.play : degrees <= 120 ? p.warn : p.rec);
        // OFFSET: how much later or earlier the second is than the first.
        const float ms = std::abs(v.offsetMs);
        const bool together = ms < 0.005f;
        std::snprintf(value, sizeof value, "%.2f ms", static_cast<double>(std::min(together ? 0.0f : ms, 999.0f)));
        const char* side = v.offsetMs > 0 ? "LATER" : "EARLIER";
        if (v.inverted)
            std::snprintf(status, sizeof status, together ? "INVERTED" : "INVERTED, %s %s", second, side);
        else if (together)
            std::snprintf(status, sizeof status, "TOGETHER");
        else
            std::snprintf(status, sizeof status, "%s %s", second, side);
        reading(336, "OFFSET", v.offsetValid, value, status, v.inverted ? p.warn : p.text2);
        // SUM: against the two levels added as powers, what unrelated signals come to.
        const float sum = std::max(v.sumDb, -60.0f);
        number(value, sizeof value - 4, sum, true);
        std::strcat(value, " dB");
        reading(480, "SUM", v.sumValid, value, sum >= 1.0f ? "ADDS UP" : sum <= -1.0f ? "CANCELS" : "NEUTRAL",
                sum <= -1.0f ? p.rec : sum >= 1.0f ? p.play : p.text2);
    }

    ScreenHost* host_ = nullptr;
    RectF bounds_ {};
    mutable std::uint64_t drawnSerial_ = ~0ull, take_ = ~0ull;
    mutable Settings drawnSettings_ {};
    mutable double keptAliveMs_ = -1e18, steppedMs_ = -1e18, readMs_ = -1e18;
    mutable float lastFrameSeconds_ = 0.0f; // the display's interval, for TRAIL = 1 FRAME
    mutable ScopeTrace trace_;
    mutable ScopeRing ring_;
    mutable MasterMeterRamp ramp_;
    mutable std::array<Glide, StereoImageView::kSignals> bands_ {};
    mutable std::array<Gain, View::kTraces> gains_ {}; // WAVE, OVERLAY: the first is both's
    mutable View read_ {}; // refreshed every kReadoutMs
    mutable bool moving_ = false;
};

std::unique_ptr<Widget> makeOscilloscopePage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<OscilloscopePage>(a);
}

} // namespace

void registerOscilloscope(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("OscilloscopePage", &makeOscilloscopePage);
    screens.add(ScreenSpec {.id = "mixer.scope",
                            .title = "OSCILLOSCOPE",
                            .parent = "mixer.image",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "OscilloscopePage",
                            .strip = kScopeStrip});
}
} // namespace gui::screens
