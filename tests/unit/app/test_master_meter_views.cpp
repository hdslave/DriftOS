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
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/screens/mixer/StereoImageView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <string>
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
    v.set("meter.target", 0, -23.0f);
    v.set("meter.ceiling", 0, -20.0f);
    v.set("meter.hold", 0, 4.0f);
    v.set("meter.target", 0, -99.0f); // past the end: the knob's minimum
    CHECK(text(r.router, "meter.target") == "\xE2\x88\x92" "30 LUFS");
    CHECK(text(r.router, "meter.ceiling") == "\xE2\x88\x92" "2.0 dBTP");
    CHECK(text(r.router, "meter.hold") == "HOLD");
    CHECK(r.settings.text("meter.target") == "-30");
    CHECK(r.settings.text("meter.ceiling") == "-20");
    CHECK(r.settings.text("meter.hold") == "4");

    // A new start reads them back.
    app::SettingsValues kept;
    kept.setText("meter.target", "-23");
    kept.setText("meter.range", "2");
    kept.setText("meter.time", "junk"); // unreadable: the default
    edit::CommandBus bus;
    app::AppContext context;
    context.bus = &bus;
    context.settings = &kept;
    app::UiRouter again;
    app::registerFrameArea(again, context);
    CHECK(text(again, "meter.target") == "\xE2\x88\x92" "23 LUFS");
    CHECK(text(again, "meter.range") == "36 dB");
    CHECK(text(again, "meter.time") == "1 MIN");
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
