// OSCILLOSCOPE (engine/mix/SignalScope.h, gui/screens/mixer/OscilloscopeScreen.cpp): the view "meter.scope".
//
//   meter.scope1, meter.scope2, meter.scopeChannel   the two inputs and what of them is shown (ScopeField); the page's
//                      other knobs are the page's own (gui/screens/mixer/MasterMeterParams.h)
//   meter.keepScope    (command) the page is open (it sends one every 250 ms): the engine hands its samples over while
//                      they keep coming and stops a second after the last. a = 1: from STEREO IMAGE, for its small
//                      picture of the page: always the wave, so PHASE is not measured, and never held
//   meter.keepAnalysis (command) TUNER or SPECTRUM is open. Take the same signal in stereo, leaving INPUT 2 alone.
//   meter.holdScope    (command) the picture stands still / runs on
//
// The scope keeps 1.5 s per trace. Analysis keeps one window and its displayed copy. PHASE is measured here,
// off the audio thread: the correlations by the engine's own stereo meter (mix::StereoImage, the first trace as left,
// the second as right), how far the second is behind, in time and as an angle, by dsp::RelationFinder four times a
// second, of which each frame does a part, so that none of them is late for it.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "app/views/frame/MeterSources.h"
#include "dsp/BlockOps.h"
#include "dsp/MeterAnalysis.h"
#include "dsp/SignalRelation.h"
#include "engine/Engine.h"
#include "engine/mix/SignalScope.h"
#include "gui/screens/mixer/AnalysisView.h"
#include "gui/screens/mixer/ScopeView.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

namespace app::frame
{
namespace
{
using engine::mix::ScopeChunk;
using engine::mix::ScopeField;
using engine::mix::StereoImage;
using engine::mix::StereoImageFeed;
using View = gui::screens::ScopeView;
using gui::screens::AnalysisView;

constexpr double kAliveMs = 1000;  // the engine stops this long after the page's last keepalive
constexpr double kRepeatMs = 500;  // the engine's settings again this often while the page is open (a restart)
constexpr double kAnalysisMs = 40; // at most 25 transforms per second
constexpr double kRelateMs = 250;  // how often the second trace is laid over the first
constexpr int kRelatePieces = 2;   // … and how many pieces of that a frame does: all of them in 15 frames at most
constexpr std::size_t kSamples = 65536; // a trace's ring, a power of two: 1.5 s, the longest TIME and more
static_assert(std::has_single_bit(kSamples) && std::has_single_bit(std::size_t {dsp::MeterAnalysis::kSize}));
static_assert(kSamples % ScopeChunk::kFrames == 0);
static_assert(dsp::MeterAnalysis::kSize % ScopeChunk::kFrames == 0);

struct ScopePart
{
    ScopePart(AppContext& c, UiRouter& r) : ctx(c), router(r) {}

    struct PhaseTools
    {
        explicit PhaseTools(double rate)
        {
            image.prepare(rate);
            image.setActive(true);
            relation.prepare();
        }
        StereoImage image;
        dsp::RelationFinder relation;
    };
    struct Store // only while the page is open
    {
        explicit Store(bool analyse, double rate)
        {
            for (auto& trace : samples)
                trace.resize(analyse ? dsp::MeterAnalysis::kSize : kSamples);
            for (auto& trace : recent)
                trace.resize(analyse ? dsp::MeterAnalysis::kSize : dsp::RelationFinder::kSamples);
            if (analyse)
                analyser = std::make_unique<dsp::MeterAnalysis>(rate);
        }
        std::array<std::vector<float>, View::kTraces> samples, recent;
        std::unique_ptr<PhaseTools> phase;
        std::unique_ptr<dsp::MeterAnalysis> analyser;
    };
    struct Peak // held a second after it was reached, then falling 20 dB a second (as MIXER's readouts)
    {
        float at = 0.0f;
        double age = 0.0;
        void step(float peak, double seconds) noexcept
        {
            if (peak >= at)
            {
                at = peak;
                age = 0.0;
                return;
            }
            age += seconds;
            if (age > 1.0)
                at = std::max(peak, at * static_cast<float>(std::pow(10.0, -seconds)));
        }
    };

    float value(std::string_view key) const { return router.values().get(key, 0); }
    void post(ScopeField field, float v)
    {
        ctx.engine->bridge().control(engine::bridge::ControlId::SignalScope, v, false, static_cast<int>(field));
    }

    void keep(bool analyse, bool plot = false)
    {
        aliveAt = now;
        if (analysing != analyse)
        {
            hold(false);
            analysing = analyse;
            clearAnalysis();
        }
        // A tab switch can happen during HOLD. Use the transform already on screen.
        if (plot && ! wantsPlot && analysis.ready)
        {
            buildPlot();
            ++analysis.serial;
        }
        wantsPlot = plot;
    }

    // STEREO IMAGE's small picture has nothing to let a HOLD go with. It measures no PHASE either, so the readings end
    // here: the page would open with these old ones.
    void preview(bool on)
    {
        if (on && ! previewing)
        {
            view.correlated = {};
            view.sumValid = view.offsetValid = view.phaseValid = false;
        }
        previewing = on;
        if (on)
            hold(false);
    }

    void frame(double nowMs)
    {
        now = nowMs;
        if (ctx.engine == nullptr)
            return;
        auto& chunks = ctx.engine->engine().signalScope().chunks();
        if (nowMs - aliveAt >= kAliveMs)
        {
            if (running)
            {
                post(ScopeField::Active, 0.0f);
                postedAt = nowMs;
                running = false;
                view = {};
                store.reset();
                clearAnalysis();
            }
            // What was on its way; still coming a while after: the stop was not taken, so it goes again.
            bool coming = false;
            for (ScopeChunk c; chunks.pop(c);)
                coming = true;
            if (coming && nowMs - postedAt >= kRepeatMs)
            {
                post(ScopeField::Active, 0.0f);
                postedAt = nowMs;
            }
            return;
        }
        // Another rate (the desktop's device changed): every time and frequency is of it, so it all starts again.
        if (! running || analysing != bool(store->analyser) || ctx.engine->engine().sampleRate() != view.rate)
            start();
        // The inputs as the knobs have them; posted at once when one moved.
        using namespace gui::screens;
        const float second = value("meter.scope2");
        const std::array<float, 3> wanted {
            static_cast<float>(meterSourceOf(meterOutput(value("meter.scope1")), ctx.settings)),
            ! analysing && scopePaired(second) ? static_cast<float>(meterSourceOf(scopeSecond(second), ctx.settings)) : -1.0f,
            analysing ? 0.0f : value("meter.scopeChannel")};
        if (wanted != posted || nowMs - postedAt >= kRepeatMs)
        {
            if (wanted != posted && posted[0] >= 0.0f)
            {
                hold(false);
                view.first = view.total;
                clearAnalysis();
            }
            post(ScopeField::First, wanted[0]);
            post(ScopeField::Second, wanted[1]);
            post(ScopeField::Channel, wanted[2]);
            post(ScopeField::Active, 1.0f);
            posted = wanted;
            postedAt = nowMs;
        }
        const bool phase = ! analysing && ! previewing && scopeMode(value("meter.scopeView")) == ScopeMode::Phase;
        bool any = false;
        for (ScopeChunk c; chunks.pop(c);)
            if (! view.held && (! analysing || (c.first == wanted[0] && c.second == ScopeChunk::kOff)))
            {
                take(c, phase);
                any = true;
            }
        if (analysing)
        {
            updateAnalysis(any);
            return;
        }
        if (phase && view.held && measuredTake != takeNumber)
            replay();
        if (! any)
        {
            if (phase && measuredTake == takeNumber && store->phase && store->phase->relation.working())
            {
                relate(); // held, or the stream pauses: what was begun is finished
                ++view.serial;
            }
            return;
        }
        view.live = true;
        for (std::size_t t = 0; t < peaks.size(); ++t)
            view.traces[t].peakDb = peaks[t].at > 1e-6f ? 20.0f * std::log10(peaks[t].at) : View::kNone;
        if (phase)
            measure();
        else
            measuredTake = 0;
        ++view.serial;
    }

    // HOLD on or off. Let go, what comes next is a take of its own: nothing joins it to what was held.
    void hold(bool on)
    {
        if (! running || on == view.held || (analysing && on && ! analysis.ready))
            return;
        view.held = on;
        if (analysing)
        {
            if (! on)
                clearAnalysis();
            analysis.held = on;
            ++analysis.serial;
        }
        if (! on)
        {
            view.first = view.total;
            peaks = {};
            measuredTake = 0;
        }
        ++view.serial;
    }

    void start()
    {
        view = {};
        clearAnalysis();
        view.rate = ctx.engine->engine().sampleRate();
        store = std::make_unique<Store>(analysing, view.rate);
        view.capacity = static_cast<int>(store->samples[0].size());
        for (std::size_t t = 0; t < View::kTraces; ++t)
            view.traces[t].samples = store->samples[t].data();
        takeNumber = measuredTake = 0;
        posted = {-1.0f, -1.0f, -1.0f};
        peaks = {};
        running = true;
    }

    void take(const ScopeChunk& c, bool phase)
    {
        if (c.take != takeNumber) // other inputs, or samples were lost: nothing of the old ones is in the new picture
        {
            takeNumber = c.take;
            if (analysing)
                clearAnalysis();
            view.first = view.total;
            peaks = {};
            describe(c);
        }
        const auto at = static_cast<std::size_t>(view.total) & (store->samples[0].size() - 1);
        std::copy(c.a.begin(), c.a.end(), store->samples[0].data() + at);
        std::copy(c.b.begin(), c.b.end(), store->samples[1].data() + at);
        view.total += ScopeChunk::kFrames;
        if (analysing)
            return;
        const double seconds = ScopeChunk::kFrames / view.rate;
        peaks[0].step(dsp::peakAbs(c.a.data(), ScopeChunk::kFrames), seconds);
        peaks[1].step(dsp::peakAbs(c.b.data(), ScopeChunk::kFrames), seconds);
        if (! phase)
            return;
        if (! store->phase || measuredTake != takeNumber)
            measureAnew();
        compare(c.a.data(), c.b.data());
    }
    void measureAnew()
    {
        measuredTake = takeNumber;
        if (! store->phase)
            store->phase = std::make_unique<PhaseTools>(view.rate);
        store->phase->image.restart();
        store->phase->relation.drop();
        view.offsetValid = view.phaseValid = false;
        relatedAt = now;
    }
    // A chunk of both into the stereo meter; its picture's points are not used here.
    void compare(const float* a, const float* b)
    {
        store->phase->image.process(a, b, ScopeChunk::kFrames, false, false);
    }
    // PHASE on a held picture: the last second of it.
    void replay()
    {
        measureAnew();
        constexpr auto chunk = static_cast<std::uint64_t>(ScopeChunk::kFrames);
        const std::uint64_t second = static_cast<std::uint64_t>(view.rate) / chunk * chunk;
        for (auto n = view.total - std::min(view.total - view.first, second); n < view.total; n += chunk)
            compare(store->samples[0].data() + n % kSamples, store->samples[1].data() + n % kSamples);
        relatedAt = -1e18;
        measure();
        while (store->phase->relation.working()) // nothing moves meanwhile
            relate();
        ++view.serial;
    }

    void describe(const ScopeChunk& c)
    {
        using engine::mix::MeterSource;
        using engine::mix::ScopeChannel;
        using Side = View::Side;
        view.paired = c.second != ScopeChunk::kOff;
        const Side side = c.channel == static_cast<int>(ScopeChannel::Left)    ? Side::Left
                          : c.channel == static_cast<int>(ScopeChannel::Right) ? Side::Right
                                                                              : Side::Sum;
        const auto name = [](View::Trace& t, int source, Side s)
        {
            const auto o = meterSignalOf(static_cast<MeterSource>(source));
            t.signal = o.signal;
            t.track = o.track;
            t.side = s;
        };
        name(view.traces[0], c.first, view.paired ? side : Side::Left);
        name(view.traces[1], view.paired ? c.second : c.first, view.paired ? side : Side::Right);
    }

    // PHASE: the pair's correlations, what they add up to, and how far the second is behind.
    void measure()
    {
        StereoImageFeed f;
        store->phase->image.publish(f);
        static_assert(std::tuple_size_v<decltype(view.correlation)> == StereoImageFeed::kSignals);
        for (std::size_t s = 0; s < StereoImageFeed::kSignals; ++s)
        {
            view.correlation[s] = f.correlation[s];
            view.correlated[s] = (f.valid >> s & 1u) != 0;
        }
        view.sumValid = view.correlated[0];
        view.sumDb = engine::mix::monoChangeDb(f.mid, f.side) + 3.0103f; // against the two levels added as powers
        constexpr auto n = static_cast<std::uint64_t>(dsp::RelationFinder::kSamples);
        auto& relation = store->phase->relation;
        if (relation.working())
            relate();
        else if (now - relatedAt >= kRelateMs && view.total - view.first >= n)
        {
            relatedAt = now;
            relation.begin(recent<n>(0), recent<n>(1), view.rate);
            if (! relation.working()) // one of them is silent
                related();
        }
    }
    void relate()
    {
        auto& relation = store->phase->relation;
        for (int i = 0; i < kRelatePieces && relation.working(); ++i)
            relation.work();
        if (! relation.working())
            related();
    }
    void related()
    {
        const auto& r = store->phase->relation.result();
        view.offsetValid = r.offset.valid;
        view.inverted = r.offset.inverted;
        view.offsetMs = static_cast<float>(1000.0 * r.offset.samples / view.rate);
        view.phaseValid = r.phase.valid;
        view.phaseDegrees = r.phase.degrees;
        view.phaseHz = r.phase.hz;
    }

    template <std::size_t N> std::span<const float, N> recent(std::size_t trace)
    {
        const auto& ring = store->samples[trace];
        auto& contiguous = store->recent[trace];
        // Keep the displayed pair intact between transforms. Switching CHANNEL during HOLD must
        // use that pair even if newer samples arrived in the ring before the touch.
        if (analysing && view.held)
            return std::span<const float, N>(contiguous.data(), N);
        const auto from = static_cast<std::size_t>(view.total - N) & (ring.size() - 1);
        if (! analysing && from + N <= ring.size())
            return std::span<const float, N>(ring.data() + from, N);
        const std::size_t run = std::min(N, ring.size() - from);
        std::copy_n(ring.data() + from, run, contiguous.data());
        std::copy_n(ring.data(), N - run, contiguous.data() + run);
        return std::span<const float, N>(contiguous.data(), N);
    }

    void clearAnalysis()
    {
        analysis.ready = false;
        analysis.held = view.held;
        analysis.pitchHz = analysis.peakHz = 0;
        analysis.peakDb = AnalysisView::kFloor;
        analysis.spectrum.fill(AnalysisView::kFloor);
        ++analysis.take;
        ++analysis.serial;
        analysedAt = -1e18;
    }

    void buildPlot()
    {
        store->analyser->spectrum(analysis.spectrum, AnalysisView::kLowHz, AnalysisView::kHighHz);
    }

    void updateAnalysis(bool any)
    {
        using Meter = dsp::MeterAnalysis;
        if (any)
            receivedAt = now;
        if (! view.held && ! any && now - receivedAt > 250 && view.total != view.first)
        {
            view.first = view.total; // the stream stopped
            clearAnalysis();
        }
        const int side = static_cast<int>(value("meter.analysisChannel"));
        if (side != analysedSide)
        {
            clearAnalysis();
            analysedSide = side;
        }
        if (view.total - view.first < Meter::kSize || now - analysedAt < kAnalysisMs || (! any && analysis.ready))
            return;
        const auto left = recent<Meter::kSize>(0), right = recent<Meter::kSize>(1);
        const auto r = store->analyser->measure(side == 2 ? right : left, side == 1 ? left : right);
        if (wantsPlot)
            buildPlot();
        analysis.pitchHz = r.pitchHz;
        analysis.peakHz = r.peakHz;
        analysis.peakDb = r.peakDb;
        if (! view.held)
            analysis.seconds = static_cast<double>(view.total - Meter::kSize / 2) / view.rate;
        analysis.phase = r.phase;
        analysis.right = r.right;
        analysis.ready = true;
        ++analysis.serial;
        analysedAt = now;
    }

    AnalysisView analysis;
    int analysedSide = 0;
    double analysedAt = -1e18, receivedAt = -1e18;
    bool analysing = false, wantsPlot = false, previewing = false;
    AppContext& ctx;
    UiRouter& router;
    View view;
    std::unique_ptr<Store> store;
    std::array<Peak, View::kTraces> peaks {};
    std::array<float, 3> posted {-1.0f, -1.0f, -1.0f};
    std::uint32_t takeNumber = 0, measuredTake = 0;
    double now = 0, aliveAt = -1e18, postedAt = -1e18, relatedAt = -1e18;
    bool running = false;
};
} // namespace

void registerScopeViews(UiRouter& r, AppContext& context)
{
    auto part = std::make_shared<ScopePart>(context, r);
    r.addCommand("meter.keepScope", [part](const gui::UiCommand& c) {
        part->keep(false);
        part->preview(c.a != 0);
        return true;
    });
    r.addCommand("meter.keepAnalysis", [part](const gui::UiCommand& c) {
        part->keep(true, c.a != 0);
        return true;
    });
    r.addCommand("meter.holdScope", [part](const gui::UiCommand&) {
        part->hold(! part->view.held);
        return true;
    });
    r.addView(gui::screens::kAnalysisView, [part] { return static_cast<const void*>(&part->analysis); });
    r.addView(gui::screens::kScopeView, [part] { return static_cast<const void*>(&part->view); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
}
} // namespace app::frame
