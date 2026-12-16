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
    float level = 0.0f; // a square wave straight into the meter after every engine block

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
                    std::array<float, engine::kBlockFrames> x {};
                    for (std::size_t i = 0; i < x.size(); ++i)
                        x[i] = i / 16 % 2 == 0 ? level : -level;
                    host.engine().masterMeter().output(x.data(), x.data(), engine::kBlockFrames, true);
                }
            }
            if (open)
                router.command({"meter.keepAlive", 0, 0, 0});
            host.collect();
            bus.flush();
            router.frame(now += 16);
        }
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
