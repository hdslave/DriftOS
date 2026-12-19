// STEREO IMAGE (screen `mixer.image`, parent MIXER): MASTER METER's second page, one key away (LEVELS | STEREO in the
// footer, or a touch on MASTER METER's PHASE). Template Full, context bar menu. Knob strip STEREO IMAGE: SOURCE, RANGE,
// PEAK HOLD, ZOOM, TRAIL, MEASURE (MasterMeterParams.h); SHIFT page MASTER · METER, as MASTER METER's. Reads view
// "meter.stereo" (StereoImageView.h); while it is open it sends `meter.keepImage`.
//
// Body (canvas lpx; content y 152–632):
//   HEADLINE y 152–236   CORRELATION (its lowest since RESET, and IN PHASE / WIDE / OUT OF PHASE), WIDTH (0 % mono,
//                        100 % MID and SIDE equally strong, 200 % only SIDE), BALANCE, SIDE / MID (how far SIDE lies
//                        under MID) and IN MONO (what the level loses when summed)
//   FIELD    x 16–676    the stereo field: how loud the signal is in every direction, half a disc from −10 dBFS at its
//                        edge to RANGE below it in its middle, the held level as a line; under it the balance
//   SCOPE    x 688–980   the vectorscope: MID up, SIDE across, LEFT and RIGHT on its diagonals, at ZOOM; a touch on it
//                        opens OSCILLOSCOPE (`mixer.scope`)
//   PHASE    x 990–1264  the correlation of the whole signal and of four bands, +1 at the top
//   the footer it shares with MASTER METER
// The accent is sound whose left and right agree; it turns to the warning's ink and red beyond LEFT and RIGHT, where a
// sum to mono takes it away. Readouts are refreshed 5 times a second, so they can be read.
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/MasterMeterMotion.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/MasterMeterRamp.h"
#include "gui/screens/mixer/StereoField.h"
#include "gui/screens/mixer/StereoImageView.h"
#include "gui/screens/mixer/StereoPainter.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gui::screens
{
namespace
{
using namespace metering;
using View = StereoImageView;

constexpr RectF kField {16, 246, 660, 386};
constexpr RectF kDisc {72, 304, StereoPainter::kFieldW, StereoPainter::kFieldH};
constexpr float kDiscX = kDisc.x + kDisc.w / 2, kDiscY = kDisc.y + kDisc.h, kRadius = StereoPainter::kFieldRadius;
constexpr RectF kBalance {kDiscX - 136, 604, 272, 8};
constexpr float kBalanceDb = 12; // the balance's ends
constexpr RectF kScope {688, 246, 292, 334};
constexpr RectF kDiamond {704, 288, StereoPainter::kScopeSide, StereoPainter::kScopeSide};
constexpr RectF kPhase {990, 246, 274, 334};
constexpr float kLaneX = 1032, kLaneStep = 48, kLaneW = 24, kLaneTop = 296, kLaneBottom = 512;
constexpr float kWide = 0.25f; // a correlation under this is WIDE; under kPhaseCaution, OUT OF PHASE
constexpr double kReadoutMs = 200.0;

struct Settings
{
    float rangeDb = 36, holdSeconds = 2, zoomDb = kZoomAuto, trailSeconds = 0.5f;
    float signature = 0; // changes when any knob does
};
Settings settingsOf(ScreenHost* host) noexcept
{
    const float s = meterValue(host, "meter.source"), r = meterValue(host, "meter.field"),
                h = meterValue(host, "meter.hold"), z = meterValue(host, "meter.zoom"),
                t = meterValue(host, "meter.trail");
    return {meterRangeDb(r), meterHoldSeconds(h), meterZoomDb(z), meterTrailSeconds(t),
            s + 10 * r + 100 * h + 1000 * z + 10000 * t};
}
std::uint32_t phaseInk(const tokens::Palette& p, float correlation) noexcept
{
    return correlation >= kWide ? p.play : correlation >= kPhaseCaution ? p.warn : p.rec;
}

class StereoImagePage final : public Widget
{
public:
    explicit StereoImagePage(const BodyArgs& a) noexcept : host_(a.host), bounds_(a.bounds) {}
    RectF bounds() const noexcept override { return bounds_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        keepAlive(ctx.nowMs);
        const View* v = view();
        static const View kEmpty {};
        const View& now = v != nullptr ? *v : kEmpty;
        const auto s = settingsOf(host_);
        drawnSerial_ = now.serial;
        drawnSettings_ = s.signature;
        step(ctx, now, s);
        headline(dl, ctx, read_);
        field(dl, ctx, now, s);
        scope(dl, ctx, now);
        phase(dl, ctx);
        footer(dl, ctx, {Page::Stereo, now.live, now.accumulating, now.paused, now.programSeconds});
    }

    bool dirty(double nowMs) const override
    {
        keepAlive(nowMs);
        const View* v = view();
        return (v != nullptr && v->serial != drawnSerial_) || moving_ || settingsOf(host_).signature != drawnSettings_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (! contains(kScope, x, y))
            return footerTouch(*host_, Page::Stereo, x, y);
        host_->open("mixer.scope");
        return true;
    }

private:
    const View* view() const { return host_ != nullptr ? host_->viewAs<View>(kStereoImageView) : nullptr; }
    void keepAlive(double nowMs) const
    {
        if (host_ == nullptr || nowMs - keptAliveMs_ < kKeepAliveMs)
            return;
        keptAliveMs_ = nowMs;
        host_->command({"meter.keepImage"});
    }

    // The pictures and the marks, on to this frame's time.
    void step(const UiContext& ctx, const View& v, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const double elapsed = ctx.nowMs - steppedMs_;
        const auto opaque = [](std::uint32_t c) { return c | 0xFF000000u; };
        const auto face = opaque(draw::plotPanelInk(p));
        painter_.setup({face, theme::mix(face, opaque(p.text3), p.outlined ? 0.55f : 0.40f),
                        theme::mix(opaque(p.accent), opaque(p.text1), 0.55f), opaque(p.accent), opaque(p.warn),
                        opaque(p.rec), p.outlined},
                       1.0f / pixelOf(ctx), s.rangeDb);
        setPhaseRamp(phase_, p);
        if (elapsed == 0.0)
            return;
        const bool snap = elapsed < 0.0 || elapsed > MasterMeterMotion::kStallMs;
        const auto seconds = static_cast<float>(std::clamp(elapsed, 0.0, MasterMeterMotion::kStallMs) * 0.001);
        steppedMs_ = ctx.nowMs;
        if (v.programSeconds < programSeconds_ || other(v)) // RESET, or another signal
            field_.clear();
        programSeconds_ = v.programSeconds;
        field_.step(v, ctx.nowMs, s.holdSeconds);
        painter_.field(field_);
        // AUTO ZOOM: the peaks reach 85 % of the way to the edge; back at once from a louder one, forward slowly.
        if (s.zoomDb != kZoomAuto)
            zoomDb_ = snap ? s.zoomDb : zoomDb_ + (s.zoomDb - zoomDb_) * (1.0f - std::exp(-12.0f * seconds));
        else if (field_.reach() > 0.0f)
        {
            reach_ = std::max(field_.reach(), reach_ * std::exp(-0.6f * seconds));
            const float aim = std::clamp(20.0f * std::log10(0.85f / std::max(reach_, 1e-4f)), 0.0f, 36.0f);
            zoomDb_ = snap || aim < zoomDb_ ? aim : zoomDb_ + (aim - zoomDb_) * (1.0f - std::exp(-3.0f * seconds));
        }
        painter_.scope(field_, v.pointFull, std::pow(10.0f, zoomDb_ / 20.0f), seconds, s.trailSeconds);
        moving_ = field_.moving() || painter_.glowing();
        const auto glide = [&](Glide& g, float target) {
            if (snap)
                g.snap(target);
            else
                g.step(target, MasterMeterMotion::kPhaseRate, seconds);
            moving_ = moving_ || std::abs(g.at - target) > 0.002f;
        };
        for (std::size_t i = 0; i < bands_.size(); ++i)
            glide(bands_[i], v.valid[i] ? v.correlation[i] : 0.0f);
        glide(balance_, v.levelValid ? std::clamp(v.balanceDb / kBalanceDb, -1.0f, 1.0f) : 0.0f);
        if (snap || ctx.nowMs - readMs_ >= kReadoutMs || v.live != read_.live || other(v))
        {
            read_ = v;
            readMs_ = ctx.nowMs;
        }
    }

    bool other(const View& v) const noexcept
    {
        return v.tap != read_.tap || v.output != read_.output || v.outputTrack != read_.outputTrack;
    }

    // ---- HEADLINE ----------------------------------------------------------------------------------------------
    void headline(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        const auto& p = ctx.palette;
        char value[24], status[64], a[24], b[24];
        // CORRELATION.
        std::snprintf(value, sizeof value, "--");
        status[0] = '\0';
        const bool valid = v.valid[0];
        const float c = v.correlation[0];
        if (valid)
        {
            correlationText(value, sizeof value, c);
            const char* words = c >= kWide ? "IN PHASE" : c >= kPhaseCaution ? "WIDE" : "OUT OF PHASE";
            if (v.programValid)
            {
                correlationText(a, sizeof a, v.correlationMin);
                std::snprintf(status, sizeof status, "MIN %s  %s", a, words);
            }
            else
                std::snprintf(status, sizeof status, "%s", words);
        }
        const auto ink = valid ? phaseInk(p, c) : p.text3;
        const bool named = v.tap == 2 && v.output != MeterSignal::MainOut; // the METER knob's signal
        tile(dl, ctx, 0,
             {"CORRELATION", named ? meterSourceName(2, v.output, v.outputTrack) : "", value, "",
              valid && c < kPhaseCaution ? p.rec : valid ? p.text1 : ink, status, ink, valid ? ink : 0u,
              named ? signalInk(host_, p, v.output, v.outputTrack) : 0u});
        const auto number1 = [&](float x, bool plus) {
            if (v.levelValid)
                number(value, sizeof value, x, plus);
            else
                std::snprintf(value, sizeof value, "--");
        };
        const auto plain = v.levelValid ? p.text1 : p.text3;
        // WIDTH.
        if (v.levelValid)
            std::snprintf(value, sizeof value, "%ld", std::lround(v.width));
        else
            std::snprintf(value, sizeof value, "--");
        std::snprintf(status, sizeof status, "MAX --");
        if (v.programValid)
            std::snprintf(status, sizeof status, "MAX %ld %%", std::lround(v.widthMax));
        tile(dl, ctx, 1, {"WIDTH", "", value, "%", plain, status, p.text2});
        // BALANCE: the louder channel and by how much.
        number1(std::abs(v.balanceDb), false);
        const bool centred = std::abs(v.balanceDb) < 0.05f;
        level(a, sizeof a, v.leftDb, v.live);
        level(b, sizeof b, v.rightDb, v.live);
        std::snprintf(status, sizeof status, "L %s  R %s", a, b);
        tile(dl, ctx, 2,
             {"BALANCE", ! v.levelValid ? "" : centred ? "CENTRE" : v.balanceDb < 0.0f ? "LEFT" : "RIGHT", value, "dB",
              plain, status, p.text2});
        // SIDE against MID.
        number1(std::clamp(v.sideDb - v.midDb, -99.0f, 99.0f), true);
        level(a, sizeof a, v.midDb, v.live);
        level(b, sizeof b, v.sideDb, v.live);
        std::snprintf(status, sizeof status, "M %s  S %s", a, b);
        tile(dl, ctx, 3, {"SIDE / MID", "", value, "dB", plain, status, p.text2});
        // IN MONO: unrelated channels lose 3 dB; more than that is cancelled.
        const float mono = std::max(v.monoDb, -99.0f);
        number1(mono, false);
        std::snprintf(status, sizeof status, "WORST --");
        if (v.programValid)
        {
            number(a, sizeof a, std::max(v.monoWorstDb, -99.0f));
            std::snprintf(status, sizeof status, "WORST %s dB", a);
        }
        const auto loss = mono > -3.2f ? p.play : mono > -6.0f ? p.warn : p.rec;
        tile(dl, ctx, 4,
             {"IN MONO", "", value, "dB", v.levelValid && mono <= -3.2f ? loss : plain, status, p.text2,
              v.levelValid ? loss : 0u});
    }

    // ---- FIELD -------------------------------------------------------------------------------------------------
    void field(DrawList& dl, const UiContext& ctx, const View& v, const Settings& s) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        draw::plotPanel(dl, p, kField, tokens::radiusM);
        dl.text(kField.x + 12, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, "STEREO FIELD");
        dl.text(kField.x + 12 + ctx.measure(TextStyleId::Label, "STEREO FIELD") + 10, CapMid {kHeadY}, Align::Left,
                TextStyleId::Label, p.text3, "dBFS");
        dl.text(kField.right() - 10, CapMid {kHeadY}, Align::Right, TextStyleId::Label, p.text2,
                meterSourceName(v.tap, v.output, v.outputTrack));
        dl.image(kDisc, painter_.fieldImage(), opacityOf(p));
        // The directions: LEFT and RIGHT where only they sound, OUT OF PHASE beyond them.
        const float at = (kRadius + 14) * 0.70710678f;
        dl.text(kDiscX, CapMid {kDisc.y - 4}, Align::Centre, TextStyleId::Label, p.text2, "CENTRE");
        dl.text(kDiscX - at, CapMid {kDiscY - at}, Align::Right, TextStyleId::BodyStrong, p.text1, "L");
        dl.text(kDiscX + at, CapMid {kDiscY - at}, Align::Left, TextStyleId::BodyStrong, p.text1, "R");
        for (const bool right : {false, true})
        {
            const float x = right ? kField.right() - 12 : kField.x + 12;
            const auto align = right ? Align::Right : Align::Left;
            dl.text(x, CapMid {kBalance.y + kBalance.h / 2}, align, TextStyleId::Caption, p.text3, "OUT OF PHASE");
        }
        // The rings' levels, up the line to the right.
        char t[24];
        for (float db = StereoPainter::kFieldTopDb; db > StereoPainter::kFieldTopDb - s.rangeDb + 5;
             db -= StereoPainter::kRingDb)
        {
            const float r = kRadius * (1 + (db - StereoPainter::kFieldTopDb) / s.rangeDb) * 0.70710678f;
            if (r < 0.2f * kRadius)
                break; // too near the middle to read
            std::snprintf(t, sizeof t, "\xE2\x88\x92%ld", std::lround(-db));
            dl.text(kDiscX + r + 6, CapMid {kDiscY - r + 9}, Align::Left, TextStyleId::Caption, p.text3, t);
        }
        // The balance: RIGHT over LEFT, ± 12 dB.
        dl.fill(kBalance, laneInk(p), 2);
        const float mid = kBalance.x + kBalance.w / 2, cy = kBalance.y + kBalance.h / 2;
        dl.fill({snapped(mid - px / 2, px), kBalance.y - 4, px, kBalance.h + 8}, withAlpha(p.text1, 0x70u));
        dl.text(kBalance.x - 10, CapMid {cy}, Align::Right, TextStyleId::Label, p.text3, "L");
        dl.text(kBalance.right() + 10, CapMid {cy}, Align::Left, TextStyleId::Label, p.text3, "R");
        if (v.levelValid)
            dl.fill({mid + balance_.at * (kBalance.w / 2 - 4) - 4, kBalance.y - 4, 8, kBalance.h + 8}, p.accent, 2);
    }

    // ---- SCOPE -------------------------------------------------------------------------------------------------
    void scope(DrawList& dl, const UiContext& ctx, const View&) const
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kScope, tokens::radiusM);
        dl.text(kScope.x + 14, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, "VECTORSCOPE");
        // It opens: two corners pulled apart.
        const float px = pixelOf(ctx), side = 5 * px, right = snapped(kScope.right() - 14, px);
        const float top = snapped(kHeadY - 7, px), bottom = top + 9 * px, left = right - 9 * px;
        for (const RectF r : {RectF {right - side, top, side, px}, RectF {right - px, top, px, side},
                              RectF {left, bottom - px, side, px}, RectF {left, bottom - side, px, side}})
            dl.fill(r, p.text3);
        dl.image(kDiamond, painter_.scopeImage(), opacityOf(p));
        dl.text(kDiamond.x + 44, CapMid {kDiamond.y + 44}, Align::Centre, TextStyleId::BodyStrong, p.text1, "L");
        dl.text(kDiamond.right() - 44, CapMid {kDiamond.y + 44}, Align::Centre, TextStyleId::BodyStrong, p.text1, "R");
        char t[24];
        const long zoom = std::lround(zoomDb_);
        std::snprintf(t, sizeof t, zoom > 0 ? "+%ld dB" : "%ld dB", zoom);
        dl.text(kScope.right() - 14, CapMid {kScope.bottom() - 16}, Align::Right, TextStyleId::Label, p.text2, t);
        dl.text(kScope.x + 14, CapMid {kScope.bottom() - 16}, Align::Left, TextStyleId::Label, p.text3, "ZOOM");
    }

    // ---- PHASE -------------------------------------------------------------------------------------------------
    void phase(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        draw::plotPanel(dl, p, kPhase, tokens::radiusM);
        dl.text(kPhase.x + 14, CapMid {kHeadY}, Align::Left, TextStyleId::Label, p.text2, "PHASE");
        dl.text(kPhase.right() - 12, CapMid {kHeadY}, Align::Right, TextStyleId::Label, p.text3, "BY BAND");
        static constexpr const char* kNames[View::kSignals][2] = {
            {"ALL", ""}, {"LOW", "< 150"}, {"LOW", "MID"}, {"HIGH", "MID"}, {"HIGH", "> 5k"}};
        const float scaleX = kLaneX - 8, mid = (kLaneTop + kLaneBottom) / 2;
        dl.text(scaleX, CapMid {kLaneTop + 6}, Align::Right, TextStyleId::Label, p.text3, "+1");
        dl.text(scaleX, CapMid {mid}, Align::Right, TextStyleId::Label, p.text3, "0");
        dl.text(scaleX, CapMid {kLaneBottom - 6}, Align::Right, TextStyleId::Label, p.text3, "\xE2\x88\x92" "1");
        for (int i = 0; i < View::kSignals; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            const RectF lane {kLaneX + static_cast<float>(i) * kLaneStep, kLaneTop, kLaneW, kLaneBottom - kLaneTop};
            phaseColumn(dl, p, px, lane, bands_[at].at, read_.valid[i], phase_);
            const float cx = lane.x + lane.w / 2;
            char t[24];
            std::snprintf(t, sizeof t, "--");
            if (read_.valid[i])
                correlationText(t, sizeof t, read_.correlation[i]);
            const auto ink = ! read_.valid[i] ? p.text3 : read_.correlation[i] < kPhaseCaution ? p.rec : p.text1;
            dl.text(cx, CapMid {kLaneBottom + 15}, Align::Centre, TextStyleId::Caption, ink, t);
            dl.text(cx, CapMid {kLaneBottom + 36}, Align::Centre, TextStyleId::Caption, i == 0 ? p.text1 : p.text2,
                    kNames[i][0]);
            dl.text(cx, CapMid {kLaneBottom + 51}, Align::Centre, TextStyleId::Caption, p.text3, kNames[i][1]);
        }
    }

    ScreenHost* host_ = nullptr;
    RectF bounds_ {};
    mutable std::uint64_t drawnSerial_ = ~0ull;
    mutable float drawnSettings_ = -1;
    mutable double keptAliveMs_ = -1e18, steppedMs_ = -1e18, readMs_ = -1e18, programSeconds_ = 0.0;
    mutable StereoField field_;
    mutable StereoPainter painter_;
    mutable MasterMeterRamp phase_;
    mutable std::array<Glide, View::kSignals> bands_ {};
    mutable Glide balance_;
    mutable float zoomDb_ = 0.0f, reach_ = 0.0f;
    mutable View read_ {}; // refreshed every kReadoutMs
    mutable bool moving_ = false;
};

std::unique_ptr<Widget> makeStereoImagePage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<StereoImagePage>(a);
}

constexpr StripSpec kStereoStrip {
    .tab = "STEREO IMAGE",
    .columns = {"meter.source", "meter.field", "meter.hold", "meter.zoom", "meter.trail", "meter.measure"},
    .shiftColumns = {"project.masterVolume", "afs.active", "afs.drive", "afs.hpCutoff", "meter.output"},
    .shiftTab = "MASTER \xC2\xB7 METER"};
} // namespace

void registerStereoImage(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("StereoImagePage", &makeStereoImagePage);
    screens.add(ScreenSpec {.id = "mixer.image",
                            .title = "STEREO IMAGE",
                            .parent = "mixer",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "StereoImagePage",
                            .strip = kStereoStrip});
}
} // namespace gui::screens
