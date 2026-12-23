// A slice's own sound in the application's wiring: the commands and the view "slices", the one table an edit installs in
// the engine, a slice played under a finger (slice.play), as a key is (note.audition), and its copies on the pads.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"

#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/voice/SliceMap.h"
#include "gui/core/Shell.h"
#include "gui/screens/setslice/SliceView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr int kLength = 44100; // frames, one second

// Track 1 plays a one-second tone in 16 slices, the engine, the shell and the panel together.
struct Rig
{
    explicit Rig(const char* name)
        : samples(base::threads::ThreadMap {}, folder(name), [] { return fs::path {}; }), engine(2, 0, 44100)
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        auto project = std::make_unique<model::Project>(bus.project());
        project->samples.push_back({"tone", "$Lib/Samples/tone.wav", "Tone", {}});
        project->samples.push_back({"plain", "$Lib/Samples/plain.wav", "", {}});
        project->scenes[0].tracks[0].playback.sample = "tone";
        bus.replaceProject(std::move(project));
        for (int i = 0; i < 2000 && samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) == nullptr; ++i)
        {
            samples.workers().drain();
            block();
        }
        REQUIRE(samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) != nullptr);
        app::AppContext context;
        context.samples = &samples;
        gui = std::make_unique<app::GuiHost>(bus, &engine, "", fs::path {}, context);
        blocks(8);
    }
    ~Rig()
    {
        gui.reset();
        bus.setApplyHook({});
        samples.detach();
    }
    static fs::path folder(const char* name)
    {
        const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / name;
        fs::remove_all(lib);
        fs::create_directories(lib / "Samples");
        std::vector<float> tone(kLength);
        for (int i = 0; i < kLength; ++i)
            tone[static_cast<std::size_t>(i)] = 0.5f * std::sin(0.03f * static_cast<float>(i));
        platform::shared::WavWriter wav;
        REQUIRE(wav.open((lib / "Samples" / "tone.wav").string(), kLength, 1, platform::shared::WavSampleFormat::Float32));
        REQUIRE(wav.write(std::span<const float>(tone)));
        REQUIRE(wav.close());
        return lib;
    }
    // One engine block, then the UI frame's work: returns its peak.
    float block()
    {
        std::array<float, 64> l {}, r {};
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 64;
        engine.process(io);
        engine.collect();
        samples.frame();
        if (gui)
            gui->router().frame(now += 2);
        float peak = 0;
        for (const float v : l)
            peak = std::max(peak, std::abs(v));
        return peak;
    }
    float blocks(int n)
    {
        float last = 0;
        for (int i = 0; i < n; ++i)
            last = block();
        return last;
    }
    // The next event of `kind` on track 1 within a few blocks.
    std::optional<engine::notes::NoteEvent> next(engine::notes::NoteKind kind)
    {
        for (int i = 0; i < 4; ++i)
        {
            block();
            for (const auto& e : engine.engine().router().blockEvents())
                if (e.track == 0 && e.kind == kind)
                    return e;
        }
        return {};
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return gui->router().command({id, a, b, c}); }
    const gui::screens::SliceView& slices()
    {
        return *static_cast<const gui::screens::SliceView*>(gui->router().view("slices"));
    }
    void set(params::ParamId id, int value) // on track 1
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(id, scope, value)));
    }
    model::Track& track(int t = 0) { return const_cast<model::Project&>(bus.project()).scenes[0].tracks[static_cast<std::size_t>(t)]; }
    void press(hal::Control c)
    {
        gui->control({.kind = hal::ControlEvent::Kind::Press, .control = c, .value = 100}, now += 5);
        blocks(4);
        gui->control({.kind = hal::ControlEvent::Kind::Release, .control = c}, now += 5);
        blocks(4);
    }
    // The toast the shell shows, "" = none.
    std::string toast(std::string_view start)
    {
        gui::DrawList draw;
        gui->shell().frame(draw, now += 5);
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Text && draw.textOf(c).starts_with(start))
                return std::string(draw.textOf(c));
        return {};
    }

    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
    std::unique_ptr<app::GuiHost> gui;
    double now = 1000.0;
};
} // namespace

TEST_CASE("app: the slice sound commands edit one slice, show in the view and reach the engine once", "[slice-sound]")
{
    Rig r("slice-sound-commands");
    const auto installed = [&] { return r.engine.engine().sliceMap(0, 0); };
    const auto* before = installed();
    REQUIRE(before != nullptr);
    CHECK(r.slices().sounds == 0);

    REQUIRE(r.cmd("slice.setReverse", 0, 4, 1));
    r.blocks(4);
    const auto* after = installed();
    CHECK(after != before);
    CHECK(after->reversed == 1u << 4);
    r.blocks(8);
    CHECK(installed() == after); // one edit, one table
    REQUIRE(r.cmd("slice.setColour", 0, 4, 3)); // the engine plays no colours
    r.blocks(8);
    CHECK(installed() == after);

    REQUIRE(r.cmd("slice.setPitch", 0, 4, -700));
    REQUIRE(r.cmd("slice.setLevel", 0, 5, -60));
    r.blocks(4);
    CHECK(installed()->cents[4] == -700);
    CHECK(installed()->gain[5] == Catch::Approx(0.501187));
    const auto& v = r.slices();
    CHECK(v.sounds == 0b110000);
    CHECK(v.reversed == 0b010000);
    CHECK(v.pitchCents[4] == -700);
    CHECK(v.levelTenths[5] == -60);
    CHECK(v.levelTenths[4] == 0);

    REQUIRE(r.cmd("slice.soundToAll", 0, 4));
    CHECK(r.slices().sounds == 0xffff);
    CHECK(r.slices().reversed == 0xffff);
    REQUIRE(r.bus.undo());
    CHECK(r.slices().sounds == 0b110000);
    REQUIRE(r.cmd("slice.resetSound", 0, 4));
    CHECK(r.slices().sounds == 0b100000);
    REQUIRE(r.cmd("slice.setReverse", 0, 6, 1));
    REQUIRE(r.cmd("slice.setReverse", 0, 6, 0));
    CHECK(r.slices().sounds == 0b100000);
    CHECK_FALSE(r.cmd("slice.setPitch", 0, 16, 100)); // no such slice
    r.blocks(4);
    CHECK(r.engine.sync().stats().failed == 0);
}

TEST_CASE("app: the slice view says what the sixteen pads play", "[slice-sound]")
{
    Rig r("slice-sound-pads");
    REQUIRE(r.slices().pads.size() == base::kTracks);
    const auto pad = [&](int t) { return r.slices().pads[static_cast<std::size_t>(t)]; };
    CHECK(pad(0).sample == "Tone");
    CHECK_FALSE(pad(0).empty);
    CHECK(pad(1).empty);
    CHECK(pad(1).type == 0);

    REQUIRE(r.cmd("slice.toPad", 0, 2, 1)); // an edit of another track is seen
    CHECK(pad(1).sample == "Tone");
    CHECK_FALSE(pad(1).empty);
    REQUIRE(r.bus.undo());
    CHECK(pad(1).empty);

    auto project = std::make_unique<model::Project>(r.bus.project()); // another document
    project->scenes[0].tracks[1].type = model::TrackType::Midi;
    project->scenes[0].tracks[2].playback.sample = "plain";
    project->scenes[0].tracks[3].playback.sample = "lost";
    project->scenes[1].tracks[0].playback.sample.clear();
    r.bus.replaceProject(std::move(project));
    CHECK(pad(1).type == static_cast<int>(model::TrackType::Midi));
    CHECK_FALSE(pad(1).empty); // it takes no slice
    CHECK(pad(2).sample == "plain.wav"); // a nameless one is called by its file
    CHECK_FALSE(pad(3).empty);
    CHECK(pad(3).sample.empty());
    r.gui->shell().state().scene = 2;
    CHECK(pad(0).empty);
}

TEST_CASE("app: slice.play sounds a slice as its pad does and always lets go", "[slice-sound][slice-play]")
{
    using engine::notes::NoteKind;
    Rig r("slice-play");
    REQUIRE(r.gui->shell().open("track.playback"));
    auto& voice = r.engine.engine().sources().sample(0);

    SECTION("a tap plays the whole slice in ONE SHOT")
    {
        REQUIRE(r.cmd("slice.play", 0, 5, 1));
        const auto on = r.next(NoteKind::On);
        REQUIRE(on);
        CHECK(on->velocity == 127);
        CHECK(on->semitones == 0);
        CHECK_FALSE(on->gate);
        CHECK(voice.playingSlice() == 5);
        CHECK(r.blocks(2) > 0.01f);
        REQUIRE(r.cmd("slice.play", 0, 5, 0));
        const auto off = r.next(NoteKind::Off);
        REQUIRE(off);
        CHECK(off->noteId == on->noteId);
        CHECK(r.blocks(20) > 0.01f); // 43 blocks long
        r.blocks(40);
        CHECK(r.blocks(1) < 0.0001f);
    }
    SECTION("the finger holds it in GATE, and holds a LOOP and WAVE in ONE SHOT too")
    {
        const int kind = GENERATE(0, 1, 2);
        CAPTURE(kind);
        if (kind == 0)
            r.set(params::ParamId::TrackTriggerMode, static_cast<int>(model::TriggerMode::Gate));
        else if (kind == 1)
            r.set(params::ParamId::PlaybackLoop, 1);
        else
            r.set(params::ParamId::PlaybackStretch, static_cast<int>(model::StretchMode::Wave));
        r.blocks(4);
        REQUIRE(r.cmd("slice.play", 0, 5, 1));
        const auto on = r.next(NoteKind::On);
        REQUIRE(on);
        CHECK(on->gate);
        if (kind == 1)
            CHECK(r.blocks(100) > 0.01f); // round and round
        REQUIRE(r.cmd("slice.play", 0, 5, 0));
        r.blocks(20);
        CHECK_FALSE(voice.voice().mainActive());
    }
    SECTION("leaving lets go: another screen, a popup, another track, another scene")
    {
        REQUIRE(r.cmd("slice.play", 0, 5, 1));
        const auto on = r.next(NoteKind::On);
        REQUIRE(on);
        CHECK_FALSE(r.next(NoteKind::Off)); // held
        auto& shell = r.gui->shell();
        const int way = GENERATE(0, 1, 2, 3);
        CAPTURE(way);
        switch (way)
        {
            case 0: shell.home(); break;
            case 1: ++shell.state().popupSerial; break;
            case 2: shell.state().selectedTrack = 2; break;
            default: shell.state().scene = 2; break;
        }
        const auto off = r.next(NoteKind::Off);
        CHECK((off && off->noteId == on->noteId));
        CHECK_FALSE(r.next(NoteKind::Off)); // once
    }
    SECTION("another slice takes over from the one held")
    {
        REQUIRE(r.cmd("slice.play", 0, 5, 1));
        const auto first = r.next(NoteKind::On);
        REQUIRE(first);
        REQUIRE(r.cmd("slice.play", 0, 6, 1));
        const auto off = r.next(NoteKind::Off);
        REQUIRE(off);
        CHECK(off->noteId == first->noteId);
        CHECK(voice.playingSlice() == 6);
    }
    SECTION("refused: no such slice, a track that is not selected, a track without slices")
    {
        CHECK_FALSE(r.cmd("slice.play", 0, 16, 1));
        CHECK_FALSE(r.cmd("slice.play", 0, -1, 1));
        CHECK_FALSE(r.cmd("slice.play", 1, 0, 1));
        r.set(params::ParamId::TrackType, static_cast<int>(model::TrackType::Thru));
        CHECK_FALSE(r.cmd("slice.play", 0, 0, 1));
        CHECK_FALSE(r.next(NoteKind::On));
    }
}

TEST_CASE("app: a key or a scale pad on the glass plays its pitch and lets go by the same rules", "[slice-play][note-touch]")
{
    using engine::notes::NoteKind;
    Rig r("note-audition");
    auto& shell = r.gui->shell();
    REQUIRE(shell.open("track.playback"));
    const int scope = shell.state().trackScope();
    auto& voice = r.engine.engine().sources().sample(0);

    REQUIRE(r.cmd("slice.play", 0, 5, 1));
    const auto slice = r.next(NoteKind::On);
    REQUIRE(slice);
    REQUIRE(r.cmd("note.audition", scope, -3, 90)); // one finger's note at a time: it takes over from the slice
    const auto off = r.next(NoteKind::Off);
    REQUIRE(off);
    CHECK(off->noteId == slice->noteId);
    CHECK(voice.playingSlice() == -1); // the track's region, not a slice
    REQUIRE(r.cmd("note.audition"));
    r.blocks(4);

    const bool sample = GENERATE(true, false);
    CAPTURE(sample);
    if (! sample)
    {
        r.set(params::ParamId::TrackType, static_cast<int>(model::TrackType::Midi));
        r.blocks(4);
        CHECK_FALSE(r.cmd("note.audition", scope, 128, 90)); // no such key
    }
    ++shell.state().popupSerial; // a popup that was open before does not let go of it
    REQUIRE(r.cmd("note.audition", scope, sample ? -3 : 64, 90));
    const auto on = r.next(NoteKind::On);
    REQUIRE(on);
    CHECK(on->velocity == 90);
    CHECK((sample ? on->semitones == -3 : on->absoluteNote == 64));
    CHECK(on->gate == ! sample); // ONE SHOT rings on, a note track's key is held
    CHECK_FALSE(r.next(NoteKind::Off));
    const int way = GENERATE(0, 1, 2);
    CAPTURE(way);
    switch (way)
    {
        case 0: REQUIRE(r.cmd("note.audition")); break; // the finger lifts
        case 1: shell.home(); break;
        default: ++shell.state().popupSerial; break;
    }
    const auto end = r.next(NoteKind::Off);
    CHECK((end && end->noteId == on->noteId));

    CHECK_FALSE(r.cmd("note.audition", scope + 1, 0, 90)); // a track that is not selected
    CHECK_FALSE(r.next(NoteKind::On));
}

TEST_CASE("app: REC never writes a slice played under a finger", "[slice-sound][slice-play]")
{
    Rig r("slice-play-rec");
    const auto triggers = [&] {
        return std::ranges::count(r.bus.project().scenes[0].patterns[0].cells[0], model::Trig::Full, &model::StepCell::trig);
    };
    r.press(hal::Control::PadModeSlice);
    r.press(hal::Control::Rec);
    r.press(hal::Control::Play);
    const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i)
        {
            r.blocks(8);
            const auto feed = r.engine.feed();
            r.gui->surface().frame(r.now += 12, &feed);
        }
    };
    frames(8);
    REQUIRE(r.gui->surface().performer().recArmed());
    REQUIRE(r.gui->surface().performer().playing());
    REQUIRE(r.cmd("slice.play", 0, 5, 1));
    frames(4);
    CHECK(r.engine.engine().sources().sample(0).playingSlice() == 5);
    REQUIRE(r.cmd("slice.play", 0, 5, 0));
    frames(8);
    CHECK(triggers() == 0);
    r.press(hal::Control::Pad3); // the pad is recorded
    frames(8);
    CHECK(triggers() == 1);
}

TEST_CASE("app: a slice copied to a pad says so, and what is left to do", "[slice-sound][chop]")
{
    Rig r("slice-copies");
    r.gui->shell().state().selectedTrack = 1;
    r.track().playback.reverse = true;
    REQUIRE(r.cmd("slice.setReverse", 0, 4, 1));
    REQUIRE(r.cmd("slice.setPitch", 0, 4, 300));
    REQUIRE(r.cmd("slice.toPad", 0, 4, 6));
    CHECK(r.toast("A copy") == "A copy of slice 5 is on pad 7");
    CHECK_FALSE(r.track(6).playback.reverse);
    CHECK(r.track(6).playback.pitchCents == 300);
    CHECK(r.track(6).slices == model::SliceSettings {});

    REQUIRE(r.cmd("slice.setLevel", 0, 4, 60));
    REQUIRE(r.cmd("slice.toPad", 0, 4, 7));
    CHECK(r.toast("A copy") == "A copy of slice 5 is on pad 8. Set LEVEL on that track");
    REQUIRE(r.cmd("slice.setLevel", 0, 4, -60));
    REQUIRE(r.cmd("slice.toPad", 0, 4, 7));
    CHECK(r.toast("A copy") == "A copy of slice 5 is on pad 8");
    CHECK(r.track(7).ampEnv.volume < 127);

    REQUIRE(r.cmd("slice.setLevel", 0, 14, 60));
    REQUIRE(r.cmd("slice.setPitch", 0, 15, -100));
    REQUIRE(r.cmd("slice.toPads", 0, 14, 10));
    REQUIRE(r.gui->shell().popupOpen());
    r.gui->shell().textKey(gui::TextKey::Return);
    CHECK(r.toast("Copies") == "Copies of 2 slices are on their pads. Set LEVEL on 1 of them");
    CHECK(r.track(11).playback.pitchCents == -100);
    CHECK(r.track(11).playback.reverse);
}
