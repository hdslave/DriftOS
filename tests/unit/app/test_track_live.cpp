// The heard VOLUME, PAN, SEND and PITCH of every track as live values (app/views/track/TrackLive.cpp over the
// engine's UiFeed::trackLive): with a running engine a motion lane that plays moves the live value of its catalogue key
// on its track (selected or not), the GUI's ModelParamSource passes it on behind the model's own values, and the set
// value stays what the model holds. Stopped, or nothing moving it, the live value is the set one; another scene than
// the engine's has none.
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/BlockContext.h"
#include "engine/Engine.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    app::ModelParamSource model {bus}; // the GUI's chain: the catalogue, then the router's layers
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;

    explicit Rig(std::unique_ptr<model::Project> project) : bus(std::move(project))
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerTrackArea(router, context);
        model.setFallback(&router.values());
    }
    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
        }
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    void settle() // past the live values' poll interval (≈ 30 a second)
    {
        for (int i = 0; i < 3; ++i)
            run(4);
    }
};

model::MotionLane flat(const char* key, double value)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = 0;
    l.points = {{0.0, value, {}}};
    return l;
}
} // namespace

TEST_CASE("track live: a playing motion lane is the live value of its key, on any track", "[app][track-live]")
{
    auto project = model::newProject();
    auto& motion = project->scenes[0].tracks[4].motion; // track 5: not the selected track
    motion.push_back(flat("track.volume", 20.0));
    motion.push_back(flat("track.pan", -32.0));
    motion.push_back(flat("send.amount", 90.0));
    motion.push_back(flat("playback.pitch", -7.0));
    Rig r(std::move(project));
    constexpr std::uint16_t track5 = 4, track1 = 0; // scene 1
    r.settle();

    float v = -1.0f;
    REQUIRE(r.model.liveOf("track.volume", track5, v)); // stopped: the set value
    CHECK(v == r.model.get("track.volume", track5));
    REQUIRE(r.model.liveOf("playback.pitch", track5, v));
    CHECK(v == 0.0f);
    CHECK_FALSE(r.model.liveOf("track.mute", track5, v)); // not a heard value
    const auto serial = r.model.liveSerial();
    const auto volumeSerial = r.model.liveSerialOf("track.volume"), muteSerial = r.model.liveSerialOf("track.mute");
    const auto at5 = r.model.liveSerialAt("track.volume", track5), at1 = r.model.liveSerialAt("track.volume", track1);

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.settle();
    REQUIRE(r.host.feed().playing);
    CHECK(r.model.liveSerial() != serial); // the GUI redraws
    CHECK(r.model.liveSerialOf("track.volume") != volumeSerial);
    CHECK(r.model.liveSerialOf("track.mute") == muteSerial); // not a heard value: an FX page does not redraw
    CHECK(r.model.liveSerialAt("track.volume", track5) != at5);
    CHECK(r.model.liveSerialAt("track.volume", track1) == at1); // HOME on track 1 does not redraw for track 5
    REQUIRE(r.model.liveOf("track.volume", track5, v));
    CHECK(v == 20.0f);
    REQUIRE(r.model.liveOf("track.pan", track5, v));
    CHECK(v == -32.0f);
    REQUIRE(r.model.liveOf("send.amount", track5, v));
    CHECK(v == 90.0f);
    REQUIRE(r.model.liveOf("playback.pitch", track5, v));
    CHECK(v == Catch::Approx(-7.0f).margin(0.01));
    CHECK(r.model.get("track.volume", track5) == 100.0f); // the set value (the readout) stays the model's
    CHECK(r.model.get("playback.pitch", track5) == 0.0f);
    REQUIRE(r.model.liveOf("track.volume", track1, v)); // a track without lanes: its set value
    CHECK(v == r.model.get("track.volume", track1));
    CHECK_FALSE(r.model.liveOf("track.volume", track5 | 1u << 4, v)); // scene 2: the engine plays scene 1

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Stop, 1.0));
    r.settle();
    REQUIRE(r.model.liveOf("track.volume", track5, v)); // the lanes let go
    CHECK(v == 100.0f);
    REQUIRE(r.model.liveOf("playback.pitch", track5, v));
    CHECK(v == 0.0f);
}

TEST_CASE("track live: a key's serial changes with that key only", "[app][track-live]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[4].motion.push_back(flat("track.volume", 20.0)); // track 5's VOLUME only
    Rig r(std::move(project));
    constexpr std::uint16_t track5 = 4;
    r.settle();
    float v = -1.0f;
    REQUIRE(r.model.liveOf("track.volume", track5, v)); // polled
    const auto volume = r.model.liveSerialOf("track.volume"), pan = r.model.liveSerialOf("track.pan");
    const auto send = r.model.liveSerialOf("send.amount"), pitch = r.model.liveSerialOf("playback.pitch");
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.settle();
    REQUIRE(r.model.liveOf("track.volume", track5, v));
    REQUIRE(v == 20.0f);
    CHECK(r.model.liveSerialOf("track.volume") != volume);
    CHECK(r.model.liveSerialOf("track.pan") == pan); // MIXER's PAN marks: no redraw of their own
    CHECK(r.model.liveSerialOf("send.amount") == send);
    CHECK(r.model.liveSerialOf("playback.pitch") == pitch);
}

TEST_CASE("track live: no engine, no live values", "[app][track-live]")
{
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    float v = 0;
    CHECK_FALSE(router.values().liveOf("track.volume", 0, v));
}
