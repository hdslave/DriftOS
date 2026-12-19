// OSCILLOSCOPE (engine/mix/SignalScope.h, gui/screens/mixer/OscilloscopeScreen.cpp): the view "meter.scope".
//
//   meter.scope1, meter.scope2, meter.scopeChannel   the two inputs and what of them is shown (ScopeField); the page's
//                      other knobs are the page's own (gui/screens/mixer/MasterMeterParams.h)
//   meter.keepScope    (command) the page is open (it sends one every 250 ms): the engine hands its samples over while
//                      they keep coming and stops a second after the last
//   meter.holdScope    (command) the picture stands still / runs on
//
// The samples go into a ring of 1.5 s a trace, kept while the page is open. What the PHASE view reads is measured here,
// off the audio thread: the correlations by the engine's own stereo meter (mix::StereoImage, the first trace as left,
// the second as right), how far the second is behind, in time and as an angle, by dsp::RelationFinder four times a
// second.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "app/views/frame/MeterSources.h"
#include "dsp/BlockOps.h"
#include "dsp/SignalRelation.h"
#include "engine/Engine.h"
#include "engine/mix/SignalScope.h"
#include "gui/screens/mixer/ScopeView.h"

#include <algorithm>
#include <array>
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

constexpr double kAliveMs = 1000;  // the engine stops this long after the page's last keepalive
constexpr double kRepeatMs = 500;  // the engine's settings again this often while the page is open (a restart)
constexpr double kRelateMs = 250;  // how often the second trace is laid over the first
constexpr std::size_t kSamples = 65536; // a trace's ring, a power of two: 1.5 s, the longest TIME and more
static_assert(kSamples % ScopeChunk::kFrames == 0);

struct ScopePart
{
    ScopePart(AppContext& c, UiRouter& r) : ctx(c), router(r) {}

    struct Store // only while the page is open
    {
        std::array<std::vector<float>, View::kTraces> samples {std::vector<float>(kSamples),
                                                               std::vector<float>(kSamples)};
        std::array<std::vector<float>, View::kTraces> recent {
            std::vector<float>(dsp::RelationFinder::kSamples), std::vector<float>(dsp::RelationFinder::kSamples)};
        StereoImage image;
        dsp::RelationFinder relation;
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
        if (! running || ctx.engine->engine().sampleRate() != view.rate)
            start();
        // The inputs as the knobs have them; posted at once when one moved.
        using namespace gui::screens;
        const float second = value("meter.scope2");
        const std::array<float, 3> wanted {
            static_cast<float>(meterSourceOf(meterOutput(value("meter.scope1")), ctx.settings)),
            scopePaired(second) ? static_cast<float>(meterSourceOf(scopeSecond(second), ctx.settings)) : -1.0f,
            value("meter.scopeChannel")};
        if (wanted != posted || nowMs - postedAt >= kRepeatMs)
        {
            if (wanted != posted && posted[0] >= 0.0f)
                hold(false); // another signal is asked for: the old picture goes
            post(ScopeField::First, wanted[0]);
            post(ScopeField::Second, wanted[1]);
            post(ScopeField::Channel, wanted[2]);
            post(ScopeField::Active, 1.0f);
            posted = wanted;
            postedAt = nowMs;
        }
        const bool phase = scopeMode(value("meter.scopeView")) == ScopeMode::Phase;
        bool any = false;
        for (ScopeChunk c; chunks.pop(c);)
            if (! view.held)
            {
                take(c, phase);
                any = true;
            }
        if (phase && view.held && measuredTake != takeNumber)
            replay();
        if (! any)
            return;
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
        if (! running || on == view.held)
            return;
        view.held = on;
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
        store = std::make_unique<Store>();
        view.capacity = static_cast<int>(kSamples);
        view.rate = ctx.engine->engine().sampleRate();
        for (std::size_t t = 0; t < View::kTraces; ++t)
            view.traces[t].samples = store->samples[t].data();
        store->image.prepare(view.rate);
        store->image.setActive(true);
        store->relation.prepare();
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
            view.first = view.total;
            peaks = {};
            describe(c);
        }
        const auto at = static_cast<std::size_t>(view.total % kSamples);
        std::copy(c.a.begin(), c.a.end(), store->samples[0].data() + at);
        std::copy(c.b.begin(), c.b.end(), store->samples[1].data() + at);
        view.total += ScopeChunk::kFrames;
        const double seconds = ScopeChunk::kFrames / view.rate;
        peaks[0].step(dsp::peakAbs(c.a.data(), ScopeChunk::kFrames), seconds);
        peaks[1].step(dsp::peakAbs(c.b.data(), ScopeChunk::kFrames), seconds);
        if (! phase)
            return;
        if (measuredTake != takeNumber)
            measureAnew();
        compare(c.a.data(), c.b.data());
    }
    void measureAnew()
    {
        measuredTake = takeNumber;
        store->image.restart();
        view.offsetValid = view.phaseValid = false;
        relatedAt = now;
    }
    // A chunk of both into the stereo meter; its picture's points are not used here.
    void compare(const float* a, const float* b)
    {
        store->image.process(a, b, ScopeChunk::kFrames, false);
        for (StereoImage::Point p; store->image.points().pop(p);)
            ;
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
        store->image.publish(f);
        static_assert(std::tuple_size_v<decltype(view.correlation)> == StereoImageFeed::kSignals);
        for (std::size_t s = 0; s < StereoImageFeed::kSignals; ++s)
        {
            view.correlation[s] = f.correlation[s];
            view.correlated[s] = (f.valid >> s & 1u) != 0;
        }
        view.sumValid = view.correlated[0];
        view.sumDb = engine::mix::monoChangeDb(f.mid, f.side) + 3.0103f; // against the two levels added as powers
        constexpr auto n = static_cast<std::uint64_t>(dsp::RelationFinder::kSamples);
        if (now - relatedAt < kRelateMs || view.total - view.first < n)
            return;
        relatedAt = now;
        const auto from = static_cast<std::size_t>((view.total - n) % kSamples);
        for (std::size_t t = 0; t < View::kTraces; ++t)
        {
            const auto& ring = store->samples[t];
            const std::size_t run = std::min<std::size_t>(n, kSamples - from);
            std::copy_n(ring.data() + from, run, store->recent[t].data());
            std::copy_n(ring.data(), n - run, store->recent[t].data() + run);
        }
        using Recent = dsp::RelationFinder::Span;
        const auto r = store->relation.find(Recent(store->recent[0].data(), n), Recent(store->recent[1].data(), n),
                                            view.rate);
        view.offsetValid = r.offset.valid;
        view.inverted = r.offset.inverted;
        view.offsetMs = static_cast<float>(1000.0 * r.offset.samples / view.rate);
        view.phaseValid = r.phase.valid;
        view.phaseDegrees = r.phase.degrees;
        view.phaseHz = r.phase.hz;
    }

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
    r.addCommand("meter.keepScope", [part](const gui::UiCommand&) {
        part->aliveAt = part->now;
        return true;
    });
    r.addCommand("meter.holdScope", [part](const gui::UiCommand&) {
        part->hold(! part->view.held);
        return true;
    });
    r.addView(gui::screens::kScopeView, [part] { return static_cast<const void*>(&part->view); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
}
} // namespace app::frame
