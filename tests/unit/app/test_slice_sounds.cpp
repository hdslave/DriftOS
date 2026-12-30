// A slice's own sound in the application's wiring: the commands and the view "slices", the one table an edit installs in
// the engine, a slice played under a finger (slice.play), as a key is (note.audition), and its copies on the pads.
#include "unit/app/SliceRig.h"
#include "unit/app/StickPlatform.h"

#include "engine/voice/SliceMap.h"
#include "surface/LampRules.h"

#include <map>

using slice_test::Rig;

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

// "Select a scaled pad and, while pressing it, enter a step": the step plays the pad's pitch afterwards.
TEST_CASE("app: a step pressed while a SCALE pad is held plays that pad's pitch", "[step-scale]")
{
    using Kind = hal::ControlEvent::Kind;
    Rig r("scale-held-step");
    const bool sample = GENERATE(true, false);
    const bool running = GENERATE(false, true); // the sequencer runs while the step is entered
    CAPTURE(sample, running);
    if (! sample)
        r.set(params::ParamId::TrackType, static_cast<int>(model::TrackType::Midi));
    const auto ev = [&](Kind kind, hal::Control c) {
        r.gui->control({.kind = kind, .control = c, .value = 100, .source = hal::kSourcePanel}, r.now += 5);
        r.blocks(2);
    };
    if (running)
        r.press(hal::Control::Play);
    r.press(hal::Control::PadModeScale);
    const auto enter = [&](hal::Control pad, hal::Control step) {
        ev(Kind::Press, pad);
        ev(Kind::Press, step);
        ev(Kind::Release, step);
        ev(Kind::Release, pad);
    };
    enter(hal::Control::Pad1, hal::Control::Step1);
    enter(hal::Control::Pad8, hal::Control::Step5);
    enter(hal::Control::Pad4, hal::Control::Step9);
    if (running)
        r.press(hal::Control::Stop);
    r.press(hal::Control::PadModeScale); // the pads are let go, and the mode is off
    r.blocks(1500);

    // What each step sounds like: the rising zero crossings of a sample's tone, or the note a MIDI track sends.
    std::array<double, 3> heard {};
    r.gui->control({.kind = Kind::Press, .control = hal::Control::Play, .value = 100}, r.now += 5);
    std::size_t step = 0;
    int left = 0;
    float last = 0;
    for (int i = 0; i < 2000 && (step < heard.size() || left > 0); ++i)
    {
        std::array<float, 64> l {}, unused {};
        float* outs[] = {l.data(), unused.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 64;
        r.engine.process(io);
        r.engine.collect();
        for (const auto& e : r.engine.engine().router().blockEvents())
            if (e.track == 0 && e.kind == engine::notes::NoteKind::On && step < heard.size())
            {
                ++step;
                left = sample ? 205 : 0;
                last = 0;
                if (! sample)
                    heard[step - 1] = r.engine.engine().midi().notePlay(e, 0, 120).keys[0];
            }
        if (left > 0 && --left < 200) // past the attack
            for (const float v : l)
            {
                heard[step - 1] += last < 0 && v >= 0 ? 1 : 0;
                last = v;
            }
    }
    REQUIRE(step == heard.size());
    CAPTURE(heard[0], heard[1], heard[2]);
    if (sample) // pads 1, 8 and 4 of the chromatic scale: 0, 7 and 3 semitones up
    {
        CHECK(std::abs(heard[1] / heard[0] - std::pow(2.0, 7.0 / 12.0)) < 0.05);
        CHECK(std::abs(heard[2] / heard[0] - std::pow(2.0, 3.0 / 12.0)) < 0.05);
    }
    else
        CHECK(heard == std::array<double, 3> {60, 67, 63});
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
    CHECK_FALSE(r.gui->shell().popupOpen()); // empty pads: nothing to ask
    CHECK(r.toast("Copies") == "Copies of 2 slices are on their pads. Set LEVEL on 1 of them");
    CHECK(r.track(11).playback.pitchCents == -100);
    CHECK(r.track(11).playback.reverse);
    const auto before = r.track(11);
    REQUIRE(r.cmd("slice.toPads", 0, 14, 11)); // pad 12 has a sample now, pad 13 none
    REQUIRE(r.gui->shell().popupOpen());
    CHECK(r.track(12).playback.sample.empty());
    r.gui->shell().textKey(gui::TextKey::Return); // CANCEL is the first choice
    CHECK(r.track(11) == before);
    REQUIRE(r.cmd("slice.toPads", 0, 14, 11));
    r.gui->shell().textKey(gui::TextKey::Right);
    r.gui->shell().textKey(gui::TextKey::Return);
    CHECK(r.track(11).playback.pitchCents == 0);
    CHECK(r.track(12).playback.pitchCents == -100);
    REQUIRE(r.bus.undo());
    CHECK(r.track(11) == before);
    CHECK(r.track(12).playback.sample.empty());
}

namespace
{
struct Lamps final : hal::Panel
{
    std::map<hal::Control, hal::Rgb> lit;
    hal::PanelCaps caps() const noexcept override
    {
        hal::PanelCaps c;
        c.lamps = true;
        return c;
    }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(hal::Control c, hal::Rgb rgb, std::uint8_t) noexcept override { lit[c] = rgb; }
    void commitLamps() noexcept override {}
};
} // namespace

// As on stock, whose slices have no colours: the pads are the track's colour, not those of sixteen tracks.
TEST_CASE("app: SLICE mode lights the pads in the track's colour, a slice with its own PAD COLOR in that", "[slice][colour]")
{
    Lamps lamps;
    auto native = hal::createPlatform({{"data_root", (slice_test::fs::path(APP_ARTIFACT_DIR) / "app" / "slice-lamps-root").string()}});
    REQUIRE(native.ok());
    StickPlatform platform(std::move(native.value()), {}, false, {});
    platform.attached = &lamps;
    Rig r("slice-lamps", &platform);
    const auto pads = [&] {
        r.now += 1000;
        r.gui->surface().frame(r.now, nullptr);
        std::vector<hal::Rgb> out;
        for (int pad = 0; pad < base::kPads; ++pad)
            out.push_back(lamps.lit[static_cast<hal::Control>(static_cast<int>(hal::Control::Pad1) + pad)]);
        return out;
    };
    const auto colour = [](int index) { // every slice's pad is a dim one
        const auto rgb = surface::ledColour(index).dim;
        return hal::Rgb {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8),
                         static_cast<std::uint8_t>(rgb)};
    };
    r.set(params::ParamId::TrackColour, 9);
    r.press(hal::Control::PadModeSlice);
    const auto one = pads();
    CHECK(one == std::vector<hal::Rgb>(base::kPads, colour(9)));

    REQUIRE(r.cmd("slice.setCount", 0, 32));
    REQUIRE(r.cmd("slice.setColour", 0, 18, 3));
    r.blocks(4);
    CHECK(pads() == one); // slice 19 is not among the first sixteen
    REQUIRE(r.cmd("slice.area", 0, 1));
    r.blocks(4);
    auto second = one;
    second[2] = colour(3);
    REQUIRE(second[2] != one[2]);
    CHECK(pads() == second);

    REQUIRE(r.cmd("slice.setColour", 0, 18, -1));
    r.blocks(4);
    CHECK(pads() == one); // AUTO again
}
