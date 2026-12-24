// MASTER METER in the Frame area (app/views/frame/MasterMeterViews.cpp): the meter.* knobs kept as preferences, and
// what reaches the engine: it measures while the page's keepalives come, and MEASURE PLAYING holds the program values
// while the sequencer is stopped.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/mix/SignalScope.h"
#include "gui/screens/mixer/AnalysisView.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/screens/mixer/ScopeView.h"
#include "gui/screens/mixer/StereoImageView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::string text(app::UiRouter& r, std::string_view key)
{
    char buf[32];
    const auto* s = r.values().spec(key);
    REQUIRE(s != nullptr);
    REQUIRE(s->format != nullptr);
    const int n = s->format(nullptr, r.values().get(key, 0), buf, sizeof buf);
    return std::string(buf, static_cast<std::size_t>(n));
}

struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;
    bool picture = false; // the page open is STEREO IMAGE
    float level = 0.0f; // a square wave straight into the meter after every engine block, the right channel
    float right = 1.0f; // so many times it

    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        context.settings = &settings;
        app::registerFrameArea(router, context);
    }
    // `frames` UI frames of 16 ms, each after the engine blocks that time holds; `open`: the page sends its keepalive.
    void run(int frames, bool open)
    {
        for (int f = 0; f < frames; ++f)
        {
            for (int k = 0; k < 11; ++k)
            {
                engine::AudioIO io;
                io.in = in.data();
                io.numIn = engine::Engine::kInputs;
                io.out = out.data();
                io.numOut = engine::Engine::kOutputs;
                io.frames = engine::kBlockFrames;
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
                if (level > 0.0f)
                {
                    std::array<float, engine::kBlockFrames> x {}, y {};
                    for (std::size_t i = 0; i < x.size(); ++i)
                    {
                        x[i] = i / 16 % 2 == 0 ? level : -level;
                        y[i] = right * x[i];
                    }
                    host.engine().masterMeter().output(x.data(), y.data(), engine::kBlockFrames, true);
                }
            }
            if (open)
                router.command({picture ? "meter.keepImage" : "meter.keepAlive", 0, 0, 0});
            host.collect();
            bus.flush();
            router.frame(now += 16);
        }
    }
    const gui::screens::StereoImageView& image()
    {
        const auto* v = static_cast<const gui::screens::StereoImageView*>(router.view(gui::screens::kStereoImageView));
        REQUIRE(v != nullptr);
        return *v;
    }
    const gui::screens::MasterMeterView& view()
    {
        const auto* v = static_cast<const gui::screens::MasterMeterView*>(router.view(gui::screens::kMasterMeterView));
        REQUIRE(v != nullptr);
        return *v;
    }
};
} // namespace

TEST_CASE("MASTER METER views: the knobs, their defaults and the settings file", "[meter]")
{
    Rig r;
    auto& v = r.router.values();
    CHECK(text(r.router, "meter.target") == "\xE2\x88\x92" "14 LUFS");
    CHECK(text(r.router, "meter.ceiling") == "\xE2\x88\x92" "1.0 dBTP");
    CHECK(text(r.router, "meter.time") == "1 MIN");
    CHECK(text(r.router, "meter.range") == "60 dB");
    CHECK(text(r.router, "meter.hold") == "2 S");
    CHECK(text(r.router, "meter.measure") == "ALWAYS");
    CHECK(text(r.router, "meter.fieldView") == "FIELD");
    v.set("meter.target", 0, -23.0f);
    v.set("meter.ceiling", 0, -20.0f);
    v.set("meter.hold", 0, 4.0f);
    v.set("meter.fieldView", 0, 1.0f);
    v.set("meter.target", 0, -99.0f); // past the end: the knob's minimum
    CHECK(text(r.router, "meter.target") == "\xE2\x88\x92" "30 LUFS");
    CHECK(text(r.router, "meter.ceiling") == "\xE2\x88\x92" "2.0 dBTP");
    CHECK(text(r.router, "meter.hold") == "HOLD");
    CHECK(r.settings.text("meter.target") == "-30");
    CHECK(r.settings.text("meter.ceiling") == "-20");
    CHECK(r.settings.text("meter.hold") == "4");
    CHECK(r.settings.text("meter.fieldView") == "1");

    // A new start reads them back.
    app::SettingsValues kept;
    kept.setText("meter.target", "-23");
    kept.setText("meter.range", "2");
    kept.setText("meter.fieldView", "1");
    kept.setText("meter.time", "junk"); // unreadable: the default
    kept.setText("meter.analysisChannel", "nan");
    kept.setText("meter.reference", "432Hz");
    kept.setText("meter.lock", "1.7");
    edit::CommandBus bus;
    app::AppContext context;
    context.bus = &bus;
    context.settings = &kept;
    app::UiRouter again;
    app::registerFrameArea(again, context);
    CHECK(text(again, "meter.target") == "\xE2\x88\x92" "23 LUFS");
    CHECK(text(again, "meter.range") == "36 dB");
    CHECK(text(again, "meter.fieldView") == "GONIOMETER");
    CHECK(text(again, "meter.time") == "1 MIN");
    CHECK(again.values().get("meter.analysisChannel", 0) == 0);
    CHECK(again.values().get("meter.reference", 0) == 440);
    CHECK(again.values().get("meter.lock", 0) == 2);
    again.values().set("meter.cursor", 0, std::numeric_limits<float>::quiet_NaN());
    CHECK(again.values().get("meter.cursor", 0) == 0);
}

TEST_CASE("MASTER METER views: the engine measures while the page is open; MEASURE PLAYING holds while stopped",
          "[meter]")
{
    Rig r;
    r.run(4, false);
    CHECK_FALSE(r.host.engine().masterMeter().active()); // closed: nothing measured
    CHECK_FALSE(r.view().live);

    r.run(8, true);
    CHECK(r.host.engine().masterMeter().active());
    CHECK(r.view().live);
    CHECK(r.view().accumulating); // ALWAYS: stopped counts
    CHECK(r.view().historyTotal > 0); // the graph scrolls by it: one a 100 ms step
    CHECK(std::lround(r.view().programSeconds * 10) == static_cast<long>(r.view().historyTotal));

    r.router.values().set("meter.measure", 0, 1.0f); // PLAYING
    r.run(4, true);
    CHECK(r.view().live);
    CHECK_FALSE(r.view().accumulating); // the sequencer is stopped

    r.router.values().set("meter.measure", 0, 0.0f);
    r.run(4, true);
    CHECK(r.view().accumulating);

    r.run(80, false); // closed for 1.3 s: the engine stops
    CHECK_FALSE(r.host.engine().masterMeter().active());
    CHECK_FALSE(r.view().live);
}

TEST_CASE("MASTER METER views: cached levels follow the feed through holds, silence and reset", "[meter]")
{
    using View = gui::screens::MasterMeterView;
    Rig r;
    r.right = 0.25f;
    const auto check = [&r](float level) {
        r.level = level;
        r.run(5, true);
        const auto& v = r.view();
        const auto m = r.host.feed().meter;
        const auto db = [](float x) { return x > 1e-6f ? 20.0f * std::log10(x) : View::kNone; };
        for (std::size_t t = 0; t < v.taps.size(); ++t)
            for (int c = 0; c < 2; ++c)
            {
                CHECK(v.taps[t].peakDb[c] == db(m.peak[t][c]));
                CHECK(v.taps[t].holdDb[c] == db(m.hold[t][c]));
                CHECK(v.taps[t].rmsDb[c] == db(m.rms[t][c]));
                CHECK(v.taps[t].maxDb[c] == db(m.max[t][c]));
            }
        CHECK(v.truePeakMaxDb == db(m.truePeakMax));
    };
    check(0.0f);
    check(0.5f);
    REQUIRE(r.view().truePeakMaxDb > View::kNone);
    check(0.5f);
    check(0.1f);
    check(0.0f);
    r.router.command({"meter.reset", 0, 0, 0});
    check(0.0f);
    CHECK(r.view().truePeakMaxDb == View::kNone);
    check(0.25f);
}

TEST_CASE("MASTER METER views: the distribution counts SHORT TERM once it covers 3 s", "[meter]")
{
    Rig r;
    r.level = 0.1f;
    const auto counted = [&r]
    {
        std::uint32_t n = 0;
        for (const auto b : r.view().distribution)
            n += b;
        return n;
    };
    while (r.view().historyTotal < 25)
        r.run(1, true);
    CHECK(r.view().shortTerm > -60.0f); // it reads, over what there is
    CHECK(counted() == 0);
    while (r.view().historyTotal < 45)
        r.run(1, true);
    CHECK(counted() == r.view().historyTotal - 29);
    r.router.command({"meter.reset", 0, 0, 0});
    r.run(4, true);
    CHECK(r.view().historyTotal < 10);
    CHECK(counted() == 0);
    CHECK(r.view().distributionMax == 0);
}

TEST_CASE("MASTER METER views: the stereo image is measured while its page is open", "[meter]")
{
    Rig r;
    r.level = 0.5f;
    r.right = -0.5f;
    r.run(20, true); // MASTER METER
    CHECK(r.view().live);
    CHECK_FALSE(r.image().live);
    CHECK_FALSE(r.host.engine().masterMeter().image().active());
    CHECK(r.image().pointTotal == 0);

    r.picture = true;
    r.run(60, true);
    const auto& v = r.image();
    CHECK(r.view().live); // the loudness goes on behind it
    CHECK(v.live);
    CHECK(v.tap == 2); // OUTPUT
    REQUIRE(v.valid[0]);
    CHECK(v.correlation[0] < -0.99f);
    CHECK(v.balanceDb == Catch::Approx(-6.02).margin(0.05)); // RIGHT under LEFT
    CHECK(v.width == Catch::Approx(150.0).margin(1.0));      // MID 1, SIDE 3
    CHECK(v.monoDb == Catch::Approx(-10.0).margin(0.1));     // a tenth of the energy
    CHECK(v.programSeconds == r.view().programSeconds);
    // The points: those of every engine block (silence) and of the wave after it, a frame in four.
    CHECK(v.pointsPerSecond == 11025.0f);
    CHECK(v.pointTotal > 10000);
    bool wave = false;
    for (int i = 0; i < v.pointCapacity; ++i)
    {
        const auto p = v.points[i];
        wave = wave || p.l != 0;
        CHECK(std::abs(p.r + p.l / 2) <= 1);
    }
    CHECK(wave);

    r.router.values().set("meter.source", 0, 2.0f); // PRE FILTER: the engine's own silence
    r.run(60, true);
    CHECK(r.image().tap == 0);
    CHECK(r.host.engine().masterMeter().image().tap() == 0);
    CHECK_FALSE(r.image().valid[0]);

    r.picture = false;
    r.run(80, true); // back on MASTER METER for 1.3 s
    CHECK(r.view().live);
    CHECK_FALSE(r.image().live);
    CHECK_FALSE(r.host.engine().masterMeter().image().active());
    const auto kept = r.image().pointTotal;
    r.run(10, true);
    CHECK(r.image().pointTotal == kept);
}

TEST_CASE("MASTER METER views: METER picks the signal, starts over with it and is not kept", "[meter]")
{
    using gui::screens::MeterSignal;
    using engine::mix::MeterSource;
    Rig r;
    auto& values = r.router.values();
    CHECK(text(r.router, "meter.output") == "MAIN OUT");
    r.run(60, true);
    CHECK(r.view().output == MeterSignal::MainOut);
    const auto steps = r.view().historyTotal;
    CHECK(steps > 5);
    const struct
    {
        float index;
        std::string name;
        MeterSignal signal;
        int track;
        int source;
    } picks[] = {{1, "DRIFTNET", MeterSignal::DriftNet, 0, static_cast<int>(MeterSource::DriftNetPost)},
                 {2, "TRACK 1", MeterSignal::Track, 1, static_cast<int>(MeterSource::Track1)},
                 {17, "TRACK 16", MeterSignal::Track, 16, static_cast<int>(MeterSource::Track1) + 15},
                 {18, "EXT IN 1-2", MeterSignal::ExtIn, 0, static_cast<int>(MeterSource::ExtIn)}};
    for (const auto& pick : picks)
    {
        CAPTURE(pick.name);
        values.set("meter.output", 0, pick.index);
        CHECK(text(r.router, "meter.output") == pick.name);
        r.run(4, true);
        CHECK(static_cast<int>(r.host.engine().masterMeter().source()) == pick.source);
        CHECK(r.view().output == pick.signal);
        CHECK(r.view().outputTrack == pick.track);
        CHECK_FALSE(r.view().outputPre);
        CHECK(r.view().historyTotal < steps); // another signal's history
        CHECK(r.image().output == pick.signal); // STEREO IMAGE's SOURCE at OUTPUT is the same signal
        CHECK(r.image().outputTrack == pick.track);
        r.run(20, true);
    }
    values.set("meter.output", 0, 99.0f); // past the end
    CHECK(text(r.router, "meter.output") == "EXT IN 1-2");
    CHECK(r.settings.text("meter.output").empty()); // a start measures MAIN OUT
}

namespace
{
// OSCILLOSCOPE's page open, with signals of the test's own in place of the engine's.
struct ScopeRig : Rig
{
    std::function<float(double)> a = [](double n) { return static_cast<float>(0.5 * std::sin(0.03 * n)); };
    std::function<float(double)> b = a;
    double at = 0.0;
    bool analysing = false, plot = false;
    bool preview = false; // STEREO IMAGE is open, not the page itself
    bool flowing = true;  // the engine hands samples over

    void play(int frames, bool open = true)
    {
        for (int f = 0; f < frames; ++f)
        {
            if (open)
                router.command({analysing ? "meter.keepAnalysis" : "meter.keepScope", analysing ? plot : preview});
            {
                engine::AudioIO io; // a block of the engine's own, for its messages; its silence is dropped
                io.in = in.data();
                io.numIn = engine::Engine::kInputs;
                io.out = out.data();
                io.numOut = engine::Engine::kOutputs;
                io.frames = engine::kBlockFrames;
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
            auto& scope = host.engine().signalScope();
            for (engine::mix::ScopeChunk c; scope.chunks().pop(c);)
                ;
            for (int k = 0; k < 11 && flowing && scope.active(); ++k)
            {
                std::array<float, engine::kBlockFrames> x {}, y {};
                for (std::size_t i = 0; i < x.size(); ++i, ++at)
                {
                    x[i] = a(at);
                    y[i] = b(at);
                }
                scope.process({x.data(), scope.paired() ? x.data() : y.data()}, {y.data(), y.data()});
            }
            host.collect();
            bus.flush();
            router.frame(now += 16);
        }
    }
    const gui::screens::ScopeView& scope()
    {
        const auto* v = static_cast<const gui::screens::ScopeView*>(router.view(gui::screens::kScopeView));
        REQUIRE(v != nullptr);
        return *v;
    }
    float sample(int trace, std::uint64_t n)
    {
        const auto& v = scope();
        return v.traces[static_cast<std::size_t>(trace)].samples[n % static_cast<std::uint64_t>(v.capacity)];
    }
};
} // namespace

TEST_CASE("OSCILLOSCOPE views: INPUT 1 is METER's own choice, INPUT 2 its own; the others are kept", "[meter][scope]")
{
    Rig r;
    auto& v = r.router.values();
    CHECK(text(r.router, "meter.scope1") == "MAIN OUT");
    CHECK(text(r.router, "meter.scope2") == "OFF");
    CHECK(text(r.router, "meter.scopeView") == "WAVE");
    CHECK(text(r.router, "meter.scopeTime") == "20 MS");
    CHECK(text(r.router, "meter.scopeTrail") == "80 MS");
    v.set("meter.scopeTrail", 0, 0);
    CHECK(text(r.router, "meter.scopeTrail") == "1 FRAME");
    CHECK(r.settings.text("meter.scopeTrail") == "0");
    v.set("meter.scopeTrail", 0, 1);
    CHECK(text(r.router, "meter.scopeTrail") == "20 MS");
    CHECK(r.settings.text("meter.scopeTrail") == "1");
    CHECK(v.reset("meter.scopeTrail", 0));
    CHECK(text(r.router, "meter.scopeTrail") == "80 MS");
    CHECK(text(r.router, "meter.trail") == "0.5 S"); // STEREO IMAGE has its own persistence
    v.set("meter.scopeView", 0, 3);
    CHECK(text(r.router, "meter.scopeView") == "XY");
    CHECK(text(r.router, "meter.scopeFlipX") == "OFF");
    CHECK(text(r.router, "meter.scopeFlipY") == "OFF");
    v.set("meter.scopeFlipY", 0, 1);
    CHECK(text(r.router, "meter.scopeFlipY") == "ON");
    CHECK(text(r.router, "meter.scopeFlipX") == "OFF");
    CHECK(r.settings.text("meter.scopeFlipY") == "1");
    v.set("meter.scopeFlipX", 0, 1);
    CHECK(r.settings.text("meter.scopeFlipX") == "1");
    CHECK(v.reset("meter.scopeFlipY", 0));
    CHECK(text(r.router, "meter.scopeFlipY") == "OFF");
    CHECK(text(r.router, "meter.scopeFlipX") == "ON");
    CHECK(text(r.router, "meter.scopeGain") == "AUTO");
    CHECK(text(r.router, "meter.scopeTrigger") == "INPUT 1");
    CHECK(text(r.router, "meter.scopeChannel") == "L + R");
    v.set("meter.output", 0, 4.0f);
    CHECK(text(r.router, "meter.scope1") == "TRACK 3");
    v.set("meter.scope1", 0, 18.0f);
    CHECK(text(r.router, "meter.output") == "EXT IN 1-2");
    for (const auto& [value, name] : {std::pair {1.0f, "MAIN OUT"}, {2.0f, "DRIFTNET"}, {3.0f, "TRACK 1"},
                                      {18.0f, "TRACK 16"}, {19.0f, "EXT IN 1-2"}, {99.0f, "EXT IN 1-2"}})
    {
        v.set("meter.scope2", 0, value);
        CHECK(text(r.router, "meter.scope2") == name);
    }
    v.set("meter.scopeView", 0, 2.0f);
    v.set("meter.scopeTime", 0, 99.0f);
    CHECK(text(r.router, "meter.scopeTime") == "1 S");
    CHECK(r.settings.text("meter.scopeView") == "2");
    CHECK(r.settings.text("meter.scopeTime") == "7");
    CHECK(r.settings.text("meter.scope1").empty()); // a session's, as METER
    CHECK(r.settings.text("meter.scope2").empty());
}

TEST_CASE("OSCILLOSCOPE views: every sample once and in order, while the page is open", "[meter][scope]")
{
    ScopeRig r;
    r.a = [](double n) { return static_cast<float>(std::fmod(n, 4096.0) / 8192.0); };
    r.b = [](double n) { return static_cast<float>(-std::fmod(n, 4096.0) / 8192.0); };
    r.play(5, false);
    CHECK_FALSE(r.host.engine().signalScope().active());
    CHECK(r.scope().traces[0].samples == nullptr); // no memory while it is closed
    r.play(150);
    const auto& v = r.scope();
    REQUIRE(v.live);
    CHECK_FALSE(v.paired);
    CHECK(v.total - v.first > 64000);
    bool whole = true;
    for (auto n = v.total - 60000; n < v.total; ++n)
    {
        const float step = r.sample(0, n) - r.sample(0, n - 1);
        whole = whole && (std::abs(step - 1.0f / 8192.0f) < 1e-6f || std::abs(step + 4095.0f / 8192.0f) < 1e-6f) &&
                r.sample(1, n) == -r.sample(0, n);
    }
    CHECK(whole);
    CHECK(v.traces[0].peakDb == Catch::Approx(-6.02).margin(0.02));
    // Held: the samples stand, and run on afterwards.
    r.router.command({"meter.holdScope", 0, 0, 0});
    const auto total = v.total;
    r.play(10);
    CHECK(v.held);
    CHECK(v.total == total);
    r.router.command({"meter.holdScope", 0, 0, 0});
    r.play(10);
    CHECK_FALSE(v.held);
    CHECK(v.total > total);
    CHECK(v.first == total); // let go, it starts anew: nothing joins what comes to what was held
    // Another input while held lets it run: the picture asked for is another.
    r.router.command({"meter.holdScope", 0, 0, 0});
    r.play(2);
    REQUIRE(v.held);
    r.router.values().set("meter.scope2", 0, 5.0f); // TRACK 3
    r.play(4);
    CHECK_FALSE(v.held);
    CHECK(v.paired);
    CHECK(v.traces[1].signal == gui::screens::MeterSignal::Track);
    CHECK(v.traces[1].track == 3);
    CHECK(v.first > total); // nothing of the input before
    // Closed: the engine stops and the memory goes.
    r.play(80, false);
    CHECK_FALSE(r.host.engine().signalScope().active());
    CHECK(r.scope().traces[0].samples == nullptr);
}

TEST_CASE("OSCILLOSCOPE views: PHASE measures the pair, a held picture too", "[meter][scope]")
{
    const auto chord = [](double n)
    {
        double x = 0.0;
        for (const double hz : {61.0, 147.3, 338.1, 911.7, 1733.9})
            x += 0.12 * std::sin(6.283185307179586 * hz * n / 44100.0 + hz);
        return static_cast<float>(x);
    };
    ScopeRig r;
    auto& values = r.router.values();
    values.set("meter.scope2", 0, 1.0f);
    r.a = chord;
    r.b = [&](double n) { return chord(n - 60.0); };
    r.play(60);
    const auto& v = r.scope();
    CHECK_FALSE(v.correlated[0]); // not measured unless it is looked at
    values.set("meter.scopeView", 0, 2.0f);
    r.play(150);
    REQUIRE(v.offsetValid);
    CHECK_FALSE(v.inverted);
    CHECK(v.offsetMs == Catch::Approx(1000.0 * 60.0 / 44100.0).margin(0.005));
    REQUIRE(v.phaseValid);
    CHECK(v.phaseHz > 20.0f);
    const double turn = 360.0 * static_cast<double>(v.phaseHz) * 60.0 / 44100.0; // 60 samples at that frequency
    CHECK(v.phaseDegrees == Catch::Approx(std::remainder(turn, 360.0)).margin(3.0));
    // The same signal twice: in step, and twice as high: +3 dB over the two powers.
    r.b = chord;
    r.play(150);
    CHECK(v.correlation[0] > 0.99f);
    REQUIRE(v.sumValid);
    CHECK(v.sumDb == Catch::Approx(3.01).margin(0.05));
    CHECK(v.offsetMs == Catch::Approx(0.0).margin(0.005));
    r.b = [&](double n) { return -chord(n); };
    r.play(150);
    CHECK(v.correlation[0] < -0.99f);
    CHECK(v.sumDb < -20.0f);
    CHECK(v.inverted);
    // Held in WAVE, then PHASE: what is held is measured.
    values.set("meter.scopeView", 0, 0.0f);
    r.b = [&](double n) { return chord(n - 100.0); };
    r.play(150);
    r.router.command({"meter.holdScope", 0, 0, 0});
    r.play(2);
    values.set("meter.scopeView", 0, 2.0f);
    r.play(2);
    REQUIRE(v.held);
    REQUIRE(v.offsetValid);
    CHECK(v.offsetMs == Catch::Approx(1000.0 * 100.0 / 44100.0).margin(0.005));
    CHECK(v.correlated[0]);
}

TEST_CASE("OSCILLOSCOPE views: PHASE's measuring takes some frames, and ends right whatever comes in between",
          "[meter][scope]")
{
    const auto chord = [](double n)
    {
        double x = 0.0;
        for (const double hz : {61.0, 147.3, 338.1, 911.7, 1733.9})
            x += 0.12 * std::sin(6.283185307179586 * hz * n / 44100.0 + hz);
        return static_cast<float>(x);
    };
    const auto late = [](double samples) { return Catch::Approx(1000.0 * samples / 44100.0).margin(0.005); };
    const auto open = [&](ScopeRig& r) -> const gui::screens::ScopeView&
    {
        r.router.values().set("meter.scope2", 0, 1.0f);
        r.router.values().set("meter.scopeView", 0, 2.0f);
        r.a = chord;
        r.b = [&](double n) { return chord(n - 60.0); };
        const auto& v = r.scope();
        while (v.total - v.first < 12288)
            r.play(1);
        return v;
    };
    // It begins in the frame that has samples enough (sooner, there would be older ones among them) and has 19 pieces
    // for this pair, two a frame.
    constexpr int frames = 10;
    {
        ScopeRig r;
        const auto& v = open(r);
        r.play(frames - 1);
        CHECK_FALSE(v.offsetValid);
        r.play(1);
        CHECK(v.offsetMs == late(60.0));
        CHECK(v.offsetValid);
        CHECK(v.phaseValid);
        // Again every 250 ms, not as soon as it is done: every 16 of these frames.
        r.b = [&](double n) { return chord(n - 60.0 - 0.0001 * n); };
        int readings = 0;
        for (int f = 0; f < 160; ++f)
        {
            const float last = v.offsetMs;
            r.play(1);
            readings += v.offsetMs != last ? 1 : 0;
        }
        CHECK(readings >= 9);
        CHECK(readings <= 11);
        // One of the two falls silent: there is nothing to compare.
        r.b = [](double) { return 0.0f; };
        r.play(60);
        CHECK_FALSE(v.offsetValid);
        CHECK_FALSE(v.phaseValid);
    }
    // The samples stop in the middle of it, or HOLD does: it is finished, of what was heard until then.
    for (int into = 0; into <= frames; into += 2)
    {
        CAPTURE(into);
        ScopeRig r;
        const auto& v = open(r);
        r.play(into);
        r.flowing = false;
        r.play(frames);
        CHECK(v.offsetValid);
        CHECK(v.offsetMs == late(60.0));
    }
    for (int into = 0; into <= frames; into += 2)
    {
        CAPTURE(into);
        ScopeRig r;
        auto& values = r.router.values();
        const auto& v = open(r);
        r.play(into);
        r.router.command({"meter.holdScope", 0, 0, 0});
        REQUIRE(v.held);
        CHECK(v.offsetValid == (into == frames));
        for (int f = 0; f < frames; ++f)
        {
            const bool had = v.offsetValid;
            const auto drawn = v.serial;
            r.play(1);
            CHECK((v.serial != drawn || v.offsetValid == had)); // a reading that comes is drawn
        }
        CHECK(v.offsetValid);
        CHECK(v.offsetMs == late(60.0));
        const auto still = v.serial;
        r.play(20);
        CHECK(v.serial == still); // and then nothing more is drawn
        // Let go with other signals, and an input changed in the middle of the next: only the new pair's comes.
        r.router.command({"meter.holdScope", 0, 0, 0});
        r.b = [&](double n) { return chord(n - 100.0); };
        r.play(1);
        CHECK_FALSE(v.offsetValid);
        for (int f = 0; f < 60; ++f)
        {
            r.play(1);
            if (v.offsetValid)
                REQUIRE(v.offsetMs == late(100.0));
        }
        CHECK(v.offsetValid);
        r.play(into);
        values.set("meter.scope2", 0, 5.0f);
        r.b = [&](double n) { return chord(n - 30.0); };
        r.play(4);
        CHECK_FALSE(v.offsetValid);
        for (int f = 0; f < 60; ++f)
        {
            r.play(1);
            if (v.offsetValid)
                REQUIRE(v.offsetMs == late(30.0));
        }
        CHECK(v.offsetValid);
    }
}

TEST_CASE("OSCILLOSCOPE views: STEREO IMAGE's small picture gets the samples, measures no PHASE and lets HOLD go",
          "[meter][scope]")
{
    ScopeRig r;
    r.router.values().set("meter.scopeView", 0, 2.0f); // PHASE is saved
    r.preview = true;
    r.play(150);
    const auto& v = r.scope();
    REQUIRE(v.live);
    CHECK(v.total - v.first > 60000);
    CHECK(v.traces[0].peakDb == Catch::Approx(-6.02).margin(0.02));
    CHECK_FALSE(v.correlated[0]);
    CHECK_FALSE(v.offsetValid);
    r.preview = false; // OSCILLOSCOPE itself
    r.play(150);
    CHECK(v.correlated[0]);
    CHECK(v.sumValid);
    CHECK(v.offsetValid);
    CHECK(v.phaseValid);
    r.router.command({"meter.holdScope"});
    r.play(2);
    REQUIRE(v.held);
    const auto total = v.total;
    r.preview = true; // back: nothing there could let it go
    r.play(2);
    for (const bool shown : v.correlated) // … and OSCILLOSCOPE does not open with this visit's readings
        CHECK_FALSE(shown);
    CHECK_FALSE(v.sumValid);
    CHECK_FALSE(v.offsetValid);
    CHECK_FALSE(v.phaseValid);
    CHECK_FALSE(v.held);
    CHECK(v.first == total); // a take of its own, as after a HOLD let go on the page
    CHECK(v.total > total);
    r.play(80, false);
    CHECK_FALSE(r.host.engine().signalScope().active());
    CHECK(v.traces[0].samples == nullptr);
}

TEST_CASE("Analysis uses the selected meter in stereo, holds a window and hands both inputs back to the scope",
          "[meter][meter-analysis]")
{
    ScopeRig r;
    auto& values = r.router.values();
    CHECK(text(r.router, "meter.reference") == "440 Hz");
    CHECK(text(r.router, "meter.span") == "50 ct");
    CHECK(text(r.router, "meter.depth") == "96 dB");
    CHECK(text(r.router, "meter.lock") == "1 ct");
    CHECK(text(r.router, "meter.cursor") == "PEAK");
    values.set("meter.cursor", 0, 361);
    CHECK(text(r.router, "meter.cursor") == "20000.0 Hz");
    CHECK(r.settings.text("meter.cursor").empty());
    REQUIRE(values.reset("meter.cursor", 0));
    values.set("meter.reference", 0, 432);
    CHECK(r.settings.text("meter.reference") == "432");
    REQUIRE(values.reset("meter.reference", 0));
    CHECK(text(r.router, "meter.reference") == "440 Hz");
    values.set("meter.scope2", 0, 6); // preserve INPUT 2 even on an immediate switch
    values.set("meter.scopeView", 0, 2);
    r.play(6);
    REQUIRE(r.scope().paired);
    r.analysing = true;
    r.a = [](double n) { return static_cast<float>(0.5 * std::sin(6.283185307179586 * 439.75 * n / 44100.0)); };
    r.b = [&](double n) { return -r.a(n); };
    r.play(120); // past a wrap of the scope ring
    const auto* v = static_cast<const gui::screens::AnalysisView*>(r.router.view(gui::screens::kAnalysisView));
    REQUIRE(v != nullptr);
    REQUIRE(v->ready);
    CHECK_FALSE(r.scope().paired);
    CHECK(v->pitchHz == Catch::Approx(439.75).margin(0.005));
    CHECK(v->peakDb == Catch::Approx(-6.02).margin(0.01));
    CHECK(r.scope().capacity == 8192);
    CHECK(*std::max_element(v->spectrum.begin(), v->spectrum.end()) == gui::screens::AnalysisView::kFloor);

    r.router.command({"meter.holdScope"});
    r.plot = true;
    r.play(1); // even held, SPECTRUM can read the last TUNER window without another transform
    CHECK(*std::max_element(v->spectrum.begin(), v->spectrum.end()) > -7.0f);
    const auto serial = v->serial;
    r.a = [](double) { return 0.0f; };
    r.b = [](double n) { return static_cast<float>(0.3 * std::sin(6.283185307179586 * 82.41 * n / 44100.0)); };
    r.play(24);
    CHECK(v->held);
    CHECK(v->serial == serial);
    CHECK(v->pitchHz == Catch::Approx(439.75).margin(0.005));

    values.set("meter.output", 0, 18);
    r.play(3);
    CHECK_FALSE(v->held);
    CHECK_FALSE(v->ready);
    CHECK(v->pitchHz == 0);
    r.play(20);
    CHECK(r.scope().traces[0].signal == gui::screens::MeterSignal::ExtIn);
    CHECK(v->pitchHz == Catch::Approx(82.41).margin(0.005));
    r.router.command({"meter.holdScope"});
    values.set("meter.analysisChannel", 0, 1);
    r.play(1);
    CHECK(v->held);
    CHECK(v->pitchHz == 0);
    CHECK(v->peakHz == 0);
    values.set("meter.analysisChannel", 0, 2);
    r.play(1);
    CHECK(v->pitchHz == Catch::Approx(82.41).margin(0.005));
    r.analysing = false;
    r.play(5);
    CHECK_FALSE(r.scope().held);
    CHECK(r.scope().paired);
    CHECK(values.get("meter.scope2", 0) == 6);
    CHECK_FALSE(v->ready);
    r.analysing = true;
    r.play(20);
    CHECK(v->ready);
    r.play(80, false);
    CHECK_FALSE(v->ready);
    CHECK_FALSE(r.host.engine().signalScope().active());
}

TEST_CASE("HOLD keeps the displayed samples through channel and page changes between readings", "[meter][meter-analysis]")
{
    ScopeRig r;
    r.analysing = true;
    r.a = [](double n) { return static_cast<float>(0.5 * std::sin(6.283185307179586 * 220 * n / 44100.0)); };
    r.b = r.a;
    r.play(18);
    const auto* v = static_cast<const gui::screens::AnalysisView*>(r.router.view(gui::screens::kAnalysisView));
    REQUIRE(v != nullptr);
    REQUIRE(v->ready);
    const auto last = v->serial;
    for (int n = 0; n < 4 && v->serial == last; ++n)
        r.play(1);
    REQUIRE(v->serial != last);
    const double time = v->seconds;
    const float phase = v->phase;
    r.a = r.b = [](double) { return 0.0f; };
    r.play(2); // 32 ms of newer samples in the ring, still displaying the same window
    REQUIRE(v->seconds == time);
    r.router.command({"meter.holdScope"});
    r.router.values().set("meter.analysisChannel", 0, 1);
    r.plot = true;
    r.play(1);
    CHECK(v->held);
    CHECK(v->seconds == time);
    CHECK(v->phase == phase);
    CHECK(v->pitchHz == Catch::Approx(220).margin(0.005));
    r.router.command({"meter.holdScope"});
    r.play(15);
    CHECK_FALSE(v->held);
    CHECK(v->ready);
    CHECK(v->pitchHz == 0);
    CHECK(*std::max_element(v->spectrum.begin(), v->spectrum.end()) == gui::screens::AnalysisView::kFloor);
}
