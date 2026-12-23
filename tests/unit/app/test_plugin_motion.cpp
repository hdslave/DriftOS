// MOTION RECORD of a plug-in's parameters, end to end: the XY pad fixture (fixtures/clap/PadFixture.cpp) in the real
// app parts (GuiHost, PluginHost, the engine and its sync). A finger on the plug-in's own screen records both axes and
// the pattern's next passes play them back to the plug-in; saved and opened they still do, and RENDER AUDIO plays them
// too. The page's and HOME's encoders and an insert's plug-in record the same way; a hand on a control has it to
// itself; REC off takes a lane over until the pass ends; one lane too many says so; MOTION names, badges and clears.
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "base/PluginClips.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Render.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/Shell.h"
#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/widgets/Message.h"
#include "model/PluginMotion.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"
#include "services/store/Bundle.h"
#include "unit/plugin/PadRig.h"

#include <sixteen/screen.h>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace fs = std::filesystem;
constexpr const char* kX = "plugin:-1:test.pad:1";
constexpr const char* kY = "plugin:-1:test.pad:2";
constexpr double kPass = 4.0; // beats: pattern 1's 16 steps

// Track 1 of scene 1 a PLUGIN track with the pad, MOTION RECORD on; `insert` ("" = none) in its FX2.
std::unique_ptr<model::Project> song(const std::string& insert = {})
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->scenes[0].patterns[0].length = 16;
    auto& t = p->scenes[0].tracks[0];
    t.type = model::TrackType::Plugin;
    t.plugin.id = "test.pad";
    t.plugin.name = "Pad";
    t.motionRec = true;
    if (! insert.empty())
    {
        t.insertFx[1].type = model::EffectType::Plugin;
        t.insertFx[1].plugin.id = insert;
    }
    return p;
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-motion-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries; // outlives the engine
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    std::unique_ptr<app::PluginHost> plugins;
    app::AppContext ctx;
    std::unique_ptr<app::GuiHost> gui;
    platform::shared::MemorySurface screen {{800, 480}};
    double now = 1000.0;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};

    explicit Rig(std::unique_ptr<model::Project> project = song())
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(plugintest::padFixture(), clapDir / "pad.clap");
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        for (std::size_t c = 0; c < out.size(); ++c)
            out[c] = bufs[c].data();
        in.fill(silence.data());
        bus.replaceProject(std::move(project));
        app::PluginHost::Options o;
        o.scan.probeExe = CLAP_PROBE_TOOL;
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30;
        o.sessionFolder = (dir / "session").string();
        plugins = std::make_unique<app::PluginHost>(
            libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; }, std::move(o));
        ctx.plugins = plugins.get();
        gui = std::make_unique<app::GuiHost>(bus, &engine, "", fs::path {}, ctx); // no atlas: a frame draws nothing
        gui->surface().performer().setPreCountBars(0);
        frames(4);
        REQUIRE(plugins->tracks().live(0, 0));
    }
    ~Rig()
    {
        gui.reset();
        plugins.reset();
        bus.setApplyHook({});
        fs::remove_all(dir);
    }
    // One UI tick as the app runs it: what the audio thread rendered since the last (16 ms), the plug-in host, the GUI.
    void frame()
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
            engine.engine().process(io);
        }
        now += 16.0;
        const auto f = engine.feed();
        plugins->frame(static_cast<std::uint32_t>(now), f.scene, f.pendingScene);
        gui->frame(screen, now);
    }
    void frames(int n)
    {
        for (int k = 0; k < n; ++k)
            frame();
    }
    double beat() const { return engine.feed().ppq; }
    void runTo(double b)
    {
        for (int guard = 0; beat() < b && guard < 2000; ++guard)
            frame();
        REQUIRE(beat() >= b);
    }
    // The PLUGIN page of track 1 with the plug-in's screen.
    void openPage()
    {
        REQUIRE(gui->shell().open("track.plugin"));
        shown({});
        frames(2);
        const auto* v = static_cast<const gui::screens::PluginPageView*>(gui->router().view("plugin.page"));
        REQUIRE(v != nullptr);
        REQUIRE(v->screenOpen);
    }
    void rec() { gui->surface().performer().toggleRecArm(); }
    void play()
    {
        gui->surface().performer().play();
        frames(2);
        REQUIRE(engine.feed().playing);
        REQUIRE(beat() < 0.25); // from the top
    }
    void stop()
    {
        gui->surface().performer().stop();
        frames(12); // 192 ms: a move that was still open has ended
        REQUIRE_FALSE(engine.feed().playing);
    }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0) { return gui->router().command({id, a, b, c}); }
    void touch(int phase, int x, int y) { REQUIRE(command("plugin.touch", phase, x, y)); }
    plugin::clap::Instance& instrument() { return plugins->tracks().node(0, 0)->instance(); }
    plugin::clap::Instance& effect() { return plugins->fx().node(0, engine::fxbank::insertSlot(0, 1))->instance(); }
    PadIntrospect& pad() { return plugintest::pad(instrument()); }
    const model::Track& track() const { return bus.project().scenes[0].tracks[0]; }
    const model::MotionLane* lane(std::string_view key) const
    {
        const auto it = std::ranges::find(track().motion, key, &model::MotionLane::param);
        return it != track().motion.end() ? &*it : nullptr;
    }
    const gui::screens::MotionLanesView& motion()
    {
        const auto* v = static_cast<const gui::screens::MotionLanesView*>(gui->router().view("motion.lanes"));
        REQUIRE(v != nullptr);
        return *v;
    }
    bool shown(std::string_view text) // drawn now
    {
        gui::DrawList dl;
        gui->shell().frame(dl, now);
        return std::ranges::any_of(dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(text) != std::string_view::npos;
        });
    }
};

// The finger's path over the pad: down at `from` beats, across for `across` beats, then at rest until `to`.
struct Path
{
    double from = 0.75, across = 1.5, to = 3.0;
    static constexpr double x0 = 10, x1 = 90, y0 = 80, y1 = 20;
    std::pair<int, int> at(double beat) const
    {
        const double f = std::clamp((beat - from) / across, 0.0, 1.0);
        return {static_cast<int>(std::lround(x0 + (x1 - x0) * f)), static_cast<int>(std::lround(y0 + (y1 - y0) * f))};
    }
    double x(double beat) const { return at(beat).first / 99.0; }
    double y(double beat) const { return at(beat).second / 9.9; }
    void draw(Rig& rig) const
    {
        rig.runTo(from);
        auto finger = at(rig.beat());
        rig.touch(SIXTEEN_TOUCH_DOWN, finger.first, finger.second);
        for (int guard = 0; rig.beat() < to && guard < 2000; ++guard)
        {
            rig.frame();
            if (const auto p = at(rig.beat()); p != finger) // at rest a panel reports nothing
                rig.touch(SIXTEEN_TOUCH_MOVE, p.first, p.second);
            finger = at(rig.beat());
        }
        rig.touch(SIXTEEN_TOUCH_UP, finger.first, finger.second);
    }
};

// What a lane plays at `step`.
double playedAt(model::MotionLane lane, double step)
{
    auto& p = lane.points;
    REQUIRE_FALSE(p.empty());
    std::ranges::stable_sort(p, {}, &model::MotionPoint::position);
    const auto next = std::ranges::upper_bound(p, step, {}, &model::MotionPoint::position);
    if (next == p.begin() || next == p.end())
        return next == p.begin() ? p.front().value : p.back().value;
    const auto& a = *(next - 1);
    return a.value + (next->value - a.value) * (step - a.position) / (next->position - a.position);
}

// What the plug-in heard of X and Y in the passes from `pass` on, against the finger's path at the same place of the
// pattern; a UI frame and a block late at the most, and the points a move is thinned to.
void checkHeard(const PadIntrospect& pad, const Path& path, double pass)
{
    int values = 0;
    double worstX = 0.0, worstY = 0.0;
    for (const int k : {PadIntrospect::X, PadIntrospect::Y})
        for (std::size_t i = 0; i < pad.count[static_cast<std::size_t>(k)]; ++i)
        {
            const auto& h = pad.heard[static_cast<std::size_t>(k)][i];
            const double at = h.beats - pass;
            if (at < path.from + 0.1 || at > path.to - 0.1)
                continue;
            ++values;
            auto& worst = k == PadIntrospect::X ? worstX : worstY;
            const double expected = k == PadIntrospect::X ? path.x(at) : path.y(at);
            worst = std::max(worst, std::fabs(h.value - expected));
        }
    CHECK(values > 100); // the moves, not a jump to their end
    CHECK(worstX < 0.05);
    CHECK(worstY < 0.4);
}
} // namespace

TEST_CASE("MOTION RECORD in the app: a finger on a plug-in's XY pad records, loops, saves and opens",
          "[app][plugin][motion]")
{
    Rig rig;
    rig.openPage();
    rig.rec();
    rig.play();
    const Path path;
    path.draw(rig);
    rig.runTo(kPass + 0.1);
    REQUIRE(rig.track().motion.size() == 2);
    const auto* x = rig.lane(kX);
    const auto* y = rig.lane(kY);
    REQUIRE(x != nullptr);
    REQUIRE(y != nullptr);
    CHECK(x->device == "Pad");
    CHECK(x->name == "X");
    CHECK(y->high == 10.0);
    CHECK(x->points.size() > 2);
    // The resting finger kept recording: its held value is written up to where it left (and the hold of a move's end).
    const auto last = std::ranges::max(x->points, {}, &model::MotionPoint::position);
    CHECK(last.position > path.to * 4.0 - 0.5);
    CHECK(last.position < path.to * 4.0 + 2.0);
    CHECK(last.value == Catch::Approx(90 / 99.0));

    // The next pass plays the movement to the plug-in, a value a block at the most.
    rig.pad().forget();
    rig.runTo(2 * kPass + 0.1);
    checkHeard(rig.pad(), path, kPass);
    CHECK(rig.pad().mostInBlock == 1);
    CHECK(rig.pad().whileTouched == 0);
    // Playing it back records nothing new and is no take-over.
    CHECK(rig.track().motion.size() == 2);
    CHECK_FALSE(rig.gui->surface().recorder().takenOver(0, 0, 0, {}));

    // A knob shows the player's own value while the lane plays; STOP gives it back to the plug-in.
    CHECK(rig.instrument().value(1) == Catch::Approx(90 / 99.0));
    rig.stop();
    CHECK(rig.pad().values[PadIntrospect::X] == Catch::Approx(90 / 99.0));
    CHECK(rig.pad().values[PadIntrospect::Y] == Catch::Approx(20 / 9.9));

    // Saved and opened again: the same lanes, and they play.
    const auto lanes = rig.track().motion;
    REQUIRE(rig.plugins->saveFor(rig.bundle));
    services::store::SaveOptions options;
    options.folders.push_back(rig.plugins->companions(rig.bus.project()));
    REQUIRE(services::store::saveBundle(rig.bus.project(), rig.bundle, options));
    auto opened = services::store::openBundle(rig.bundle);
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[0].tracks[0].motion == lanes);
    rig.rec(); // REC off
    rig.bus.replaceProject(std::move(opened.value().project));
    rig.frames(30);
    REQUIRE(rig.plugins->tracks().live(0, 0));
    rig.pad().forget();
    rig.play();
    rig.runTo(kPass);
    checkHeard(rig.pad(), path, 0.0);
    CHECK(rig.track().motion == lanes);
}

TEST_CASE("MOTION RECORD in the app: one UNDO takes a pad's take back; another pass goes over it",
          "[app][plugin][motion]")
{
    Rig rig;
    rig.openPage();
    rig.rec();
    rig.play();
    Path {0.5, 1.0, 1.75}.draw(rig);
    rig.runTo(kPass + 1.0);
    // Overdub: a finger that stays in a corner from 1.0 to 1.5 takes the lane's place there; the rest stays.
    const auto before = *rig.lane(kX);
    rig.touch(SIXTEEN_TOUCH_DOWN, 0, 0);
    rig.pad().forget();
    rig.runTo(kPass + 1.5);
    CHECK(rig.pad().whileTouched == 0); // the finger has the control to itself
    CHECK(rig.pad().count[PadIntrospect::X] <= 1); // the block that brought the touch
    rig.touch(SIXTEEN_TOUCH_UP, 0, 0);
    rig.runTo(2 * kPass + 0.1);
    const auto after = *rig.lane(kX);
    CHECK(playedAt(before, 5.0) > 0.2);
    CHECK(playedAt(after, 5.0) == 0.0);
    CHECK(playedAt(after, 3.0) == Catch::Approx(playedAt(before, 3.0)));
    // The pass after plays the lane to the plug-in again.
    CHECK(rig.pad().count[PadIntrospect::X] > 0);
    rig.stop();
    rig.rec(); // REC off closes the take
    rig.frames(2);
    CHECK(rig.bus.undoLabel() == "RECORD");
    REQUIRE(rig.bus.undo());
    CHECK(rig.track().motion.empty());
    REQUIRE(rig.bus.redo());
    CHECK(rig.track().motion.size() == 2);
    // And without its lane the plug-in gets nothing.
    REQUIRE(rig.bus.undo());
    rig.frames(2);
    rig.pad().forget();
    rig.play();
    rig.runTo(1.0);
    CHECK(rig.pad().count[PadIntrospect::X] == 0);
}

TEST_CASE("MOTION RECORD in the app: REC off, a finger on a control that plays takes its lane over until the pass ends",
          "[app][plugin][motion]")
{
    auto project = song();
    model::MotionLane lane;
    lane.param = kX;
    lane.points = {{0.0, 0.0, {}}, {15.9, 1.0, {}}};
    lane.device = "Pad";
    lane.name = "X";
    project->scenes[0].tracks[0].motion.push_back(lane);
    Rig rig(std::move(project));
    rig.openPage();
    rig.play();
    rig.runTo(1.0);
    REQUIRE(rig.pad().count[PadIntrospect::X] > 10);
    rig.touch(SIXTEEN_TOUCH_DOWN, 99, 50);
    rig.frames(4);
    CHECK(rig.gui->surface().recorder().takenOver(0, 0, 0, kX));
    rig.touch(SIXTEEN_TOUCH_UP, 99, 50);
    rig.frames(3);
    rig.pad().forget();
    rig.runTo(kPass - 0.2);
    CHECK(rig.pad().count[PadIntrospect::X] == 0); // the finger's value stays
    CHECK(rig.pad().values[PadIntrospect::X] == 1.0);
    rig.runTo(kPass + 1.0);
    CHECK(rig.pad().count[PadIntrospect::X] > 10); // the lane again
    CHECK(rig.pad().values[PadIntrospect::X] == Catch::Approx(0.25).margin(0.03));
    CHECK_FALSE(rig.gui->surface().recorder().takenOver(0, 0, 0, {}));
    REQUIRE(rig.track().motion.size() == 1); // and nothing was written
    CHECK(rig.track().motion[0] == lane);
}

TEST_CASE("MOTION RECORD in the app: a take-over that ends while the instrument rings out leaves its lane playing",
          "[app][plugin][motion][scene]")
{
    using plugin::clap::Instance;
    auto project = song();
    model::MotionLane lane;
    lane.param = kX;
    lane.points = {{0.0, 0.0, {}}, {15.9, 1.0, {}}};
    lane.device = "Pad";
    lane.name = "X";
    project->scenes[0].tracks[0].motion.push_back(lane);
    Rig rig(std::move(project));
    rig.play();
    rig.runTo(0.5);
    rig.plugins->setMotionRest(0, 0, kX, Instance::MotionTaken, true);
    rig.frames(2);
    rig.pad().forget();
    rig.frames(4);
    REQUIRE(rig.pad().count[PadIntrospect::X] == 0);

    auto& tracks = rig.plugins->tracks();
    const auto* node = tracks.node(0, 0);
    tracks.setScenes(1, -1); // its scene is left, and back before the instrument has rung out
    REQUIRE_FALSE(tracks.live(0, 0));
    REQUIRE(tracks.hasInstance(0, 0));
    rig.plugins->setMotionRest(0, 0, kX, Instance::MotionTaken, false);
    tracks.setScenes(0, -1);
    REQUIRE(tracks.live(0, 0));
    REQUIRE(tracks.node(0, 0) == node);
    rig.frames(4);
    CHECK(rig.pad().count[PadIntrospect::X] > 10);
}

TEST_CASE("MOTION RECORD in the app: the PLUGIN page's and HOME's encoders and an insert's plug-in record",
          "[app][plugin][motion]")
{
    Rig rig(song("test.pad.fx"));
    REQUIRE(rig.plugins->fx().live(0, engine::fxbank::insertSlot(0, 1)));
    rig.openPage();
    rig.rec();
    rig.play();
    rig.runTo(0.5);
    for (int k = 0; k < 10; ++k) // the page's third encoder: Mode, which is stepped
    {
        rig.command("plugin.turn", 2, 1);
        rig.frame();
    }
    REQUIRE(rig.lane("plugin:-1:test.pad:3") != nullptr);
    CHECK(rig.lane("plugin:-1:test.pad:3")->stepped);
    // HOME's two show what moved last: Mode.
    rig.gui->shell().home();
    rig.shown({});
    rig.frames(2);
    const auto* page = static_cast<const gui::screens::PluginPageView*>(rig.gui->router().view("plugin.page"));
    REQUIRE(page != nullptr);
    const int home = page->home[0].name == "Mode" ? 0 : 1;
    REQUIRE(page->home[static_cast<std::size_t>(home)].name == "Mode");
    rig.runTo(1.5);
    const auto points = rig.lane("plugin:-1:test.pad:3")->points.size();
    const auto was = rig.instrument().value(3);
    for (int k = 0; k < 10 && rig.instrument().value(3) == was; ++k)
    {
        rig.command("plugin.home.turn", home, was > 1.0 ? -1 : 1);
        rig.frame();
    }
    REQUIRE(rig.instrument().value(3) != was);
    CHECK(rig.lane("plugin:-1:test.pad:3")->points.size() > points);

    // The insert's plug-in moved by the player (its page's encoders and a mapped MIDI knob both end in setValue).
    rig.runTo(2.0);
    for (int k = 0; k <= 20; ++k)
    {
        REQUIRE(rig.effect().setValue(1, k / 20.0));
        rig.frame();
    }
    constexpr const char* kFx = "plugin:1:test.pad.fx:1";
    REQUIRE(rig.lane(kFx) != nullptr);
    CHECK(rig.lane(kFx)->device == "Pad FX");
    CHECK(rig.track().motion.size() == 2);
    rig.runTo(kPass + 1.9);
    auto& fx = plugintest::pad(rig.effect());
    fx.forget();
    rig.pad().forget();
    rig.runTo(kPass + 3.0);
    CHECK(fx.count[PadIntrospect::X] > 100);
    CHECK(fx.values[PadIntrospect::X] == 1.0);
    CHECK(rig.pad().count[PadIntrospect::X] == 0); // the instrument's own X has no lane
}

TEST_CASE("MOTION RECORD in the app: a button of a plug-in plays at the steps it was pressed on, once each",
          "[app][plugin][motion]")
{
    constexpr auto kButton = PadIntrospect::Mode;
    Rig rig;
    rig.pad().springs = kButton;
    rig.rec();
    rig.play();
    std::vector<double> pressed;
    for (const double at : {1.0, 2.5})
    {
        rig.runTo(at);
        REQUIRE(rig.instrument().setValue(PadIntrospect::id(kButton), 1.0));
        pressed.push_back(rig.beat());
    }
    rig.runTo(kPass - 0.1);
    REQUIRE(rig.lane("plugin:-1:test.pad:3") != nullptr);
    CHECK(rig.lane("plugin:-1:test.pad:3")->points.size() >= 4);
    CHECK(rig.instrument().value(PadIntrospect::id(kButton)) == 0.0);
    rig.pad().forget();
    rig.runTo(3 * kPass - 0.1);
    std::vector<double> heard; // the presses of two passes
    const auto& pad = rig.pad();
    for (std::size_t i = 0; i < pad.count[kButton]; ++i)
        if (pad.heard[kButton][i].value != 0.0)
            heard.push_back(pad.heard[kButton][i].beats);
    REQUIRE(heard.size() == 4);
    for (std::size_t i = 0; i < heard.size(); ++i)
        CHECK(std::fabs(heard[i] - static_cast<double>(1 + i / 2) * kPass - pressed[i % 2]) < 0.1);
}

TEST_CASE("MOTION RECORD in the app: a track full of plug-in lanes records those it has, and a toast says so",
          "[app][plugin][motion]")
{
    auto project = song();
    for (int i = 0; i < base::kPluginLanes; ++i) // Y's, and 31 of parameters this plug-in does not have
    {
        model::MotionLane l;
        l.param = "plugin:-1:test.pad:" + std::to_string(i == 0 ? 2 : 100 + i);
        l.points = {{0.0, 5.0, {}}};
        l.high = 10.0;
        project->scenes[0].tracks[0].motion.push_back(l);
    }
    Rig rig(std::move(project));
    rig.openPage();
    rig.rec();
    rig.play();
    rig.runTo(0.5);
    CHECK_FALSE(rig.shown("NO MORE PLUG-IN MOTION LANES"));
    rig.touch(SIXTEEN_TOUCH_DOWN, 20, 20);
    rig.frames(3);
    CHECK(rig.shown("NO MORE PLUG-IN MOTION LANES"));
    rig.touch(SIXTEEN_TOUCH_MOVE, 40, 40);
    rig.frames(3);
    rig.touch(SIXTEEN_TOUCH_UP, 40, 40);
    rig.frames(3);
    CHECK(rig.lane(kX) == nullptr);
    CHECK(rig.lane(kY)->points.size() > 1);
    CHECK(rig.track().motion.size() == static_cast<std::size_t>(base::kPluginLanes));
}

TEST_CASE("MOTION in the app: plug-in lanes have the parameter's name, their badge, ON / OFF and CLEAR",
          "[app][plugin][motion]")
{
    auto project = song("test.pad.fx");
    const auto add = [&](const char* key, const char* device, const char* name, double high, double value) {
        model::MotionLane l;
        l.param = key;
        l.points = {{0.0, value, {}}};
        l.device = device;
        l.name = name;
        l.high = high;
        project->scenes[0].tracks[0].motion.push_back(l);
    };
    add(kX, "Pad", "X", 1.0, 0.25);
    add("plugin:1:test.pad.fx:2", "Pad FX", "Y", 10.0, 7.5);
    add("plugin:-1:gone.synth:9", "Gone", "CUTOFF", 1.0, 0.5); // the track holds another plug-in now
    Rig rig(std::move(project));
    const auto& v = rig.motion();
    REQUIRE(v.rows.size() == 3);
    CHECK(v.rows[0].name == "X");
    CHECK(v.rows[1].name == "FX2 Y");
    CHECK(v.rows[2].name == "CUTOFF (Gone)");
    REQUIRE_FALSE(v.rows[1].curve.empty());
    CHECK(v.rows[1].curve[0] == Catch::Approx(0.75f)); // of its range

    // The encoder that moves X carries the badge; the others none.
    rig.openPage();
    CHECK(rig.shown("Mode")); // its knobs
    const auto& columns = rig.gui->shell().strip().model().columns;
    CHECK(columns[0].motion == 1);
    CHECK(columns[0].motionLane == 0);
    CHECK(columns[1].motion == 0);

    // OFF: kept, not played.
    rig.play();
    rig.runTo(0.5);
    CHECK(rig.pad().values[PadIntrospect::X] == 0.25);
    CHECK(rig.command("motion.lanes.toggle", 0, 0));
    rig.frames(3);
    CHECK_FALSE(rig.track().motion[0].enabled);
    CHECK(rig.pad().values[PadIntrospect::X] == 0.5); // its own value again
    REQUIRE(rig.bus.undo());
    rig.frames(3);
    CHECK(rig.pad().values[PadIntrospect::X] == 0.25);
    CHECK(rig.command("motion.lanes.clear", 0, 1)); // asks first
    CHECK(rig.track().motion.size() == 3);
    auto* message = dynamic_cast<gui::Message*>(rig.gui->shell().topPopup());
    REQUIRE(message != nullptr);
    message->press(1); // CLEAR
    CHECK(rig.track().motion.size() == 2);
    CHECK(rig.lane("plugin:1:test.pad.fx:2") == nullptr);
}

TEST_CASE("RENDER AUDIO: a plug-in's MOTION RECORD lane plays as it does live", "[app][plugin][motion][render]")
{
    auto project = song();
    model::MotionLane lane;
    lane.param = kX;
    lane.points = {{0.0, 0.2, {}}, {8.0, 0.8, {}}};
    project->scenes[0].tracks[0].motion.push_back(lane);
    Rig rig(std::move(project));
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const auto plugins = rig.plugins->forRender(*copy);
    domain::render::Job job;
    job.source = domain::render::Source::Track;
    job.instrumentOnly = true;
    domain::render::OfflineRender render(*copy, job, {}, plugins);
    for (int guard = 0; render.step(256) && guard < 100000; ++guard)
    {
    }
    REQUIRE(render.done());
    const auto r = render.take();
    REQUIRE(r.missing.empty());
    REQUIRE(r.left.size() == 88200);
    const auto at = [&](double step) { return static_cast<double>(r.left[static_cast<std::size_t>(step * 5512.5)]); };
    REQUIRE(at(12.0) > 0.0);
    const double full = at(12.0) / 0.8; // whatever level the print has
    CHECK(at(1.0) / full == Catch::Approx(0.275).margin(0.005));
    CHECK(at(4.0) / full == Catch::Approx(0.5).margin(0.005));
    CHECK(at(7.0) / full == Catch::Approx(0.725).margin(0.005));
    CHECK(at(15.5) / full == Catch::Approx(0.8).margin(0.005));
}
#endif
