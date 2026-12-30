// The Frame area with a running engine: scene.queue switches at once while stopped and at the pattern boundary while
// playing (the SCENE MANAGER shows the pending switch, the model's selection follows the engine), an opened project's
// saved selection reaches the engine, the ARRANGER shows the row the song plays, nudge / metronome reach the engine.
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/widgets/Message.h"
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
    void block()
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = engine::Engine::kInputs;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        host.engine().process(io);
    }
    // `blocks` engine blocks, a UI frame (collect, flush, the router's frame hooks) every 16.
    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            block();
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
    // SCENE MANAGER's marker: the step heard, 0-based.
    const auto marker = [&] {
        const auto* v = static_cast<const gui::screens::SceneManagerView*>(r.router.view("sceneManager"));
        REQUIRE(v != nullptr);
        CHECK(v->playScene == 0);
        CHECK(v->playPattern == 0);
        return v->playStep;
    };
    constexpr double stepPpq = model::musictime::kQuartersPerStep;
    const double loopEnd = length * stepPpq;
    CHECK(marker() == 0); // stopped: where PLAY starts
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.run(8);
    CHECK(position() == "001:01:01");
    CHECK(marker() == 0);

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Locate, loopEnd - stepPpq));
    r.run(4);
    CHECK(position() == (partialBar ? "002:01:03" : "004:04:04"));
    CHECK(marker() == length - 1);

    // Cross the loop in real playback, with the transport clock still advancing.
    for (int i = 0; i < 16 && r.host.feed().ppq < loopEnd; ++i)
        r.run(8);
    REQUIRE(r.host.feed().ppq >= loopEnd);
    CHECK(position() == "001:01:01");
    r.run(96);
    CHECK(position() == "001:01:02");
    CHECK(marker() == 1);

    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Pause));
    r.run(4);
    CHECK(position() == "001:01:02");
    CHECK(marker() == 1);
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Stop, 1.0));
    r.run(4);
    CHECK(position() == "001:01:01");
    CHECK(marker() == 0);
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
    CHECK(v->playScene == 3); // the marker stays with the pattern that plays
    CHECK(v->playPattern == 2);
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

namespace
{
// The shell as SCENE BPM ASK sees it: the questions it is shown (a closed one goes with the next frame, as in Shell).
struct AskHost final : gui::ScreenHost
{
    using gui::ScreenHost::showToast;
    gui::ScreenSpec page {};
    gui::UiState ui;
    gui::EngineFeeds feeds_;
    gui::ParamSource* source = nullptr;
    std::vector<std::unique_ptr<gui::PopupWidget>> popups;
    int shown = 0;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
    gui::PopupWidget* showPopup(std::unique_ptr<gui::PopupWidget> popup) override
    {
        ++shown;
        popups.push_back(std::move(popup));
        return popups.back().get();
    }
    int open()
    {
        std::erase_if(popups, [](const auto& p) { return p->closed; });
        return static_cast<int>(popups.size());
    }
};
constexpr int kCancel = 0, kKeep = 1, kUse = 2;

// Scenes 1 (no tempo), 2 (90 BPM), 3 (no tempo) and 4 (150 BPM), one-step patterns, 120 BPM.
struct TempoRig
{
    app::SettingsValues settings;
    AskHost host;
    Rig r;
    app::UtilitySync sync;
    explicit TempoRig(int policy)
        : r([] {
              auto p = model::newProject();
              p->settings.tempo = 120.0;
              for (auto& scene : p->scenes)
                  for (auto& pattern : scene.patterns)
                      pattern.length = 1;
              p->scenes[1].bpm = 90.0;
              p->scenes[3].bpm = 150.0;
              return p;
          }()),
          sync(r.host.bridge(), settings, &r.bus)
    {
        settings.set("scene.bpmPolicy", 0, static_cast<float>(policy));
        r.context.settings = &settings;
        r.context.host = &host;
        run(8);
    }
    void run(int blocks)
    {
        sync.frame();
        r.run(blocks);
    }
    void play()
    {
        REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
        run(4);
        REQUIRE(r.host.feed().playing);
    }
    void answer(int button)
    {
        REQUIRE(host.open() == 1);
        static_cast<gui::Message&>(*host.popups.back()).press(button);
        CHECK(host.open() == 0);
        run(200); // past the pattern's end
    }
    // The engine and the project agree on the scene and the tempo.
    void check(int scene, double tempo)
    {
        CHECK(r.host.feed().scene == scene);
        CHECK(r.settings().currentScene == scene);
        CHECK(static_cast<double>(r.host.feed().bpm) == tempo);
        CHECK(r.settings().tempo == tempo);
    }
};
} // namespace

TEST_CASE("Frame area + engine: SCENE BPM APPLY takes a scene's tempo, IGNORE keeps the current one", "[scene-bpm]")
{
    app::SettingsValues fresh;
    CHECK(app::sceneBpmPolicy(&fresh) == app::SceneBpmPolicy::Apply); // the default is what an unset program does
    CHECK(app::sceneBpmPolicy(nullptr) == app::SceneBpmPolicy::Apply);
    const bool playing = GENERATE(false, true);
    const bool ignore = GENERATE(false, true);
    CAPTURE(playing, ignore);
    TempoRig t(ignore ? 2 : 0);
    if (playing)
        t.play();
    REQUIRE(t.r.cmd("scene.queue", 1, 0));
    t.run(200);
    t.check(1, ignore ? 120.0 : 90.0);
    REQUIRE(t.r.cmd("scene.queue", 2, 0)); // no tempo of its own
    t.run(200);
    t.check(2, ignore ? 120.0 : 90.0);
    CHECK(t.host.shown == 0);
}

TEST_CASE("Frame area + engine: SCENE BPM ASK waits for the answer", "[scene-bpm]")
{
    const bool playing = GENERATE(false, true);
    CAPTURE(playing);
    TempoRig t(1);
    if (playing)
        t.play();
    REQUIRE(t.r.cmd("scene.queue", 1, 2));
    t.run(200);
    t.check(0, 120.0); // nothing moved yet

    SECTION("CANCEL stays")
    {
        t.answer(kCancel);
        t.check(0, 120.0);
    }
    SECTION("KEEP switches at the current tempo")
    {
        t.answer(kKeep);
        t.check(1, 120.0);
        CHECK(t.r.settings().currentPattern == 2);
        REQUIRE(t.r.cmd("scene.queue", 1, 0)); // a pattern of the same scene: nothing to ask
        CHECK(t.host.shown == 1);
        t.run(200);
        t.check(1, 120.0);
    }
    SECTION("USE switches with the scene's tempo; the scene's other patterns and a scene without one do not ask")
    {
        t.answer(kUse);
        t.check(1, 90.0);
        CHECK(t.r.settings().currentPattern == 2);
        REQUIRE(t.r.cmd("scene.queue", 1, 0));
        t.run(200);
        CHECK(t.r.settings().currentPattern == 0);
        REQUIRE(t.r.cmd("scene.queue", 2, 0));
        t.run(200);
        t.check(2, 90.0);
        REQUIRE(t.r.cmd("scene.queue", 1, 0)); // it plays at 90 already
        t.run(200);
        t.check(1, 90.0);
        CHECK(t.host.shown == 1);
    }
    SECTION("USE reaches the engine with the switch, not a frame later")
    {
        static_cast<gui::Message&>(*t.host.popups.back()).press(kUse);
        for (int k = 0; k < 400 && t.r.host.feed().scene != 1; ++k)
            t.r.block(); // no frame: a playing project has not followed yet
        REQUIRE(t.r.host.feed().scene == 1);
        CHECK(static_cast<double>(t.r.host.feed().bpm) == 90.0);
        t.run(8);
        t.check(1, 90.0);
    }
    SECTION("another scene chosen meanwhile replaces the question")
    {
        REQUIRE(t.r.cmd("scene.queue", 3, 0));
        CHECK(t.host.shown == 2);
        t.answer(kUse);
        t.check(3, 150.0);
    }
    SECTION("another scene that asks nothing closes the question")
    {
        CHECK_FALSE(t.r.cmd("scene.ask", 2, 0)); // the step keys' form
        CHECK(t.host.open() == 0);
        t.run(200);
        t.check(0, 120.0);
    }
    SECTION("an answer does not reach another project")
    {
        t.r.bus.replaceProject(model::newProject());
        t.run(8);
        t.answer(kUse);
        CHECK(t.r.settings().currentScene == 0);
        CHECK(t.r.settings().tempo == model::newProject()->settings.tempo);
    }
    SECTION("the song owns the switches")
    {
        t.answer(kCancel);
        model::Section row;
        row.scene = 0;
        auto song = std::make_unique<model::Project>(t.r.bus.project());
        song->arrangement.sections = {row};
        song->settings.playArrangement = true;
        t.r.bus.replaceProject(std::move(song));
        t.run(8);
        CHECK_FALSE(t.r.cmd("scene.queue", 1, 0));
        CHECK_FALSE(t.r.cmd("scene.ask", 1, 0));
        CHECK(t.host.shown == 1);
    }
}

TEST_CASE("Frame area + engine: a project opens at its saved tempo, whatever its scene's own is", "[scene-bpm]")
{
    const int policy = GENERATE(0, 1, 2);
    CAPTURE(policy);
    TempoRig t(policy);
    auto p = std::make_unique<model::Project>(t.r.bus.project());
    p->settings.currentScene = 1; // 90 BPM of its own; the tempo was turned to 100 before the save
    p->settings.tempo = 100.0;
    t.r.bus.replaceProject(std::move(p));
    t.run(64);
    t.check(1, 100.0);
    t.play();
    t.run(200);
    t.check(1, 100.0);
    if (policy == 1)
        return;
    REQUIRE(t.r.cmd("scene.queue", 3, 0)); // the next switch follows the setting again
    t.run(200);
    t.check(3, policy == 0 ? 150.0 : 100.0);
    CHECK(t.host.shown == 0);
}

TEST_CASE("Frame area + engine: a UI frame before the open is announced leaves the project's selection alone",
          "[scene-bpm]")
{
    const int policy = GENERATE(0, 1, 2);
    const bool playing = GENERATE(false, true);
    CAPTURE(policy, playing);
    TempoRig t(policy);
    const int stands = policy == 1 ? 2 : 3; // another scene and pattern: scene 4 has a tempo, for which ASK would ask
    REQUIRE(t.r.cmd("scene.queue", stands, 6));
    t.run(200);
    REQUIRE(t.r.settings().currentScene == stands);
    if (playing)
    {
        t.play();
        REQUIRE(t.r.host.bridge().transport(engine::TransportCmd::HardStop)); // OPEN's
    }
    auto p = std::make_unique<model::Project>(t.r.bus.project());
    p->settings.currentScene = 1;
    p->settings.currentPattern = 4;
    p->settings.tempo = 100.0;
    t.r.bus.replaceProject(std::move(p));
    for (int k = 0; k < 4; ++k) // as in the program: the load is installed after the tick's flush, then the GUI draws
    {
        t.r.block();
        t.r.host.collect();
        t.r.router.frame(t.r.now += 16);
    }
    CHECK(t.r.settings().currentScene == 1);
    CHECK(t.r.settings().currentPattern == 4);
    CHECK(t.r.settings().tempo == 100.0);
    t.run(64);
    t.check(1, 100.0);
    CHECK(t.r.settings().currentPattern == 4);
    CHECK(t.r.host.feed().pattern == 4);
}

TEST_CASE("Frame area + engine: a switch by hand that a key replaces or cancels does not hold the selection",
          "[scene-bpm]")
{
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 64;
    Rig r(std::move(p));
    r.run(8);
    REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
    r.run(8);
    REQUIRE(r.cmd("scene.queue", 0, 5));
    r.run(8);
    REQUIRE(r.host.feed().pendingPattern == 5);
    // The step keys post straight to the engine: pattern 1 again cancels it, then pattern 4, at once.
    engine::bridge::SwitchMsg key;
    REQUIRE(r.host.bridge().post(key));
    r.run(64);
    REQUIRE(r.host.feed().pendingPattern == -1);
    REQUIRE(r.host.bridge().post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Unit, 0, 0, false, 0.0f}));
    key.pattern = 3;
    REQUIRE(r.host.bridge().post(key));
    r.run(64);
    REQUIRE(r.host.feed().playing);
    REQUIRE(r.host.feed().pattern == 3);
    CHECK(r.settings().currentPattern == 3);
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
    const double tempo = r.settings().tempo;
    r.run(8); // the selection followed: scene 2's own tempo stays out of the song and of the project
    REQUIRE(r.settings().currentScene == 1);
    CHECK(r.host.feed().bpm == bpm);
    CHECK(r.settings().tempo == tempo);
    CHECK(tempo != 177.0);
}

TEST_CASE("Frame area + engine: a project that opens in song mode keeps its saved tempo", "[arranger][scene-bpm]")
{
    TempoRig t(0);
    REQUIRE(t.r.cmd("scene.queue", 3, 0)); // the engine stands at a scene of 150 BPM
    t.run(200);
    auto p = std::make_unique<model::Project>(t.r.bus.project());
    p->settings.currentScene = 2;
    p->settings.tempo = 100.0;
    p->arrangement.sections = {{1, 0, 2, {}}}; // row 1: a scene of 90 BPM, no tempo of the row
    p->settings.playArrangement = true;
    const bool queued = GENERATE(false, true); // a switch of the last project is still on its way
    CAPTURE(queued);
    if (queued)
    {
        t.play();
        REQUIRE(t.r.cmd("scene.queue", 1, 0));
        REQUIRE(t.r.host.bridge().transport(engine::TransportCmd::HardStop));
    }
    t.r.bus.replaceProject(std::move(p));
    t.run(64);
    CHECK(t.r.settings().tempo == 100.0);
    CHECK(t.r.host.feed().bpm == Catch::Approx(100.0));
}

TEST_CASE("SCENE BPM: what is rendered or frozen for a scene takes the tempo it plays at", "[scene-bpm]")
{
    app::SettingsValues settings;
    model::Project p;
    p.settings.currentScene = 4;
    const auto projects = [&](int policy, int scene)
    {
        settings.set("scene.bpmPolicy", 0, static_cast<float>(policy));
        return app::playsAtProjectTempo(&settings, p, scene);
    };
    CHECK_FALSE(app::playsAtProjectTempo(nullptr, p, 4));
    CHECK_FALSE(projects(0, 4)); // APPLY
    CHECK_FALSE(projects(0, 5));
    CHECK(projects(1, 4)); // ASK: KEEP or USE, the project has the tempo
    CHECK_FALSE(projects(1, 5));
    CHECK(projects(2, 4)); // IGNORE
    CHECK(projects(2, 5));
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
