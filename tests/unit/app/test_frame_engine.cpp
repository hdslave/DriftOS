// The Frame area with a running engine: scene.queue switches at once while stopped and at the pattern boundary while
// playing (the SCENE MANAGER shows the pending switch, the model's selection follows the engine), an opened project's
// saved selection reaches the engine, the ARRANGER shows the row the song plays, nudge / metronome reach the engine.
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "model/MusicTime.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host;
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;

    explicit Rig(std::unique_ptr<model::Project> p = nullptr, bool phones = false)
        : host(phones ? 10 : 2, phones ? 2 : 0, 44100.0,
               phones ? app::EngineHost::ChannelMap::UnitCodecs : app::EngineHost::ChannelMap::Desktop)
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        if (p)
            bus.replaceProject(std::move(p));
        else
            host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerFrameArea(router, context);
    }
    // `blocks` engine blocks, a UI frame (collect, flush, the router's frame hooks) every 16.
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
            if (k % 16 == 15)
                frame();
        }
        frame();
    }
    void frame()
    {
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0) { return router.command({id, a, b, 0}); }
    const model::ProjectSettings& settings() const { return bus.project().settings; }
};
} // namespace

TEST_CASE("The DSP helper starts when adaptive scheduling is unavailable", "[forkjoin]")
{
    app::EngineHost host {2, 0, 44100.0};
    auto map = base::threads::unitThreadMap();
    if (GENERATE(false, true))
        map.fitToLimit(0);
    else
        map[base::threads::Role::Dsp].cores = 1u << 2;

    REQUIRE(host.startDspHelper(map, true, false));
    host.audioThreadReady(false);
    host.stopDspHelper();
}

TEST_CASE("Frame area + engine: the bar counter follows the running pattern through a loop")
{
    const bool partialBar = GENERATE(false, true);
    const int length = partialBar ? 19 : 64;
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = length;
    Rig r(std::move(p));
    gui::UiState ui;
    const auto position = [&] {
        const auto feed = r.host.feed();
        app::fillUiState(ui, r.bus.project(), &feed);
        return ui.position.view();
    };
    constexpr double stepPpq = model::musictime::kQuartersPerStep;
    const double loopEnd = length * stepPpq;
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.run(8);
    CHECK(position() == "001:01:01");

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Locate, loopEnd - stepPpq));
    r.run(4);
    CHECK(position() == (partialBar ? "002:01:03" : "004:04:04"));

    // Cross the loop in real playback, with the transport clock still advancing.
    for (int i = 0; i < 16 && r.host.feed().ppq < loopEnd; ++i)
        r.run(8);
    REQUIRE(r.host.feed().ppq >= loopEnd);
    CHECK(position() == "001:01:01");
    r.run(96);
    CHECK(position() == "001:01:02");

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Pause));
    r.run(4);
    CHECK(position() == "001:01:02");
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Stop, 1.0));
    r.run(4);
    CHECK(position() == "001:01:01");
}

TEST_CASE("Frame area + engine: scene / pattern switches and the selection")
{
    Rig r;
    r.run(8);
    REQUIRE(r.cmd("scene.queue", 3, 2)); // stopped: at once
    CHECK(r.settings().currentScene == 3);
    r.run(8);
    CHECK(r.host.feed().scene == 3);
    CHECK(r.host.feed().pattern == 2);
    CHECK(r.settings().currentScene == 3); // the follow hook keeps it

    r.host.bridge().transport(engine::TransportCmd::Play);
    r.run(8);
    REQUIRE(r.host.feed().playing);
    REQUIRE(r.cmd("scene.queue", 5, 1));
    r.run(4);
    const auto* v = static_cast<const gui::screens::SceneManagerView*>(r.router.view("sceneManager"));
    REQUIRE(v != nullptr);
    CHECK(v->queueHandled);
    CHECK(v->pendingScene == 5);
    CHECK(v->pendingPattern == 1);
    CHECK(r.settings().currentScene == 3); // queued: still the old one
    for (int i = 0; i < 200 && r.host.feed().scene != 5; ++i)
        r.run(16);
    CHECK(r.host.feed().scene == 5);
    r.run(16);
    CHECK(r.settings().currentScene == 5);
    CHECK(r.settings().currentPattern == 1);

    CHECK(r.cmd("transport.nudge", 1));
    CHECK(r.cmd("transport.nudge", 0));
    CHECK(r.cmd("transport.metronome", 1));
}

TEST_CASE("MASTER LEVEL PER SCENE follows the playing scene and keeps the project level", "[scene-master-level]")
{
    auto project = model::newProject();
    project->settings.masterVolume = 82;
    project->settings.masterVolumePerScene = true;
    project->settings.currentScene = 2;
    project->scenes[2].masterVolume = 0;
    project->scenes[2].patterns[0].length = 1;
    Rig r(std::move(project));
    app::ModelParamSource values(r.bus);
    gui::UiState ui;
    constexpr std::string_view master = "project.masterVolume";
    constexpr std::string_view perScene = "project.masterVolumePerScene";
    const auto checkMaster = [&](int scene, int level) {
        const auto feed = r.host.feed();
        REQUIRE(feed.scene == scene);
        app::fillUiState(ui, r.bus.project(), &feed);
        CHECK(values.get(master, ui.trackScope()) == level);
        CHECK(ui.masterGain == dsp::GainLaw::gain(level));
        CHECK(r.host.engine().mixer().global(engine::mix::GlobalParam::MasterVolume) == level);
    };

    r.run(8);
    checkMaster(2, 0);
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.run(8);
    REQUIRE(r.cmd("scene.queue", 5, 0));
    r.run(4);
    checkMaster(2, 0);
    for (int i = 0; i < 64 && r.host.feed().scene == 2; ++i)
        r.run(8);
    checkMaster(5, 82);

    values.set(master, ui.trackScope(), 55);
    r.run(8);
    checkMaster(5, 55);
    CHECK(r.bus.project().scenes[5].masterVolume == 55);
    CHECK(r.settings().masterVolume == 82);
    REQUIRE(r.bus.undo());
    r.run(8);
    checkMaster(5, 82);
    REQUIRE(r.bus.redo());
    r.run(8);
    checkMaster(5, 55);

    const gui::ParamSource::ParamEdit levels[] = {{master, 65}, {"project.headphoneVolume", 75}};
    values.setParams(ui.trackScope(), levels);
    r.run(8);
    checkMaster(5, 65);
    CHECK(r.settings().headphoneVolume == 75);
    REQUIRE(r.bus.undo());
    r.run(8);
    checkMaster(5, 55);
    CHECK(r.settings().headphoneVolume == 100);

    values.set(perScene, 0, 0);
    r.run(8);
    checkMaster(5, 82);
    values.set(master, ui.trackScope(), 92);
    r.run(8);
    checkMaster(5, 92);
    values.set(perScene, 0, 1);
    r.run(8);
    checkMaster(5, 55);
    CHECK(r.settings().masterVolume == 92);

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Stop, 1.0));
    r.run(8);
    r.bus.replaceProject(model::newProject());
    r.run(8);
    checkMaster(0, 100);
    CHECK(values.get(perScene, 0) == 0);
    values.set(perScene, 0, 1);
    REQUIRE(r.cmd("scene.queue", 5, 0));
    r.run(8);
    checkMaster(5, 100);
}

TEST_CASE("Frame area + engine: the saved selection and the arrangement")
{
    auto p = model::newProject();
    p->settings.currentScene = 7;
    p->settings.currentPattern = 4;
    p->settings.masterVolumePerScene = true;
    p->scenes[1].masterVolume = 60;
    p->arrangement.sections.push_back({2, 0, 1, {}, {}});
    p->arrangement.sections.push_back({1, 3, 2, {}, {}});
    Rig r(std::move(p)); // opened before the area registers (resume)
    r.run(8);
    CHECK(r.host.feed().scene == 7);
    CHECK(r.host.feed().pattern == 4);
    CHECK(r.settings().currentScene == 7);

    // Song mode: the arranger owns the switches (a manual one is refused), the selection follows the song.
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPlayArrangement, base::Scope::project(), 1.0));
    REQUIRE(r.cmd("arranger.start", 1));
    CHECK_FALSE(r.cmd("arranger.start", 5));
    r.run(32);
    const auto* a = static_cast<const gui::screens::ArrangerView*>(r.router.view("arranger"));
    REQUIRE(a != nullptr);
    CHECK(a->playing == 1);
    CHECK(a->remaining == 2);
    CHECK(r.settings().currentScene == 1); // the song's switch reached the model
    CHECK(r.settings().currentPattern == 3);
    CHECK(r.host.engine().mixer().global(engine::mix::GlobalParam::MasterVolume) == 60);
}

TEST_CASE("Frame area + engine: the song owns tempo and pattern changes while it plays", "[arranger]")
{
    const float bpm = GENERATE(96.0f, 30.0f);
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 1;
    p->scenes[1].patterns[3].length = 1;
    p->scenes[1].bpm = 177.0;
    p->arrangement.sections = {{0, 0, 2, static_cast<double>(bpm)}, {1, 3, 2, {}}};
    p->settings.playArrangement = true;
    Rig r(std::move(p));
    r.run(16);
    CHECK(r.host.feed().bpm == bpm);

    auto chain = std::make_unique<engine::seq::ChainPlan>();
    chain->length = 2;
    chain->patterns[0] = 0;
    chain->patterns[1] = 5;
    REQUIRE(r.host.bridge().install(engine::bridge::InstallKind::Chain, 0, 0, std::move(chain)));
    r.host.bridge().transport(engine::TransportCmd::Play);
    r.run(8);
    REQUIRE(r.host.feed().arrangerRow == 0);
    CHECK_FALSE(r.cmd("scene.queue", 2, 2));

    engine::bridge::SwitchMsg manual;
    manual.scene = 5;
    manual.pattern = 5;
    REQUIRE(r.host.bridge().post(manual));
    r.run(8);
    CHECK(r.host.feed().pendingPattern == -1);
    for (int i = 0; i < 64 && r.host.feed().arrangerRemaining == 2; ++i)
        r.run(8);
    REQUIRE(r.host.feed().arrangerRow == 0);
    CHECK(r.host.feed().arrangerRemaining == 1);
    CHECK(r.host.feed().pattern == 0);
    for (int i = 0; i < 64 && r.host.feed().arrangerRow == 0; ++i)
        r.run(8);
    const auto feed = r.host.feed();
    CHECK(feed.arrangerRow == 1);
    CHECK(feed.scene == 1);
    CHECK(feed.pattern == 3);
    CHECK(feed.bpm == bpm);
}

TEST_CASE("EngineHost: the unit's codec group maps PHONES, FILTER SEND and the filter's return", "[app][engine]")
{
    const app::EngineHost desktop {12, 4, 44100.0};
    CHECK(desktop.outputPairs() == 4); // a 12-channel interface: MAIN … OUT 7/8, the rest silent
    CHECK(desktop.inputChannels() == 2);
    const app::EngineHost unit {12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs};
    CHECK(unit.outputPairs() == 6);
    CHECK(unit.inputChannels() == 4);
    const app::EngineHost partial {10, 2, 44100.0, app::EngineHost::ChannelMap::UnitCodecs}; // no loop PCM
    CHECK(partial.outputPairs() == 5);
    CHECK(partial.inputChannels() == 2);
}

TEST_CASE("EngineHost: DJS-1000 sends the second pair to PHONES", "[app][engine][routing]")
{
    app::EngineHost djs {4, 2, 44100.0, app::EngineHost::ChannelMap::MainPhones};
    CHECK(djs.outputPairs() == 2);
    CHECK(djs.inputChannels() == 2);
    auto& outputs = djs.engine().outputs();
    CHECK(outputs.hasPhones());
    outputs.setHeadphoneVolume(127.0f);
    outputs.set(engine::mix::RoutingParam::Monitor, base::Scope::project(), 1.0f);

    constexpr auto frames = engine::kBlockFrames;
    std::array<float, frames> left {}, right {};
    left.fill(0.25f);
    right.fill(0.125f);
    const std::array<const float*, 2> input {left.data(), right.data()};
    std::array<std::array<float, frames>, 4> sound {};
    const std::array<float*, 4> output {sound[0].data(), sound[1].data(), sound[2].data(), sound[3].data()};
    for (int block = 0; block < 8; ++block)
        djs.process({input, output, frames});
    CHECK(sound[0].back() > sound[1].back());
    CHECK(sound[1].back() > 0.0f);
    CHECK(sound[2].back() == sound[0].back());
    CHECK(sound[3].back() == sound[1].back());
}

TEST_CASE("Frame area + engine: LIVE QNT sends the switch and the QUANTIZE row's grid to the engine")
{
    Rig r;
    REQUIRE(r.cmd("seq.recordQuantize", 4)); // 1/8T: grid index 4 = 64 / 48 steps
    r.run(2);
    CHECK(r.bus.project().settings.liveQuantize == false);
    CHECK_FALSE(r.host.engine().liveQuant().enabled());
    CHECK(r.host.engine().liveQuant().grid48() == 64);
    REQUIRE(r.cmd("seq.liveQuantize", 1));
    CHECK(r.bus.project().settings.liveQuantize);
    r.run(2);
    CHECK(r.host.engine().liveQuant().enabled());
    CHECK(r.host.engine().liveQuant().grid48() == 64);
    REQUIRE(r.cmd("seq.recordQuantize", 3)); // 1/16: 48 / 48 steps
    r.run(2);
    CHECK(r.host.engine().liveQuant().enabled());
    CHECK(r.host.engine().liveQuant().grid48() == 48);
    REQUIRE(r.cmd("seq.recordQuantize", 0)); // OFF: no grid, so no live quantise
    r.run(2);
    CHECK_FALSE(r.host.engine().liveQuant().enabled());
    REQUIRE(r.cmd("seq.recordQuantize", 1)); // 1/32
    r.run(2);
    CHECK(r.host.engine().liveQuant().enabled());
    CHECK(r.host.engine().liveQuant().grid48() == 24);
    REQUIRE(r.cmd("seq.liveQuantize", 0));
    r.run(2);
    CHECK_FALSE(r.host.engine().liveQuant().enabled());
    CHECK_FALSE(r.bus.project().settings.liveQuantize);
    // The model's value alone reaches the engine (a project load / undo).
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectLiveQuantize, base::Scope::project(), 1.0));
    r.run(2);
    CHECK(r.host.engine().liveQuant().enabled());
    CHECK(r.host.engine().liveQuant().grid48() == 24);
}

TEST_CASE("Frame area + engine: RETRIGGER SWING follows the saved project and live edits", "[retrig][swing]")
{
    const bool saved = GENERATE(false, true);
    const bool edit = GENERATE(false, true);
    auto p = model::newProject();
    p->settings.swing = 150;
    p->settings.retriggerSwing = saved;
    auto& scene = p->scenes[0];
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    scene.tracks[0].seq.retriggerCount = 4;
    Rig r(std::move(p));
    r.run(2);
    if (edit)
        REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectRetriggerSwing,
                                                              base::Scope::project(), saved ? 0.0 : 1.0)));
    CHECK(r.settings().retriggerSwing == (saved != edit));
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.run(1);
    const auto& retrig = r.host.engine().perf().retrig;
    REQUIRE(retrig.pending(0));
    CHECK(retrig.nextFrame(0) + engine::kBlockFrames == (saved != edit ? 2067 : 1378));
}

TEST_CASE("Frame area + engine: CUE sends a playing pad only to PHONES with its fader down", "[cue][routing]")
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> tone(dsp::allocateSampleBuffer(44100, 2, 44100.0));
    REQUIRE(tone);
    std::fill_n(dsp::writableChannel(tone.get(), 0), 44100, 0.25f);
    std::fill_n(dsp::writableChannel(tone.get(), 1), 44100, 0.125f);
    Rig r(nullptr, true);
    r.run(16);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {15});
    REQUIRE(r.host.bridge().installSample(0, 15, tone.get()));
    r.host.bridge().setParam(params::ParamId::TrackVolume, scope, 0.0f);
    r.run(8);
    constexpr int phones = 2 * static_cast<int>(engine::OutPort::Phones);
    REQUIRE(r.cmd("mixer.setCue", 0x8000));
    r.run(8);
    REQUIRE(r.bufs[phones].back() == 0.0f); // selecting does not play the sample
    REQUIRE(r.host.bridge().postNote({.pad = 15, .track = 15, .velocity = 127}));
    r.run(12);
    const auto* view = static_cast<const gui::screens::MixerView*>(r.router.view("mixer"));
    REQUIRE(view != nullptr);
    CHECK(view->cue.pads == 0x8000);
    CHECK_FALSE(r.bus.dirty());
    CHECK(r.bufs[0].back() == 0.0f);
    CHECK(r.bufs[1].back() == 0.0f);
    CHECK(r.bufs[phones].back() > r.bufs[phones + 1].back());
    CHECK(r.bufs[phones + 1].back() > 0.0f);
    CHECK(r.host.feed().phonesPeak[0] >= r.bufs[phones].back());
    CHECK(r.host.feed().phonesPeak[1] >= r.bufs[phones + 1].back());
    CHECK_FALSE(r.cmd("mixer.setCue", -1));
    CHECK_FALSE(r.cmd("mixer.setCue", 65536));
    REQUIRE(r.cmd("mixer.setCue", 0));
    r.run(4);
    CHECK(r.bufs[phones].back() == 0.0f);
    REQUIRE(r.cmd("mixer.setCue", 1, static_cast<int>(base::CueInput::Stereo)));
    r.bus.replaceProject(model::newProject());
    r.frame();
    CHECK(! r.host.engine().cueSelection().active());
}

TEST_CASE("Frame area + engine: CUE monitors the physical inputs with no playing pads", "[cue][routing]")
{
    Rig r(nullptr, true);
    engine::StereoBlock line {};
    std::fill_n(line.l, engine::kBlockFrames, 0.25f);
    std::fill_n(line.r, engine::kBlockFrames, -0.125f);
    r.in[0] = line.l;
    r.in[1] = line.r;
    r.run(16);
    constexpr int phones = 2 * static_cast<int>(engine::OutPort::Phones);
    const auto listen = [&](base::CueInput input, float l, float right) {
        REQUIRE(r.cmd("mixer.setCue", 0, static_cast<int>(input)));
        r.run(4);
        CHECK(r.bufs[phones].back() == l);
        CHECK(r.bufs[phones + 1].back() == right);
        CHECK(r.bufs[0].back() == 0.0f);
        CHECK(r.bufs[1].back() == 0.0f);
        CHECK_FALSE(r.bus.dirty());
    };
    // Default headphone level is half gain.
    listen(base::CueInput::In1, 0.125f, 0.125f);
    listen(base::CueInput::In2, -0.0625f, -0.0625f);
    listen(base::CueInput::Stereo, 0.125f, -0.0625f);
    CHECK_FALSE(r.cmd("mixer.setCue", 0, -1));
    CHECK_FALSE(r.cmd("mixer.setCue", 0, 4));
    CHECK(r.host.engine().cueSelection().input == base::CueInput::Stereo);
    listen(base::CueInput::Off, 0.0f, 0.0f);
}
