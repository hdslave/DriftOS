// TUNER and SPECTRUM share a stereo window, including when held. The graph cursor inspects a frequency
// independently of HOLD. BACK leaves metering, just as it does from LEVELS and STEREO.
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/AnalysisView.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/TunerStrobe.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/PianoRoll.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
using namespace metering;
using View = AnalysisView;
constexpr RectF kPanel {16, 152, 1248, 428};
constexpr RectF kPlot {72, 224, 1152, 312};
constexpr RectF kHold {1116, 588, 148, 44};
constexpr RectF kSwitch {456, 588, 148, 44};
constexpr RectF kClear {620, 588, 148, 44};
constexpr float kCentre = 640, kHalf = 560;
constexpr int kLast = View::kPoints - 1;
constexpr float kStep = kPlot.w / kLast;

struct Note
{
    int key = 0;
    float cents = 0, target = 0;
    std::string_view name() const { return target > 0 ? PianoRoll::noteName(key) : "--"; }
};

Note noteOf(float hz, float reference)
{
    if (hz <= 0)
        return {};
    // PianoRoll numbers C0 as zero, so A4 is 57.
    const double offset = 12 * std::log2(static_cast<double>(hz) / static_cast<double>(reference));
    const int steps = static_cast<int>(std::lround(offset));
    return {57 + steps, static_cast<float>(100 * (offset - steps)),
            reference * static_cast<float>(std::exp2(steps / 12.0))};
}

float position(float hz)
{
    return std::clamp(std::log(hz / View::kLowHz) / std::log(View::kHighHz / View::kLowHz), 0.0f, 1.0f);
}
void hzText(char* buf, std::size_t n, float hz)
{
    if (hz > 0)
        std::snprintf(buf, n, "%.2f Hz", static_cast<double>(hz));
    else
        std::snprintf(buf, n, "--");
}

struct Settings
{
    float reference = 440, span = 50, lock = 1, depth = 96, hold = 2;
    int cursor = -1;
    bool strobe = false;
    bool operator== (const Settings&) const = default;
};
Settings settingsOf(ScreenHost* host, Page page)
{
    Settings s;
    s.reference = meterValue(host, "meter.reference");
    if (page == Page::Tuner)
    {
        s.span = meterSpanCents(meterValue(host, "meter.span"));
        s.lock = meterLockCents(meterValue(host, "meter.lock"));
        s.strobe = meterValue(host, "meter.tunerView") >= 0.5f;
    }
    else
    {
        s.depth = meterDepthDb(meterValue(host, "meter.depth"));
        s.hold = meterHoldSeconds(meterValue(host, "meter.hold"));
        s.cursor = static_cast<int>(meterValue(host, "meter.cursor")) - 1;
    }
    return s;
}

class AnalysisPage final : public Widget
{
public:
    AnalysisPage(const BodyArgs& a, Page page) : host_(a.host), bounds_(a.bounds), page_(page) {}
    RectF bounds() const noexcept override { return bounds_; }

    bool dirty(double nowMs) const override
    {
        keepAlive(nowMs);
        const auto& v = view();
        if (v.serial != serial_ && (! idle_ || take_ != v.take || ! quiet(v)))
            return true;
        return reset_ || settingsOf(host_, page_) != settings_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (! host_ || ! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            dragging_ = false;
            if (tabTouch(*host_, page_, x, y))
                return true;
            if (contains(kHold, x, y) || (page_ == Page::Tuner && contains(kPanel, x, y)))
            {
                if (view().ready)
                    host_->command({"meter.holdScope"});
                return true;
            }
            if (page_ == Page::Tuner && contains(kSwitch, x, y))
            {
                const bool strobe = meterValue(host_, "meter.tunerView") >= 0.5f;
                host_->values().set("meter.tunerView", 0, strobe ? 0.0f : 1.0f);
                return true;
            }
            if (contains(kClear, x, y))
            {
                reset_ = true;
                if (page_ == Page::Spectrum)
                    host_->values().set("meter.cursor", 0, 0);
                return true;
            }
            if (page_ == Page::Spectrum && settings_.cursor >= 0 && contains(kSwitch, x, y))
            {
                host_->values().set("meter.cursor", 0, 0);
                return true;
            }
            dragging_ = page_ == Page::Spectrum && contains(kPlot, x, y);
        }
        if (! dragging_)
            return false;
        if (e.value == touch::kUp)
            dragging_ = false;
        else
        {
            const long column = std::clamp(std::lround((x - kPlot.x) / kStep), 0L, static_cast<long>(kLast));
            host_->values().set("meter.cursor", 0, static_cast<float>(column + 1));
        }
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        keepAlive(ctx.nowMs);
        const auto& v = view();
        const auto settings = settingsOf(host_, page_);
        const bool fresh = reset_ || take_ != v.take;
        if (fresh || settings.reference != settings_.reference)
        {
            strobe_ = {};
            history_.fill({});
            next_ = 0;
        }
        if (fresh)
        {
            peaks_.fill(View::kFloor);
            curve_.fill(View::kFloor);
            ages_.fill(0);
        }
        settings_ = settings;
        if (v.ready && (fresh || serial_ != v.serial))
        {
            if (page_ == Page::Spectrum)
            {
                // HOLD shows the actual frozen window, without the live curve's release tail.
                if (v.held)
                    curve_ = v.spectrum;
                follow(v, v.held ? 0.0f : static_cast<float>(std::clamp((ctx.nowMs - lastMs_) / 1000, 0.0, 1.0)));
            }
            else if (! v.held || fresh)
            {
                history_[next_] = noteOf(v.pitchHz, settings.reference);
                next_ = (next_ + 1) % history_.size();
            }
            lastMs_ = ctx.nowMs;
        }
        serial_ = v.serial;
        take_ = v.take;
        reset_ = false;
        // Keep requesting audio while idle. Stop drawing only after the last visible trace has faded.
        idle_ = quiet(v) && (page_ == Page::Spectrum
                                ? emptyCurve(curve_) && (settings.hold == 0 || emptyCurve(peaks_))
                                : std::none_of(history_.begin(), history_.end(), [](const Note& n) { return n.target > 0; }));
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, kPanel, tokens::radiusM);
        if (page_ == Page::Tuner)
        {
            tuner(dl, ctx, v);
            Button::draw(dl, ctx, kSwitch, {settings.strobe ? "NEEDLE" : "STROBE"});
        }
        else
        {
            spectrum(dl, ctx, v);
            if (settings.cursor >= 0)
                Button::draw(dl, ctx, kSwitch, {"PEAK"});
        }
        const auto state = v.held ? "HELD" : v.ready ? "LIVE" : "WAITING";
        const auto ink = v.held ? p.warn : v.ready ? p.play : p.text3;
        dl.fill({24, 605, 10, 10}, ink, 5);
        dl.text(44, CapMid {610}, Align::Left, TextStyleId::Label, ink, state);
        dl.text(152, CapMid {610}, Align::Left, TextStyleId::Label, p.text2,
                page_ == Page::Spectrum ? "DRAG TO INSPECT" : "PLAY ONE NOTE AT A TIME");
        Button::draw(dl, ctx, kClear, {"CLEAR"});
        pageTabs(dl, ctx, page_);
        Button::draw(dl, ctx, kHold, {v.held ? "RESUME" : "HOLD", v.held ? ButtonStyle::Primary : ButtonStyle::Plain});
    }

private:
    static bool emptyCurve(const std::array<float, View::kPoints>& values)
    {
        return std::all_of(values.begin(), values.end(), [](float db) { return db <= View::kFloor; });
    }
    bool quiet(const View& v) const
    {
        return v.ready && ! v.held && v.pitchHz == 0 && v.peakHz == 0 &&
               (page_ == Page::Tuner || emptyCurve(v.spectrum));
    }
    const View& view() const
    {
        static const View empty;
        const auto* v = host_ ? host_->viewAs<View>(kAnalysisView) : nullptr;
        return v ? *v : empty;
    }
    void keepAlive(double nowMs) const
    {
        if (host_ && nowMs - keptAliveMs_ >= kKeepAliveMs)
        {
            keptAliveMs_ = nowMs;
            host_->command({"meter.keepAnalysis", page_ == Page::Spectrum ? 1 : 0});
        }
    }

    void tuner(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), span = settings_.span;
        const auto note = noteOf(v.pitchHz, settings_.reference);
        const bool pitched = note.target > 0, locked = pitched && std::abs(note.cents) <= settings_.lock;
        const auto ink = ! pitched ? p.text3 : locked ? p.play : p.warn;
        const auto caption = [&](float x, std::string_view label, std::string_view value) {
            dl.text(x, CapMid {193}, Align::Centre, TextStyleId::Label, p.text3, label);
            dl.text(x, CapMid {238}, Align::Centre, TextStyleId::ValueL, p.text1, value);
        };
        char t[32] {};
        hzText(t, sizeof t, v.pitchHz);
        caption(184, "DETECTED", t);
        hzText(t, sizeof t, note.target);
        caption(1096, "TARGET", t);
        dl.text(kCentre, CapMid {211}, Align::Centre, TextStyleId::Display, pitched ? p.text1 : p.text3, note.name());
        const char* state = ! pitched ? (v.peakHz > 0 ? "NO SINGLE PITCH" : "LISTENING")
                            : locked ? "IN TUNE" : note.cents > 0 ? "SHARP" : "FLAT";
        dl.text(kCentre, CapMid {266}, Align::Centre, TextStyleId::Title, ink, state);

        if (settings_.strobe)
        {
            strobe_.step(v, note.target);
            bands(dl, ctx, pitched, ink);
        }
        else
            needle(dl, ctx, note, ink);
        char cents[24] = "--";
        if (pitched)
            number(cents, sizeof cents, note.cents, true);
        dl.text(kCentre, CapMid {446}, Align::Centre, TextStyleId::Display, ink, cents);
        dl.text(kCentre, CapMid {490}, Align::Centre, TextStyleId::Label, p.text2, "CENTS");
        const auto side = [&](float x, Align align, bool lit, std::string_view text) {
            dl.text(x, CapMid {451}, align, TextStyleId::BodyStrong, lit ? ink : p.text3, text);
        };
        side(80, Align::Left, pitched && ! locked && note.cents < 0, "FLAT");
        side(1200, Align::Right, pitched && ! locked && note.cents > 0, "SHARP");
        // Recent deviation, with a break on a different note or silence.
        constexpr float mid = 539, height = 26;
        const float width = 2 * kHalf / static_cast<float>(history_.size() - 1);
        dl.fill({80, mid, 2 * kHalf, px}, withAlpha(p.text3, 0x60));
        for (int tick = 0; tick <= 10; ++tick)
            dl.fill({80 + static_cast<float>(tick) * kHalf / 5, mid - 4, px, 8}, withAlpha(p.text3, 0x80));
        const auto y = [&](const Note& n) { return mid - height * std::clamp(n.cents / span, -1.0f, 1.0f); };
        const auto& last = history_[(next_ + history_.size() - 1) % history_.size()];
        if (last.target > 0)
            dl.fill({kCentre + kHalf - 5, y(last) - 5, 10, 10}, ink, 5);
        for (std::size_t i = 1; i < history_.size(); ++i)
        {
            const auto& a = history_[(next_ + i - 1) % history_.size()];
            const auto& b = history_[(next_ + i) % history_.size()];
            if (a.target > 0 && a.key == b.key)
                lineColumn(dl, px, 80 + static_cast<float>(i - 1) * width, width, y(a), y(b), 3, mid - height,
                           mid + height, p.accent);
        }
    }

    void needle(DrawList& dl, const UiContext& ctx, const Note& note, std::uint32_t ink) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx), span = settings_.span;
        const bool pitched = note.target > 0;
        char t[24];
        const auto xOf = [&](float cents) { return kCentre + kHalf * std::clamp(cents / span, -1.0f, 1.0f); };
        dl.fill({xOf(-settings_.lock), 300, xOf(settings_.lock) - xOf(-settings_.lock), 76}, withAlpha(p.play, 0x30));
        dl.fill({kCentre - px, 300, 2 * px, 76}, p.play);
        for (int i = -25; i <= 25; ++i)
        {
            const float fraction = static_cast<float>(i) / 25;
            const float x = kCentre + fraction * kHalf;
            const bool major = i % 5 == 0;
            const float h = major ? 36.0f : 15.0f;
            if (i != 0)
                dl.fill({snapped(x - px / 2, px), 366 - h, px, h}, major ? p.text2 : p.text3);
            if (major)
            {
                const long cents = std::lround(span * fraction);
                std::snprintf(t, sizeof t, cents > 0 ? "+%ld" : "%ld", cents);
                dl.text(x, CapMid {388}, Align::Centre, TextStyleId::BodyStrong, i ? p.text2 : p.play, t);
            }
        }
        if (pitched)
        {
            const float x = xOf(note.cents);
            dl.fill({std::min(x, kCentre), 312, std::abs(x - kCentre), 54}, withAlpha(ink, 0x28));
            dl.fill({x - 2 * px, 312, 4 * px, 57}, ink);
            for (int i = 0; i < 9; ++i)
            {
                const float half = static_cast<float>(9 - i) * px;
                dl.fill({x - half, 298 + static_cast<float>(i) * px, 2 * half, px}, ink);
            }
        }
    }

    void bands(DrawList& dl, const UiContext& ctx, bool pitched, std::uint32_t ink) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        constexpr float left = kCentre - kHalf, right = kCentre + kHalf, cycle = 224;
        const float offset = cycle * strobe_.turns();
        for (int row = 0; row < 3; ++row)
        {
            const float y = 295 + 36 * static_cast<float>(row);
            const float period = cycle / static_cast<float>(1 << row);
            dl.fill({left, y, right - left, 28}, laneInk(p));
            if (! pitched)
                continue;
            // All bands move together. Narrow stripes make slow drift easier to see.
            const float origin = kCentre + std::remainder(offset, period) - period / 4;
            const auto colour = withAlpha(ink, 0x90u + 0x30u * static_cast<unsigned>(row));
            for (float x = origin + std::floor((left - origin) / period) * period; x < right; x += period)
            {
                const float start = std::max(x, left), end = std::min(x + period / 2, right);
                if (end <= start)
                    continue;
                // Blend the two edge pixels. Even a drift slower than one pixel per frame stays visible.
                const float a = std::ceil(start / px) * px, b = std::floor(end / px) * px;
                if (a > b)
                    dl.fill({b, y, px, 28}, theme::withOpacity(colour, (end - start) / px));
                else
                {
                    if (a > start)
                        dl.fill({a - px, y, px, 28}, theme::withOpacity(colour, (a - start) / px));
                    if (b > a)
                        dl.fill({a, y, b - a, 28}, colour);
                    if (b < end)
                        dl.fill({b, y, px, 28}, theme::withOpacity(colour, (end - b) / px));
                }
            }
        }
        for (int tick = -4; tick <= 4; ++tick)
        {
            const float x = kCentre + static_cast<float>(tick) * cycle / 2;
            dl.fill({x - px, 286, 2 * px, 6}, p.text2);
            dl.fill({x - px, 398, 2 * px, 6}, p.text2);
        }
        dl.fill({kCentre - px, 285, 2 * px, 120}, p.text1);
    }

    void follow(const View& v, float seconds) const
    {
        for (std::size_t i = 0; i < curve_.size(); ++i)
        {
            const float db = v.spectrum[i];
            curve_[i] = std::max(db, curve_[i] - 90 * seconds);
            if (db >= peaks_[i])
            {
                peaks_[i] = db;
                ages_[i] = 0;
            }
            else if (settings_.hold > 0 && (ages_[i] += seconds) > settings_.hold)
                peaks_[i] = std::max(db, peaks_[i] - 30 * seconds);
        }
    }

    void spectrum(DrawList& dl, const UiContext& ctx, const View& v) const
    {
        const auto& p = ctx.palette;
        const float px = pixelOf(ctx);
        const auto xOf = [](float hz) { return kPlot.x + kPlot.w * position(hz); };
        const auto yOf = [&](float db) { return kPlot.y + kPlot.h * std::clamp(-db / settings_.depth, 0.0f, 1.0f); };
        char t[32] {};
        for (const float decade : {10.0f, 100.0f, 1000.0f, 10000.0f})
            for (int i = 1; i <= 9; ++i)
            {
                const float hz = decade * static_cast<float>(i);
                if (hz < View::kLowHz || hz > View::kHighHz)
                    continue;
                const bool main = i == 1 || i == 2 || i == 5;
                const float x = snapped(xOf(hz), px);
                dl.fill({x, kPlot.y, px, kPlot.h}, withAlpha(p.text3, main ? 0x64u : 0x20u));
                if (! main)
                    continue;
                if (hz >= 1000)
                    std::snprintf(t, sizeof t, "%ldk", std::lround(hz / 1000));
                else
                    std::snprintf(t, sizeof t, "%ld", std::lround(hz));
                dl.text(x, CapMid {557}, Align::Centre, TextStyleId::Label, p.text2, t);
            }
        for (int db = 0; static_cast<float>(-db) <= settings_.depth; db -= 12)
        {
            const float y = snapped(yOf(static_cast<float>(db)), px);
            dl.fill({kPlot.x, y, kPlot.w, px}, withAlpha(p.text3, 0x48));
            std::snprintf(t, sizeof t, "%d", db);
            dl.text(kPlot.x - 10, CapMid {y}, Align::Right, TextStyleId::Label, p.text2, t);
        }
        using Stop = MasterMeterRamp::Stop;
        ramp_.set(std::array {Stop {0, p.warn}, Stop {0.28f, p.accent}, Stop {0.65f, p.accent}, Stop {1, p.play}});
        const float fade = fadeOf(p);
        const auto area = withAlpha(p.accent, 0x38);
        const auto trace = withAlpha(p.text2, 0xA0);
        const int subdivisions = std::clamp(static_cast<int>(std::lround(kStep / px)), 1, 4);
        float l = yOf(curve_.front()), highL = yOf(peaks_.front());
        for (std::size_t i = 1; i < curve_.size(); ++i)
        {
            const float x = kPlot.x + static_cast<float>(i - 1) * kStep;
            const float r = yOf(curve_[i]), highR = yOf(peaks_[i]);
            if (std::min(l, r) < kPlot.bottom())
            {
                // On gentle slopes the whole band fits under a single stroke. Subdivide only where
                // the edge would otherwise form visible steps, keeping all columns in the solid batch.
                const int pieces = std::abs(l - r) <= 2 * px ? 1 : subdivisions;
                const float width = kStep / static_cast<float>(pieces);
                const float dy = (r - l) / static_cast<float>(pieces);
                const float half = 0.5f * std::abs(dy) + 1.6f;
                for (int part = 0; part < pieces; ++part)
                {
                    const float left = x + static_cast<float>(part) * width;
                    const float y = l + (static_cast<float>(part) + 0.5f) * dy;
                    const float top = std::max(y - half, kPlot.y), bottom = std::min(y + half, kPlot.bottom());
                    const auto colour = theme::withOpacity(ramp_.litInk((y - kPlot.y) / kPlot.h), fade);
                    dl.fill({left, top, width, bottom - top}, colour);
                    if (bottom < kPlot.bottom())
                        dl.fill({left, bottom, width, kPlot.bottom() - bottom}, area);
                }
            }
            if (highL + highR < l + r - 4)
                lineColumn(dl, px, x, kStep, highL, highR, px, kPlot.y, kPlot.bottom(), trace);
            l = r;
            highL = highR;
        }

        const bool inspect = settings_.cursor >= 0;
        const float hz = inspect ? meterBandHz(settings_.cursor) : v.peakHz;
        const float db = inspect ? curve_[static_cast<std::size_t>(settings_.cursor)] : v.peakDb;
        const auto ink = inspect ? p.warn : p.accent;
        if (hz > 0)
        {
            const float x = xOf(hz), y = yOf(db);
            dl.fill({x - px / 2, kPlot.y, px, kPlot.h}, withAlpha(ink, 0x99));
            if (inspect)
                dl.fill({kPlot.x, y - px / 2, kPlot.w, px}, withAlpha(ink, 0x88));
            dl.fill({x - 10, y - 10, 20, 20}, withAlpha(ink, 0x50), 10);
            dl.fill({x - 5, y - 5, 10, 10}, ink, 5);
        }
        dl.text(40, CapMid {184}, Align::Left, TextStyleId::BodyStrong, ink, inspect ? "CURSOR" : "PEAK");
        hzText(t, sizeof t, hz);
        dl.text(160, CapMid {184}, Align::Left, TextStyleId::Value, p.text1, t);
        const auto note = noteOf(hz, settings_.reference);
        dl.text(488, CapMid {184}, Align::Left, TextStyleId::Value, p.text1, note.name());
        if (hz > 0)
        {
            char cents[20];
            number(cents, sizeof cents, note.cents, true);
            std::snprintf(t, sizeof t, "%s ct", cents);
            dl.text(600, CapMid {184}, Align::Left, TextStyleId::ValueS, p.text2, t);
        }
        char levelText[20] = "--";
        if (hz > 0 && db > View::kFloor)
            number(levelText, sizeof levelText, db);
        std::snprintf(t, sizeof t, "%s dBFS", levelText);
        dl.text(1232, CapMid {184}, Align::Right, TextStyleId::Value, p.text1, t);
    }

    ScreenHost* host_;
    RectF bounds_;
    Page page_;
    bool dragging_ = false;
    mutable bool idle_ = false, reset_ = true;
    mutable Settings settings_ {};
    mutable std::uint64_t take_ = 0, serial_ = 0;
    mutable double keptAliveMs_ = -1e18, lastMs_ = 0;
    mutable TunerStrobe strobe_;
    mutable MasterMeterRamp ramp_;
    mutable std::array<float, View::kPoints> curve_ {}, peaks_ {}, ages_ {};
    mutable std::array<Note, 100> history_ {};
    mutable std::size_t next_ = 0;
};

std::unique_ptr<Widget> makeAnalysisPage(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<AnalysisPage>(a, s.id == "mixer.tuner" ? Page::Tuner : Page::Spectrum);
}
} // namespace

void registerMeterAnalysis(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("AnalysisPage", &makeAnalysisPage);
    for (const bool tuner : {true, false})
    {
        const StripSpec strip = tuner
            ? StripSpec {.tab = "TUNER", .columns = {"meter.output", "meter.analysisChannel", "meter.reference",
                                                     "meter.span", "meter.tunerView", "meter.lock"}}
            : StripSpec {.tab = "SPECTRUM", .columns = {"meter.output", "meter.analysisChannel", "meter.reference",
                                                        "meter.depth", "meter.hold", "meter.cursor"}};
        screens.add(ScreenSpec {.id = tuner ? "mixer.tuner" : "mixer.spectrum",
                                .title = strip.tab,
                                .parent = "mixer",
                                .body = BodyTemplate::Full,
                                .contextBar = ContextBarKind::Menu,
                                .rail = {},
                                .bodyComponent = "AnalysisPage",
                                .strip = strip});
    }
}
} // namespace gui::screens
