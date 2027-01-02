// DECK tracks in the application's wiring (app/DeckHost.h): BROWSE puts a song on the track in one undo step, the
// host opens it on a worker, streams it and installs its player; the model is followed over undo, scenes, a track
// exchange and another project; two songs are open at most; and the TRACK MENU of a DECK track plays and seeks it.
#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/XyPad.h"
#include "app/views/Areas.h"

#include "base/threads/ThreadMap.h"
#include "domain/SampleEdits.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/utility/SongDataView.h"
#include "model/Project.h"
#include "services/library/StreamScheduler.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <latch>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using Load = app::DeckStatus::Load;

namespace
{
void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

// A mono 16-bit 44.1 kHz WAV: a sine at half scale (little-endian host).
void writeTone(const fs::path& file, int frames, double hz)
{
    std::ofstream f(file, std::ios::binary);
    f.write("RIFF", 4);
    put32(f, static_cast<std::uint32_t>(36 + frames * 2));
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, 1);
    put32(f, 44100);
    put32(f, 44100 * 2);
    put16(f, 2);
    put16(f, 16);
    f.write("data", 4);
    put32(f, static_cast<std::uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i)
        put16(f, static_cast<std::uint16_t>(
                     static_cast<std::int16_t>(16000.0 * std::sin(2.0 * 3.14159265358979 * hz * i / 44100.0))));
}

fs::path folder(const char* name)
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / name;
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "one.wav", 220500, 220); // 5 s
    writeTone(lib / "Samples" / "two.wav", 441000, 330);
    writeTone(lib / "Samples" / "three.wav", 132300, 440);
    std::ofstream(lib / "Samples" / "broken.wav", std::ios::binary) << "RIFF____WAVE, or so it says";
    return lib;
}

struct Rig
{
    explicit Rig(const char* name)
        : lib(folder(name)), samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; }), engine(2, 0, 44100),
          decks(std::make_unique<app::DeckHost>(bus, engine.bridge(), samples.workers(), base::threads::ThreadMap {},
                                                [this] { return samples.tracks().roots(); }, app::DeckHost::Occupied {},
                                                lib / "Songs", &scheduler))
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        engine.sync().addExchangeHook([this](int s, int a, int b) { decks->exchange(s, a, b); });
        engine.sync().installProject(bus.project());
        run(16);
    }
    ~Rig()
    {
        bus.setApplyHook({});
        decks.reset();
        samples.detach();
    }
    // UI frames with one device period each; the peak of MAIN L.
    float run(int frames)
    {
        float peak = 0;
        for (int i = 0; i < frames; ++i)
        {
            const auto f = engine.feed();
            decks->follow(f.scene, f.pendingScene);
            decks->install();
            float* outs[] = {left.data(), right.data()};
            hal::AudioIO io;
            io.outputs = std::span<float* const>(outs, 2);
            io.frames = 256;
            engine.process(io);
            engine.collect();
            samples.frame();
            for (float v : left)
                peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
    // No faster than the SP-16 plays: the song is decoded at the pace of a machine that does.
    void play(int frames)
    {
        for (int i = 0; i < frames; ++i)
        {
            run(1);
            std::this_thread::sleep_for(std::chrono::microseconds(5805));
        }
    }
    template <typename Done> bool wait(Done done)
    {
        for (int i = 0; i < 3000; ++i)
        {
            samples.workers().drain();
            run(1);
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    const model::Track& track(int scene, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
    }
    app::DeckStatus status(int t, int scene = 0) const { return decks->status(scene, t); }
    bool ready(int t, int scene = 0)
    {
        return wait([&] { return status(t, scene).load == Load::Ready && ! status(t, scene).waiting; });
    }
    // DECK tracks of scene 1 (and more scenes) as a project that has them already.
    void project(const std::vector<std::pair<int, std::string>>& songs, int scenes = 1)
    {
        auto p = std::make_unique<model::Project>(bus.project());
        for (const auto& [t, name] : songs)
        {
            if (p->sample("song:" + name) == nullptr)
                p->samples.push_back({"song:" + name, "$Lib/Samples/" + name + ".wav", name, {}});
            for (int s = 0; s < scenes; ++s)
            {
                auto& x = p->scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
                x.type = model::TrackType::Deck;
                x.deck.song = "song:" + name;
            }
        }
        bus.replaceProject(std::move(p));
    }
    void scene(int s)
    {
        REQUIRE(engine.bridge().post(
            engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(s), 0}));
        REQUIRE(wait([&] { return engine.feed().scene == s; }));
    }

    fs::path lib;
    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
    // Read-ahead and analysis share a thread across both decks. Keep the real work and the wait limit, but skip
    // the sleeps that protect live audio. The service tests exercise the scheduler's normal pacing.
    services::library::StreamScheduler scheduler {base::threads::ThreadMap {},
                                                  {.aheadRate = {.restNs = 0}, .backgroundRate = {.restNs = 0}}};
    std::unique_ptr<app::DeckHost> decks;
    std::vector<float> left = std::vector<float>(256), right = std::vector<float>(256);
};
} // namespace

TEST_CASE("app: a project waits for DECK audio, but a broken song cannot hold it open", "[app][deck][boot-deck]")
{
    Rig r("deck-boot-ready");
    r.project({{0, "one"}, {1, "broken"}});
    CHECK_FALSE(r.decks->projectReady());
    r.decks->follow(0, -1);
    r.decks->install();
    r.samples.workers().drain();
    REQUIRE(r.status(0).load == Load::Ready);
    CHECK_FALSE(r.decks->projectReady()); // opened but not yet installed
    REQUIRE(r.wait([&] { return r.decks->projectReady(); }));
    CHECK_FALSE(r.status(0).waiting);
    CHECK(r.status(1).load == Load::Failed);
}

TEST_CASE("app: a song is loaded onto a DECK track in one undo step, and plays", "[app][deck]")
{
    Rig rig("decks-load");
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[2].type = model::TrackType::Deck;
    rig.bus.replaceProject(std::move(p));
    rig.run(4);
    CHECK(rig.status(2).load == Load::Empty);

    std::string why;
    const auto load = [&](const char* name) {
        rig.decks->load(0, 2, rig.lib / "Samples" / name, [&](const base::Error& e) { why = e.message; });
        rig.samples.workers().drain();
    };
    load("one.wav");
    REQUIRE(rig.ready(2));
    CHECK(why.empty());
    const auto id = rig.track(0, 2).deck.song;
    CHECK(id.starts_with("song:"));
    REQUIRE(rig.bus.project().sample(id) != nullptr);
    CHECK(rig.bus.project().sample(id)->path == "$Lib/Samples/one.wav");
    CHECK(rig.status(2).name == "one");
    CHECK(rig.status(2).frames == 220500);
    CHECK(rig.run(20) < 1e-6f); // loaded, not started

    rig.decks->setPlaying(0, 2, true);
    CHECK(rig.run(40) > 0.05f);
    CHECK(rig.status(2).playing);
    CHECK(rig.status(2).position > 9000);

    // A file that is no song leaves the one that plays alone.
    load("broken.wav");
    CHECK_FALSE(why.empty());
    CHECK(rig.track(0, 2).deck.song == id);
    CHECK(rig.run(20) > 0.05f);

    // The next song takes its place, stopped at its start; undo brings the first back, and once more an empty deck.
    load("two.wav");
    REQUIRE(rig.wait([&] { return rig.status(2).name == "two" && rig.status(2).load == Load::Ready; }));
    CHECK_FALSE(rig.status(2).playing);
    CHECK(rig.status(2).position == 0);
    rig.run(20);
    CHECK(rig.run(10) < 1e-6f);
    REQUIRE(rig.bus.undo());
    CHECK(rig.track(0, 2).deck.song == id);
    REQUIRE(rig.ready(2));
    CHECK(rig.status(2).name == "one");
    REQUIRE(rig.bus.undo());
    rig.run(4);
    CHECK(rig.status(2).load == Load::Empty);
    CHECK_FALSE(rig.bus.canUndo());
    CHECK(rig.engine.sync().stats().failed == 0);
}

TEST_CASE("app: of two songs chosen in a row for a deck the last one is loaded", "[app][deck]")
{
    Rig rig("decks-race");
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[2].type = model::TrackType::Deck;
    rig.bus.replaceProject(std::move(p));
    for (const auto* name : {"two.wav", "one.wav", "three.wav"})
        rig.decks->load(0, 2, rig.lib / "Samples" / name, {});
    REQUIRE(rig.wait([&] { return rig.status(2).load == Load::Ready; }));
    CHECK(rig.status(2).name == "three");
    REQUIRE(rig.bus.undo());
    CHECK_FALSE(rig.bus.canUndo()); // the others never reached the project
}

TEST_CASE("app: TEMPO follows the parameter, and a seek waits for nothing in the interface", "[app][deck]")
{
    Rig rig("decks-tempo");
    rig.project({{0, "two"}});
    REQUIRE(rig.ready(0));
    rig.decks->setPlaying(0, 0, true);
    rig.play(50);
    const auto a = rig.status(0).position;
    rig.play(50);
    const auto normal = rig.status(0).position - a;
    CHECK(normal == 50 * 256);
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::DeckTempo,
                                               base::Scope::ofTrack(base::SceneIndex(0), base::TrackIndex(0)), 50.0)));
    rig.play(20); // the glide
    const auto b = rig.status(0).position;
    rig.play(50);
    CHECK(static_cast<double>(rig.status(0).position - b) == Catch::Approx(1.5 * 50 * 256).epsilon(0.01));
    rig.decks->seek(0, 0, 300000);
    CHECK(rig.status(0).position == 300000);
    REQUIRE(rig.wait([&] { return rig.status(0).position > 300000; }));
}

TEST_CASE("app: two decks are open at once; a third says so and stays silent", "[app][deck]")
{
    Rig rig("decks-two");
    rig.project({{1, "one"}, {4, "two"}, {9, "three"}});
    REQUIRE(rig.ready(1));
    REQUIRE(rig.ready(4));
    rig.run(10);
    CHECK(rig.status(9).load == Load::Failed);
    CHECK_FALSE(rig.status(9).error.empty());
    rig.decks->setPlaying(0, 9, true); // nothing to play
    CHECK(rig.run(20) < 1e-6f);
    rig.decks->setPlaying(0, 1, true);
    const auto one = rig.run(60);
    rig.decks->setPlaying(0, 4, true);
    const auto both = rig.run(60);
    CHECK(one > 0.05f);
    CHECK(both > 1.3f * one);
}

TEST_CASE("app: a song goes on into a scene that has it too; a scene's own songs take the places", "[app][deck][scene]")
{
    Rig rig("decks-scenes");
    rig.project({{1, "one"}}, 2);
    {
        auto p = std::make_unique<model::Project>(rig.bus.project());
        p->samples.push_back({"song:two", "$Lib/Samples/two.wav", "two", {}});
        p->samples.push_back({"song:three", "$Lib/Samples/three.wav", "three", {}});
        p->scenes[2].tracks[1].type = p->scenes[2].tracks[2].type = model::TrackType::Deck;
        p->scenes[2].tracks[1].deck.song = "song:two";
        p->scenes[2].tracks[2].deck.song = "song:three";
        rig.bus.replaceProject(std::move(p));
    }
    REQUIRE(rig.ready(1));
    rig.decks->setPlaying(0, 1, true);
    rig.run(50);
    const auto before = rig.status(1).position;
    rig.scene(1);
    CHECK(rig.run(20) > 0.05f);
    CHECK(rig.status(1, 1).playing);
    CHECK(rig.status(1, 1).position > before);
    rig.scene(2); // needs both places: the first song is closed
    REQUIRE(rig.ready(1, 2));
    REQUIRE(rig.ready(2, 2));
    CHECK(rig.status(1, 2).name == "two");
    CHECK_FALSE(rig.status(1, 2).playing);
    rig.run(20);
    CHECK(rig.run(10) < 1e-6f);
}

TEST_CASE("app: a deck moves with its track, leaves with its type and with its project", "[app][deck]")
{
    Rig rig("decks-follow");
    rig.project({{1, "one"}});
    REQUIRE(rig.ready(1));
    rig.decks->setPlaying(0, 1, true);
    rig.run(50);
    const auto at = rig.status(1).position;
    REQUIRE(rig.bus.execute(domain::scenes::exchangeTracks(rig.bus.project(), 0, 1, 6)));
    CHECK(rig.run(20) > 0.05f); // the song plays on, on track 7
    CHECK(rig.status(1).load == Load::Empty);
    CHECK(rig.status(6).playing);
    CHECK(rig.status(6).position > at);

    const auto type = [&](model::TrackType t) {
        return rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                  base::Scope::ofTrack(base::SceneIndex(0), base::TrackIndex(6)),
                                                  static_cast<double>(t)));
    };
    REQUIRE(type(model::TrackType::Sample));
    rig.run(20);
    CHECK(rig.run(10) < 1e-6f);
    CHECK(rig.status(6).load == Load::Empty);
    REQUIRE(type(model::TrackType::Deck)); // the song is still the track's
    REQUIRE(rig.ready(6));

    rig.bus.replaceProject(model::newProject());
    rig.run(8);
    CHECK(rig.engine.engine().instrument(0, 6) == nullptr);
}

TEST_CASE("app: a song whose file comes back while it is being opened is opened again", "[app][deck]")
{
    Rig rig("decks-back");
    const auto file = rig.lib / "Samples" / "one.wav";
    fs::rename(file, rig.lib / "away.wav");
    rig.project({{1, "one"}});
    const auto feed = rig.engine.feed();
    rig.decks->follow(feed.scene, feed.pendingScene); // it is opened
    const auto opened = std::make_shared<std::latch>(rig.samples.workers().threads() + 1);
    for (int i = 0; i < rig.samples.workers().threads(); ++i)
        rig.samples.workers().run([opened] { opened->arrive_and_wait(); });
    opened->arrive_and_wait(); // every worker is past it: it was not there, and nobody has heard yet
    REQUIRE(rig.status(1).load == Load::Loading);
    fs::rename(rig.lib / "away.wav", file);
    rig.decks->retry();
    CHECK(rig.ready(1));
}

TEST_CASE("app: a song whose file is missing says so and is opened once it is back", "[app][deck]")
{
    Rig rig("decks-missing");
    const auto file = rig.lib / "Samples" / "one.wav";
    fs::rename(file, rig.lib / "away.wav");
    rig.project({{1, "one"}});
    REQUIRE(rig.wait([&] { return rig.status(1).load == Load::Failed; }));
    CHECK_FALSE(rig.status(1).error.empty());
    CHECK(rig.status(1).name == "one");
    rig.decks->retry(); // still away
    REQUIRE(rig.wait([&] { return rig.status(1).load == Load::Failed; }));
    fs::rename(rig.lib / "away.wav", file);
    rig.decks->retry();
    REQUIRE(rig.ready(1));
}

TEST_CASE("app: a deck says which stick it needs while its song is open", "[app][deck]")
{
    Rig r("deck_stick");
    CHECK_FALSE(r.decks->openFrom(r.lib));
    r.project({{2, "one"}});
    r.run(1);
    CHECK(r.decks->openFrom(r.lib)); // from the moment it is being opened
    REQUIRE(r.ready(2));
    CHECK(r.decks->openFrom(r.lib));
    CHECK_FALSE(r.decks->openFrom(r.lib / "Songs"));
    CHECK_FALSE(r.decks->openFrom(r.lib.parent_path() / "deck_sti")); // a folder, not the start of a name
    r.bus.replaceProject(std::make_unique<model::Project>());
    CHECK(r.wait([&] { return ! r.decks->openFrom(r.lib); }));
}

TEST_CASE("app: BROWSE loads the song, and the DECK track's screen plays it and jumps", "[app][deck][track-menu]")
{
    Rig rig("decks-screen");
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[0].type = model::TrackType::Deck;
    rig.bus.replaceProject(std::move(p));
    app::AppContext context;
    context.samples = &rig.samples;
    context.decks = rig.decks.get();
    // On the heap: with the hosts and the interface all on the stack, the exception of a failing check ended the program
    // instead of the test.
    const auto interface = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, context);
    auto& host = *interface;
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        rig.run(2);
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto finger = [&](hal::TouchEvent::Kind kind, float x, float y) {
        host.touch({kind, static_cast<int>(std::lround(x / gui::touch::kToCanvas)),
                    static_cast<int>(std::lround(y / gui::touch::kToCanvas))}, ++now);
    };
    const auto tap = [&](float x, float y) {
        finger(hal::TouchEvent::Kind::Down, x, y);
        finger(hal::TouchEvent::Kind::Up, x, y);
        draw();
    };
    const auto drew = [&](std::string_view text) {
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text;
        });
    };
    const auto push = [&] {
        host.control({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++now);
        draw();
    };

    REQUIRE(shell.open("track.menu"));
    draw();
    CHECK(drew("DECK"));
    CHECK(drew("NO SONG"));
    CHECK(drew("SEQUENCE"));
    push(); // an empty deck asks for a song
    CHECK(shell.current().id == "track.browse");

    const auto row = [&](std::string_view name) {
        const auto* v = shell.viewAs<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < v->rows.size(); ++i)
            if (v->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(row("Library") >= 0);
    REQUIRE(shell.command({"browse.toggle", row("Library")})); // folders are read on a worker
    REQUIRE(rig.wait([&] { return row("Samples") >= 0; }));
    REQUIRE(shell.command({"browse.toggle", row("Samples")}));
    REQUIRE(rig.wait([&] { return row("one.wav") >= 0; }));
    REQUIRE(shell.command({"browse.load", 0, row("one.wav"), 0}));
    REQUIRE(rig.ready(0));

    REQUIRE(shell.open("track.menu"));
    draw();
    CHECK(drew("PAUSED"));
    CHECK(drew("PLAY"));
    CHECK(drew("0:00.0"));
    CHECK(drew("-0:05.0"));
    tap(664, 204);
    draw();
    CHECK(rig.status(0).playing);
    CHECK(drew("PLAYING"));
    CHECK(drew("PAUSE"));

    // A finger on the whole song aims, the lift jumps.
    constexpr float middle = 464, whole = 456, near = 350;
    finger(hal::TouchEvent::Kind::Down, 60, whole);
    finger(hal::TouchEvent::Kind::Move, middle, whole);
    draw();
    CHECK(rig.status(0).position < 60000);
    finger(hal::TouchEvent::Kind::Up, middle, whole);
    CHECK(rig.status(0).position == Catch::Approx(110250).margin(400));
    tap(664, 204); // PAUSE
    draw();
    CHECK_FALSE(rig.status(0).playing);

    // SEEK: a second a detent, a twentieth with SHIFT.
    const auto from = rig.status(0).position;
    host.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, ++now);
    CHECK(rig.status(0).position == Catch::Approx(from + 44100).margin(2));

    // The song selected by a tap opens DECK by a second one, where a finger holds the song and moves it.
    tap(middle, near);
    CHECK(shell.current().id == "track.menu");
    tap(middle, near);
    REQUIRE(shell.current().id == gui::screens::kDeckScreen);
    REQUIRE(shell.command({gui::screens::kDeckRestart}));
    REQUIRE(rig.wait([&] { return ! rig.status(0).waiting; }));
    draw();
    finger(hal::TouchEvent::Kind::Down, 700, 270);
    rig.run(60);
    CHECK_FALSE(rig.status(0).held); // it may be a tap
    draw();
    rig.run(60);
    CHECK(rig.status(0).held); // it stayed
    draw();
    CHECK(drew("SCRATCH"));
    finger(hal::TouchEvent::Kind::Move, 700 - 12 - 96, 270); // it sets off, then 60 pixels, half a second
    rig.run(200);
    CHECK(rig.status(0).position == Catch::Approx(22080).margin(400));
    finger(hal::TouchEvent::Kind::Up, 700 - 12 - 96, 270);
    rig.run(60);
    draw();
    CHECK_FALSE(rig.status(0).held);

    // CUE and a hand end on the track they began on, also when one without a song is selected by then.
    for (const auto id : {gui::screens::kDeckGrab, gui::screens::kDeckCue})
    {
        CAPTURE(id);
        const auto on = [&] { return id == gui::screens::kDeckGrab ? rig.status(0).held : rig.status(0).cueing; };
        REQUIRE(shell.command({gui::screens::kDeckRestart}));
        rig.run(60);
        REQUIRE(rig.wait([&] { return ! rig.status(0).waiting; }));
        REQUIRE(shell.command({id, 1}));
        rig.run(60);
        CHECK(on());
        shell.state().selectedTrack = 9;
        CHECK_FALSE(shell.command({id, 1}));
        CHECK(shell.command({id, 0}));
        rig.run(60);
        CHECK_FALSE(on());
        shell.state().selectedTrack = 1;
    }

    // A hot cue and QUANTIZE by their keys: the project has them.
    tap(16 + 52, 515);
    draw();
    REQUIRE(rig.track(0, 0).deck.hotCues.size() == 1);
    CHECK(rig.track(0, 0).deck.hotCues[0].pad == 0);
    const bool quantized = rig.track(0, 0).deck.quantize;
    const auto key = [](int i) { return 62.4f + 118.4f * static_cast<float>(i); };
    tap(key(4), 445);
    CHECK(rig.track(0, 0).deck.quantize != quantized);
    tap(key(5), 445); // JOG: NUDGE
    CHECK(rig.track(0, 0).deck.nudge);
    tap(key(6), 445); // STRIP: SEARCH
    draw();
    CHECK(rig.decks->strip(0) == app::DeckHost::Strip::Search);

    // Its pad plays while a finger is on it, and lets go with it.
    finger(hal::TouchEvent::Kind::Down, 1100, 540);
    rig.run(8);
    CHECK(rig.status(0).padActive);
    finger(hal::TouchEvent::Kind::Up, 1100, 540);
    rig.run(200);
    CHECK_FALSE(rig.status(0).padActive);

    // Its name brings the pad's knobs, a second tap its page.
    tap(1000, 430);
    CHECK(drew("DRY / WET"));
    CHECK_FALSE(drew("SEEK"));
    tap(1000, 430);
    CHECK(shell.current().id == gui::screens::kDeckXyScreen);
}

TEST_CASE("app: SONG DATA lists what is kept and deletes it for good", "[app][deck]")
{
    Rig rig("decks-song-data");
    auto p = std::make_unique<model::Project>();
    for (const int t : {2, 5})
        p->scenes[0].tracks[static_cast<std::size_t>(t)].type = model::TrackType::Deck;
    rig.bus.replaceProject(std::move(p));
    rig.run(4);
    app::AppContext context;
    context.samples = &rig.samples;
    context.decks = rig.decks.get();
    const auto interface = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, context);
    auto& shell = interface->shell();
    using View = gui::screens::SongDataView;
    const auto view = [&]() -> const View& { return *shell.viewAs<View>(gui::screens::kSongDataView); };
    const auto listed = [&] {
        REQUIRE(shell.command({gui::screens::kSongDataRead}));
        return rig.wait([&] { return view().ready; });
    };
    REQUIRE(listed());
    CHECK(view().songs.empty());
    CHECK_FALSE(shell.command({gui::screens::kSongDataDelete}));

    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.wait([&] { return rig.status(2).analysed && rig.status(5).analysed; }));
    rig.decks->hotCue(0, 5, 0);
    rig.run(8);
    rig.bus.replaceProject(std::make_unique<model::Project>()); // both are kept as they leave
    rig.run(4);
    rig.samples.workers().drain();
    fs::remove(rig.lib / "Samples" / "two.wav");
    REQUIRE(listed());
    REQUIRE(view().songs.size() == 2);
    const auto& one = view().songs[0];
    const auto& two = view().songs[1];
    CHECK((one.name == "one" && two.name == "two")); // though the project that named them is gone
    CHECK((one.found && ! one.loaded && one.hotCues == 0 && one.seconds == Catch::Approx(5.0)));
    CHECK((! two.found && two.hotCues == 1 && two.bytes > 1000));

    REQUIRE(shell.command({gui::screens::kSongDataMarkAll, View::NotFound}));
    CHECK((! one.marked && two.marked));
    REQUIRE(shell.command({gui::screens::kSongDataDelete}));
    REQUIRE(rig.wait([&] { return view().ready; }));
    REQUIRE(view().songs.size() == 1);
    CHECK(rig.decks->songs()->list().size() == 1);
    CHECK(rig.decks->songs()->list()[0].data.frames == 220500);
    CHECK(std::distance(fs::directory_iterator(rig.lib / "Songs"), fs::directory_iterator {}) == 2); // .song and .wave
}

namespace
{
// An empty project whose tracks 3 and 6 of scene 1 are decks.
void twoDecks(Rig& rig)
{
    auto p = std::make_unique<model::Project>();
    for (const int t : {2, 5})
        p->scenes[0].tracks[static_cast<std::size_t>(t)].type = model::TrackType::Deck;
    rig.bus.replaceProject(std::move(p));
    rig.run(4);
}
} // namespace

TEST_CASE("app: cues set on a deck are the project's, and the song has them wherever it is loaded", "[app][deck]")
{
    Rig rig("decks-cues");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    rig.decks->seek(0, 2, 100000);
    rig.run(20);
    rig.decks->hotCue(0, 2, 3); // an empty one: set here
    rig.decks->cue(0, 2, true); // paused elsewhere than on the cue point: it moves here
    rig.decks->cue(0, 2, false);
    rig.run(8);
    const auto& deck = rig.track(0, 2).deck;
    REQUIRE(deck.hotCues.size() == 1);
    CHECK(deck.hotCues[0].pad == 3);
    CHECK(deck.hotCues[0].frame == 100000);
    CHECK(deck.cue == 100000);

    // Undo and redo reach the player.
    REQUIRE(rig.bus.undo());
    REQUIRE(rig.bus.undo());
    rig.run(4);
    CHECK(rig.track(0, 2).deck.hotCues.empty());
    rig.decks->seek(0, 2, 200000);
    rig.run(20);
    rig.decks->hotCue(0, 2, 3); // empty again: set, not played from
    rig.run(8);
    REQUIRE(rig.track(0, 2).deck.hotCues.size() == 1);
    CHECK(rig.track(0, 2).deck.hotCues[0].frame == 200000);
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    rig.run(70); // it is kept after about a second
    rig.samples.workers().drain();
    CHECK(rig.decks->songs()->list().size() == 1);

    // Another project, another track.
    twoDecks(rig);
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    rig.samples.workers().drain();
    rig.run(1);
    REQUIRE(rig.status(5).load == Load::Ready);
    CHECK(rig.status(5).analysed); // at once
    CHECK(rig.status(5).peaks->known() == rig.status(5).peaks->count());
    REQUIRE(rig.track(0, 5).deck.hotCues.size() == 1);
    CHECK(rig.track(0, 5).deck.hotCues[0].frame == 200000);
    REQUIRE(rig.ready(5));
    rig.decks->hotCue(0, 5, 3); // … and played from
    rig.run(4);
    CHECK(rig.status(5).playing);
    CHECK(rig.status(5).position >= 200000);
    rig.decks->clearHotCue(0, 5, 3);
    CHECK(rig.track(0, 5).deck.hotCues.empty());
    REQUIRE(rig.bus.undo());
    REQUIRE(rig.bus.undo()); // the song and its cues are one step
    CHECK(rig.track(0, 5).deck.song.empty());
    CHECK(rig.track(0, 5).deck.hotCues.empty());
}

TEST_CASE("app: tapping a DECK screen cue plays and records its MIDI note only with REC armed", "[app][deck][deck-seq]")
{
    Rig rig("decks-live");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.ready(2));
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[2].deck.hotCues = {{4, 3000, {}}, {7, 20000, {}}};
    rig.bus.replaceProject(std::move(p));
    REQUIRE(rig.ready(2));
    app::AppContext context;
    context.decks = rig.decks.get();
    auto host = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, context);
    double now = 1000;
    const auto frame = [&] {
        rig.run(2);
        const auto feed = rig.engine.feed();
        app::fillUiState(host->shell().state(), rig.bus.project(), &feed);
        host->surface().frame(now += 12, &feed);
    };
    const auto tap = [&](hal::Control c) {
        using Kind = hal::ControlEvent::Kind;
        host->control({Kind::Press, c, 100}, ++now);
        frame();
        host->control({Kind::Release, c, 0}, ++now);
        frame();
    };
    frame();
    rig.decks->hotCue(0, 2, 4);
    frame();
    REQUIRE(rig.status(2).playing);
    const auto& pattern = rig.bus.project().scenes[0].patterns[0];
    CHECK(pattern.locks.empty());
    tap(hal::Control::Rec);
    tap(hal::Control::Play);
    REQUIRE(host->surface().performer().recArmed());
    rig.decks->hotCue(0, 2, 7);
    frame();
    frame();
    CHECK(rig.status(2).position >= 20000);
    CHECK(std::ranges::count_if(pattern.locks, [](const model::StepLock& l) {
        return l.track == 2 && l.slot == model::LockSlot::MidiNote && l.value == 43;
    }) == 1);
}

TEST_CASE("app: a DECK hot cue on step one starts the loaded song on the downbeat", "[app][deck][deck-seq]")
{
    Rig rig("decks-step");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.ready(2));
    auto p = std::make_unique<model::Project>(rig.bus.project());
    auto& scene = p->scenes[0];
    scene.tracks[2].deck.hotCues = {{4, 3000, {}}};
    scene.patterns[0].cells[2][0].trig = model::Trig::Full;
    scene.patterns[0].setLock({0, 2, model::LockSlot::Slice, 4});
    rig.bus.replaceProject(std::move(p));
    REQUIRE(rig.ready(2));
    rig.run(4);
    REQUIRE_FALSE(rig.status(2).playing);
    REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play));
    rig.run(1);
    CHECK(rig.status(2).playing);
    CHECK(rig.status(2).position == 3000 + 256);
    CHECK(rig.run(5) > 0.01f);
    CHECK(rig.track(0, 2).deck.hotCues.size() == 1);
}

TEST_CASE("app: a deck starts at its cue point, and a project's cues win over the song's", "[app][deck]")
{
    Rig rig("decks-project-cues");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.ready(2));
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[2].deck.cue = 44100;
    p->scenes[0].tracks[2].deck.hotCues = {{0, 1000, {}}};
    rig.bus.replaceProject(std::move(p));
    REQUIRE(rig.ready(2));
    CHECK(rig.status(2).position == 44100);
    CHECK(rig.track(0, 2).deck.hotCues.size() == 1);
}

TEST_CASE("app: SYNC off leaves the song at its speed", "[app][deck]")
{
    Rig rig("decks-sync");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.ready(2));
    rig.decks->setSync(0, 2, true);
    rig.run(4);
    CHECK(rig.track(0, 2).deck.sync);
    CHECK(rig.status(2).speed == Catch::Approx(1.0)); // a tone has no beats: TEMPO goes on
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::DeckTempo,
                                               base::Scope::ofTrack(base::SceneIndex(0), base::TrackIndex(2)), 8.0)));
    rig.decks->setPlaying(0, 2, true);
    rig.run(100);
    rig.decks->setSync(0, 2, false);
    CHECK_FALSE(rig.track(0, 2).deck.sync);
    CHECK(rig.track(0, 2).deck.tempo == Catch::Approx(8.0).margin(0.01));
}

TEST_CASE("app: a deck has an XY pad of its own, kept in the project", "[app][deck]")
{
    Rig rig("decks-pad");
    twoDecks(rig);
    CHECK(rig.decks->pad(0, 2) == nullptr);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.ready(5));
    auto* pad = rig.decks->pad(0, 2);
    REQUIRE(pad != nullptr);
    CHECK(pad->get("deck.xy.mix") == 100.0f);
    CHECK(pad->spec("deck.xy.output") == nullptr); // it plays the deck, nothing else
    CHECK(pad->spec("xy.mix") == nullptr);
    pad->set("deck.xy.mix", 0, 40.0f);
    pad->set("deck.xy.mix", 0, 50.0f);
    pad->set("deck.xy.effect", 0, 3.0f);
    REQUIRE(rig.track(0, 2).deck.pad.size() == 2);
    CHECK(rig.track(0, 2).deck.pad[0].key == "mix");
    CHECK(rig.track(0, 2).deck.pad[0].value == "50");
    CHECK(rig.track(0, 5).deck.pad.empty());
    CHECK(rig.decks->pad(0, 5)->get("deck.xy.mix") == 100.0f);
    REQUIRE(rig.bus.undo()); // the effect
    REQUIRE(rig.bus.undo()); // both turns of the mix
    rig.run(2);
    CHECK(pad->get("deck.xy.mix") == 100.0f);
    CHECK(rig.track(0, 2).deck.pad.empty());

    // Its place on the pad is not saved, and a finger is heard.
    rig.decks->setPlaying(0, 2, true);
    rig.run(40);
    pad->set("deck.xy.x", 0, 0.0f);
    pad->set("deck.xy.y", 0, 0.0f);
    CHECK(rig.track(0, 2).deck.pad.empty());
    const float open = rig.run(20);
    pad->set("deck.xy.touch", 0, 1.0f);
    rig.run(80);
    const float filtered = rig.run(20); // the first effect, a low-pass at its lowest
    INFO(open << " " << filtered);
    CHECK(filtered < 0.7f * open);
}

TEST_CASE("app: the touch strip searches and scratches a deck", "[app][deck]")
{
    using Strip = app::DeckHost::Strip;
    Rig rig("decks-strip");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {}); // 441,000 frames
    REQUIRE(rig.ready(2));
    CHECK_FALSE(rig.decks->stripSearchActive());
    CHECK_FALSE(rig.decks->stripMoved(64, true)); // the ribbon's
    CHECK(rig.decks->stripPlace() == -1);
    rig.decks->setStrip(5, Strip::Search); // a deck without a song leaves it there too
    CHECK_FALSE(rig.decks->stripMoved(64, true));

    rig.decks->setStrip(2, Strip::Search);
    CHECK(rig.decks->strip(2) == Strip::Search);
    CHECK(rig.decks->stripSearchActive());
    CHECK(rig.decks->strip(5) == Strip::Off); // one deck has it
    CHECK(rig.decks->stripMoved(127, true));
    CHECK(rig.decks->stripMoved(64, true));
    rig.run(8);
    CHECK(rig.status(2).position == 441000 * 64 / 127);
    CHECK(rig.decks->stripPlace() == 63);
    CHECK(rig.decks->stripMoved(64, false));
    REQUIRE(rig.wait([&] { return ! rig.status(2).waiting; }));

    rig.decks->setStrip(2, Strip::Jog);
    CHECK_FALSE(rig.decks->stripSearchActive());
    const auto from = rig.status(2).position;
    CHECK(rig.decks->stripMoved(20, true));
    rig.run(4);
    CHECK(rig.status(2).held);
    CHECK(std::abs(rig.status(2).position - from) < 100);
    CHECK(rig.decks->stripMoved(40, true));
    rig.run(200);
    CHECK(static_cast<double>(rig.status(2).position - from) ==
          Catch::Approx(1.8 * 44100 * 20 / 127).margin(200));
    CHECK(rig.decks->stripMoved(40, false));
    rig.run(60);
    CHECK_FALSE(rig.status(2).held);

    // JOG on NUDGE: the same finger bends the speed of the song, which plays on.
    auto deck = rig.track(0, 2).deck;
    deck.nudge = true;
    REQUIRE(domain::setDeck(rig.bus, 0, 2, deck, "JOG"));
    rig.decks->setPlaying(0, 2, true);
    REQUIRE(rig.wait([&] { return rig.status(2).playing && ! rig.status(2).waiting; }));
    CHECK(rig.decks->stripMoved(20, true));
    for (int i = 21; i < 60; ++i)
    {
        CHECK(rig.decks->stripMoved(i, true));
        rig.run(4);
    }
    CHECK_FALSE(rig.status(2).held);
    const double finger = 1.8 * 44100 / 127 / (4 * 256); // times the song's speed
    CHECK(rig.status(2).bend == Catch::Approx(finger / 16).epsilon(0.12)); // (it follows a little behind)
    CHECK(rig.status(2).speed == 1.0);
    CHECK(rig.decks->stripMoved(60, false));
    rig.run(300);
    CHECK(rig.status(2).bend == 0.0);
    CHECK(rig.status(2).playing);
    rig.decks->setStrip(2, Strip::Off);
    CHECK_FALSE(rig.decks->stripMoved(40, true));
}

TEST_CASE("app: a song on two decks is one song, and an edit on either changes only what it is about", "[app][deck]")
{
    Rig rig("decks-same-song");
    twoDecks(rig);
    for (const int t : {2, 5})
    {
        rig.decks->load(0, t, rig.lib / "Samples" / "two.wav", {});
        REQUIRE(rig.ready(t));
    }
    const auto set = [&](int track, int pad, std::int64_t frame) {
        rig.decks->seek(0, track, frame);
        rig.run(20);
        rig.decks->hotCue(0, track, pad);
        rig.run(8);
    };
    set(2, 3, 50000);
    set(5, 4, 60000);
    REQUIRE(rig.track(0, 2).deck.hotCues.size() == 1); // each track has its own …
    REQUIRE(rig.track(0, 5).deck.hotCues.size() == 1);
    REQUIRE(rig.wait([&] { return rig.status(2).analysed && rig.status(5).analysed; }));
    rig.run(70);
    rig.samples.workers().drain();
    const auto id = rig.track(0, 2).deck.song;
    auto kept = rig.decks->songs()->read(id);
    REQUIRE(kept);
    CHECK(kept->hotCues[3] == 50000); // … and the song has both
    CHECK(kept->hotCues[4] == 60000);
    CHECK(kept->analysed);

    // What one takes off is gone, the other's stays, also when both decks close.
    rig.decks->clearHotCue(0, 2, 3);
    rig.run(2);
    twoDecks(rig);
    rig.samples.workers().drain();
    kept = rig.decks->songs()->read(id);
    REQUIRE(kept);
    CHECK(kept->hotCues[3] == services::decks::SongData::kNoCue);
    CHECK(kept->hotCues[4] == 60000);
}

TEST_CASE("app: a finger that leaves a deck's pad lets go of the pad it came down on", "[app][deck]")
{
    Rig rig("decks-pad-touch");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.ready(5));
    rig.decks->touchPad(0, 2, true);
    rig.run(8);
    CHECK(rig.status(2).padActive);
    rig.decks->touchPad(0, 5, false); // the other track is selected by now
    rig.run(200);
    CHECK_FALSE(rig.status(2).padActive);
    CHECK_FALSE(rig.status(5).padActive);

    rig.decks->touchPad(0, 2, true);
    rig.run(8);
    REQUIRE(rig.status(2).padActive);
    rig.scene(1); // which has no decks
    rig.run(8);
    rig.scene(0);
    rig.run(200);
    CHECK_FALSE(rig.status(2).padActive);
    rig.decks->touchPad(0, 2, false);
}

TEST_CASE("app: a hand on the strip and one on the screen hold a song each", "[app][deck]")
{
    using Strip = app::DeckHost::Strip;
    Rig rig("decks-two-hands");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.ready(5));
    rig.decks->setStrip(2, Strip::Jog);
    CHECK(rig.decks->stripMoved(20, true));
    rig.decks->grab(0, 5, true);
    rig.run(8);
    CHECK(rig.status(2).held);
    CHECK(rig.status(5).held);
    CHECK(rig.decks->stripMoved(20, false));
    rig.run(60);
    CHECK_FALSE(rig.status(2).held);
    CHECK(rig.status(5).held);
    rig.decks->grab(0, 5, false);
    rig.run(60);
    CHECK_FALSE(rig.status(5).held);

    // Of one song the first hand has it, to its own end.
    CHECK(rig.decks->stripMoved(20, true));
    rig.decks->grab(0, 2, true);
    rig.decks->drag(0, 2, 40000);
    rig.run(100);
    CHECK(rig.status(2).position < 200);
    rig.decks->grab(0, 2, false);
    rig.run(60);
    CHECK(rig.status(2).held);
    CHECK(rig.decks->stripMoved(20, false));
    rig.run(60);
    CHECK_FALSE(rig.status(2).held);
}

TEST_CASE("app: XFADER and XY FX take the touch strip from a deck of whatever track", "[app][deck]")
{
    using Strip = app::DeckHost::Strip;
    Rig rig("decks-strip-shared");
    app::SettingsValues settings;
    app::AppContext context;
    context.bus = &rig.bus;
    context.settings = &settings;
    context.decks = rig.decks.get();
    app::UiRouter router;
    app::registerFrameArea(router, context);
    for (const auto* key : {"xf.strip", "xy.strip"})
    {
        CAPTURE(key);
        rig.decks->setStrip(5, Strip::Search); // not the selected track
        router.values().set(key, 0, 0.0f);
        CHECK(rig.decks->strip(5) == Strip::Search);
        router.values().set(key, 0, 1.0f);
        CHECK(rig.decks->strip(5) == Strip::Off);
        router.values().set(key, 0, 0.0f);
    }
}

TEST_CASE("app: a song that was missing opens when its file is chosen again, and one that moved keeps its cues",
          "[app][deck]")
{
    Rig rig("decks-moved");
    const auto file = rig.lib / "Samples" / "one.wav", moved = rig.lib / "Samples" / "elsewhere.wav";
    twoDecks(rig);
    rig.decks->load(0, 2, file, {});
    REQUIRE(rig.ready(2));
    auto deck = rig.track(0, 2).deck;
    deck.cue = 5000, deck.hotCues = {{1, 9000, {}}}, deck.tempo = 3;
    REQUIRE(domain::setDeck(rig.bus, 0, 2, deck, "CUE"));
    const auto had = std::make_shared<model::Project>(rig.bus.project());
    const auto openWithout = [&] {
        rig.bus.replaceProject(std::make_unique<model::Project>(*had));
        return rig.wait([&] { return rig.status(2).load == Load::Failed; });
    };
    twoDecks(rig);
    fs::rename(file, moved);
    REQUIRE(openWithout());

    // In its new place: the same song, one undo step that changes only where it is.
    rig.decks->load(0, 2, moved, {});
    REQUIRE(rig.ready(2));
    CHECK(rig.track(0, 2).deck == deck);
    REQUIRE(rig.bus.project().samples.size() == 1);
    CHECK(rig.bus.project().samples[0].path == "$Lib/Samples/elsewhere.wav");
    REQUIRE(rig.bus.undo());
    CHECK(rig.bus.project() == *had);
    CHECK_FALSE(rig.bus.canUndo());

    twoDecks(rig);
    REQUIRE(openWithout());
    fs::rename(moved, file);
    rig.decks->load(0, 2, file, {}); // the project knows it so: nothing to change, but it opens
    REQUIRE(rig.ready(2));
    CHECK_FALSE(rig.bus.canUndo());
    CHECK(rig.status(2).position == 5000);
}

TEST_CASE("app: a song that a save copies into the project keeps its place in the song data", "[app][deck]")
{
    Rig rig("decks-saved");
    const auto file = rig.lib / "Samples" / "one.wav", bundle = rig.lib / "Song.sixteen";
    twoDecks(rig);
    rig.decks->load(0, 2, file, {});
    REQUIRE(rig.ready(2));
    const auto id = rig.track(0, 2).deck.song;
    const auto kept = [&] { return services::decks::SongStore(rig.lib / "Songs").read(id); };
    // As a SAVE does.
    const auto before = rig.bus.project().samples;
    auto saved = before;
    for (auto& ref : saved)
        if (ref.id == id)
            ref.path = "$Bundle/one.wav";
    fs::create_directories(bundle / "samples");
    fs::copy_file(file, bundle / "samples" / "one.wav");
    auto roots = rig.samples.tracks().roots();
    roots.bundle = bundle;
    rig.samples.tracks().setRoots(roots);
    rig.bus.adoptSamplePaths(before, saved);
    const auto changes = rig.bus.history().state();
    rig.decks->load(0, 2, file, {}); // the same song: nothing to change in the project
    REQUIRE(rig.ready(2));
    CHECK(rig.bus.history().state() == changes);
    CHECK(rig.bus.project().sample(id)->path == "$Bundle/one.wav");

    const bool gone = GENERATE(false, true);
    if (gone)
        fs::remove(file);
    auto deck = rig.track(0, 2).deck;
    deck.cue = 5000;
    REQUIRE(domain::setDeck(rig.bus, 0, 2, deck, "CUE"));
    REQUIRE(rig.wait([&] { // about a second later the song's data is written again
        const auto data = kept();
        return data && data->cue == 5000;
    }));
    CHECK(kept()->path == (gone ? "$Lib/Song.sixteen/samples/one.wav" : "$Lib/Samples/one.wav"));
}

TEST_CASE("app: another song under a song's name has its own data", "[app][deck]")
{
    Rig rig("decks-replaced");
    twoDecks(rig);
    const auto file = rig.lib / "Samples" / "one.wav";
    rig.decks->load(0, 2, file, {});
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    rig.decks->seek(0, 2, 70000);
    rig.run(20);
    rig.decks->hotCue(0, 2, 0);
    rig.run(8);
    const auto id = rig.track(0, 2).deck.song;
    const auto had = std::make_shared<model::Project>(rig.bus.project());
    twoDecks(rig); // the song is kept as it leaves
    fs::copy_file(rig.lib / "Samples" / "two.wav", file, fs::copy_options::overwrite_existing);
    rig.bus.replaceProject(std::make_unique<model::Project>(*had));
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    CHECK(rig.status(2).frames == 441000);
    CHECK(rig.status(2).peaks->count() > 1000); // its own picture, not the shorter song's
    rig.decks->seek(0, 2, 300000);
    rig.run(20);
    rig.decks->hotCue(0, 2, 7);
    rig.run(8);
    twoDecks(rig);
    rig.samples.workers().drain();
    const auto kept = rig.decks->songs()->read(id);
    REQUIRE(kept);
    CHECK(kept->frames == 220500);
    CHECK(kept->hotCues[0] == 70000);
    CHECK(kept->hotCues[7] == services::decks::SongData::kNoCue);
    REQUIRE(rig.decks->songs()->list().size() == 2);
    for (const auto& song : rig.decks->songs()->list())
        if (song.song != id)
            CHECK(song.data.hotCues[7] == 300000);
}

TEST_CASE("app: song data that could not be written is written once it can be", "[app][deck]")
{
    Rig rig("decks-unwritten");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    rig.run(70);
    rig.samples.workers().drain();
    const auto id = rig.track(0, 2).deck.song;
    REQUIRE(rig.decks->songs()->read(id));
    const auto songs = rig.lib / "Songs", away = rig.lib / "Songs away";
    fs::rename(songs, away);
    std::ofstream(songs) << "in the way";
    rig.decks->seek(0, 2, 30000);
    rig.run(20);
    rig.decks->hotCue(0, 2, 2);
    rig.run(70);
    rig.samples.workers().drain(); // tried, and failed
    fs::remove(songs);
    fs::rename(away, songs);
    CHECK(rig.decks->songs()->read(id)->hotCues[2] == services::decks::SongData::kNoCue);
    SECTION("when a stick comes")
    {
        rig.decks->retry();
        rig.run(4);
    }
    SECTION("when the song goes") { twoDecks(rig); }
    rig.samples.workers().drain();
    const auto kept = rig.decks->songs()->read(id);
    REQUIRE(kept);
    CHECK(kept->hotCues[2] == 30000);
}

TEST_CASE("app: a song that is replaced while it plays fades out", "[app][deck]")
{
    Rig rig("decks-fade");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.ready(2));
    rig.decks->setPlaying(0, 2, true);
    rig.run(60);
    float last = 0, step = 0;
    const auto listen = [&](int periods) {
        last = rig.left.back(), step = 0;
        for (int i = 0; i < periods; ++i)
        {
            rig.run(1);
            for (const float v : rig.left)
                step = std::max(step, std::abs(v - last)), last = v;
        }
        return step;
    };
    const float tone = listen(20);
    REQUIRE(tone > 0.002f);
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {});
    rig.samples.workers().drain();
    CHECK(listen(40) < 1.5f * tone);
    CHECK(rig.status(2).name == "two");
    REQUIRE(rig.ready(2));
    rig.decks->setPlaying(0, 2, true);
    rig.run(60);
    const float higher = listen(20);
    REQUIRE(domain::assignSong(rig.bus, 0, 2, {})); // off the deck
    CHECK(listen(40) < 1.5f * higher);
    CHECK(rig.run(4) < 1e-6f);
    CHECK(rig.engine.engine().instrument(0, 2) == nullptr);
}

TEST_CASE("app: a song that is still being opened follows its track, and a cue belongs to the scene it was set in",
          "[app][deck]")
{
    Rig rig("decks-on-the-way");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    REQUIRE(rig.bus.execute(domain::scenes::exchangeTracks(rig.bus.project(), 0, 2, 6)));
    REQUIRE(rig.wait([&] { return rig.status(6).load == Load::Ready; }));
    CHECK(rig.track(0, 2).deck.song.empty());

    REQUIRE(rig.ready(6));
    rig.decks->seek(0, 6, 12345);
    rig.run(20);
    rig.decks->hotCue(0, 6, 1);
    rig.run(1);               // the player has set it
    rig.decks->follow(1, -1); // the interface hears of it when another scene plays
    REQUIRE(rig.track(0, 6).deck.hotCues.size() == 1);
    CHECK(rig.track(0, 6).deck.hotCues[0].frame == 12345);
    CHECK(rig.track(1, 6).deck.hotCues.empty());
}

TEST_CASE("app: SET 1 moves the bar of a song on every deck and is kept with it", "[app][deck][loop]")
{
    const dsp::BeatGrid detected {22050, 45200}; // 120 BPM, found two beats late
    const auto marked = detected.anchored(1100 + 4 * 22050 + 950);
    CHECK(marked.beat == detected.beat);
    CHECK(marked.downbeat == 1100);
    CHECK(detected.anchored(-1) == detected);
    CHECK_FALSE(dsp::BeatGrid {}.anchored(1100).known());
    gui::screens::DeckView panel;
    panel.state = gui::screens::DeckView::State::Ready;
    CHECK(panel.beatOfBar(0) == -1);
    panel.beat = marked.beat / 44100;
    panel.downbeat = detected.downbeat / 44100;
    CHECK(panel.beatOfBar(1100.0 / 44100) == 2);
    panel.downbeat = marked.downbeat / 44100;
    CHECK(panel.beatOfBar(0) == 3);
    for (int n = 0; n < 20; ++n)
        CHECK(panel.beatOfBar((1100.0 + 22050 * n) / 44100) == n % 4);

    Rig rig("decks-bar");
    twoDecks(rig);
    REQUIRE_FALSE(rig.decks->markBeatOne(0, 2, false));
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    rig.run(70);
    rig.samples.workers().drain();
    const auto id = rig.track(0, 2).deck.song;
    auto* store = rig.decks->songs();
    auto data = store->read(id);
    REQUIRE(data);
    REQUIRE(data->analysed);
    twoDecks(rig);
    rig.run(10);
    data->grid = detected;
    REQUIRE(store->write(id, *data, nullptr, store->turn()));
    const auto load = [&](int t) {
        rig.decks->load(0, t, rig.lib / "Samples" / "two.wav", {});
        REQUIRE(rig.ready(t));
    };
    load(2);
    load(5);
    REQUIRE(rig.status(2).grid == detected);
    CHECK_FALSE(rig.status(2).markedBar);
    rig.decks->seek(0, 2, 89300);
    REQUIRE(rig.wait([&] { return rig.status(2).position == 89300 && ! rig.status(2).waiting; }));
    REQUIRE(rig.decks->markBeatOne(0, 2, false));
    CHECK(rig.status(2).position == 89300);
    for (const int t : {2, 5})
    {
        CHECK(rig.status(t).grid == marked);
        CHECK(rig.status(t).markedBar);
    }
    rig.run(70);
    rig.samples.workers().drain();
    twoDecks(rig);
    rig.run(10);
    load(5);
    CHECK(rig.status(5).grid == marked);
    REQUIRE(rig.decks->markBeatOne(0, 5, true));
    CHECK(rig.status(5).grid == detected);
    CHECK_FALSE(rig.status(5).markedBar);
}

TEST_CASE("app: STOP stops the decks, but for one that the project lets play on", "[app][deck][deck-stop]")
{
    Rig rig("decks-stop");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "one.wav", {});
    rig.decks->load(0, 5, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.ready(5));
    REQUIRE(rig.track(0, 2).deck.followStop); // a new deck, and one of an older project
    app::AppContext context;
    context.decks = rig.decks.get();
    auto host = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, context);
    auto& shell = host->shell();
    shell.state().selectedTrack = 6;
    shell.values().set(gui::screens::kDeckFollowStopKey, shell.state().trackScope(), 0.0f);
    CHECK(rig.track(0, 2).deck.followStop); // each track has its own
    CHECK_FALSE(rig.track(0, 5).deck.followStop);
    for (const int t : {2, 5})
        rig.decks->setPlaying(0, t, true);
    rig.play(20);
    REQUIRE(rig.status(2).playing);
    REQUIRE(rig.status(5).playing);
    rig.engine.bridge().transport(engine::TransportCmd::Stop, 1.0);
    rig.play(20);
    CHECK_FALSE(rig.status(2).playing);
    CHECK(rig.status(5).playing);
    REQUIRE(rig.bus.undo());
    rig.run(5);
    CHECK(rig.track(0, 5).deck.followStop);
    rig.engine.bridge().transport(engine::TransportCmd::Stop, 1.0);
    rig.play(20);
    CHECK_FALSE(rig.status(5).playing);
}

TEST_CASE("app: a deck loops, slips and jumps by beats from the DECK page's commands", "[app][deck][loop]")
{
    using namespace gui::screens;
    using Loop = base::LoopAction;
    Rig rig("decks-loop");
    twoDecks(rig);
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));
    REQUIRE(rig.wait([&] { return rig.status(2).analysed; }));
    rig.run(70);
    rig.samples.workers().drain();
    auto* store = rig.decks->songs();
    const auto id = rig.track(0, 2).deck.song;
    auto data = store->read(id);
    REQUIRE(data);
    twoDecks(rig);
    rig.run(10);
    data->grid = {22050, 0};
    REQUIRE(store->write(id, *data, nullptr, store->turn()));
    rig.decks->load(0, 2, rig.lib / "Samples" / "two.wav", {});
    REQUIRE(rig.ready(2));

    app::AppContext context;
    context.decks = rig.decks.get();
    auto host = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, context);
    auto& shell = host->shell();
    shell.state().selectedTrack = 3;
    const auto view = [&] { return shell.viewAs<DeckView>(kDeckView); };
    REQUIRE(view() != nullptr);
    CHECK_FALSE(view()->loopKeys);
    REQUIRE(shell.command({kDeckBank, 1}));
    CHECK(view()->loopKeys);

    REQUIRE(shell.command({kDeckJump, 4}));
    REQUIRE(rig.wait([&] { return rig.status(2).position == 4 * 22050 && ! rig.status(2).waiting; }));
    REQUIRE(shell.command({kDeckJump, -16})); // no further back than the start
    REQUIRE(rig.wait([&] { return rig.status(2).position == 0 && ! rig.status(2).waiting; }));

    const auto loop = [&](Loop action, int eighths = 0) { return shell.command({kDeckLoop, static_cast<int>(action), eighths}); };
    REQUIRE(loop(Loop::Slip));
    REQUIRE(shell.command({kDeckPlay}));
    rig.play(20);
    REQUIRE(loop(Loop::Auto, 16));
    rig.play(200);
    auto s = rig.status(2);
    REQUIRE(s.loop.active);
    CHECK(s.loop.in == 0);
    CHECK(s.loop.out == 44100);
    CHECK(s.position < 44100);
    CHECK(s.loop.returning > 44100);
    CHECK(view()->loop.out == Catch::Approx(1.0));
    CHECK(view()->loop.slip);
    REQUIRE(loop(Loop::Reloop)); // EXIT
    rig.play(10);
    CHECK_FALSE(rig.status(2).loop.active);
    CHECK(rig.status(2).position > 200 * 256);

    // A hot cue held on the page: back to where the song would be, also when the page asks for another track by then.
    REQUIRE(shell.command({kDeckHotCue, 3}));
    REQUIRE(shell.command({kDeckHotCueUp}));
    rig.play(4);
    REQUIRE(rig.track(0, 2).deck.hotCues.size() == 1);
    const auto place = rig.track(0, 2).deck.hotCues[0].frame;
    rig.play(100);
    const auto before = rig.status(2).position;
    REQUIRE(before > place + 10000); // (the cue is on the nearest beat)
    REQUIRE(shell.command({kDeckHotCue, 3}));
    rig.play(20);
    CHECK(rig.status(2).position < place + 25 * 256);
    shell.state().selectedTrack = 9;
    REQUIRE(shell.command({kDeckHotCueUp}));
    rig.play(4);
    CHECK(rig.status(2).position > before + 20 * 256);
    CHECK_FALSE(shell.command({kDeckLoop, static_cast<int>(Loop::In)}));
}

TEST_CASE("deck: SYNC START follows the sampler's BAR MODE and can switch to BEAT", "[app][deck][sync]")
{
    Rig rig("decks-sync-start");
    auto host = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "");
    auto& values = host->shell().values();
    const auto update = [&](double now) {
        const auto feed = rig.engine.feed();
        host->surface().frame(now, &feed);
        rig.run(2);
        return rig.engine.engine().context().deckStartBars;
    };
    CHECK(update(1000) == 8); // BAR MODE defaults to eight bars.
    values.set("seq.barMode", 0, 0);
    CHECK(update(1250) == 4);
    values.set("seq.barMode", 0, 1);
    CHECK(update(1500) == 8);
    values.set("deck.syncStart", 0, 1);
    CHECK(update(2000) == 0);
    values.set("deck.syncStart", 0, 0);
    CHECK(update(2500) == 8);
}
