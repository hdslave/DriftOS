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
#include "domain/Performer.h"
#include "domain/Recorder.h"
#include "edit/CommandBus.h"
#include "engine/BlockContext.h"
#include "engine/Engine.h"
#include "engine/notes/TrackSettings.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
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

TEST_CASE("track live: the roll grows each held key of a recorded chord until its own release",
          "[app][track-live][chord-notes]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[0].type = model::TrackType::Plugin;
    scene.tracks[0].midi.notes[0] = 48;
    scene.tracks[0].seq.transpose = 2; // playback adds it again: a step stores the key without it
    Rig r(std::move(project));
    domain::Performer perf {r.bus, &r.host.bridge()};
    r.settle();
    perf.setSelected(0);
    perf.setPadMode(domain::PadMode::Scale);
    perf.toggleRecArm();
    perf.play();
    r.run(8);
    const auto note = [&](int pad) { // what a SCALE pad plays, as a step stores it
        return engine::notes::midiScalePadNote(r.host.engine().router().settings(0, 0), pad) - 2;
    };
    const auto held = [&] {
        const auto* v = static_cast<const gui::screens::SequenceView*>(r.router.view("sequence"));
        std::vector<gui::RollHold> holds(v->held.begin(), v->held.end());
        std::sort(holds.begin(), holds.end(), [](const auto& a, const auto& b) { return a.pitch < b.pitch; });
        return holds;
    };
    CHECK(held().empty());
    perf.padPress(1, 100);
    r.run(4);
    auto holds = held();
    REQUIRE(holds.size() == 1);
    CHECK(holds[0].pitch == -1); // a SCALE pad alone sounds the track's chord: the step's every note
    const int step = holds[0].step;
    // The step as the recorder writes it once a second pad joins.
    auto& pat = const_cast<model::Project&>(r.bus.project()).scenes[0].patterns[0];
    pat.setLock({static_cast<std::uint8_t>(step), 0, model::LockSlot::Note2, 7.0});
    perf.padPress(5, 100);
    r.run(4);
    holds = held();
    REQUIRE(holds.size() == 2);
    CHECK(holds[0].pitch == note(1));
    CHECK(holds[1].pitch == note(5));
    CHECK(holds[0].length > holds[1].length);
    perf.padRelease(1);
    r.run(4);
    holds = held();
    REQUIRE(holds.size() == 1);
    CHECK(holds[0].pitch == note(5));
    perf.padRelease(5);
    perf.setPadMode(domain::PadMode::Play);
    perf.padPress(0, 100); // not pitched: the step's every note
    r.run(4);
    holds = held();
    REQUIRE(holds.size() == 1);
    CHECK(holds[0].pitch == -1);
}

TEST_CASE("track live: the note that grows on the roll is as long as the LENGTH its release records",
          "[app][track-live][stock-midi-gate]")
{
    const bool stock = GENERATE(true, false);
    CAPTURE(stock);
    auto project = model::newProject();
    if (stock)
    {
        project->origin.format = "sp16-prj";
        project->origin.sourceVersion = 3;
    }
    project->settings.swing = 60; // a fifth of a step
    project->settings.tempo = 120;
    project->scenes[0].tracks[0].type = model::TrackType::Midi;
    Rig r(std::move(project));
    domain::Performer perf {r.bus, &r.host.bridge()};
    domain::Recorder recorder {r.bus};
    const auto steps = [&r, &recorder](double n)
    {
        r.run(static_cast<int>(n * 5512.5 / engine::kBlockFrames)); // 120 BPM at 44.1 kHz
        engine::EngineEvent e;
        while (r.host.engine().events().pop(e))
            recorder.onEvent(e, 0, 0);
    };
    r.settle();
    perf.setSelected(0);
    perf.toggleRecArm();
    perf.play();
    steps(1.3); // past the swung second step
    perf.padPress(0, 100);
    steps(1.5);
    const auto* v = static_cast<const gui::screens::SequenceView*>(r.router.view("sequence"));
    REQUIRE(v->held.size() == 1);
    CHECK(v->held[0].step == 1);
    const double grown = v->held[0].length / 120.0;
    CHECK(grown == Catch::Approx(1.5 + (stock ? 0.2 : 0.0)).margin(0.05));
    perf.padRelease(0);
    steps(0.1);
    const auto* length = r.bus.project().scenes[0].patterns[0].lock(1, 0, model::LockSlot::MidiLength);
    REQUIRE(length != nullptr);
    CHECK(length->value == Catch::Approx(grown).margin(0.05));
}
