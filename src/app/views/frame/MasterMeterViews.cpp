// MASTER METER (engine/mix/MasterMeter.h, gui/screens/mixer/MasterMeterScreen.cpp): the view "meter.master", the
// meter.* knobs and the meter.* commands.
//
//   meter.target, meter.ceiling, meter.time, meter.range, meter.hold, meter.measure
//                      the page's knobs (gui/screens/mixer/MasterMeterParams.h), kept in the settings file; PEAK HOLD
//                      and MEASURE reach the engine (MasterMeterField::HoldSeconds, PlayingOnly)
//   meter.output       the signal they measure (MasterMeterField::Source); DRIFTNET is taken where NETWORK MASTER
//                      (driftnet.master, POST DSI or PRE DSI) takes it. Not kept: a start measures MAIN OUT
//   meter.source, meter.field, meter.zoom, meter.trail, meter.fieldView
//                      STEREO IMAGE's own; SOURCE reaches the engine (ImageSource)
//   meter.keepAlive    (command) the page is open (it sends one every 250 ms): the engine measures while they keep
//                      coming and stops a second after the last (MasterMeterField::Active; the program values stay)
//   meter.keepImage    (command) the same from STEREO IMAGE: the stereo image is measured too (MasterMeterField::Image)
//                      and fills the view "meter.stereo"
//   meter.reset        (command) RESET: the program values (INTEGRATED, LOUDNESS RANGE, the maxima, OVERS, held peaks)
//                      and the history
//   meter.pause        (command) PAUSE: the program values stop growing (the level meters keep moving)
//
// The engine sends its 100 ms loudness steps in a ring of the last 16 (MasterMeterFeed::recent*); this part keeps the
// last 5 minutes of them for the graph and the SHORT TERM distribution since RESET.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "app/views/frame/MeterSources.h"
#include "engine/Engine.h"
#include "engine/mix/MasterMeter.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/screens/mixer/StereoImageView.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace app::frame
{
namespace
{
using engine::mix::MasterMeterFeed;
using engine::mix::MasterMeterField;
using View = gui::screens::MasterMeterView;
using gui::screens::MeterSignal;
using ImageView = gui::screens::StereoImageView;
using engine::mix::MeterSource;
using engine::mix::StereoImage;
using engine::mix::StereoImageFeed;
static_assert(ImageView::kSignals == StereoImageFeed::kSignals);

constexpr double kAliveMs = 1000;   // the engine stops this long after the page's last keepalive
constexpr double kRepeatMs = 500;   // the engine's settings again this often while the page is open (a restart)
constexpr int kHistorySteps = 3000 + 64; // 5 minutes of 100 ms steps, and what scrolls out at the graph's left edge
constexpr double kStepSeconds = 0.1;
constexpr std::size_t kPoints = 4096; // the stereo image's points kept (a third of a second)

float db(float linear) noexcept
{
    return linear > 1e-6f ? 20.0f * std::log10(linear) : View::kNone;
}

// The meter.* knobs: the column specs are the GUI's; the values are preferences in the settings file.
class MeterValues final : public gui::ParamSource
{
public:
    explicit MeterValues(AppContext& ctx) : ctx_(ctx)
    {
        const auto params = gui::screens::meterParams();
        values_.resize(params.size());
        for (std::size_t i = 0; i < params.size(); ++i)
        {
            values_[i] = params[i].defaultValue;
            if (ctx_.settings == nullptr || params[i].session)
                continue; // (and a key with another's value has none of its own)
            const auto t = ctx_.settings->text(params[i].key);
            if (t.empty())
                continue;
            float v = 0;
            const auto result = std::from_chars(t.data(), t.data() + t.size(), v);
            if (result.ec == std::errc {} && result.ptr == t.data() + t.size() && std::isfinite(v))
                values_[i] = params[i].column.clamp(std::round(v));
        }
    }
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::meterColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
    {
        const int i = index(key);
        return i < 0 ? 0.0f : values_[static_cast<std::size_t>(i)];
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        const int i = index(key);
        if (i < 0 || ! std::isfinite(value))
            return;
        const auto& p = gui::screens::meterParams()[static_cast<std::size_t>(i)];
        const float v = p.column.clamp(std::round(value));
        values_[static_cast<std::size_t>(i)] = v;
        // Only these controls change the engine meter. In particular, a cursor drag stays in the UI.
        if (p.key == "meter.output" || p.key == "meter.hold" || p.key == "meter.measure" || p.key == "meter.source")
            ++changes_;
        if (ctx_.settings != nullptr && ! p.session)
        {
            char buf[24];
            std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
            ctx_.settings->setText(p.key, buf);
        }
    }
    bool reset(std::string_view key, std::uint16_t scope) override
    {
        const auto* p = gui::screens::meterParam(key);
        if (! p)
            return false;
        set(key, scope, p->defaultValue);
        return true;
    }
    std::uint64_t changes() const noexcept { return changes_; }

private:
    static int index(std::string_view key) noexcept
    {
        const auto params = gui::screens::meterParams();
        for (std::size_t i = 0; i < params.size(); ++i)
            if (params[i].key == key)
                return params[i].same.empty() ? static_cast<int>(i) : index(params[i].same);
        return -1;
    }
    AppContext& ctx_;
    std::vector<float> values_;
    std::uint64_t changes_ = 0;
};

struct MeterPart
{
    explicit MeterPart(AppContext& c) :
        ctx(c), values(c), momentary(kHistorySteps, View::kNone), shortTerm(kHistorySteps, View::kNone)
    {
        view.historyMomentary = momentary.data();
        view.historyShortTerm = shortTerm.data();
        view.historyCapacity = kHistorySteps;
        image.points = points.data();
        image.pointCapacity = static_cast<int>(kPoints);
        image.pointFull = StereoImage::kPointFull;
    }

    bool command(const gui::UiCommand& c)
    {
        if (c.id == "meter.keepAlive")
            aliveAt = now;
        else if (c.id == "meter.keepImage")
            aliveAt = imageAt = now;
        else if (c.id == "meter.reset")
            post(MasterMeterField::Reset, 1.0f);
        else if (c.id == "meter.pause")
            post(MasterMeterField::Pause, last.paused ? 0.0f : 1.0f);
        else
            return false;
        return true;
    }

    void frame(double nowMs)
    {
        now = nowMs;
        if (ctx.engine == nullptr)
            return;
        const bool open = nowMs - aliveAt < kAliveMs, picture = nowMs - imageAt < kAliveMs;
        if (open && (! running || picture != pictured || nowMs - postedAt >= kRepeatMs ||
                     values.changes() != postedChanges))
        {
            post(MasterMeterField::Active, 1.0f);
            post(MasterMeterField::HoldSeconds, gui::screens::meterHoldSeconds(values.get("meter.hold", 0)));
            post(MasterMeterField::PlayingOnly, values.get("meter.measure", 0) >= 0.5f ? 1.0f : 0.0f);
            const auto output = gui::screens::meterOutput(values.get("meter.output", 0));
            post(MasterMeterField::Source, static_cast<float>(meterSourceOf(output, ctx.settings)));
            const float source = values.get("meter.source", 0);
            post(MasterMeterField::ImageSource, static_cast<float>(gui::screens::meterSourceTap(source)));
            post(MasterMeterField::Image, picture ? 1.0f : 0.0f);
            postedAt = nowMs;
            postedChanges = values.changes();
            running = true;
            pictured = picture;
        }
        else if (! open && (running || (ctx.engine->shownFeed().meter.active && nowMs - postedAt >= kRepeatMs)))
        {
            post(MasterMeterField::Active, 0.0f); // again while the engine measures on: the stop was not taken
            postedAt = nowMs;
            running = false;
        }
        auto& engine = ctx.engine->engine();
        image.pointsPerSecond =
            static_cast<float>(engine.sampleRate() / static_cast<double>(StereoImage::kPointFrames));
        follow(engine.masterMeter().image().points(), picture);
        if (! open)
        {
            view.live = image.live = false;
            return;
        }
        const auto f = ctx.engine->feed();
        const auto& m = f.meter;
        follow(m);
        fill(m);
        fill(m, m.image);
        last = m;
    }

    // The stereo image's points as they arrive; those left from before the page opened are dropped.
    void follow(StereoImage::Points& queue, bool picture)
    {
        for (StereoImage::Point p; queue.pop(p);)
            if (picture && image.live)
                points[image.pointTotal++ % kPoints] = {p.l, p.r};
    }

    void post(MasterMeterField field, float v)
    {
        if (ctx.engine != nullptr)
            ctx.engine->bridge().control(engine::bridge::ControlId::MasterMeter, v, false, static_cast<int>(field));
    }

    // The engine's new steps into the history and the distribution (RESET clears both).
    void follow(const MasterMeterFeed& m)
    {
        if (m.resets != resets)
        {
            resets = m.resets;
            std::fill(momentary.begin(), momentary.end(), View::kNone);
            std::fill(shortTerm.begin(), shortTerm.end(), View::kNone);
            view.historyCount = view.historyHead = 0;
            view.historyTotal = 0;
            view.distribution = {};
            view.distributionMax = 0;
            steps = 0;
        }
        if (m.steps < steps) // a restarted engine
            steps = 0;
        // Only the last kRecent steps are in the feed; any older ones were missed (a stalled UI) and are skipped.
        constexpr auto recent = static_cast<std::uint32_t>(MasterMeterFeed::kRecent);
        const std::uint32_t from = std::max(steps, m.steps > recent ? m.steps - recent : 0u);
        for (std::uint32_t s = from; s < m.steps; ++s)
        {
            const auto at = static_cast<std::size_t>(s % recent);
            add(m.recentMomentary[at], m.recentShortTerm[at], (m.recentWhole >> at & 1u) != 0);
        }
        steps = m.steps;
    }

    // `whole`: st covers 3 s of the program. The distribution counts those, the same readings LOUDNESS RANGE is from.
    void add(float mom, float st, bool whole)
    {
        const auto i = static_cast<std::size_t>(view.historyHead);
        momentary[i] = mom;
        shortTerm[i] = st;
        view.historyHead = (view.historyHead + 1) % kHistorySteps;
        view.historyCount = std::min(view.historyCount + 1, kHistorySteps);
        ++view.historyTotal;
        if (whole && st > View::kDistributionLow && st < 0.0f)
        {
            const auto b = static_cast<std::size_t>(
                std::clamp(static_cast<int>(st - View::kDistributionLow), 0, View::kDistributionBins - 1));
            view.distributionMax = std::max(view.distributionMax, ++view.distribution[b]);
        }
    }

    void fill(const MasterMeterFeed& m)
    {
        view.live = m.active;
        view.accumulating = m.accumulating;
        view.paused = m.paused;
        for (int t = 0; t < View::kTaps; ++t)
        {
            auto& tap = view.taps[static_cast<std::size_t>(t)];
            for (int c = 0; c < 2; ++c)
            {
                // Held levels and program maxima often stay put for many frames. Reuse the exact conversion.
                if (m.peak[t][c] != last.peak[t][c])
                    tap.peakDb[c] = db(m.peak[t][c]);
                if (m.hold[t][c] != last.hold[t][c])
                    tap.holdDb[c] = db(m.hold[t][c]);
                if (m.rms[t][c] != last.rms[t][c])
                    tap.rmsDb[c] = db(m.rms[t][c]);
                if (m.max[t][c] != last.max[t][c])
                    tap.maxDb[c] = db(m.max[t][c]);
                tap.clip[c] = (m.clip >> (2 * t + c) & 1u) != 0;
            }
        }
        view.truePeakDb[0] = db(m.truePeak[0]);
        view.truePeakDb[1] = db(m.truePeak[1]);
        if (m.truePeakMax != last.truePeakMax)
            view.truePeakMaxDb = db(m.truePeakMax);
        view.overs = m.overs;
        view.correlation = m.correlation;
        view.correlationValid = m.correlationValid;
        const auto lufs = [](float v) noexcept { return v <= -70.0f ? View::kNone : v; };
        view.momentary = lufs(m.momentary);
        view.shortTerm = lufs(m.shortTerm);
        view.integrated = lufs(m.integrated);
        view.momentaryMax = lufs(m.momentaryMax);
        view.shortTermMax = lufs(m.shortTermMax);
        view.range = m.range;
        view.rangeValid = m.rangeValid;
        view.filter = static_cast<View::Filter>(m.filterPoint);
        view.filterTrack = m.filterTrack + 1;
        // What a stage does to the level: the RMS of both channels after it against before it.
        const auto both = [&m](int t) noexcept {
            const float l = m.rms[t][0], r = m.rms[t][1];
            return std::sqrt(0.5f * (l * l + r * r));
        };
        const float pre = both(0), post = both(1), out = both(2);
        constexpr float kAudible = 1e-4f; // −80 dBFS: quieter, a difference means nothing
        view.filterDeltaValid = view.filter == View::Filter::Master && pre > kAudible && post > 1e-6f;
        view.filterDeltaDb = view.filterDeltaValid ? 20.0f * std::log10(post / pre) : 0.0f;
        const auto source = static_cast<MeterSource>(m.source);
        const auto named = meterSignalOf(source);
        view.output = named.signal;
        view.outputTrack = named.track;
        view.outputPre = source == MeterSource::DriftNetPre;
        // Against the point of the master it comes from or goes to; the inputs meet it nowhere.
        const float beside = view.outputPre || view.output == MeterSignal::Track ? pre : post;
        view.outputDeltaValid = view.output != MeterSignal::ExtIn && beside > kAudible && out > 1e-6f;
        view.outputDeltaDb = view.outputDeltaValid ? 20.0f * std::log10(out / beside) : 0.0f;
        view.programSeconds = static_cast<double>(m.steps) * kStepSeconds;
        ++view.serial; // the level meters move every frame
    }

    void fill(const MasterMeterFeed& m, const StereoImageFeed& i)
    {
        image.live = m.active && i.active;
        image.accumulating = m.accumulating;
        image.paused = m.paused;
        image.output = view.output;
        image.outputTrack = view.outputTrack;
        image.tap = i.active ? i.tap : gui::screens::meterSourceTap(values.get("meter.source", 0));
        for (int s = 0; s < ImageView::kSignals; ++s)
        {
            image.correlation[s] = i.correlation[s];
            image.valid[s] = image.live && (i.valid >> s & 1u) != 0;
        }
        image.leftDb = db(i.left);
        image.rightDb = db(i.right);
        image.midDb = db(i.mid);
        image.sideDb = db(i.side);
        constexpr float kAudible = 1e-3f; // −60 dBFS: quieter, the next three mean nothing
        image.levelValid = image.live && std::max(i.left, i.right) > kAudible;
        image.width = engine::mix::stereoWidth(i.mid, i.side);
        image.balanceDb = std::clamp(image.rightDb - image.leftDb, -99.0f, 99.0f);
        image.monoDb = engine::mix::monoChangeDb(i.mid, i.side);
        image.programValid = i.programValid;
        image.correlationMin = i.correlationMin;
        image.widthMax = i.widthMax;
        image.monoWorstDb = i.monoWorstDb;
        image.programSeconds = view.programSeconds;
        ++image.serial;
    }

    AppContext& ctx;
    MeterValues values;
    View view;
    ImageView image;
    std::vector<ImageView::Point> points = std::vector<ImageView::Point>(kPoints);
    std::vector<float> momentary, shortTerm;
    MasterMeterFeed last {};
    std::uint32_t steps = 0, resets = 0;
    double now = 0, aliveAt = -1e18, imageAt = -1e18, postedAt = -1e18;
    std::uint64_t postedChanges = 0;
    bool running = false, pictured = false;
};
} // namespace

void registerMasterMeterViews(UiRouter& r, AppContext& context)
{
    auto part = std::make_shared<MeterPart>(context);
    r.addValues("meter.", &part->values);
    r.addCommand("meter.", [part](const gui::UiCommand& c) { return part->command(c); });
    r.addView(gui::screens::kMasterMeterView, [part] { return static_cast<const void*>(&part->view); });
    r.addView(gui::screens::kStereoImageView, [part] { return static_cast<const void*>(&part->image); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
}
} // namespace app::frame
