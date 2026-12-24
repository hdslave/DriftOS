// A SAMPLING/EDIT take goes on wherever the user is (app/views/track/Sampling.cpp, SamplingEditScreen.cpp): armed or
// recording it survives its screen, lands on the scene and track of its REC, and is stopped from any screen through the
// status row's chip. The real shell and screens, the sampling session, the sample loader and the engine, with a tone on
// LINE IN.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"

#include "base/threads/ThreadMap.h"
#include "domain/EngineSync.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

namespace
{
using base::capture::RecState;
using hal::Control;
using Kind = hal::ControlEvent::Kind;
namespace screens = gui::screens;

constexpr int kPeriod = 256;
constexpr double kRate = 44100.0;
constexpr float kPlayThreshold = 42; // REC THRESHOLD's last value: PLAY

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("take-elsewhere-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

struct Rig
{
    explicit Rig(const std::string& name)
        : samples(base::threads::ThreadMap {}, scratch(name), [] { return fs::path {}; }), engine(2, 2, kRate),
          gui(bus, &engine, APP_SOURCE_DIR "/resources/atlas", {}, context())
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        play(0.05);
    }
    ~Rig()
    {
        bus.setApplyHook({});
        samples.detach();
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    app::AppContext context()
    {
        app::AppContext c;
        c.samples = &samples;
        return c;
    }
    // Audio for that long, with the tone on LINE IN, and a screen frame every few periods.
    void play(double seconds)
    {
        for (int n = static_cast<int>(std::ceil(seconds * kRate / kPeriod)); n > 0; --n)
        {
            period();
            if (n % 8 == 1)
                frame();
        }
    }
    void period()
    {
        std::array<float, kPeriod> in {}, l {}, r {};
        const float* ins[] = {in.data(), in.data()};
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.inputs = ins;
        io.outputs = outs;
        io.frames = kPeriod;
        for (auto& x : in)
            x = 0.25f * static_cast<float>(std::sin(0.05 * static_cast<double>(frames++)));
        engine.process(io);
        now += 1000.0 * kPeriod / kRate;
    }
    void frame()
    {
        samples.workers().drain();
        samples.frame();
        drew |= gui.frame(surface, now);
    }
    void tap(Control c)
    {
        press(c);
        play(0.05);
    }
    void press(Control c) // before the next frame
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        e.kind = Kind::Press;
        gui.control(e, now);
        e.kind = Kind::Release;
        e.value = 0;
        gui.control(e, now);
    }
    // The text's rectangle as drawn now (empty: it is not on the screen).
    const gui::DrawCmd* drawn(std::string_view text)
    {
        dl.clear();
        shell().frame(dl, now);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return &c;
        return nullptr;
    }
    bool shows(std::string_view text) { return drawn(text) != nullptr; }
    void touch(std::string_view text) // a tap on it
    {
        const auto* c = drawn(text);
        REQUIRE(c != nullptr);
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(c->rect.x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(20 / gui::touch::kToCanvas); // the status row's middle
        e.value = gui::touch::kDown;
        gui.control(e, now);
        e.value = gui::touch::kUp;
        gui.control(e, now);
        play(0.05);
    }
    gui::Shell& shell() { return gui.shell(); }
    const screens::SamplingView& view()
    {
        return *static_cast<const screens::SamplingView*>(gui.router().view("sampling"));
    }
    RecState state()
    {
        const auto* hub = view().hub;
        return hub != nullptr ? static_cast<RecState>(hub->status.state.load()) : RecState::Idle;
    }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0)
    {
        return gui.router().command({id, a, b, c});
    }
    void open(int track, std::string_view screen = "sampling.edit")
    {
        shell().selectTrack(track);
        REQUIRE(shell().open(screen));
        play(0.05);
        REQUIRE(shell().state().selectedTrack == track);
        REQUIRE(shell().current().id == screen);
    }
    // SAMPLING/EDIT on `track` with these settings, and REC.
    void record(int track, int source, float threshold, int bars = 0)
    {
        open(track);
        REQUIRE(command("sampling.set", screens::kSmpSource, source));
        REQUIRE(command("sampling.set", screens::kSmpThreshold, static_cast<int>(threshold)));
        REQUIRE(command("sampling.set", screens::kSmpLength, bars));
        tap(Control::Rec);
    }
    const std::string& sampleOf(int scene, int track)
    {
        return bus.project().scenes[static_cast<std::size_t>(scene - 1)].tracks[static_cast<std::size_t>(track - 1)]
            .playback.sample;
    }
    // The take on its track, as recorded.
    const dsp::SampleBuffer* landed(int scene, int track)
    {
        for (int i = 0; i < 50 && sampleOf(scene, track).empty(); ++i)
            play(0.02);
        return sampleOf(scene, track).empty()
                   ? nullptr
                   : samples.tracks().current(base::SceneIndex(scene - 1), base::TrackIndex(track - 1));
    }
    static float peak(const dsp::SampleBuffer& b, std::int64_t from, int count)
    {
        float top = 0;
        for (int i = 0; i < count; ++i)
            top = std::max(top, std::abs(dsp::sampleAt(b, 0, from + i)));
        return top;
    }

    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
    platform::shared::MemorySurface surface {{800, 480}};
    app::GuiHost gui;
    gui::DrawList dl;
    double now = 1000.0;
    std::int64_t frames = 0;
    bool drew = false; // a screen frame was drawn since this was cleared
};
constexpr int kLineIn = model::input::kCodeLine, kResample = model::input::kCodeSpecial;
} // namespace

TEST_CASE("take elsewhere: RESAMPLE armed for PLAY on track 4 records on while the user plays with track 1", "[take]")
{
    Rig r("report");
    r.bus.execute(std::make_unique<edit::SetParam>( // the mix: LINE IN through a THRU track
        params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {8}),
        static_cast<double>(model::TrackType::Thru)));
    r.record(4, kResample, kPlayThreshold);
    REQUIRE(r.state() == RecState::Standby);
    const auto from = r.frames;
    r.tap(Control::Play);
    REQUIRE(r.state() == RecState::Recording);
    r.play(1.0);

    r.tap(Control::Home);
    r.shell().selectTrack(1);
    r.play(4.0);
    CHECK(r.state() == RecState::Recording);
    r.open(1, "track.playback");
    r.play(4.0); // 4 bars at 120 BPM since track 4 was left
    CHECK(r.state() == RecState::Recording);
    CHECK(r.sampleOf(1, 4).empty());

    r.open(4);
    CHECK(r.shows("STOP AND KEEP"));
    const auto to = r.frames;
    r.tap(Control::Rec);
    const auto* take = r.landed(1, 4);
    REQUIRE(take != nullptr);
    CHECK(std::abs(take->frames - (to - from)) <= 3 * kPeriod); // all of it
    // The THRU track plays all along: it is in the take to the end.
    const float first = Rig::peak(*take, 8192, 4096);
    CHECK(first > 0.01f);
    CHECK(Rig::peak(*take, take->frames - 8192, 4096) == Catch::Approx(first).epsilon(0.05));
    CHECK(r.sampleOf(1, 1).empty());
    CHECK((r.view().unsaved >> 3 & 1u) == 1u);
}

TEST_CASE("take elsewhere: REC LENGTH ends the take on its own track, said in one toast", "[take]")
{
    Rig r("length");
    r.record(4, kLineIn, kPlayThreshold, 2);
    r.tap(Control::Home); // armed, too, it waits on
    r.shell().selectTrack(1);
    r.play(0.5);
    REQUIRE(r.state() == RecState::Standby);
    r.tap(Control::Play);
    REQUIRE(r.state() == RecState::Recording);
    r.play(3.5);
    CHECK(r.state() == RecState::Recording);
    const auto* take = r.landed(1, 4);
    REQUIRE(take != nullptr);
    CHECK(take->frames == static_cast<std::int64_t>(4.0 * kRate)); // 2 bars at 120 BPM
    CHECK(r.sampleOf(1, 1).empty());
    CHECK(r.shows("Take finished on track 4"));
    CHECK_FALSE(r.shell().popupOpen());

    // It is not saved yet: the tile says so, and leaving SAMPLING/EDIT on that track asks.
    CHECK(r.shows("UNSAVED TAKE"));
    r.open(4);
    r.tap(Control::Home);
    CHECK(r.shell().current().id == "sampling.edit");
    CHECK(r.shows("Unsaved recording"));
}

TEST_CASE("take elsewhere: the status row's chip and the tile show the take, and a tap opens it", "[take]")
{
    Rig r("chip");
    r.play(1.0);
    CHECK_FALSE(r.shows("REC T04"));
    CHECK_FALSE(r.shell().dirty(r.now));
    r.play(1.0);
    CHECK_FALSE(r.shell().dirty(r.now));
    r.record(4, kLineIn, kPlayThreshold);
    r.tap(Control::Home);
    r.shell().selectTrack(1);
    r.play(4.0); // what the screen was showing settles
    CHECK(r.shows("ARMED T04"));
    CHECK(r.shows("ARMED")); // the tile of an empty track
    r.drew = false;
    r.play(0.2);
    CHECK_FALSE(r.drew); // nothing moves: no frame is drawn for it
    REQUIRE(r.command("sampling.stop"));
    r.play(0.2);
    CHECK(r.drew); // but one is when it changes
    CHECK_FALSE(r.shows("ARMED T04"));

    r.open(4);
    r.tap(Control::Rec);
    r.tap(Control::Home);
    r.shell().selectTrack(1);
    r.tap(Control::Play);
    r.play(0.5);
    CHECK(r.shows("REC T04"));
    CHECK(r.shows("RECORDING"));
    r.touch("REC T04");
    CHECK(r.shell().state().selectedTrack == 4);
    CHECK(r.shell().current().id == "sampling.edit");
    CHECK(r.state() == RecState::Recording);
    r.tap(Control::Rec);
    REQUIRE(r.landed(1, 4) != nullptr);
    CHECK_FALSE(r.shows("REC T04"));
    CHECK_FALSE(r.shows("Take finished on track 4")); // the user is looking at it
}

TEST_CASE("take elsewhere: the chip opens the take from every page, and BACK returns to the page and track it left",
          "[take]")
{
    Rig r("back");
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
        static_cast<double>(model::TrackType::Plugin), edit::Coalesce::No)));
    r.record(4, kLineIn, 0);
    r.tap(Control::Home);
    // The plug-in page holds on to a PLUGIN track, and track 4 is not one.
    for (const std::string_view page : {"home", "track.plugin", "track.playback", "mixer"})
    {
        CAPTURE(page);
        r.open(1, page);
        r.touch("REC T04");
        CHECK(r.shell().current().id == "sampling.edit");
        CHECK(r.shell().state().selectedTrack == 4);
        CHECK(r.state() == RecState::Recording);
        r.tap(Control::Back);
        CHECK(r.shell().current().id == page);
        CHECK(r.shell().state().selectedTrack == 1);
        r.tap(Control::Home);
    }

    // The same from pages opened by their keys over SAMPLING/EDIT itself, which is not on BACK's way twice.
    r.open(4);
    r.tap(Control::ExtMixer);
    r.tap(Control::ExtUtility);
    r.shell().selectTrack(1);
    r.touch("REC T04");
    CHECK(r.shell().current().id == "sampling.edit");
    for (const std::string_view page : {"utility", "mixer", "home"})
    {
        r.tap(Control::Back);
        CHECK(r.shell().current().id == page);
        CHECK(r.shell().state().selectedTrack == 1);
    }

    // The same once the take is stopped there and its question is answered.
    r.open(1, "track.plugin");
    r.touch("REC T04");
    r.tap(Control::Rec);
    REQUIRE(r.landed(1, 4) != nullptr);
    r.tap(Control::Back);
    CHECK(r.shows("Unsaved recording"));
    CHECK(r.shell().state().selectedTrack == 4);
    r.tap(Control::Back); // CANCEL
    REQUIRE(r.command("live.saveTrack", 0, 3)); // SAVE
    r.tap(Control::Back);
    CHECK(r.shell().current().id == "track.plugin");
    CHECK(r.shell().state().selectedTrack == 1);
}

TEST_CASE("take elsewhere: the chip does not pass by an unsaved take on the track shown", "[take]")
{
    Rig r("unsaved");
    r.record(1, kLineIn, 0, 1);
    r.tap(Control::Home);
    r.play(1.5);
    REQUIRE(r.landed(1, 1) != nullptr);
    r.open(4);
    r.tap(Control::Rec);
    r.open(1);
    r.touch("REC T04");
    CHECK(r.shows("Unsaved recording"));
    CHECK(r.shell().state().selectedTrack == 1);
    r.tap(Control::Back); // CANCEL
    REQUIRE(r.command("live.saveTrack", 0, 0)); // SAVE
    r.touch("REC T04");
    CHECK(r.shell().state().selectedTrack == 4);
    CHECK(r.shell().current().id == "sampling.edit");
}

TEST_CASE("take elsewhere: REC in the moment a take ends does not replace it", "[take]")
{
    const int next = GENERATE(4, 1);
    CAPTURE(next);
    Rig r("ends-" + std::to_string(next));
    r.record(4, kLineIn, 0, 1);
    r.open(next);
    for (int n = 0; n < 1000 && r.state() == RecState::Recording; ++n)
        r.period(); // no screen frame: nobody has fetched the take yet
    REQUIRE(r.state() == RecState::Done);
    r.press(Control::Rec);
    const auto* take = r.landed(1, 4);
    REQUIRE(take != nullptr);
    CHECK(take->frames == static_cast<std::int64_t>(2.0 * kRate)); // 1 bar at 120 BPM
    CHECK(r.state() == RecState::Done);
    r.tap(Control::Rec); // and from the next frame on REC starts one
    CHECK(r.state() == RecState::Recording);
    CHECK(r.view().hub->status.takeTrack.load() == next - 1);
}

TEST_CASE("take elsewhere: after a scene change the take is stopped from there and lands on its own scene", "[take]")
{
    Rig r("scene");
    r.record(4, kLineIn, 0);
    REQUIRE(r.state() == RecState::Recording);
    r.tap(Control::Home);
    REQUIRE(r.command("scene.queue", 1, 0));
    r.play(0.5);
    REQUIRE(r.shell().state().scene == 2);
    CHECK_FALSE(r.shows("RECORDING")); // scene 2's track 4 records nothing
    r.touch("REC S01 T04");
    CHECK(r.shell().state().scene == 2);
    REQUIRE(r.shell().current().id == "sampling.edit");
    CHECK(r.shows("STOP AND KEEP"));
    r.tap(Control::Rec);
    REQUIRE(r.landed(1, 4) != nullptr);
    CHECK(r.sampleOf(2, 4).empty());
    CHECK(r.shows("Take finished on scene 1 track 4"));

    // DROP THE TAKE reaches it there, too.
    REQUIRE(r.command("live.saveTrack", 0, 3)); // SAVE
    r.open(6);
    r.tap(Control::Rec);
    r.tap(Control::Home);
    REQUIRE(r.command("scene.queue", 0, 0));
    r.play(0.1);
    r.open(6);
    REQUIRE(r.state() == RecState::Recording);
    REQUIRE(r.shows("DROP THE TAKE"));
    hal::ControlEvent e;
    e.kind = Kind::Touch;
    e.control = Control::Screen;
    e.value = gui::touch::kDown;
    e.x = static_cast<std::int16_t>(1100 / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(590 / gui::touch::kToCanvas);
    r.gui.control(e, r.now);
    r.play(0.1);
    CHECK(r.state() == RecState::Cancelled);
}

TEST_CASE("take elsewhere: until it ends, another REC, a live arm and a SOURCE change are refused", "[take]")
{
    Rig r("busy");
    r.record(4, kLineIn, kPlayThreshold);
    r.open(1); // from SAMPLING/EDIT to the next track's
    r.tap(Control::Rec);
    CHECK(r.shows("Track 4 is armed. Stop it first"));
    r.tap(Control::Play);
    r.play(0.5);
    REQUIRE(r.state() == RecState::Recording);
    r.tap(Control::Rec);
    CHECK(r.shows("Track 4 is recording. Stop it first"));
    CHECK(r.view().hub->status.takeTrack.load() == 3);
    CHECK_FALSE(r.command("sampling.set", screens::kSmpSource, kResample));
    CHECK(r.view().settings[screens::kSmpSource] == static_cast<float>(kLineIn));

    r.open(1, "sampling.live");
    CHECK_FALSE(r.command("live.arm", 0, 0));
    CHECK(r.shows("Track 4 is recording. Stop it first"));
    r.shell().values().set("send.amount", r.shell().state().trackScope(), 42); // the scene has something to delete
    r.play(3.0);
    REQUIRE_FALSE(r.shows("Track 4 is recording. Stop it first")); // that toast is gone
    CHECK_FALSE(r.command("scene.delete", 0)); // nor is the take's track replaced
    CHECK(r.shows("Track 4 is recording. Stop it first"));
    CHECK(r.state() == RecState::Recording);

    r.open(4);
    r.tap(Control::Rec);
    REQUIRE(r.landed(1, 4) != nullptr);
    CHECK(r.command("sampling.set", screens::kSmpSource, kResample)); // free again
}

TEST_CASE("take elsewhere: the input monitor goes off with the screen, and stays out of a RESAMPLE take", "[take]")
{
    Rig r("monitor");
    const auto heard = [&] { return r.engine.engine().outputs().input().on(); };
    r.record(4, kLineIn, 0);
    CHECK(heard());
    r.tap(Control::Home);
    r.play(0.2);
    REQUIRE(r.state() == RecState::Recording);
    CHECK_FALSE(heard()); // LINE IN is recorded before the monitor
    r.play(4.0);
    (void) r.shows("REC T04");
    CHECK_FALSE(r.shell().dirty(r.now)); // a running take asks for no frames either
    r.open(4);
    r.tap(Control::Rec);
    REQUIRE(r.landed(1, 4) != nullptr);
    REQUIRE(r.command("live.saveTrack", 0, 3)); // SAVE

    REQUIRE(r.command("sampling.set", screens::kLiveMonitor, 1));
    r.record(5, kResample, 0, 1);
    REQUIRE(r.state() == RecState::Recording);
    CHECK_FALSE(heard()); // it would be in the master the take records
    r.open(6, "sampling.live");
    r.play(0.2);
    REQUIRE(r.state() == RecState::Recording);
    CHECK_FALSE(heard()); // nor with LIVE SAMPLING's INPUT MONITOR on
    r.play(1.8); // REC LENGTH ends it
    const auto* take = r.landed(1, 5);
    REQUIRE(take != nullptr);
    // REC came with the SOURCE change, sooner than a hand can: the monitor's 3 ms fade-out is all the take has of it.
    std::int64_t heardUntil = 0;
    for (std::int64_t i = 0; i < take->frames; ++i)
        if (std::abs(dsp::sampleAt(*take, 0, i)) > 1e-3f)
            heardUntil = i + 1;
    CHECK(heardUntil <= kPeriod);
    r.play(0.2);
    CHECK(heard()); // the take is over: as INPUT MONITOR says
}
