// MOTION and the M badges (ported from tristantinus's SP-16 APP, its own design): the "motion.lanes" view of
// the selected track's MOTION RECORD lanes (names, the playback's own line, ON / OFF), its commands (toggle, clear one,
// clear all; one undo step each), the badges' lane lookup (catalogue keys, an insert's knob keys) and their taps on a
// knob column, a HOME tile and a MIXER strip; the REC-off take-over of a playing lane (engine and badge), the SEQUENCE
// card's line under recorded steps, and a TRACK TYPE change dropping the track's lanes.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "base/Log.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Chords.h"
#include "domain/EngineSync.h"
#include "domain/Recorder.h"
#include "domain/SceneOps.h"
#include "engine/Engine.h"

#include "base/FxSlot.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/MotionBadge.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/TrackTile.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
model::MotionLane lane(std::string key, int pattern, std::vector<model::MotionPoint> points, bool enabled = true)
{
    model::MotionLane l;
    l.param = std::move(key);
    l.pattern = pattern;
    l.points = std::move(points);
    l.enabled = enabled;
    return l;
}

model::Project& doc(edit::CommandBus& bus) { return const_cast<model::Project&>(bus.project()); } // set-up only

struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    Area()
    {
        ctx.bus = &bus;
        app::registerTrackArea(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    const gui::screens::MotionLanesView& view() const
    {
        const auto* v = static_cast<const gui::screens::MotionLanesView*>(router.view("motion.lanes"));
        REQUIRE(v != nullptr);
        return *v;
    }
};

// A tap at canvas point (x, y), as the panel reports it.
void tap(app::GuiHost& host, float x, float y, double& now)
{
    const auto px = static_cast<int>(x / gui::touch::kToCanvas), py = static_cast<int>(y / gui::touch::kToCanvas);
    host.touch({hal::TouchEvent::Kind::Down, px, py}, ++now);
    host.touch({hal::TouchEvent::Kind::Up, px, py}, ++now);
}
float midX(const gui::RectF& r) { return r.x + r.w / 2; }
float midY(const gui::RectF& r) { return r.y + r.h / 2; }

// The engine running blocks with silence in and the outputs discarded.
struct Blocks
{
    app::EngineHost& host;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    explicit Blocks(app::EngineHost& h) : host(h)
    {
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
    }
    void run(int n)
    {
        for (int k = 0; k < n; ++k)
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
        host.collect();
    }
};
} // namespace

TEST_CASE("MOTION: the lanes of the track in the pattern with the line they play", "[app][motion-lanes]")
{
    Area a;
    auto& lanes = doc(a.bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.volume", 0, {{8, 127, {}}, {0, 0, {}}})); // unsorted, as MOTION RECORD appends
    lanes.push_back(lane("track.pan", 1, {{0, 10, {}}}));                // another pattern: not listed
    lanes.push_back(lane("fx1.p2", 0, {{4, 0.25, {}}}, false));
    lanes.push_back(lane("midi.cc2.p1", 0, {{0, 64, {}}}));

    const auto& v = a.view();
    CHECK(v.track == 0);
    CHECK(v.length == 16);
    CHECK(v.playStep < 0);
    REQUIRE(v.rows.size() == 3);
    CHECK(v.rows[0].lane == 0);
    CHECK(v.rows[0].name == "VOLUME");
    CHECK(v.rows[0].on);
    CHECK_FALSE(v.rows[0].recording);
    CHECK(v.rows[0].points == 2);
    REQUIRE(v.rows[0].curve.size() == 16 * 8 + 1);
    CHECK(v.rows[0].curve[0] == Catch::Approx(0.0f));
    CHECK(v.rows[0].curve[4 * 8] == Catch::Approx(0.5f)); // step 4: half way, linear as the playback plays it
    CHECK(v.rows[0].curve[8 * 8] == Catch::Approx(1.0f));
    CHECK(v.rows[0].curve[16 * 8] == Catch::Approx(1.0f)); // held after the last point
    CHECK(v.rows[1].lane == 2);
    CHECK(v.rows[1].name == "FX1 KNOB 2");
    CHECK_FALSE(v.rows[1].on);
    CHECK(v.rows[1].curve[0] == Catch::Approx(0.25f)); // held before the first point
    CHECK(v.rows[2].name == "CC2 P1");
}

TEST_CASE("MOTION: ON / OFF, CLEAR and CLEAR ALL are undo steps", "[app][motion-lanes]")
{
    Area a;
    auto& lanes = doc(a.bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.volume", 0, {{0, 10, {}}}));
    lanes.push_back(lane("track.pan", 1, {{0, 10, {}}}));
    lanes.push_back(lane("send.amount", 0, {{0, 10, {}}}));
    const auto& track = a.bus.project().scenes[0].tracks[0];

    CHECK(a.cmd("motion.lanes.toggle", 0, 0));
    CHECK_FALSE(track.motion[0].enabled);
    REQUIRE(a.bus.undo());
    CHECK(track.motion[0].enabled);
    CHECK_FALSE(a.cmd("motion.lanes.toggle", 0, 7)); // no such lane

    CHECK(a.cmd("motion.lanes.clear", 0, 2)); // no shell: no question
    REQUIRE(track.motion.size() == 2);
    CHECK(track.motion[1].param == "track.pan");
    REQUIRE(a.bus.undo());
    CHECK(track.motion.size() == 3);

    CHECK(a.cmd("motion.lanes.clear", 0, -1)); // every lane of the track in this pattern; pattern 2's stays
    REQUIRE(track.motion.size() == 1);
    CHECK(track.motion[0].pattern == 1);
    CHECK(a.view().rows.empty());
    CHECK_FALSE(a.cmd("motion.lanes.clear", 0, -1)); // nothing left to clear
    REQUIRE(a.bus.undo());
    CHECK(track.motion.size() == 3);

    // A badge's tap: MOTION asked to select the lane; SHIFT clears it.
    const auto before = a.view().focusRequest;
    CHECK(a.cmd("motion.open", 0, 2, 0));
    CHECK(a.view().focusLane == 2);
    CHECK(a.view().focusRequest == before + 1);
    CHECK(a.cmd("motion.open", 0, 2, 1));
    CHECK(track.motion.size() == 2);
}

TEST_CASE("MOTION: HOME summaries mark a track with a lane in the current pattern", "[app][motion-lanes]")
{
    edit::CommandBus bus;
    auto& lanes = doc(bus).scenes[0].tracks[2].motion;
    lanes.push_back(lane("track.volume", 0, {{0, 10, {}}}, false));
    lanes.push_back(lane("track.pan", 1, {{0, 10, {}}}));
    gui::UiState st;
    app::fillUiState(st, bus.project(), nullptr);
    CHECK(st.tracks[0].motion == 0);
    CHECK(st.tracks[2].motion == 2); // its only lane in pattern 1 is OFF
    doc(bus).settings.currentPattern = 1;
    app::fillUiState(st, bus.project(), nullptr);
    CHECK(st.tracks[2].motion == 1);
}

TEST_CASE("M badges: a knob column, a HOME tile and a MIXER strip open their automation clip; SHIFT asks, then clears",
          "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    shell.state().skin = gui::theme::Skin::Dark; // token HOME, shared wide MIXER
    auto& lanes = doc(bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.pan", 0, {{0, 10, {}}}));
    lanes.push_back(lane("track.volume", 0, {{0, 10, {}}, {4, 90, {}}}));
    gui::DrawList draw;
    double now = 1000;
    shell.frame(draw, ++now);
    REQUIRE(shell.current().id == "home");
    const auto& palette = gui::theme::palette(shell.state().skin);
    REQUIRE_FALSE(palette.classic);

    // HOME's strip: VOLUME (column 1) and PAN (column 2) carry their lanes.
    const auto& columns = shell.strip().model().columns;
    CHECK(columns[0].motion == 1);
    CHECK(columns[0].motionLane == 1);
    CHECK(columns[1].motionLane == 0);
    CHECK(columns[2].motion == 0); // PITCH: no lane
    const auto badge = gui::ParamColumn::motionBadge(0, palette);
    tap(host, midX(badge), midY(badge), now);
    CHECK(shell.current().id == "track.motion");
    const auto view = [&host] { // read again each time: the app fills it at each read
        const auto* v = static_cast<const gui::screens::MotionLanesView*>(host.router().view("motion.lanes"));
        REQUIRE(v != nullptr);
        return *v;
    };
    CHECK(view().focusLane == 1);
    CHECK(view().rows.size() == 2);

    // A HOME tile (its summary marks the track) opens the page on the track's first lane.
    shell.home();
    shell.state().tracks[0].motion = 1;
    shell.frame(draw, ++now);
    const auto tile = gui::TrackTile::motionBadge(gui::layout::trackTile(1), palette, shell.state().tracks[0]);
    tap(host, midX(tile), midY(tile), now);
    CHECK(shell.current().id == "track.motion");
    CHECK(view().focusLane == -1);

    // MIXER: the strip's badge over the meter's foot; SHIFT + tap asks first, CLEAR removes VOLUME's lane.
    REQUIRE(shell.open("mixer"));
    shell.frame(draw, ++now);
    const auto strip = gui::ChannelStrip::motionBadge(1, true, true);
    host.control({hal::ControlEvent::Kind::Press, hal::Control::Shift}, ++now);
    tap(host, midX(strip), midY(strip), now);
    host.control({hal::ControlEvent::Kind::Release, hal::Control::Shift}, ++now);
    CHECK(lanes.size() == 2);
    auto* message = dynamic_cast<gui::Message*>(shell.topPopup());
    REQUIRE(message != nullptr);
    message->press(1); // CLEAR
    REQUIRE(lanes.size() == 1);
    CHECK(lanes[0].param == "track.pan");
    shell.frame(draw, ++now);
    shell.home();
    shell.frame(draw, ++now);
    CHECK(shell.strip().model().columns[0].motion == 0);
    CHECK(shell.strip().model().columns[1].motion == 1);
}

TEST_CASE("M badges: an insert's knob column finds its fxN.pK lane while that effect holds the slot",
          "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    REQUIRE(domain::selectFxType(bus, static_cast<int>(base::FxSlot::Fx1), 0, 0, model::EffectType::InsertDelay));
    auto& lanes = doc(bus).scenes[0].tracks[0].motion;
    for (int k = 1; k <= 6; ++k)
        lanes.push_back(lane("fx1.p" + std::to_string(k), 0, {{0, 0.5, {}}}));
    gui::DrawList draw;
    REQUIRE(shell.open("track.fx1"));
    shell.frame(draw, 1000);
    int marked = 0;
    for (const auto& c : shell.strip().model().columns)
        if (c.motion == 1)
        {
            ++marked;
            REQUIRE(c.motionLane >= 0);
            CHECK(lanes[static_cast<std::size_t>(c.motionLane)].param.starts_with("fx1.p"));
        }
    CHECK(marked > 0);
}

TEST_CASE("Take-over: REC off, a knob moved while its lane plays takes the lane over until the pass ends",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motion.push_back(lane("track.volume", 0, {{0, 10, {}}, {8, 120, {}}}));
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& shell = gui.shell();
    auto& values = shell.values();
    const auto scope = shell.state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&] {
        feed = engine.feed();
        gui.surface().frame(now += 16, &feed);
    };
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    blocks.run(64);
    frame();
    const double pass = engine.feed().patternStartPpq;
    REQUIRE(engine.feed().playing);
    int mark = 0;
    REQUIRE(values.motionLane("track.volume", scope, mark) == 0);
    CHECK(mark == 1);

    values.set("track.volume", scope, 64); // REC off: heard, not recorded
    blocks.run(2);
    CHECK(engine.engine().motion().taken(0, params::ParamId::TrackVolume));
    CHECK(gui.surface().recorder().takenOver(0, 0, 0, "track.volume"));
    REQUIRE(values.motionLane("track.volume", scope, mark) == 0);
    CHECK(mark == 4); // the dim badge
    const auto& track = bus.project().scenes[0].tracks[0];
    CHECK(values.get("track.volume", scope) == Catch::Approx(64));
    REQUIRE(track.motion.size() == 1);
    CHECK(track.motion[0].points.size() == 2); // nothing recorded

    // A pass is 16 steps (2 s at 120 BPM): the next one plays the lane again, engine and badge.
    for (int i = 0; i < 200 && engine.feed().patternStartPpq == pass; ++i)
    {
        blocks.run(16);
        frame();
    }
    REQUIRE(engine.feed().patternStartPpq != pass);
    blocks.run(2);
    frame();
    CHECK_FALSE(engine.engine().motion().taken(0, params::ParamId::TrackVolume));
    CHECK_FALSE(gui.surface().recorder().takenOver(0, 0, 0, "track.volume"));
    values.motionLane("track.volume", scope, mark);
    CHECK(mark == 1);

    // A parameter without a lane is not taken over; STOP ends a take-over.
    values.set("track.pan", scope, 10);
    CHECK_FALSE(gui.surface().recorder().takenOver(0, 0, 0, {}));
    values.set("track.volume", scope, 70);
    CHECK(gui.surface().recorder().takenOver(0, 0, 0, {}));
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Stop));
    blocks.run(4);
    frame();
    CHECK_FALSE(gui.surface().recorder().takenOver(0, 0, 0, {}));
}

TEST_CASE("MIXER: knob 3 records the selected track's SEND into the current pattern", "[app][mixer-motion]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[2].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& shell = gui.shell();
    REQUIRE(shell.open("mixer"));
    shell.state().selectedTrack = 3;
    Blocks blocks {engine};
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    blocks.run(64);
    auto feed = engine.feed();
    gui.surface().frame(1000, &feed);
    REQUIRE(gui.surface().performer().recArmed());
    const auto scope = shell.state().trackScope(3);
    const auto before = shell.values().get("send.amount", scope);
    gui.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 12}, 1001);
    blocks.run(32);
    feed = engine.feed();
    gui.surface().frame(1050, &feed);
    gui.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 12}, 1051);
    blocks.run(32);
    feed = engine.feed();
    gui.surface().frame(1300, &feed);
    CHECK(shell.values().get("send.amount", scope) > before);
    const auto& tracks = bus.project().scenes[0].tracks;
    CHECK(tracks[0].motion.empty());
    REQUIRE(tracks[2].motion.size() == 1);
    const auto& recorded = tracks[2].motion.front();
    CHECK(recorded.param == "send.amount");
    CHECK(recorded.pattern == 0);
    REQUIRE(recorded.points.size() >= 2);
    CHECK(recorded.points.front().value < recorded.points.back().value);

    const auto first = recorded.points.front();
    const auto last = recorded.points.back();
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Stop));
    blocks.run(12);
    feed = engine.feed();
    gui.surface().frame(1400, &feed);
    REQUIRE_FALSE(gui.surface().performer().recArmed());
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    const auto blockAt = [](double position) {
        return static_cast<int>(std::lround(position * 5512.5 / engine::kBlockFrames)); // 120 BPM at 44.1 kHz
    };
    blocks.run(blockAt(first.position) + 1);
    CHECK(engine.engine().mixer().applied(2).send == first.value);
    blocks.run(blockAt(last.position) - blockAt(first.position));
    CHECK(engine.engine().mixer().applied(2).send == last.value);
}

TEST_CASE("AUTOMATION: drawn SEND points play across rests", "[app][motion-lanes][motion-playback]")
{
    using Slot = model::LockSlot;
    using Touch = hal::TouchEvent::Kind;
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    auto& initial = project->scenes[0].patterns[0];
    initial.length = base::kStepsPerBar;
    enum class Setup { Rests, Param, Recorded };
    const auto setup = GENERATE(Setup::Rests, Setup::Param, Setup::Recorded);
    CAPTURE(setup);
    if (setup == Setup::Recorded)
        project->scenes[0].tracks[0].motion.push_back(lane("send.amount", 0, {{0, 36, {}}, {4, 36, {}}}));
    if (setup == Setup::Param)
        for (auto& cell : initial.cells[0])
            cell.trig = model::Trig::Param;
    bus.replaceProject(std::move(project));
    app::GuiHost host {bus, &engine, ""};
    auto& shell = host.shell();
    REQUIRE(shell.open("track.motion"));
    double now = 1000;
    gui::DrawList draw;
    shell.frame(draw, ++now);
    // A recorded take opens in CLIPS. ADD PARAMETER deliberately creates a separate lock row underneath it.
    REQUIRE(host.router().command({"motion.addLane", 0, static_cast<int>(Slot::SendAmount)}));
    draw.clear();
    shell.frame(draw, now += 20);
    host.touch({Touch::Down, 175, 145}, ++now);
    host.touch({Touch::Move, 265, 170}, ++now);
    host.touch({Touch::Up, 265, 170}, ++now);

    const auto& pattern = bus.project().scenes[0].patterns[0];
    Blocks blocks {engine};
    blocks.run(12);
    if (setup == Setup::Recorded)
    {
        // A recorded curve still controls the strip until turned off. The swipe edits only the locks.
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        blocks.run(40);
        CHECK(engine.engine().mixer().applied(0).send == 36);
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Stop));
        blocks.run(12);
        REQUIRE(host.router().command({"motion.lanes.toggle", 0, 0}));
        blocks.run(12);
    }
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    blocks.run(4);
    for (int step = 0; step < 3; ++step)
    {
        CAPTURE(step);
        const auto* point = pattern.lock(step, 0, Slot::SendAmount);
        REQUIRE(point != nullptr);
        REQUIRE(point->value > 0);
        CHECK(pattern.cells[0][static_cast<std::size_t>(step)].trig == model::Trig::Param);
        CHECK(engine.engine().mixer().applied(0).send == point->value);
        blocks.run(86); // 5512.5 frames per step at 120 BPM, 64 frames per block
    }
}

TEST_CASE("AUTOMATION: drawing a mixer or insert lane preserves programmed hits and dormant locks",
          "[app][motion-lanes][motion-playback]")
{
    using Slot = model::LockSlot;
    using Touch = hal::TouchEvent::Kind;
    using Trig = model::Trig;
    const auto slot = GENERATE(Slot::Volume, Slot::Fx1P1);
    CAPTURE(slot);
    edit::CommandBus bus;
    auto& scene = doc(bus).scenes[0];
    REQUIRE(domain::selectFxType(bus, static_cast<int>(base::FxSlot::Fx1), 0, 0, model::EffectType::InsertDelay));
    auto& pattern = scene.patterns[0];
    pattern.length = base::kStepsPerBar;
    pattern.cells[0][1] = {Trig::Full, 90, -4, 2};
    pattern.cells[0][2].trig = Trig::Half;
    pattern.cells[0][3].trig = Trig::Param;
    pattern.setLock({4, 0, Slot::Fx1P2, 0.0}); // a sleeping lock must stay asleep
    const auto original = pattern.cells[0];
    const auto locks = pattern.locks;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    REQUIRE(shell.open("track.motion"));
    double now = 1000;
    gui::DrawList draw;
    shell.frame(draw, ++now);
    REQUIRE(host.router().command({"motion.addLane", 0, static_cast<int>(slot)}));
    draw.clear();
    shell.frame(draw, now += 20);
    host.touch({Touch::Down, 175, 145}, ++now);
    host.touch({Touch::Move, 340, 170}, ++now);
    host.touch({Touch::Move, 175, 160}, ++now);
    host.touch({Touch::Up, 175, 160}, ++now);
    REQUIRE(pattern.lock(0, 0, slot));
    REQUIRE(pattern.lock(4, 0, slot));
    CHECK(pattern.cells[0][0].trig == Trig::Param);
    for (std::size_t step = 1; step < original.size(); ++step)
        CHECK(pattern.cells[0][step] == original[step]);
    REQUIRE(pattern.lock(4, 0, Slot::Fx1P2));
    CHECK(pattern.lock(4, 0, Slot::Fx1P2)->value == 0);
    const auto drawn = pattern.locks;
    REQUIRE(bus.undo());
    CHECK(pattern.cells[0] == original);
    CHECK(pattern.locks == locks);
    REQUIRE(bus.redo());
    CHECK(pattern.cells[0][0].trig == Trig::Param);
    CHECK(pattern.locks == drawn);
}

TEST_CASE("AUTOMATION: note parameters, ordinary locks and active generators leave rests intact",
          "[app][motion-lanes][motion-playback]")
{
    using Slot = model::LockSlot;
    edit::CommandBus bus;
    auto& scene = doc(bus).scenes[0];
    auto& pattern = scene.patterns[0];
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    const auto scope = shell.state().trackScope(1);
    auto& values = shell.values();
    values.setLock("track.volume", scope, 1, 50);
    REQUIRE(pattern.lock(0, 0, Slot::Volume));
    CHECK(pattern.cells[0][0].empty());
    const auto add = [&](std::string_view key, int step) {
        const gui::ParamSource::LockEdit point {key, step, 20, true};
        values.setLocks(scope, {&point, 1});
    };
    add("env.attack", 2);
    REQUIRE(pattern.lock(1, 0, Slot::Attack));
    CHECK(pattern.cells[0][1].empty());
    scene.tracks[0].seq.gen.enabled = true;
    add("send.amount", 3);
    REQUIRE(pattern.lock(2, 0, Slot::SendAmount));
    CHECK(pattern.cells[0][2].empty());
}

TEST_CASE("MOTION RECORD in the app: a move just before the next pass is heard goes on at the pass's end",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& shell = gui.shell();
    auto& values = shell.values();
    const auto scope = shell.state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&] {
        feed = engine.feed();
        gui.surface().frame(now += 16, &feed);
    };
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 3.8; ++i) // step 16 of the first pass (a pass is 4 quarters)
    {
        blocks.run(16);
        frame();
    }
    REQUIRE(gui.surface().performer().recArmed());
    REQUIRE(engine.feed().patternStartPpq == 0.0);
    REQUIRE(engine.feed().heardPpq >= 3.8);
    values.set("track.volume", scope, 64); // a move of track 1's VOLUME
    const auto& lanes = bus.project().scenes[0].tracks[0].motion;
    REQUIRE(lanes.size() == 1);
    // The render has started the next pass; the output still plays the last one's end (heard trails it). The run
    // began at 0, so this is not a switch: the move goes on there, up to the pass's end.
    feed = engine.feed();
    feed.ppq = 4.01;
    feed.patternStartPpq = 4.0;
    feed.heardPpq = 3.97;
    REQUIRE(feed.runStartPpq == 0.0);
    gui.surface().frame(now += 16, &feed);
    gui.surface().frame(now += 200, &feed); // the hand rests: the move ends, its held value written up to there
    double last = -1.0;
    for (const auto& point : lanes[0].points)
        last = std::max(last, point.position);
    CHECK(last >= 15.75);
}

TEST_CASE("MOTION RECORD in the app: just after a CONTINUE switch, a move still heard in the old pattern writes "
          "nothing in the new one",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& shell = gui.shell();
    const auto scope = shell.state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 3.8; ++i)
    {
        blocks.run(16);
        feed = engine.feed();
        gui.surface().frame(now += 16, &feed);
    }
    REQUIRE(engine.feed().heardPpq >= 3.8);
    shell.values().set("track.volume", scope, 64); // a move of track 1's VOLUME at pattern 1's end
    // SWITCH MODE CONTINUE switched to pattern 2 at quarter 4: its pass began at 0, its run plays from 4, and the
    // output still plays pattern 1's end.
    feed = engine.feed();
    feed.pattern = 1;
    feed.ppq = 4.01;
    feed.patternStartPpq = 0.0;
    feed.runStartPpq = 4.0;
    feed.heardPpq = 3.97;
    gui.surface().frame(now += 16, &feed);
    gui.surface().frame(now += 16, &feed);
    for (const auto& lane : bus.project().scenes[0].tracks[0].motion)
        CHECK(lane.pattern == 0); // nothing at pattern 2's step 16
}

TEST_CASE("MOTION RECORD in the app: the engine's feed says where a run began to play (SWITCH MODE CONTINUE)",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].patterns[1].cells[0][0].trig = model::Trig::Full;
    bus.replaceProject(std::move(project));
    Blocks blocks {engine};
    using engine::bridge::SwitchMsg;
    using engine::bridge::SwitchOp;
    const auto beat = static_cast<float>(model::QuantizeUnit::Beat);
    REQUIRE(engine.bridge().post(SwitchMsg {SwitchOp::Unit, 0, 0, false, beat}));
    REQUIRE(engine.bridge().post(SwitchMsg {SwitchOp::Continue, 0, 0, true, 0.0f}));
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().ppq < 0.5; ++i)
        blocks.run(4);
    CHECK(engine.feed().runStartPpq == Catch::Approx(0.0).margin(1e-9));
    REQUIRE(engine.bridge().post(SwitchMsg {SwitchOp::Request, 0, 1, false, 0.0f}));
    for (int i = 0; i < 400 && engine.feed().ppq < 1.5; ++i)
        blocks.run(4);
    const auto feed = engine.feed();
    REQUIRE(feed.pattern == 1);
    CHECK(feed.patternStartPpq == Catch::Approx(0.0).margin(1e-9)); // CONTINUE: its pass began at 0
    CHECK(feed.runStartPpq == Catch::Approx(1.0));                  // its run plays from the beat it switched on
}

TEST_CASE("Take-over: a track exchange moves a taken-over lane with its track, in the engine and the recorder",
          "[app][motion-lanes][track-exchange]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motion.push_back(lane("track.volume", 0, {{0, 10, {}}, {8, 120, {}}}));
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& values = gui.shell().values();
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&] {
        feed = engine.feed();
        gui.surface().frame(now += 16, &feed);
    };
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    blocks.run(64);
    frame();
    values.set("track.volume", gui.shell().state().trackScope(1), 64); // REC off: taken over
    blocks.run(2);
    REQUIRE(engine.engine().motion().taken(0, params::ParamId::TrackVolume));
    REQUIRE(gui.surface().recorder().takenOver(0, 0, 0, "track.volume"));

    auto swap = domain::scenes::exchangeTracks(bus.project(), 0, 0, 3);
    REQUIRE(swap != nullptr);
    bus.execute(std::move(swap));
    blocks.run(2);
    frame();
    REQUIRE(bus.project().scenes[0].tracks[3].motion.size() == 1); // the lane moved with track 1's data
    CHECK(engine.engine().motion().taken(3, params::ParamId::TrackVolume));
    CHECK_FALSE(engine.engine().motion().taken(0, params::ParamId::TrackVolume));
    CHECK(gui.surface().recorder().takenOver(0, 0, 3, "track.volume"));
    CHECK_FALSE(gui.surface().recorder().takenOver(0, 0, 0, {}));
}

TEST_CASE("Track exchange in the app: an engine event pushed before the exchange reached the engine finds its track",
          "[app][motion-lanes][track-exchange]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].patterns[0].cells[0][5].trig = model::Trig::Full;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    Blocks blocks {engine};
    blocks.run(4);
    double now = 1000;
    engine::UiFeed feed = engine.feed();
    gui.surface().frame(now += 16, &feed);
    engine::EngineEvent erased; // track 1's step 6 erased (the strip's ERASE), in the block before the exchange
    erased.kind = engine::EngineEvent::Kind::ErasedStep;
    erased.track = 0;
    erased.step = 5;
    erased.scene = 0;
    erased.pattern = 0;
    REQUIRE(engine.engine().events().pushEvent(erased));
    auto swap = domain::scenes::exchangeTracks(bus.project(), 0, 0, 3);
    REQUIRE(swap != nullptr);
    bus.execute(std::move(swap));
    const auto& cells = bus.project().scenes[0].patterns[0].cells;
    REQUIRE(cells[3][5].trig == model::Trig::Full); // the step moved with track 1's data
    blocks.run(2);
    feed = engine.feed();
    gui.surface().frame(now += 16, &feed);
    CHECK(cells[3][5].trig == model::Trig::Off); // erased where it is now
    CHECK(cells[0][5].trig == model::Trig::Off);
}

TEST_CASE("MOTION RECORD in the app: a lane's message that found the bridge's queue full goes at the next frame",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& values = gui.shell().values();
    const auto scope = gui.shell().state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&](double ms) {
        feed = engine.feed();
        gui.surface().frame(now += ms, &feed);
    };
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 1.0; ++i)
    {
        blocks.run(16);
        frame(16);
    }
    REQUIRE(engine.feed().heardPpq >= 1.0);
    const auto fill = [&] {
        while (engine.bridge().setParam(params::ParamId::TrackPan,
                                        base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 0.0f))
        {
        }
    };
    const auto live = [&] { return engine.engine().motion().live(0, params::ParamId::TrackVolume, 0); };
    fill();
    values.set("track.volume", scope, 64); // the move begins: no room for "its lane rests"
    REQUIRE(gui.surface().recorder().motionMoves() == 1);
    blocks.run(8); // the engine drains the queue
    CHECK_FALSE(live());
    frame(16);
    blocks.run(1);
    CHECK(live());
    fill();
    for (int i = 0; i < 20 && gui.surface().recorder().motionMoves() > 0; ++i)
        gui.surface().frame(now += 100, &feed); // the hand rests: the move ends, then is forgotten
    REQUIRE(gui.surface().recorder().motionMoves() == 0);
    blocks.run(8);
    CHECK(live()); // "ended" found no room either
    frame(16);
    blocks.run(1);
    CHECK_FALSE(live()); // the lane plays again
}

TEST_CASE("Track exchange in the app: one the engine did not get rests a lane being recorded on the track's new number",
          "[app][motion-lanes][track-exchange]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& values = gui.shell().values();
    const auto scope = gui.shell().state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&](double ms) {
        feed = engine.feed();
        gui.surface().frame(now += ms, &feed);
    };
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 1.0; ++i)
    {
        blocks.run(16);
        frame(16);
    }
    REQUIRE(engine.feed().heardPpq >= 1.0);
    const auto live = [&](int track) { return engine.engine().motion().live(track, params::ParamId::TrackVolume, 0); };
    values.set("track.volume", scope, 64); // a move on track 1 begins: its lane rests
    blocks.run(1);
    REQUIRE(live(0));
    REQUIRE(gui.surface().recorder().motionMoves() == 1);

    while (engine.bridge().setParam(params::ParamId::TrackPan,
                                    base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 0.0f))
    {
    }
    const auto failed = engine.sync().stats().failed;
    auto swap = domain::scenes::exchangeTracks(bus.project(), 0, 0, 3); // finds the engine's queue full
    REQUIRE(swap != nullptr);
    bus.execute(std::move(swap));
    REQUIRE(engine.sync().stats().failed > failed);
    blocks.run(8); // the engine drains the queue
    frame(16);     // the lane's messages go: off on track 1, on on track 4, where the model now has the move
    blocks.run(1);
    CHECK(live(3));
    CHECK_FALSE(live(0));
    REQUIRE(gui.surface().recorder().motionMoves() == 1);
}

TEST_CASE("Track exchange in the app: a lane's message still waiting for the bridge's queue goes to the track's new "
          "number",
          "[app][motion-lanes][track-exchange]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    project->scenes[0].tracks[1].motion.push_back(lane("track.pan", 0, {{0, -20, {}}, {8, 20, {}}}));
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& values = gui.shell().values();
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&](double ms) {
        feed = engine.feed();
        gui.surface().frame(now += ms, &feed);
    };
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 1.0; ++i)
    {
        blocks.run(16);
        frame(16);
    }
    REQUIRE(engine.feed().heardPpq >= 1.0);
    while (engine.bridge().setParam(params::ParamId::TrackPan,
                                    base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 0.0f))
    {
    }
    values.set("track.volume", gui.shell().state().trackScope(1), 64); // a move on track 1: "its lane rests" waits
    values.set("track.pan", gui.shell().state().trackScope(2), 5);     // REC off on track 2: its take-over waits
    REQUIRE(gui.surface().recorder().motionMoves() == 1);
    REQUIRE(gui.surface().recorder().takenOver(0, 0, 1, "track.pan"));
    blocks.run(8); // the engine drains the queue; the messages still wait

    const auto exchanges = engine.sync().stats().exchanges;
    auto swap = domain::scenes::exchangeTracks(bus.project(), 0, 0, 3); // 1 <-> 4: posted ahead of them
    REQUIRE(swap != nullptr);
    bus.execute(std::move(swap));
    REQUIRE(engine.sync().stats().exchanges > exchanges);
    swap = domain::scenes::exchangeTracks(bus.project(), 0, 1, 5); // 2 <-> 6
    REQUIRE(swap != nullptr);
    bus.execute(std::move(swap));
    frame(16);
    blocks.run(1);
    const auto& motion = engine.engine().motion();
    CHECK(motion.live(3, params::ParamId::TrackVolume, 0)); // where the model has the move now
    CHECK_FALSE(motion.live(0, params::ParamId::TrackVolume, 0));
    CHECK(motion.taken(5, params::ParamId::TrackPan));
    CHECK_FALSE(motion.taken(1, params::ParamId::TrackPan));
}

TEST_CASE("M badges: a taken-over lane's badge is dim: the accent's weak fill under a light M", "[app][motion-lanes]")
{
    gui::DrawList dl;
    gui::FocusState focus;
    const gui::TextMeasure measure;
    gui::UiContext ctx {gui::theme::palette(gui::theme::Skin::Dark), measure, 0, focus};
    const auto& p = ctx.palette;
    gui::MotionBadge::draw(dl, ctx, gui::MotionBadge::at(100, 0), gui::MotionMark::TakenOver);
    REQUIRE(dl.commands().size() == 2);
    CHECK(dl.commands()[0].argb == p.accentWeak); // the weak fill
    CHECK(dl.commands()[1].argb == p.accent);     // a light M
    dl.clear();
    gui::MotionBadge::draw(dl, ctx, gui::MotionBadge::at(100, 0), gui::MotionMark::On);
    CHECK(dl.commands()[0].argb == p.accent);
}

TEST_CASE("MOTION: TRACK MENU's SEQUENCE card underlines the shown bar's steps with recorded movement",
          "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    shell.state().skin = gui::theme::Skin::Dark;
    doc(bus).scenes[0].patterns[0].length = 32;
    auto& lanes = doc(bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.volume", 0, {{0.5, 10, {}}, {3.0, 20, {}}, {17.25, 30, {}}}));
    lanes.push_back(lane("track.pan", 0, {{5, 10, {}}}, false)); // OFF: not underlined
    lanes.push_back(lane("send.amount", 1, {{6, 10, {}}}));      // another pattern
    const auto* v = static_cast<const gui::screens::MotionView*>(host.router().view("motion"));
    REQUIRE(v != nullptr);
    CHECK(v->recordedSteps == ((std::uint64_t {1} << 0) | (std::uint64_t {1} << 3) | (std::uint64_t {1} << 17)));

    const auto& palette = gui::theme::palette(shell.state().skin);
    double now = 1000;
    const auto lines = [&] {
        gui::DrawList draw;
        shell.frame(draw, now += 1000); // past the screen's push transition (a fade and a slide)
        draw.clear();
        shell.frame(draw, now += 1000);
        std::vector<float> xs;
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == palette.accent && c.rect.h == 2 && c.rect.y == 448 + 75)
                xs.push_back(c.rect.x);
        return xs;
    };
    REQUIRE(shell.open("track.menu"));
    const float ix = 32 + 32, iw = 1016 - 64; // SEQUENCE at x 32, 1016 wide: its steps 32 lpx inside each end
    auto xs = lines();
    REQUIRE(xs.size() == 2); // steps 1 and 4 of bar 1
    CHECK(xs[0] == Catch::Approx(ix + 2));
    CHECK(xs[1] == Catch::Approx(ix + iw * 3 / 16 + 2));
    shell.state().bars.setCount(2);
    shell.state().bars.select(1);
    xs = lines();
    REQUIRE(xs.size() == 1); // step 18 = step 2 of bar 2
    CHECK(xs[0] == Catch::Approx(ix + iw / 16 + 2));
}

TEST_CASE("TRACK TYPE: a new type drops the track's recordings in the scene, one undo step, logged",
          "[app][motion-lanes]")
{
    const std::string logPath = std::string(APP_ARTIFACT_DIR) + "/motion-track-type.log";
    std::remove(logPath.c_str());
    REQUIRE(base::Log::instance().openFile(logPath));
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& values = host.shell().values();
    auto& lanes = doc(bus).scenes[0].tracks[1].motion;
    lanes.push_back(lane("track.volume", 0, {{0, 10, {}}}));
    lanes.push_back(lane("track.pan", 3, {{0, 10, {}}}));
    doc(bus).scenes[1].tracks[1].motion.push_back(lane("track.volume", 0, {{0, 10, {}}})); // another scene keeps its own
    const auto scope = host.shell().state().trackScope(2);
    const auto& track = bus.project().scenes[0].tracks[1];

    values.set("track.type", scope, static_cast<float>(model::TrackType::Midi));
    CHECK(track.type == model::TrackType::Midi);
    CHECK(track.motion.empty());
    CHECK(bus.project().scenes[1].tracks[1].motion.size() == 1);
    REQUIRE(bus.undo()); // one step: the type and its lanes
    CHECK(track.type == model::TrackType::Sample);
    CHECK(track.motion.size() == 2);
    REQUIRE(bus.redo());
    CHECK(track.motion.empty());
    values.set("track.type", scope, static_cast<float>(model::TrackType::Thru)); // no lanes left: a plain change
    CHECK(track.type == model::TrackType::Thru);

    std::ifstream in(logPath);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str().find("TRACK TYPE change: 2 motion lane(s) of track 2 dropped") != std::string::npos);
}

TEST_CASE("AUTOMATION and TRACK MENU show recorded lanes in the parameter list",
          "[app][motion-lanes]")
{
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].motionRec = true;
    bus.replaceProject(std::move(project));
    app::GuiHost gui {bus, &engine, ""};
    auto& shell = gui.shell();
    auto& values = shell.values();
    const auto scope = shell.state().trackScope(1);
    Blocks blocks {engine};
    double now = 1000;
    engine::UiFeed feed {};
    const auto frame = [&] {
        feed = engine.feed();
        gui.surface().frame(now += 16, &feed);
    };
    gui.surface().performer().toggleRecArm();
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    for (int i = 0; i < 400 && engine.feed().heardPpq < 0.5; ++i)
    {
        blocks.run(16);
        frame();
    }
    REQUIRE(engine.feed().playing);
    values.set("track.volume", scope, 64);
    values.set("env.attack", scope, 40);
    frame();

    const auto& track = bus.project().scenes[0].tracks[0];
    REQUIRE(track.motion.size() == 2);

    const auto* mv = static_cast<const gui::screens::MotionView*>(gui.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK(mv->recordedLanes == 2);
    CHECK(mv->isRecorded(static_cast<int>(model::LockSlot::Volume)));
    CHECK(mv->isRecorded(static_cast<int>(model::LockSlot::Attack)));

    const auto textsOf = [&] {
        gui::DrawList draw;
        shell.frame(draw, now += 1000);
        draw.clear();
        shell.frame(draw, now += 1000);
        std::vector<std::string> texts;
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                texts.emplace_back(draw.textOf(c));
        return texts;
    };
    const auto hasText = [](const std::vector<std::string>& texts, std::string_view needle) {
        return std::any_of(texts.begin(), texts.end(),
                           [&](const std::string& t) { return t.find(needle) != std::string::npos; });
    };

    REQUIRE(shell.open("track.menu"));
    auto menuTexts = textsOf();
    CHECK(hasText(menuTexts, "2 PARAMS"));
    CHECK_FALSE(hasText(menuTexts, "NO AUTOMATION"));

    REQUIRE(shell.open("track.motion"));
    auto motionTexts = textsOf();
    CHECK_FALSE(hasText(motionTexts, "NO AUTOMATION ON THIS TRACK"));
    CHECK(hasText(motionTexts, "VOLUME"));
    CHECK(hasText(motionTexts, "ATTACK"));

    // End the recording pass before testing CLEAR PARAMETER undo.
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Stop));
    blocks.run(4);
    frame();

    // One parameter with both a step lock and a recorded curve counts once and clears in one undo step.
    doc(bus).scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Volume, 72.0});
    mv = static_cast<const gui::screens::MotionView*>(gui.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK(mv->recordedLanes == 1);
    CHECK(gui.router().command({"motion.clear", 0, static_cast<int>(model::LockSlot::Volume), -1}));
    CHECK(track.motion.size() == 1);
    CHECK(track.motion[0].param == "env.attack");
    CHECK(bus.project().scenes[0].patterns[0].locks.empty());
    REQUIRE(bus.undo());
    CHECK(track.motion.size() == 2);
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Volume) != nullptr);

    // Recorded-only lanes without a LockSlot (e.g. CC3) also appear and clear cleanly.
    doc(bus).scenes[0].tracks[0].motion.push_back(lane("midi.cc3.p1", 0, {{0, 1000, {}}, {4, 8000, {}}}));
    motionTexts = textsOf();
    CHECK(hasText(motionTexts, "CC3 P1"));
    CHECK(gui.router().command({"motion.clear", 0, -1, 2}));
    CHECK(track.motion.size() == 2);

    // A stale recorded-only index must not clear a lane from a different pattern.
    doc(bus).scenes[0].tracks[0].motion.push_back(lane("midi.cc3.p1", 1, {{0, 1000, {}}}));
    gui.router().command({"motion.clear", 0, -1, 2});
    CHECK(track.motion.size() == 3);

    // CLEAR ALL removes every step lock and recorded lane in the current pattern as one undo step.
    {
        Area a;
        doc(a.bus).scenes[0].tracks[0].motion.push_back(lane("track.volume", 0, {{0, 10, {}}, {8, 90, {}}}));
        doc(a.bus).scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Pan, 20.0});
        REQUIRE(a.cmd("motion.confirmClearAll", 0, 2, 0));
        CHECK(a.bus.project().scenes[0].tracks[0].motion.empty());
        CHECK(a.bus.project().scenes[0].patterns[0].locks.empty());
        REQUIRE(a.bus.undo());
        CHECK(a.bus.project().scenes[0].tracks[0].motion.size() == 1);
        CHECK(a.bus.project().scenes[0].patterns[0].locks.size() == 1);
    }
}

TEST_CASE("AUTOMATION: four touch rows scroll, draw and zoom on the selected parameter", "[app][motion-lanes]")
{
    using Slot = model::LockSlot;
    using Kind = hal::ControlEvent::Kind;
    edit::CommandBus bus;
    auto& pattern = doc(bus).scenes[0].patterns[0];
    for (auto slot : {Slot::Volume, Slot::Pitch, Slot::Pan, Slot::SendAmount, Slot::Attack})
        pattern.setLock({0, 0, slot, 10.0});
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now += 1000);
    };
    const auto shows = [&](std::string_view text) {
        return std::any_of(draw.commands().begin(), draw.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == text;
        });
    };
    REQUIRE(shell.open("track.menu"));
    frame();
    tap(host, 100, 600, now); // lower edge of the 64-high AUTOMATION bar
    REQUIRE(shell.current().id == "track.motion");
    frame();
    CHECK(shows("AUTOMATION"));
    CHECK(shows("1–4 / 5"));
    CHECK_FALSE(shows("ATTACK"));

    // Bottom of row four: a name tap only selects. The next detent brings ATTACK into the same row.
    tap(host, 72, 528, now);
    CHECK(pattern.locks.size() == 5);
    shell.dispatch({Kind::Turn, hal::Control::Selector, 1}, ++now);
    frame();
    REQUIRE(shows("2–5 / 5"));
    CHECK(shows("ATTACK"));
    tap(host, 362, 528, now); // step 2, below the plot but inside the row
    const auto* point = pattern.lock(1, 0, Slot::Attack);
    REQUIRE(point != nullptr);
    CHECK(point->value == 0);
    CHECK(pattern.lock(1, 0, Slot::SendAmount) == nullptr);
    tap(host, 422, 454, now); // the gap between the third and fourth rows
    CHECK(pattern.locks.size() == 6);

    shell.dispatch({Kind::Press, hal::Control::SelectorPush}, ++now);
    frame();
    CHECK(shows("BACK: ALL PARAMETERS"));
    shell.back();
    frame();
    CHECK(shows("2–5 / 5"));
    tap(host, 1144, 584, now); // UNDO stays on the same editor
    REQUIRE(shell.current().id == "track.motion");
    frame();
    CHECK(pattern.lock(1, 0, Slot::Attack) == nullptr);
}

TEST_CASE("AUTOMATION: a stroke cannot follow a row onto another parameter, track or pattern", "[app][motion-lanes]")
{
    using Slot = model::LockSlot;
    using Touch = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    auto& scene = doc(bus).scenes[0];
    auto& pattern = scene.patterns[0];
    pattern.setLock({0, 0, Slot::Pan, 10.0});
    pattern.setLock({0, 1, Slot::Pan, 10.0});
    scene.patterns[1].setLock({0, 0, Slot::Pan, 10.0});
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    REQUIRE(shell.open("track.motion"));
    double now = 1000;
    gui::DrawList draw;
    shell.frame(draw, ++now);
    host.touch({Touch::Down, 226, 145}, ++now);
    REQUIRE(pattern.lock(1, 0, Slot::Pan) != nullptr);
    SECTION("same lane fills every step crossed")
    {
        host.touch({Touch::Move, 340, 170}, ++now);
        host.touch({Touch::Up, 340, 170}, ++now);
        for (int step = 1; step <= 4; ++step)
            CHECK(pattern.lock(step, 0, Slot::Pan) != nullptr);
        return;
    }
    SECTION("pad selects a different track") { shell.selectTrack(2); }
    SECTION("pattern switches") { shell.state().pattern = 2; }
    SECTION("a new lane takes the row") { pattern.setLock({0, 0, Slot::Volume, 90.0}); }
    host.touch({Touch::Move, 340, 170}, ++now);
    host.touch({Touch::Up, 340, 170}, ++now);
    CHECK(pattern.lock(4, 1, Slot::Pan) == nullptr);
    CHECK(scene.patterns[1].lock(4, 0, Slot::Pan) == nullptr);
    CHECK(pattern.lock(4, 0, Slot::Volume) == nullptr);
}

TEST_CASE("AUTOMATION: a pending CLEAR ALL never clears another pattern or project", "[app][motion-lanes]")
{
    edit::CommandBus bus;
    auto& scene = doc(bus).scenes[0];
    scene.patterns[0].setLock({0, 0, model::LockSlot::Volume, 10.0});
    scene.patterns[1].setLock({0, 0, model::LockSlot::Pan, 20.0});
    scene.tracks[0].motion.push_back(lane("track.pan", 1, {{0, 20, {}}}));
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    REQUIRE(shell.open("track.motion"));
    REQUIRE(host.router().command({"motion.confirmClearAll", 0, 1}));
    auto* message = dynamic_cast<gui::Message*>(shell.topPopup());
    REQUIRE(message != nullptr);
    const auto asks = [&shell](std::string_view text) {
        gui::DrawList draw;
        shell.frame(draw, 1000);
        return std::any_of(draw.commands().begin(), draw.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == text;
        });
    };
    CHECK(asks("Clear the motion of 1 parameter on track 1, this pattern?"));
    CHECK_FALSE(asks("This also clears 1 recorded take."));
    SECTION("the recorded takes of this pattern are named")
    {
        message->press(0);
        scene.tracks[0].motion.push_back(lane("track.sendAmount", 0, {{0, 20, {}}}));
        scene.tracks[0].motion.push_back(lane("midi.velocity", 0, {{0, 20, {}}})); // CLEAR ALL keeps those
        REQUIRE(host.router().command({"motion.confirmClearAll", 0, 1}));
        CHECK(asks("This also clears 1 recorded take."));
        CHECK(scene.tracks[0].motion.size() == 3);
    }
    SECTION("same pattern clears only the displayed data")
    {
        message->press(1);
        CHECK(scene.patterns[0].locks.empty());
        CHECK(scene.patterns[1].locks.size() == 1);
        CHECK(scene.tracks[0].motion.size() == 1);
        REQUIRE(bus.undo());
        CHECK(scene.patterns[0].locks.size() == 1);
    }
    SECTION("pattern changes")
    {
        shell.state().pattern = 2;
        message->press(1);
        CHECK(scene.patterns[1].locks.size() == 1);
        CHECK(scene.tracks[0].motion.size() == 1);
        CHECK(asks("Another pattern is on now. Nothing was cleared"));
    }
    SECTION("project is replaced")
    {
        auto next = model::newProject();
        next->scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Volume, 30.0});
        bus.replaceProject(std::move(next));
        message->press(1);
        CHECK(bus.project().scenes[0].patterns[0].locks.size() == 1);
    }
}

TEST_CASE("AUTOMATION and MOTION read the recorded curves once per frame", "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    const gui::screens::MotionLaneRow rows[] = {{0, "CC3 P1"}, {1, "CC3 P2"}, {2, "CC3 P3"}, {3, "CC3 P4"}};
    gui::screens::MotionLanesView view;
    view.rows = rows;
    int reads = 0;
    host.router().addView("motion.lanes", [&] {
        ++reads;
        return &view;
    });
    gui::DrawList draw;
    double now = 1000;
    REQUIRE(host.shell().open("track.motion"));
    reads = 0;
    host.shell().frame(draw, now += 1000);
    CHECK(reads == 1);
}

TEST_CASE("AUTOMATION: edit a recorded take as a clip without changing its other substeps or adding locks",
          "[app][motion-lanes][clip-focus]")
{
    edit::CommandBus bus;
    auto& scene = doc(bus).scenes[0];
    auto& track = scene.tracks[0];
    track.motionRec = false;
    track.motion.push_back(lane("track.volume", 0, {{0, 24, {}}, {0.5, 30, {}}, {2, 64, {}}, {2.75, 90, {}}}));
    track.motion.push_back(lane("track.pan", 0, {{0, -4, {}}, {3, 3, {}}}));
    track.motion.push_back(lane("track.volume", 1, {{1, 44, {}}}));
    const auto before = track.motion;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    REQUIRE(shell.open("track.motion"));
    gui::DrawList draw;
    double now = 1000;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now += 300);
    };
    const auto shows = [&](std::string_view text) {
        return std::ranges::any_of(draw.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == text;
        });
    };
    frame();
    frame();
    CHECK(shows("CLIPS"));
    CHECK(shows("FOCUS"));
    CHECK(shows("PAN"));
    tap(host, 682, 180, now); // FOCUS
    frame();
    REQUIRE(shows("GRID"));
    CHECK_FALSE(shows("PAN"));
    tap(host, 194, 534, now); // step 2 near the bottom of what used to be row four
    frame();
    CHECK(shows("STEP 02"));
    CHECK(track.motion == before);
    using Kind = hal::ControlEvent::Kind;
    shell.dispatch({Kind::Turn, hal::Control::Knob2, 1}, ++now);
    frame();
    REQUIRE(track.motion[0].points.size() == 5);
    const auto at = std::ranges::find(track.motion[0].points, 1.0, &model::MotionPoint::position);
    REQUIRE(at != track.motion[0].points.end());
    CHECK(at->value > 30);
    CHECK(at->value < 64);
    CHECK(scene.patterns[0].locks.empty());
    CHECK(track.motion[1] == before[1]);
    CHECK(track.motion[2] == before[2]);
    REQUIRE(bus.undo());
    CHECK(track.motion == before);
    frame();

    // A swipe across two steps is one undo. It replaces the selected intervals only.
    using Touch = hal::TouchEvent::Kind;
    host.touch({Touch::Down, 84, 325}, ++now);
    host.touch({Touch::Move, 122, 173}, ++now);
    host.touch({Touch::Up, 122, 173}, ++now);
    frame();
    REQUIRE(track.motion[0].points.size() == 4);
    CHECK(std::ranges::count(track.motion[0].points, 0.5, &model::MotionPoint::position) == 0);
    CHECK(std::ranges::count(track.motion[0].points, 2.75, &model::MotionPoint::position) == 1);
    CHECK(track.motion[1] == before[1]);
    REQUIRE(bus.undo());
    CHECK(track.motion == before);
    frame();
    tap(host, 1210, 180, now); // next clip, same step
    frame();
    CHECK(shows("STEP 02"));
    tap(host, 1120, 285, now); // disable PAN while focused
    frame();
    CHECK_FALSE(track.motion[1].enabled);
    CHECK(track.motion[0].enabled);
    shell.back();
    frame();
    CHECK(shell.current().id == "track.motion");
    CHECK(shows("FOCUS"));
    CHECK(shows("PAN"));
}


TEST_CASE("AUTOMATION: PLUGIN steps leave only mixer locks in the lane and step counts", "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    auto& scene = doc(bus).scenes[0];
    scene.tracks[0].type = model::TrackType::Plugin;
    for (int s = 0; s < 4; ++s)
    {
        scene.patterns[0].setLock({static_cast<std::uint8_t>(s), 0, model::LockSlot::MidiNote, 60.0 + s});
        scene.patterns[0].setLock({static_cast<std::uint8_t>(s), 0, model::LockSlot::MidiLength, 1.0});
    }
    scene.patterns[0].setLock({4, 0, model::LockSlot::Volume, 80.0});
    scene.patterns[0].setLock({5, 0, model::LockSlot::Pan, 20.0});
    // A lock on a removed effect counts neither as a parameter nor as a step.
    scene.patterns[0].setLock({6, 0, model::LockSlot::Fx1P1, 0.5});

    const auto* mv = static_cast<const gui::screens::MotionView*>(host.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::MidiNote)));
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::MidiLength)));
    CHECK(mv->lane(static_cast<int>(model::LockSlot::Volume)));
    CHECK(mv->lane(static_cast<int>(model::LockSlot::Pan)));
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::Fx1P1)));
    CHECK(mv->stepsMask.count() == 2);

    double now = 1000;
    const auto textsOf = [&] {
        gui::DrawList draw;
        shell.frame(draw, now += 1000);
        draw.clear();
        shell.frame(draw, now += 1000);
        std::vector<std::string> texts;
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                texts.emplace_back(draw.textOf(c));
        return texts;
    };
    const auto hasText = [](const std::vector<std::string>& texts, std::string_view needle) {
        return std::any_of(texts.begin(), texts.end(),
                           [&](const std::string& t) { return t.find(needle) != std::string::npos; });
    };

    REQUIRE(shell.open("track.menu"));
    const auto menuTexts = textsOf();
    CHECK(hasText(menuTexts, "2 PARAMS · 2 STEPS"));
    CHECK_FALSE(hasText(menuTexts, "NO AUTOMATION"));

    REQUIRE(shell.open("track.motion"));
    const auto motionTexts = textsOf();
    CHECK_FALSE(hasText(motionTexts, "NO AUTOMATION ON THIS TRACK"));
    CHECK_FALSE(hasText(motionTexts, "NOTE"));
    CHECK_FALSE(hasText(motionTexts, "LENGTH"));
    CHECK(hasText(motionTexts, "VOLUME"));
    CHECK(hasText(motionTexts, "PAN"));

    scene.patterns[0].setLock({0, 0, model::LockSlot::Note8, 12.0});
    mv = static_cast<const gui::screens::MotionView*>(host.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::Note8)));
    scene.patterns[0].setLock({0, 0, model::LockSlot::NoteVel2, 0.5}); // a chord note's own values: note data too
    scene.patterns[0].setLock({0, 0, model::LockSlot::NoteLen8, 0.5});
    mv = static_cast<const gui::screens::MotionView*>(host.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::NoteVel2)));
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::NoteLen8)));
    scene.tracks[0].type = model::TrackType::As1;
    mv = static_cast<const gui::screens::MotionView*>(host.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::MidiNote)));
    CHECK_FALSE(mv->lane(static_cast<int>(model::LockSlot::Note8)));
}

TEST_CASE("AUTOMATION: overview step counts follow the active pattern length", "[app][motion-lanes]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& scene = doc(bus).scenes[0];
    auto& pattern = scene.patterns[0];
    pattern.length = base::kStepsPerBar;
    const auto later = static_cast<std::uint8_t>(2 * base::kStepsPerBar - 1);
    pattern.setLock({0, 0, model::LockSlot::Volume, 90.0});
    pattern.setLock({later, 0, model::LockSlot::Volume, 80.0});
    scene.tracks[0].motion.push_back(lane("track.volume", 0, {{2, 70, {}}, {later, 60, {}}}));

    const auto view = [&] { return static_cast<const gui::screens::MotionView*>(host.router().view("motion")); };
    const auto* mv = view();
    REQUIRE(mv != nullptr);
    CHECK(mv->lane(static_cast<int>(model::LockSlot::Volume)));
    CHECK(mv->recordedLanes == 0); // the step and recorded lanes for VOLUME count once
    CHECK(mv->stepsMask.count() == 1);
    CHECK_FALSE(mv->stepsMask[later]);
    CHECK(mv->recordedSteps.count() == 1);
    CHECK_FALSE(mv->recordedSteps[later]);

    pattern.length = 2 * base::kStepsPerBar;
    mv = view();
    REQUIRE(mv != nullptr);
    CHECK(mv->stepsMask[later]);
    CHECK(mv->recordedSteps[later]);
}

TEST_CASE("Recorded notes and written chords survive clearing automation", "[app][motion-lanes][chord-mode]")
{
    using Slot = model::LockSlot;
    Area a;
    auto& scene = doc(a.bus).scenes[0];
    auto& track = scene.tracks[0];
    track.type = model::TrackType::Midi;
    track.motionRec = true;
    auto& pattern = scene.patterns[0];
    domain::Recorder recorder(a.bus);
    engine::EngineEvent event;
    event.kind = engine::EngineEvent::Kind::RecordedHit;
    event.origin = engine::EngineEvent::kOriginMidi;
    event.pitched = true;
    event.track = event.scene = event.pattern = event.step = 0;
    event.value = 93;
    REQUIRE(recorder.onEvent(event, 0, 0));
    event.semitones = 7;
    REQUIRE(recorder.onEvent(event, 0, 0));
    event.kind = engine::EngineEvent::Kind::RecordedLength;
    event.amount = 2.5f;
    REQUIRE(recorder.onEvent(event, 0, 0));
    recorder.update(false, false);
    REQUIRE(pattern.lock(0, 0, Slot::Note2));
    REQUIRE(pattern.lock(0, 0, Slot::MidiVelocity));
    REQUIRE(pattern.lock(0, 0, Slot::MidiLength));
    REQUIRE(domain::chords::write(a.bus, {}, 3, {48, 52, 55, 59, 62, 65, 67, 71}, -12, 91, 3));
    const auto notes = pattern;
    const auto motion = [&] { return static_cast<const gui::screens::MotionView*>(a.router.view("motion")); };
    const auto* view = motion();
    REQUIRE(view);
    CHECK(view->lanes == 0);
    CHECK(view->lanesHi == 0);
    CHECK(view->stepsMask.none());
    CHECK(view->recordedLanes == 0);
    for (const auto& lock : notes.locks)
    {
        const int slot = static_cast<int>(lock.slot);
        CHECK(std::none_of(view->slots.begin(), view->slots.end(), [slot](auto s) { return s.slot == slot; }));
        CHECK_FALSE(a.cmd("motion.addLane", 0, slot));
        CHECK_FALSE(a.cmd("motion.clearStep", 0, slot, lock.step));
        CHECK_FALSE(a.cmd("motion.clear", 0, slot));
    }
    for (auto key : {"midi.note", "midi.note8", "midi.length", "midi.velocity", "midi.strum"})
        CHECK_FALSE(domain::scenes::recordMotionPoint(a.bus.project(), 0, 0, 0, key, 2, 1));
    REQUIRE(a.bus.execute(domain::scenes::recordMotionPoint(a.bus.project(), 0, 0, 0, "midi.pitchBend", 2, 100)));
    pattern.setLock({3, 0, Slot::Aftertouch, 80});
    CHECK(motion()->lane(static_cast<int>(Slot::Aftertouch)));
    CHECK(motion()->recordedLanes == 1);
    REQUIRE(a.cmd("motion.confirmClearAll", 0, 2));
    CHECK(pattern == notes);
    CHECK(track.motion.empty());
    REQUIRE(a.bus.undo());
    CHECK(pattern.lock(3, 0, Slot::Aftertouch));
    CHECK(track.motion.size() == 1);
}
