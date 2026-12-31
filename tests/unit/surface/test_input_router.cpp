// surface::InputRouter with PadModes, StepKeys, KeyChords and the encoder acceleration, over a real engine and a fake
// shell: what each control does in each mode, what reaches the shell, and the chords of plan §12.3 / A p.89.
// Covers PAD-001/004/006/007, SCN-011/020/021/027, SEQ-040, UI-104, A p.23, p.89.
#include "surface/InputRouter.h"

#include "base/rt/RealtimeContract.h"
#include "domain/EngineSync.h"
#include "domain/PadTriggers.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/BarMode.h"
#include "model/DrumPads.h"
#include "model/Project.h"
#include "params/Params.h"
#include "surface/ShellPort.h"
#include "surface/StepKeys.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <optional>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using domain::PadMode;
using surface::Destination;

namespace
{
struct FakeShell final : surface::ShellPort
{
    std::vector<hal::ControlEvent> forwarded;
    std::vector<Destination> opened;
    int backs = 0, ejects = 0, bootmenuExits = 0, selected = 0;
    bool allowBackExit = false;
    std::uint32_t capture = 0;
    int entry = 0, last = -1; // FULL / HALF / PARAM, the slice a pad last played
    bool deferEntry = false, takesPitch = false, takesSlices = false;
    std::uint32_t holds = 0;
    base::StepMask held; // the step keys held now, pattern 1 bar 1
    long long steps = 0;
    Destination showingNow = Destination::SetSlice;
    bool showingAny = false;
    std::vector<int> hits, slices;
    std::vector<std::pair<int, int>> asked; // scene / pattern offered for SCENE BPM ASK
    bool asks = false;

    bool askSceneTempo(int scene, int pattern) override
    {
        asked.emplace_back(scene, pattern);
        return asks;
    }

    void forward(const hal::ControlEvent& e, double) override
    {
        forwarded.push_back(e);
        if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            holds += e.kind == Kind::Press && held.none() ? 1 : 0;
            held[static_cast<std::size_t>(hal::indexOf(e.control) - 1)] = e.kind == Kind::Press;
        }
    }
    int stepEntry() const override { return entry; }
    bool deferStepEntry() const override { return deferEntry; }
    domain::HeldSteps takeHeldSteps() override { return {{0, 0, selected}, held, {}, holds}; }
    bool stepTakesPitch() const override { return takesPitch; }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    void trackHit(int t, double) override { hits.push_back(t); }
    void slicePadHit(int pad) override { slices.push_back(pad); }
    int lastSlice() const override { return last; }
    bool stepTakesSlices() const override { return takesSlices; }
    bool showing(Destination d) const override { return showingAny && showingNow == d; }
    void open(Destination d) override
    {
        opened.push_back(d);
        showingAny = true;
        showingNow = d;
    }
    void back() override
    {
        ++backs;
        showingAny = false;
    }
    std::uint32_t captures() const override { return capture; }
    long long knobSteps(int) const override { return steps; }
    void safeEject() override { ++ejects; }
    bool canHoldBackToExit() const override { return allowBackExit; }
    void exitToBootmenu() override { ++bootmenuExits; }
    bool forwardedControl(Control c) const
    {
        for (const auto& e : forwarded)
            if (e.control == c)
                return true;
        return false;
    }
};

void runBlocks(engine::Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<engine::Engine> engine = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    FakeShell shell;
    surface::InputRouter router {perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100, std::uint8_t source = hal::kSourceKeyboard)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        router.handle(e, now);
    }
    void press(Control c, int v = 100) { ev(Kind::Press, c, v); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c, int v = 100)
    {
        press(c, v);
        release(c);
    }
    // The On notes the engine applied in one block.
    std::vector<int> playedTracks()
    {
        runBlocks(*engine, 1);
        std::vector<int> out;
        for (const auto& n : engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
                out.push_back(n.track);
        return out;
    }
    const model::Track& track(int t) const { return bus.project().scenes[0].tracks[static_cast<std::size_t>(t)]; }
    // UTILITY › PADS › TRACK MODE: SILENT (true) or STANDARD (false, the default).
    void silent(bool on = true)
    {
        auto o = router.options();
        o.silentTrack = on;
        o.shiftPick = false;
        router.setOptions(o);
    }
    // UTILITY › PADS › TRACK MODE: SHIFT+PAD (SHIFT + pad in TRACK mode selects the track, silently).
    void shiftPick(bool on = true)
    {
        auto o = router.options();
        o.shiftPick = on;
        o.silentTrack = false;
        router.setOptions(o);
    }
};
} // namespace

TEST_CASE("surface: holding strip MODE opens the editor and preserves the current gesture", "[ribbon]")
{
    Rig r;
    r.tap(Control::StripMode);
    r.tap(Control::StripMode);
    r.tap(Control::StripHold);
    r.ev(Kind::Touch, Control::Strip, 83);
    r.ev(Kind::Release, Control::Strip, 83);
    r.press(Control::StripMode);
    r.router.frame(r.now += 499);
    r.router.frame(r.now += 1);
    r.router.frame(r.now += 500);
    CHECK(r.shell.opened.empty()); // held: quick map is armed, the editor waits for the release
    r.release(Control::StripMode);
    CHECK(r.shell.opened == std::vector<Destination>{Destination::TouchStrip});
    runBlocks(*r.engine, 1);
    CHECK(r.shell.opened.size() == 1);
    CHECK(r.engine->ribbon().effectivePosition() == 83);
    CHECK(r.perf.stripHold());
    CHECK(r.engine->ribbon().hold());
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::User1);
}

TEST_CASE("surface: strip MODE tap and hold work between frames and leave SHIFT + HOLD for GENERATE", "[ribbon]")
{
    Rig r;
    r.press(Control::StripMode);
    r.now += 499;
    r.release(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    r.press(Control::StripMode);
    r.now += 501;
    r.release(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    CHECK(r.shell.showing(Destination::TouchStrip));
    r.press(Control::Shift);
    r.tap(Control::StripHold);
    r.release(Control::Shift);
    CHECK(r.shell.showing(Destination::Generate));
    CHECK_FALSE(r.perf.stripHold());
}

TEST_CASE("surface: strip MODE recovers when a press loses its release", "[ribbon]")
{
    Rig r;
    r.ev(Kind::Press, Control::StripMode, 100, hal::kSourceMidi); // its release never comes
    r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    r.press(Control::StripMode);
    r.router.frame(r.now += 600);
    CHECK_FALSE(r.shell.showing(Destination::TouchStrip));
    r.router.frame(r.now += surface::InputRouter::kStripMapIdleMs);
    CHECK(r.shell.showing(Destination::TouchStrip)); // a hold whose release is lost ends by itself
    CHECK_FALSE(r.router.stripMapArmed());
    r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 2);
}

TEST_CASE("surface: holding strip MODE arms quick map, hints at half a second, and a mapping ends the hold quietly",
          "[ribbon]")
{
    Rig r;
    int hints = 0;
    r.router.stripMapHint = [&] { ++hints; };
    CHECK_FALSE(r.router.stripMapArmed());
    r.press(Control::StripMode);
    const auto hold = r.router.stripMapHold();
    CHECK(r.router.stripMapArmed());
    r.router.frame(r.now += 499);
    CHECK(hints == 0);
    r.router.frame(r.now += 1);
    r.router.frame(r.now += 16);
    CHECK(hints == 1);
    r.router.stripMapUsed(); // the app mapped a control
    r.router.frame(r.now += surface::InputRouter::kStripMapIdleMs - 1);
    CHECK(r.router.stripMapArmed()); // a mapping starts the idle time again
    r.release(Control::StripMode);
    CHECK_FALSE(r.router.stripMapArmed());
    CHECK(r.shell.opened.empty());   // no editor
    CHECK(r.perf.stripMode() == 0);  // no cycle
    r.press(Control::StripMode);
    CHECK(r.router.stripMapHold() != hold);
    r.router.stripMapUsed(); // even a quick tap that maps does not cycle
    r.release(Control::StripMode);
    CHECK(r.perf.stripMode() == 0);
    r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    r.router.stripMapUsed(); // nothing held: ignored
    r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 2);
}

TEST_CASE("surface: SHIFT + strip MODE never arms quick map", "[ribbon][scratch]")
{
    Rig r;
    int hints = 0;
    r.router.stripMapHint = [&] { ++hints; };
    r.press(Control::Shift);
    r.press(Control::StripMode);
    CHECK_FALSE(r.router.stripMapArmed());
    r.router.frame(r.now += 1000);
    r.release(Control::StripMode);
    r.release(Control::Shift);
    CHECK(hints == 0);
    CHECK(r.shell.opened.empty());
}

TEST_CASE("surface: a quick-mapped hold that is never released ends without opening the editor", "[ribbon]")
{
    Rig r;
    r.ev(Kind::Press, Control::StripMode, 100, hal::kSourceMidi);
    r.router.stripMapUsed();
    r.router.frame(r.now += surface::InputRouter::kStripMapIdleMs);
    CHECK_FALSE(r.router.stripMapArmed());
    CHECK(r.shell.opened.empty());
    r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
}

TEST_CASE("surface: SHIFT + strip MODE selects SCRATCH and plain MODE returns to PITCH", "[scratch]")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::StripMode);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1);
    using engine::mod::RibbonMode;
    CHECK(r.engine->ribbon().mode() == RibbonMode::Scratch);
    r.ev(Kind::Touch, Control::Strip, 112);
    surface::LampFrame lamps;
    r.router.lamps(lamps, {}, r.now);
    CHECK(lamps[Control::StripModePitch].mode == surface::LampMode::BlinkFast);
    CHECK(lamps[Control::StripLed8].mode == surface::LampMode::On);
    CHECK(lamps[Control::StripLed1].mode == surface::LampMode::Off);
    surface::LampFeed engineLamps;
    engineLamps.scratchStripLeds = 0; // another strip owner cancelled the audio engine's scratch
    r.router.lamps(lamps, engineLamps, r.now);
    CHECK(lamps[Control::StripLed8].mode == surface::LampMode::Off);
    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().mode() == RibbonMode::Pitch);
    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().mode() == RibbonMode::Repeat);
}

TEST_CASE("surface: SLICE pads show each slice's colour and turn unused pads off", "[slice][colour]")
{
    Rig r;
    r.tap(Control::PadModeSlice);
    surface::LampFeed feed;
    feed.sliceColours[0] = 7;
    feed.sliceColoursPicked = 0b11; // given a PAD COLOR
    feed.sliceColours[1] = 2;
    surface::LampFrame lamps;
    r.router.lamps(lamps, feed, r.now);
    CHECK(lamps[Control::Pad1].rgb == surface::ledColour(7).rgb);
    CHECK(lamps[Control::Pad2].rgb == surface::ledColour(2).rgb);
    CHECK(lamps[Control::Pad3].mode == surface::LampMode::Off);
    r.tap(Control::Pad2);
    CHECK(r.shell.slices == std::vector<int> {1});
}

// SLICE PAD COLOR: in TRACK COLOR (the default, as stock) every pad that holds a slice lights in the selected track's
// colour, PER SLICE brings the colours by slice number back, and a slice's own PAD COLOR shows in both.
TEST_CASE("surface: SLICE pads light in the track's colour unless PER SLICE is on or a slice has its own", "[slice][colour]")
{
    Rig r;
    r.tap(Control::PadModeSlice);
    surface::LampFeed feed;
    feed.sliceColours[0] = 7;
    feed.sliceColours[1] = 2;
    const auto lampsNow = [&] {
        surface::LampFrame lamps;
        r.router.lamps(lamps, feed, r.now);
        return lamps;
    };
    const auto track = lampsNow();
    CHECK(track[Control::Pad1].rgb == surface::ledColour(0).rgb); // track 1's default PAD COLOR (RED)
    CHECK(track[Control::Pad2].rgb == surface::ledColour(0).rgb);
    CHECK(track[Control::Pad1].mode != surface::LampMode::Off);
    CHECK(track[Control::Pad3].mode == surface::LampMode::Off);

    feed.sliceColoursPicked = 0b10;
    const auto picked = lampsNow();
    CHECK(picked[Control::Pad1].rgb == surface::ledColour(0).rgb);
    CHECK(picked[Control::Pad2].rgb == surface::ledColour(2).rgb);

    auto o = r.router.options();
    o.sliceTrackColour = false;
    r.router.setOptions(o);
    const auto perSlice = lampsNow();
    CHECK(perSlice[Control::Pad1].rgb == surface::ledColour(7).rgb);
    CHECK(perSlice[Control::Pad2].rgb == surface::ledColour(2).rgb);
}

TEST_CASE("key chords: the first matching row in its context")
{
    using surface::ChordAction;
    using surface::ChordContext;
    const auto find = [](Control c, std::uint8_t held, PadMode m = PadMode::Play, std::uint32_t cap = 0) {
        ChordContext ctx;
        ctx.held = held;
        ctx.mode = m;
        ctx.captures = cap;
        const auto* ch = surface::findChord(c, ctx);
        return ch != nullptr ? static_cast<int>(ch->action) : -1;
    };
    CHECK(find(Control::Scene, surface::kHeldShift) == int(ChordAction::SceneManager));
    CHECK(find(Control::StripHold, surface::kHeldShift) == int(ChordAction::Generate));
    CHECK(find(Control::StripHold, surface::kHeldNone) == -1);
    CHECK(find(Control::Scene, surface::kHeldNone) == -1);
    CHECK(find(Control::PadModeScale, surface::kHeldShift) == -1); // SHIFT + an unlit SCALE: the mode key
    CHECK(find(Control::PadModeScale, surface::kHeldShift, PadMode::Scale) == int(ChordAction::SetScale));
    CHECK(find(Control::PadModeSlice, surface::kHeldShift, PadMode::Slice) == int(ChordAction::SetSlice));
    CHECK(find(Control::PadModeTrack, surface::kHeldShift) == int(ChordAction::LiveSampling));
    CHECK(find(Control::Rec, surface::kHeldShift) == int(ChordAction::UndoRecordingPass));
    CHECK(find(Control::Rec, surface::kHeldShift, PadMode::Play, surface::kCaptureRec) == -1);
    CHECK(find(Control::Pad3, surface::kHeldShift) == int(ChordAction::PauseTrack));
    CHECK(find(Control::Pad3, surface::kHeldShift, PadMode::Mute) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldMute) == int(ChordAction::Solo));
    CHECK(find(Control::Pad3, surface::kHeldMute | surface::kHeldShift) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldPattern) == int(ChordAction::ClearTriggers));
    CHECK(find(Control::Pad3, surface::kHeldTrack) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack, PadMode::Mute) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack, PadMode::Play, surface::kCapturePads) ==
          int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldShift) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldPattern) == int(ChordAction::ClearTriggers));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldMute) == int(ChordAction::Solo));
    CHECK(find(Control::Step3, surface::kHeldTrack) == -1); // TRACK modifies the pads only
    CHECK(find(Control::Step3, surface::kHeldShift) == int(ChordAction::CopyPasteStep));
    CHECK(find(Control::Step3, surface::kHeldNone) == -1);
    CHECK(find(Control::Pad3, surface::kHeldNone) == -1);
    CHECK(find(Control::Pattern, surface::kHeldShift) == int(ChordAction::PatternLength));
    CHECK(find(Control::Home, surface::kHeldShift) == int(ChordAction::Shell));
    CHECK(find(Control::Back, surface::kHeldShift) == int(ChordAction::BootmenuBack));
    CHECK(find(Control::UsbStop, surface::kHeldShift) == int(ChordAction::ExitToBootmenu));
    CHECK(find(Control::UsbStop, surface::kHeldNone) == int(ChordAction::SafeEject));
    for (const auto& ch : surface::kChords)
        CHECK_FALSE(ch.source.empty()); // every row names its source
}

TEST_CASE("PLAY mode: a pad plays its track and the selection stays, as on the stock unit; releases always reach "
          "the engine",
          "[play-keeps-track]")
{
    Rig r;
    r.shell.selected = 2; // track 3, selected on the screen
    r.router.frame(r.now);
    r.press(Control::Pad5, 90);
    CHECK(r.shell.selected == 2);
    CHECK(r.playedTracks() == std::vector<int> {4});
    CHECK(r.shell.hits == std::vector<int> {4}); // the HOME flash still marks the pad's track
    r.release(Control::Pad5);
    CHECK(r.bridge.dropped() == 0);
    CHECK(r.shell.forwarded.empty()); // the pads are the surface's
    r.ev(Kind::Press, Control::Pad9, 100, hal::kSourceMidi); // a MIDI controller's pad: the same
    CHECK(r.playedTracks() == std::vector<int> {8});
    r.ev(Kind::Release, Control::Pad9, 0, hal::kSourceMidi);
    CHECK(r.shell.selected == 2);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 2);
}

TEST_CASE("Only TRACK mode's pads select: PLAY, SCALE and MUTE keep the selected track, at either TRACK MODE",
          "[play-keeps-track]")
{
    for (const bool silent : {false, true})
    {
        CAPTURE(silent);
        Rig r;
        r.silent(silent);
        r.shell.selected = 5;
        r.router.frame(r.now);
        r.tap(Control::Pad2); // PLAY
        CHECK(r.shell.selected == 5);
        r.tap(Control::PadModeScale);
        REQUIRE(r.router.pads().mode() == PadMode::Scale);
        r.tap(Control::Pad11);
        CHECK(r.shell.selected == 5);
        r.tap(Control::PadModeScale); // off
        r.tap(Control::PadModeMute);
        REQUIRE(r.router.pads().mode() == PadMode::Mute);
        r.tap(Control::Pad12);
        CHECK(r.track(11).mute);
        CHECK(r.shell.selected == 5);
        r.tap(Control::PadModeMute); // off
        r.tap(Control::PadModeTrack);
        REQUIRE(r.router.pads().mode() == PadMode::Track);
        r.tap(Control::Pad3);
        CHECK(r.shell.selected == 2); // TRACK mode selects (and at SILENT makes no sound)
        r.tap(Control::PadModeTrack); // off: PLAY
        REQUIRE(r.router.pads().mode() == PadMode::Play);
        r.tap(Control::Pad8);
        CHECK(r.shell.selected == 2);
        CHECK(r.shell.forwarded.empty());
    }
}

TEST_CASE("TRACK mode plays and selects; MUTE toggles mutes; the lit key turns its mode off (UI-104)")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.press(Control::Pad3);
    CHECK(r.shell.selected == 2);
    CHECK(r.playedTracks() == std::vector<int> {2});
    r.release(Control::Pad3);
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);
    r.tap(Control::Pad7);
    CHECK(r.track(6).mute);
    r.tap(Control::Pad7);
    CHECK_FALSE(r.track(6).mute);
    r.press(Control::Shift);
    r.tap(Control::Pad2); // SHIFT + pad in MUTE mode: the others
    r.release(Control::Shift);
    CHECK_FALSE(r.track(1).mute);
    CHECK(r.track(0).mute);
    CHECK(r.track(15).mute);
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Play);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().mode == engine::notes::PadMode::Play);
}

TEST_CASE("MUTE held: the pads toggle solos and the release restores the mode the press found")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    r.press(Control::PadModeMute);
    CHECK(r.router.pads().muteHeld());
    r.tap(Control::Pad4);
    CHECK(r.track(3).solo);
    CHECK(r.playedTracks().empty());
    r.release(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Track);
    // MUTE pressed and released alone: a mode key press
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);
}

TEST_CASE("SLICE is refused on a MIDI track and ends when one becomes selected (manual p.49)")
{
    Rig r;
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}), 2.0));
    r.shell.selected = 2;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.shell.selected = 0;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Slice);
    // The bridge drains live notes before messages: the pad state reaches the engine a block before the pad (the
    // frame tick posts the selection made on the screen long before a hit in practice).
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    r.press(Control::Pad9); // SLICE: the pad plays the selected track, the selection stays
    CHECK(r.shell.selected == 0);
    CHECK(r.playedTracks() == std::vector<int> {0});
    r.release(Control::Pad9);
    r.shell.selected = 2; // selected on the screen
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("PAD MODE SELECT RESPONSE OVER 1sec: a mode key must be held (PAD-007)")
{
    Rig r;
    surface::SurfaceOptions o;
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeTrack);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack); // too short: nothing
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.release(Control::PadModeTrack);
}

namespace
{
// Every pad event the engine applied in one block (notes, chokes, pressure): none = the pads were silent.
int padEvents(Rig& r)
{
    runBlocks(*r.engine, 1);
    int n = 0;
    for (const auto& e : r.engine->router().blockEvents())
        n += e.source == engine::notes::NoteSource::Pad ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("TRACK + pad selects that track silently and keeps the pad mode, in every mode", "[track-select]")
{
    const auto start = GENERATE(PadMode::Play, PadMode::Track, PadMode::Mute, PadMode::Slice, PadMode::Scale);
    Rig r;
    r.silent();
    const Control key[] = {Control::Count, Control::PadModeTrack, Control::PadModeMute, Control::PadModeSlice,
                           Control::PadModeScale};
    if (start != PadMode::Play)
        r.tap(key[static_cast<int>(start)]);
    REQUIRE(r.router.pads().mode() == start);
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);

    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().trackHeld());
    CHECK(r.router.pads().mode() == start); // nothing switches on the press
    r.press(Control::Pad6, 120);
    CHECK(r.shell.selected == 5);
    CHECK(padEvents(r) == 0); // no note (PLAY, TRACK, SCALE; MUTE and SLICE by the checks below)
    CHECK(r.shell.hits.empty()); // no HOME flash
    CHECK(r.shell.slices.empty());
    r.release(Control::Pad6);
    r.tap(Control::Pad11);
    CHECK(r.shell.selected == 10);
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.router.pads().trackHeld());
    CHECK(r.router.pads().mode() == start); // the release after a pad is not the mode key
    CHECK(padEvents(r) == 0);
    for (int t = 0; t < 16; ++t)
        CHECK_FALSE(r.track(t).mute); // MUTE mode: TRACK + pad does not toggle a mute
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 10);
    CHECK(static_cast<int>(r.engine->router().padState().mode) == static_cast<int>(start));

    // Let go: the pads are the mode's again (only TRACK mode's select; PLAY keeps the selection, as on the unit).
    r.press(Control::Pad3);
    CHECK(r.shell.selected == (start == PadMode::Track ? 2 : 10));
    r.release(Control::Pad3);
}

TEST_CASE("TRACK alone is still the mode key, on its release; another mode key in the hold decides", "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.tap(Control::PadModeTrack); // the lit key turns its mode off (UI-104)
    CHECK(r.router.pads().mode() == PadMode::Play);

    r.press(Control::PadModeTrack);
    r.tap(Control::PadModeScale);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale); // SCALE was the last key pressed: TRACK's release is no tap

    r.press(Control::Shift); // SHIFT + TRACK opens LIVE SAMPLING; its release is no tap either
    r.press(Control::PadModeTrack);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.opened == std::vector<Destination> {Destination::LiveSampling});
    CHECK(r.router.pads().mode() == PadMode::Scale);
    CHECK_FALSE(r.router.pads().trackHeld());

    r.press(Control::PadModeTrack); // a chord in the hold (SHIFT + lit SCALE: SET SCALE): TRACK's release is no tap
    r.press(Control::Shift);
    r.tap(Control::PadModeScale);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.opened.back() == Destination::SetScale);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack); // any other key in the hold
    r.tap(Control::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);
}

TEST_CASE("TRACK + pad: SHIFT, PATTERN and MUTE held with it; SLICE still ends on a MIDI track (manual p.49)",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    r.tap(Control::Pad4); // not SHIFT + pad's pause: TRACK makes the pads select
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);

    r.perf.toggleStep(0, 0, 6, 0);
    REQUIRE(r.perf.stepTrig(0, 0, 6, 0) == 1);
    r.press(Control::Pattern);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad7); // PATTERN + pad clears, and TRACK stays a modifier
    r.release(Control::PadModeTrack);
    r.release(Control::Pattern);
    CHECK(r.perf.stepTrig(0, 0, 6, 0) == 0);
    CHECK(r.router.pads().mode() == PadMode::Play);
    CHECK(r.shell.selected == 3);

    r.press(Control::PadModeTrack);
    r.press(Control::PadModeMute);
    r.tap(Control::Pad5); // MUTE held: the pad solos (the MUTE row comes first)
    r.release(Control::PadModeMute);
    r.release(Control::PadModeTrack);
    CHECK(r.track(4).solo);
    CHECK(r.shell.selected == 3);
    CHECK(r.router.pads().mode() == PadMode::Play); // the solo gesture puts back the mode; TRACK's release is no tap

    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {8}), 2.0));
    r.tap(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad2); // an audio track: SLICE stays
    CHECK(r.router.pads().mode() == PadMode::Slice);
    r.tap(Control::Pad9); // the MIDI track: SLICE cannot be used there
    CHECK(r.shell.selected == 8);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("TRACK + pad under OVER 1sec: a pad cancels the pending switch, and undoes one already made",
          "[track-select]")
{
    Rig r;
    r.silent();
    surface::SurfaceOptions o = r.router.options(); // TRACK MODE SILENT kept
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeScale);
    r.now += 1000;
    r.router.frame(r.now);
    REQUIRE(r.router.pads().mode() == PadMode::Scale);
    r.release(Control::PadModeScale);

    r.press(Control::PadModeTrack);
    r.now += 500;
    r.router.frame(r.now);
    r.tap(Control::Pad3);
    CHECK(r.shell.selected == 2);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Scale); // the pad cancelled the switch
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Track); // held long enough: the mode key
    r.tap(Control::Pad5);
    CHECK(r.shell.selected == 4);
    CHECK(r.router.pads().mode() == PadMode::Scale); // a pad after it: back to the mode the press found
    CHECK(padEvents(r) == 0);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track); // no pad: the switch stays

    r.tap(Control::PadModeTrack); // too short under OVER 1sec: TRACK stays on
    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    REQUIRE(r.router.pads().mode() == PadMode::Play); // the held TRACK turned its lit mode off
    r.press(Control::PadModeSlice);
    r.now += 1000;
    r.router.frame(r.now);
    r.release(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    r.tap(Control::Pad6); // SLICE switched after TRACK did: the pad does not undo it
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Slice);
}

TEST_CASE("TRACK + pad while a popup takes the pads selects without the popup's pad; SCENE MANAGER follows",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.shell.capture = surface::kCapturePads; // TO PAD: its pad would send the slice
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad12);
    CHECK(r.shell.selected == 11);
    r.press(Control::Pattern); // PATTERN + pad and MUTE + pad leave a pad-taking popup its pad: TRACK still selects
    r.tap(Control::Pad13);
    r.release(Control::Pattern);
    CHECK(r.shell.selected == 12);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off); // the pad was the PATTERN hold's too: no mode change
    r.press(Control::PadModeMute);
    r.tap(Control::Pad14);
    r.release(Control::PadModeMute);
    CHECK(r.shell.selected == 13);
    CHECK_FALSE(r.track(13).solo);
    CHECK(r.router.pads().mode() == PadMode::Play); // the same for MUTE: its release is not the mode key
    for (const auto& e : r.shell.forwarded)
        CHECK(e.kind != Kind::Press); // the popup gets the releases only (it ends nothing of its own)
    CHECK(r.shell.forwarded.size() == 3);
    r.release(Control::PadModeTrack);

    r.shell.forwarded.clear();
    r.shell.capture = surface::kSharePads; // SCENE MANAGER's track tab sees the pads too
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad2);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.selected == 1);
    REQUIRE(r.shell.forwarded.size() == 2);
    CHECK(r.shell.forwarded[0].control == Control::Pad2);
    CHECK(r.shell.forwarded[0].kind == Kind::Press);
    CHECK(r.shell.forwarded[1].kind == Kind::Release);
    CHECK(padEvents(r) == 0);
}

TEST_CASE("a screen without TRACK mode (SAMPLING/EDIT): TRACK mode ends on entry, the TRACK key does nothing and the "
          "pads play without selecting",
          "[track-select][sampling]")
{
    const bool silent = GENERATE(false, true);
    CAPTURE(silent);
    Rig r;
    r.silent(silent);
    const auto enter = [&r] { r.shell.capture = surface::kCaptureRec | surface::kNoTrackMode; };
    const auto mode = [&r] { return r.router.pads().mode(); };
    r.shell.selected = 8;
    r.tap(Control::PadModeTrack);
    REQUIRE(mode() == PadMode::Track);
    enter(); // the event that opened the screen, with no frame in between
    r.ev(Kind::Release, Control::SelectorPush, 0);
    CHECK(mode() == PadMode::Play);
    CHECK(r.perf.padMode() == PadMode::Play);

    r.press(Control::Pad5);
    CHECK(r.playedTracks() == std::vector<int> {4}); // its own track, not the selected one
    r.release(Control::Pad5);
    CHECK(r.shell.selected == 8);
    r.tap(Control::PadModeTrack);
    CHECK(mode() == PadMode::Play);
    r.press(Control::PadModeTrack); // TRACK held: no TRACK + pad here, at SILENT either
    r.press(Control::Pad6);
    CHECK(r.playedTracks() == std::vector<int> {5});
    r.release(Control::Pad6);
    r.release(Control::PadModeTrack);
    CHECK(mode() == PadMode::Play);
    CHECK(r.shell.selected == 8);
    for (const auto& e : r.shell.forwarded)
        CHECK_FALSE(hal::isPad(e.control)); // the screen never sees them

    r.tap(Control::PadModeMute); // the other modes work as on any screen
    CHECK(mode() == PadMode::Mute);
    r.tap(Control::Pad7);
    CHECK(r.track(6).mute);
    CHECK(r.shell.selected == 8);
    r.tap(Control::PadModeScale);
    CHECK(mode() == PadMode::Scale);
    runBlocks(*r.engine, 1); // the mode reaches the engine before the pad
    r.press(Control::Pad3);
    CHECK(r.playedTracks() == std::vector<int> {8}); // the selected track's scale
    r.release(Control::Pad3);
    r.tap(Control::PadModeSlice);
    CHECK(mode() == PadMode::Slice);
    r.tap(Control::PadModeSlice);
    CHECK(mode() == PadMode::Play);

    r.shell.capture = 0; // the screen closes: TRACK stays off until its key is pressed again
    r.router.frame(r.now);
    CHECK(mode() == PadMode::Play);
    r.tap(Control::PadModeTrack);
    CHECK(mode() == PadMode::Track);
    r.tap(Control::Pad2);
    CHECK(r.shell.selected == 1);
}

TEST_CASE("a screen without TRACK mode: nothing begun before it brings TRACK back", "[track-select][sampling]")
{
    Rig r;
    const auto enter = [&r] {
        r.shell.capture = surface::kCaptureRec | surface::kNoTrackMode;
        r.router.frame(r.now);
    };
    const auto mode = [&r] { return r.router.pads().mode(); };
    SECTION("SILENT: a mode entered from TRACK returns to PLAY")
    {
        r.silent();
        r.tap(Control::PadModeTrack);
        r.tap(Control::PadModeMute);
        REQUIRE(r.router.pads().base() == PadMode::Track);
        enter();
        CHECK(mode() == PadMode::Mute); // MUTE stays lit
        r.tap(Control::PadModeMute);
        CHECK(mode() == PadMode::Play);
    }
    SECTION("SILENT: TRACK held on entry: its release is no tap, its pads play")
    {
        r.silent();
        r.press(Control::PadModeTrack);
        enter();
        r.press(Control::Pad4);
        CHECK(r.playedTracks() == std::vector<int> {3});
        r.release(Control::Pad4);
        CHECK(r.shell.selected == 0);
        r.release(Control::PadModeTrack);
        CHECK(mode() == PadMode::Play);
    }
    SECTION("SILENT: TRACK alone held on entry: its release switches nothing")
    {
        r.silent();
        r.press(Control::PadModeTrack);
        enter();
        r.release(Control::PadModeTrack);
        CHECK(mode() == PadMode::Play);
    }
    SECTION("OVER 1sec: TRACK held since before does not switch when its time is up")
    {
        auto o = r.router.options();
        o.modeHoldMs = 1000;
        r.router.setOptions(o);
        r.press(Control::PadModeTrack);
        r.shell.capture = surface::kCaptureRec | surface::kNoTrackMode;
        r.now += 1500; // the first frame on the screen comes after the hold time
        r.router.frame(r.now);
        CHECK(mode() == PadMode::Play);
        r.release(Control::PadModeTrack);
        r.press(Control::PadModeMute); // the control: MUTE still switches after its hold
        r.now += 1500;
        r.router.frame(r.now);
        r.release(Control::PadModeMute);
        CHECK(mode() == PadMode::Mute);
    }
    SECTION("MUTE held since TRACK mode: a solo gesture's end returns to PLAY")
    {
        r.tap(Control::PadModeTrack);
        r.press(Control::PadModeMute);
        enter();
        r.tap(Control::Pad3);
        r.release(Control::PadModeMute);
        CHECK(r.track(2).solo);
        CHECK(mode() == PadMode::Play);
        CHECK(r.perf.padMode() == PadMode::Play);
    }
    SECTION("MUTE + TRACK: no mute latch begins")
    {
        enter();
        r.press(Control::PadModeMute);
        r.press(Control::PadModeTrack);
        CHECK_FALSE(r.router.pads().latching());
        r.release(Control::PadModeTrack);
        r.release(Control::PadModeMute);
    }
}

TEST_CASE("a screen that shows slices: SLICE mode while it is open, then the mode it found", "[pads][slice]")
{
    Rig r;
    const auto mode = [&r] { return r.router.pads().mode(); };
    const auto show = [&r](bool on) {
        r.shell.capture = on ? surface::kSliceMode | surface::kSliceScreen : 0;
        r.router.frame(r.now);
    };
    const auto check = [&](PadMode expected) {
        CHECK(mode() == expected);
        CHECK(r.perf.padMode() == expected); // the engine plays the pads: it must hear of it too
    };
    SECTION("PLAY, TRACK, MUTE and SCALE come back")
    {
        const auto [key, found] = GENERATE(table<Control, PadMode>({{Control::Home, PadMode::Play},
                                                                   {Control::PadModeTrack, PadMode::Track},
                                                                   {Control::PadModeMute, PadMode::Mute},
                                                                   {Control::PadModeScale, PadMode::Scale}}));
        r.tap(key);
        REQUIRE(mode() == found);
        show(true);
        check(PadMode::Slice);
        r.tap(Control::Pad3); // a pad is no mode key
        CHECK(r.shell.slices.size() == 1);
        show(false);
        check(found);
    }
    SECTION("the event that opens and the one that closes the screen switch at once, before the next pad")
    {
        r.shell.capture = surface::kSliceMode;
        r.ev(Kind::Release, Control::SelectorPush, 0);
        check(PadMode::Slice);
        r.shell.capture = 0;
        r.ev(Kind::Release, Control::Back, 0);
        check(PadMode::Play);
    }
    SECTION("a SLICE mode that was on already stays on")
    {
        r.tap(Control::PadModeSlice);
        show(true);
        show(false);
        check(PadMode::Slice);
    }
    SECTION("a mode key pressed there is the user's: it stays, there and after")
    {
        const auto key = GENERATE(Control::PadModeScale, Control::PadModeMute, Control::PadModeTrack);
        show(true);
        r.tap(key);
        const auto chosen = mode();
        REQUIRE(chosen != PadMode::Slice);
        r.router.frame(r.now += 16);
        check(chosen);
        show(false);
        check(chosen);
    }
    SECTION("a mode key pressed there is the user's until the screen closes, over a track without slices too")
    {
        const auto key = GENERATE(Control::PadModeScale, Control::PadModeMute);
        show(true);
        r.tap(key);
        const auto chosen = mode();
        r.shell.capture = surface::kSliceScreen;
        r.router.frame(r.now += 16);
        check(chosen);
        show(true);
        check(chosen);
        show(false);
        check(chosen);
        show(true); // opened again, it asks again
        check(PadMode::Slice);
    }
    SECTION("a track without slices gives the old mode back, and SLICE returns with the slices")
    {
        show(true);
        r.shell.capture = surface::kSliceScreen;
        r.router.frame(r.now += 16);
        check(PadMode::Play);
        show(true);
        check(PadMode::Slice);
        show(false);
        check(PadMode::Play);
    }
    SECTION("TRACK + a pad there under OVER 1sec, held past its time: the old mode still comes back")
    {
        r.silent();
        auto o = r.router.options();
        o.modeHoldMs = 1000;
        r.router.setOptions(o);
        show(true);
        r.press(Control::PadModeTrack);
        r.router.frame(r.now += 1200);
        CHECK(mode() == PadMode::Track);
        r.tap(Control::Pad4);
        r.release(Control::PadModeTrack);
        r.router.frame(r.now += 16);
        CHECK(mode() == PadMode::Slice);
        show(false);
        check(PadMode::Play);
    }
    SECTION("the lit SLICE key turns it off there, and on again: then SLICE is the user's")
    {
        show(true);
        r.tap(Control::PadModeSlice);
        r.router.frame(r.now += 16);
        check(PadMode::Play);
        r.tap(Control::PadModeSlice);
        show(false);
        check(PadMode::Slice);
    }
    SECTION("a solo gesture there keeps SLICE, and the old mode still comes back")
    {
        r.tap(Control::PadModeScale);
        show(true);
        r.press(Control::PadModeMute);
        r.tap(Control::Pad3);
        r.release(Control::PadModeMute);
        CHECK(r.track(2).solo);
        check(PadMode::Slice);
        show(false);
        check(PadMode::Scale);
    }
    SECTION("the screen opens or closes while MUTE is held: the gesture ends first")
    {
        r.press(Control::PadModeMute);
        r.tap(Control::Pad3);
        show(true);
        CHECK(r.perf.padMode() == PadMode::Mute); // the pads still solo
        r.release(Control::PadModeMute);
        r.router.frame(r.now);
        check(PadMode::Slice);
        r.press(Control::PadModeMute);
        r.tap(Control::Pad4);
        show(false);
        CHECK(r.perf.padMode() == PadMode::Mute);
        r.release(Control::PadModeMute);
        r.router.frame(r.now);
        check(PadMode::Play);
    }
    SECTION("on to a screen without TRACK mode: a TRACK mode found before ends there")
    {
        r.tap(Control::PadModeTrack);
        show(true);
        r.shell.capture = surface::kCaptureRec | surface::kNoTrackMode;
        r.router.frame(r.now);
        check(PadMode::Play);
        r.shell.capture = 0;
        r.router.frame(r.now);
        check(PadMode::Play);
    }
}

TEST_CASE("a screen without TRACK mode: the fast path's pads sound there, once, and select nothing",
          "[track-select][sampling]")
{
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.silent(); // TRACK MODE SILENT: in TRACK mode the engine's pads are silent
    r.router.setDirectPads(true);
    r.tap(Control::PadModeTrack);
    REQUIRE(r.perf.padsSilent());
    r.shell.capture = surface::kCaptureRec | surface::kNoTrackMode;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.perf.padsSilent());
    triggers.padHit(base::PadIndex::fromNumber(5), 100, 0);
    r.ev(Kind::Press, Control::Pad5, 100, hal::kSourcePanel);
    CHECK(r.playedTracks() == std::vector<int> {4});
    CHECK(r.shell.selected == 0);
    triggers.padRelease(base::PadIndex::fromNumber(5), 0);
    r.ev(Kind::Release, Control::Pad5, 0, hal::kSourcePanel);
}

TEST_CASE("pads: LIVE SAMPLING sees a pad only while it is a track's (PLAY, TRACK), not in MUTE, SLICE or SCALE",
          "[live]")
{
    Rig r;
    r.shell.capture = surface::kCaptureRec | surface::kShareTrackPads;
    const auto pads = [&] {
        int n = 0;
        for (const auto& e : r.shell.forwarded)
            n += hal::isPad(e.control) ? 1 : 0;
        r.shell.forwarded.clear();
        return n;
    };
    r.tap(Control::Pad3); // PLAY: the screen sees the press and the release, and the pad still sounds
    CHECK(pads() == 2);
    CHECK(padEvents(r) > 0);
    for (const auto mode : {Control::PadModeMute, Control::PadModeSlice, Control::PadModeScale})
    {
        CAPTURE(static_cast<int>(mode));
        r.tap(mode);
        r.shell.forwarded.clear();
        r.tap(Control::Pad3);
        CHECK(pads() == 0);
        r.tap(mode); // off: PLAY again
    }
    r.tap(Control::Pad3);
    CHECK(pads() == 2);
}

TEST_CASE("direct pads: TRACK held silences the fast path's pads; its release lets them sound", "[track-select]")
{
    Rig r;
    r.silent();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    r.press(Control::PadModeTrack);
    CHECK(r.perf.padsSilent());
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    pad(4, true);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    pad(4, false);
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.perf.padsSilent());
    CHECK(r.router.pads().mode() == PadMode::Play);
    runBlocks(*r.engine, 1);
    pad(4, true);
    CHECK(r.playedTracks() == std::vector<int> {3});
    pad(4, false);
}

namespace
{
bool choked(Rig& r, int track)
{
    runBlocks(*r.engine, 1);
    for (const auto& e : r.engine->router().blockEvents())
        if (e.source == engine::notes::NoteSource::Pad && e.kind == engine::notes::NoteKind::Choke && e.track == track)
            return true;
    return false;
}
} // namespace

TEST_CASE("TRACK MODE STANDARD (the default): TRACK switches on its press and TRACK + pad plays", "[track-select]")
{
    Rig r;
    CHECK_FALSE(r.router.options().silentTrack);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track); // the stock mode key: on its press (IMMEDIATELY)
    CHECK_FALSE(r.router.pads().trackHeld());
    r.press(Control::Pad6);
    CHECK(r.shell.selected == 5);
    CHECK(r.playedTracks() == std::vector<int> {5}); // no TRACK + pad: the pad plays as in TRACK mode
    r.release(Control::Pad6);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);

    r.tap(Control::PadModeScale);
    r.tap(Control::PadModeScale); // the lit key off: to PLAY, not back to TRACK
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("TRACK MODE SHIFT+PAD: SHIFT + pad in TRACK mode selects the track silently and keeps the screen",
          "[track-select]")
{
    Rig r;
    r.shiftPick();
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    r.press(Control::Pad4); // a plain pad still plays and selects
    CHECK(r.shell.selected == 3);
    CHECK(r.playedTracks() == std::vector<int> {3});
    r.release(Control::Pad4);
    runBlocks(*r.engine, 1);
    r.shell.hits.clear();
    r.press(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT reaches the engine before the pad
    r.press(Control::Pad7);
    CHECK(r.shell.selected == 6); // SHIFT + pad: that track is selected
    CHECK(r.router.pads().mode() == PadMode::Track);
    CHECK(padEvents(r) == 0); // silently: no note, no choke, no pressure
    CHECK(r.shell.hits.empty()); // and no HOME flash
    CHECK(r.shell.opened.empty()); // the screen stays
    r.release(Control::Pad7);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 6);
    CHECK(padEvents(r) == 0);
    // Outside TRACK mode SHIFT + pad still pauses its track (A p.89).
    r.tap(Control::PadModeTrack); // TRACK off: PLAY
    REQUIRE(r.router.pads().mode() == PadMode::Play);
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    r.press(Control::Pad2);
    CHECK(choked(r, 1));
    r.release(Control::Pad2);
    r.release(Control::Shift);
}

TEST_CASE("TRACK MODE SHIFT+PAD with the pads' fast path: SHIFT + pad picks the track and makes no sound",
          "[track-select]")
{
    Rig r;
    r.shiftPick();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    // A panel pad: the reader thread's hit first, then the event through the UI loop.
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    r.shell.hits.clear();
    r.press(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT reaches the engine before the pad
    pad(7, true);
    CHECK(r.shell.selected == 6); // the pick
    CHECK(r.router.pads().mode() == PadMode::Track);
    CHECK(padEvents(r) == 0); // the fast path's press is silent: no note and no SHIFT + pad Choke
    CHECK(r.shell.hits.empty());
    pad(7, false);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 6);
    CHECK(padEvents(r) == 0);
    // Outside TRACK mode the fast path's SHIFT + pad still pauses its track (A p.89).
    r.tap(Control::PadModeTrack); // TRACK off: PLAY
    REQUIRE(r.router.pads().mode() == PadMode::Play);
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    pad(3, true);
    CHECK(choked(r, 2));
    pad(3, false);
    r.release(Control::Shift);
}

TEST_CASE("TRACK MODE SILENT: TRACK mode's pads only select; SHIFT + pad still pauses; MUTE held still solos",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    CHECK(r.router.pads().padsSelectOnly());
    runBlocks(*r.engine, 1);
    r.press(Control::Pad4);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    CHECK(r.shell.hits.empty()); // no HOME flash
    r.release(Control::Pad4);
    CHECK(padEvents(r) == 0);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 3);

    r.press(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT reaches the engine before the pad
    r.press(Control::Pad7);
    CHECK(choked(r, 6)); // SHIFT + pad: the engine pauses that track (A p.89)
    CHECK(r.shell.selected == 3);
    r.release(Control::Pad7);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT's release reaches the engine before the next pad

    r.press(Control::PadModeMute);
    r.tap(Control::Pad5);
    r.release(Control::PadModeMute);
    CHECK(r.track(4).solo);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.press(Control::PadModeMute);
    r.tap(Control::Pad5); // the solo off again
    r.release(Control::PadModeMute);
    REQUIRE_FALSE(r.track(4).solo);

    r.tap(Control::PadModeTrack); // TRACK off: PLAY plays again
    REQUIRE(r.router.pads().mode() == PadMode::Play);
    r.press(Control::Pad2);
    CHECK(r.playedTracks() == std::vector<int> {1});
    r.release(Control::Pad2);

    r.silent(false); // back to STANDARD: TRACK mode plays
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    CHECK_FALSE(r.router.pads().padsSelectOnly());
    r.press(Control::Pad3);
    CHECK(r.playedTracks() == std::vector<int> {2});
    r.release(Control::Pad3);
}

TEST_CASE("TRACK MODE SILENT: MUTE, SLICE or SCALE turned off returns to the TRACK or PLAY it came from",
          "[track-select]")
{
    Rig r;
    r.silent();
    const auto mode = [&r] { return r.router.pads().mode(); };
    r.tap(Control::PadModeTrack);
    r.tap(Control::PadModeScale);
    CHECK(mode() == PadMode::Scale);
    r.tap(Control::PadModeSlice); // one temporary mode to another keeps the base
    CHECK(mode() == PadMode::Slice);
    r.tap(Control::PadModeSlice);
    CHECK(mode() == PadMode::Track);
    r.tap(Control::PadModeMute);
    CHECK(mode() == PadMode::Mute);
    r.tap(Control::PadModeMute);
    CHECK(mode() == PadMode::Track);

    r.tap(Control::PadModeTrack); // TRACK off: PLAY becomes the base
    CHECK(mode() == PadMode::Play);
    r.tap(Control::PadModeScale);
    r.tap(Control::PadModeScale);
    CHECK(mode() == PadMode::Play);

    // SLICE ended by a MIDI track (manual p.49) returns to the base too.
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {8}), 2.0));
    r.tap(Control::PadModeTrack);
    r.tap(Control::PadModeSlice);
    REQUIRE(mode() == PadMode::Slice);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad9);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.selected == 8);
    CHECK(mode() == PadMode::Track);

    // OVER 1sec: a pad in the TRACK hold puts back the mode and the base the press found.
    r.tap(Control::PadModeTrack);
    REQUIRE(mode() == PadMode::Play);
    auto o = r.router.options();
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeTrack);
    r.now += 1100;
    r.router.frame(r.now);
    REQUIRE(mode() == PadMode::Track);
    r.tap(Control::Pad2);
    r.release(Control::PadModeTrack);
    CHECK(mode() == PadMode::Play);
    r.press(Control::PadModeScale);
    r.now += 1100;
    r.router.frame(r.now);
    r.release(Control::PadModeScale);
    r.press(Control::PadModeScale);
    r.now += 1100;
    r.router.frame(r.now);
    r.release(Control::PadModeScale);
    CHECK(mode() == PadMode::Play); // the base is PLAY again, not the TRACK the undone switch made
}

TEST_CASE("TRACK MODE SILENT: the fast path's pads are silent in TRACK mode but for SHIFT + pad", "[track-select]")
{
    Rig r;
    r.silent();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    CHECK_FALSE(r.perf.padsSilent());
    r.tap(Control::PadModeTrack);
    CHECK(r.perf.padsSilent());
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    pad(4, true);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    pad(4, false);
    CHECK(padEvents(r) == 0);

    r.press(Control::Shift);
    CHECK_FALSE(r.perf.padsSilent());
    runBlocks(*r.engine, 1);
    pad(6, true);
    CHECK(choked(r, 5));
    pad(6, false);
    r.release(Control::Shift);
    CHECK(r.perf.padsSilent());

    r.silent(false); // STANDARD while TRACK mode is on: the pads sound at once
    CHECK_FALSE(r.perf.padsSilent());
    runBlocks(*r.engine, 1);
    pad(2, true);
    CHECK(r.playedTracks() == std::vector<int> {1});
    pad(2, false);
}

TEST_CASE("TRACK MODE SILENT: a mode switch reaches the engine with its silence in one message", "[track-select]")
{
    // The engine can apply the messages of one event across two blocks; here the queue has room for one message
    // only, so a mode posted with the old silence would be all the engine gets.
    Rig r;
    r.silent();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    constexpr int kDrainBlocks = static_cast<int>(engine::bridge::EngineBridge::kMsgCapacity) /
                                     engine::bridge::EngineBridge::kMaxPerBlock + 2;
    const auto leaveOnePlace = [&] {
        runBlocks(*r.engine, kDrainBlocks);
        const auto again = [&] {
            return r.bridge.control(engine::bridge::ControlId::PadMode, static_cast<float>(r.perf.padMode()),
                                    r.perf.padsSilent()); // the state the engine has: no change
        };
        int places = 0;
        while (again())
            ++places;
        runBlocks(*r.engine, kDrainBlocks);
        for (int i = 1; i < places; ++i)
            REQUIRE(again());
        return r.bridge.dropped();
    };
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    REQUIRE(r.perf.padsSilent());

    SECTION("MUTE released after a solo returns to TRACK mode, silent")
    {
        r.press(Control::PadModeMute);
        pad(6, true); // a solo: the release restores the mode the press found
        pad(6, false);
        CHECK_FALSE(r.perf.padsSilent());
        const auto dropped = leaveOnePlace();
        r.release(Control::PadModeMute);
        CHECK(r.router.pads().mode() == PadMode::Track);
        CHECK(r.perf.padsSilent());
        CHECK(r.bridge.dropped() == dropped);
        runBlocks(*r.engine, kDrainBlocks);
        pad(4, true);
        CHECK(padEvents(r) == 0);
        pad(4, false);
    }
    SECTION("SCALE turned off returns to TRACK mode, silent")
    {
        r.tap(Control::PadModeScale);
        CHECK_FALSE(r.perf.padsSilent());
        const auto dropped = leaveOnePlace();
        r.tap(Control::PadModeScale);
        CHECK(r.router.pads().mode() == PadMode::Track);
        CHECK(r.perf.padsSilent());
        CHECK(r.bridge.dropped() == dropped);
        runBlocks(*r.engine, kDrainBlocks);
        pad(4, true);
        CHECK(padEvents(r) == 0);
        pad(4, false);
    }
    SECTION("OVER 1sec: SCALE held off returns to TRACK mode, silent, at the frame the hold time ends")
    {
        auto o = r.router.options();
        o.modeHoldMs = 1000;
        r.router.setOptions(o);
        r.press(Control::PadModeScale);
        r.router.frame(r.now += 1000);
        r.release(Control::PadModeScale);
        REQUIRE(r.router.pads().mode() == PadMode::Scale);
        CHECK_FALSE(r.perf.padsSilent());
        const auto dropped = leaveOnePlace();
        r.press(Control::PadModeScale);
        r.router.frame(r.now += 1000);
        CHECK(r.router.pads().mode() == PadMode::Track);
        CHECK(r.perf.padsSilent());
        CHECK(r.bridge.dropped() == dropped);
        r.release(Control::PadModeScale);
        runBlocks(*r.engine, kDrainBlocks);
        pad(4, true);
        CHECK(padEvents(r) == 0);
        pad(4, false);
    }
    SECTION("TRACK turned off: PLAY sounds")
    {
        const auto dropped = leaveOnePlace();
        r.tap(Control::PadModeTrack);
        CHECK(r.router.pads().mode() == PadMode::Play);
        CHECK_FALSE(r.perf.padsSilent());
        CHECK(r.bridge.dropped() == dropped);
        runBlocks(*r.engine, kDrainBlocks);
        pad(4, true);
        CHECK(r.playedTracks() == std::vector<int> {3});
        pad(4, false);
    }
}

TEST_CASE("TRACK MODE back to STANDARD during a TRACK hold ends the hold", "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    REQUIRE(r.router.pads().trackHeld());
    r.silent(false);
    CHECK_FALSE(r.router.pads().trackHeld());
    r.press(Control::Pad6);
    CHECK(r.playedTracks() == std::vector<int> {5}); // no TRACK + pad left
    r.release(Control::Pad6);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("transport keys drive the performer; a screen that takes REC gets it")
{
    Rig r;
    r.tap(Control::Play);
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    r.tap(Control::Stop);
    CHECK(r.perf.transport() == domain::TransportState::Stopped);
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    r.shell.capture = surface::kCaptureRec;
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    CHECK(r.shell.forwardedControl(Control::Rec));
    CHECK_FALSE(r.shell.forwardedControl(Control::Play));
}

TEST_CASE("GATE PLAY: PLAY let go first cuts the cue, STOP let go first lets it play on")
{
    Rig r;
    using domain::TransportState;
    r.press(Control::Stop);
    r.press(Control::Play);
    CHECK(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Playing);
    runBlocks(*r.engine, 2);
    REQUIRE(r.engine->transport().playing());
    CHECK_FALSE(r.engine->transport().hardStopThisBlock());
    r.release(Control::Play);
    CHECK_FALSE(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Stopped);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->transport().playing());
    CHECK(r.engine->transport().hardStopThisBlock()); // the cue ends sharply: the second STOP's hard stop...
    CHECK(r.engine->transport().transport().cueStopThisBlock()); // ...that leaves a held XY FX on
    r.release(Control::Stop);

    r.press(Control::Stop); // STOP let go first: the cue latches and PLAY's release does nothing
    r.press(Control::Play);
    REQUIRE(r.perf.gating());
    runBlocks(*r.engine, 2); // the STOP press itself was a hard stop
    r.release(Control::Stop);
    CHECK_FALSE(r.perf.gating());
    r.release(Control::Play);
    CHECK(r.perf.transport() == TransportState::Playing);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->transport().playing());
    CHECK_FALSE(r.engine->transport().hardStopThisBlock());
    r.tap(Control::Stop);
    r.tap(Control::Stop);

    r.press(Control::Stop); // again, PLAY let go while STOP is still held
    r.press(Control::Play);
    REQUIRE(r.perf.gating());
    r.release(Control::Play);
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.press(Control::Play); // STOP still held: another gate
    CHECK(r.perf.gating());
    r.release(Control::Play);
    r.release(Control::Stop);
    CHECK(r.perf.transport() == TransportState::Stopped);

    r.tap(Control::Play); // without STOP, PLAY latches as ever
    CHECK_FALSE(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Playing);
    r.press(Control::Stop); // STOP held while playing stops; a PLAY then is a gate from step 1
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.press(Control::Play);
    CHECK(r.perf.gating());
    r.release(Control::Play);
    r.release(Control::Stop);
    CHECK(r.perf.transport() == TransportState::Stopped);

    // STOP held on one device, PLAY from another: an ordinary PLAY.
    r.ev(Kind::Press, Control::Stop, 100, hal::kSourceMidi);
    r.tap(Control::Play);
    CHECK_FALSE(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Playing);
    r.ev(Kind::Release, Control::Stop, 0, hal::kSourceMidi);
    CHECK(r.perf.transport() == TransportState::Playing);

    // Two devices hold STOP; one lets go, the other's PLAY still gates. Only the gate's own PLAY release ends it.
    r.press(Control::Stop);
    r.ev(Kind::Press, Control::Stop, 100, hal::kSourceMidi);
    r.ev(Kind::Release, Control::Stop, 0, hal::kSourceMidi);
    REQUIRE(r.perf.transport() == TransportState::Stopped);
    r.press(Control::Play);
    REQUIRE(r.perf.gating());
    r.ev(Kind::Release, Control::Play, 0, hal::kSourceMidi);
    CHECK(r.perf.gating());
    CHECK(r.perf.transport() == TransportState::Playing);
    r.release(Control::Play);
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.release(Control::Stop);
}

TEST_CASE("SHIFT LATCH sends one modifier edge per button press to the shell and engine", "[shift-latch]")
{
    Rig r;
    auto options = r.router.options();
    CHECK_FALSE(options.shiftLatch);
    options.shiftLatch = true;
    r.router.setOptions(options);
    const auto button = [&](Kind k) { r.ev(k, Control::Shift, k == Kind::Press ? 100 : 0, hal::kSourcePanel); };
    button(Kind::Press);
    button(Kind::Press); // repeat while down
    button(Kind::Release);
    r.tap(Control::Shift); // keyboard fine adjustment leaves the button latch alone
    REQUIRE(r.shell.forwarded.size() == 1);
    CHECK(r.shell.forwarded.back().kind == Kind::Press);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().shift);
    r.tap(Control::Scene);
    REQUIRE(r.shell.showing(Destination::SceneManager));
    button(Kind::Press);
    CHECK_FALSE(r.router.shift());
    button(Kind::Release);
    CHECK(r.shell.forwarded.back().kind == Kind::Release);
    CHECK(r.shell.forwarded.back().control == Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->router().padState().shift);

    button(Kind::Press);
    button(Kind::Release);
    r.press(Control::UsbStop);
    options.shiftLatch = false;
    r.router.setOptions(options);
    r.router.frame(r.now += surface::InputRouter::kBootmenuExitHoldMs);
    CHECK_FALSE(r.router.shift());
    CHECK(r.shell.bootmenuExits == 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->router().padState().shift);
}

TEST_CASE("SHIFT chords open screens; SHIFT + SCENE again closes SCENE MANAGER")
{
    Rig r;
    r.press(Control::Shift);
    CHECK(r.shell.forwardedControl(Control::Shift)); // the shell's FINE
    r.tap(Control::Scene);
    REQUIRE(r.shell.opened.size() == 1);
    CHECK(r.shell.opened[0] == Destination::SceneManager);
    r.tap(Control::Scene);
    CHECK(r.shell.backs == 1);
    r.tap(Control::PadModeTrack);
    CHECK(r.shell.opened.back() == Destination::LiveSampling);
    CHECK(r.router.pads().mode() == PadMode::Play); // the chord is not a mode key press
    r.tap(Control::Home);
    CHECK(r.shell.forwardedControl(Control::Home)); // SHIFT + HOME: the shell's REDO
    r.release(Control::Shift);
    r.tap(Control::PadModeScale);
    r.press(Control::Shift);
    r.tap(Control::PadModeScale); // SHIFT + lit SCALE
    CHECK(r.shell.opened.back() == Destination::SetScale);
    CHECK(r.router.pads().mode() == PadMode::Scale);
    r.release(Control::Shift);
    CHECK_FALSE(r.engine->router().padState().shift);
}

TEST_CASE("SHIFT + pad pauses that track: the note goes to the engine with SHIFT held, nothing is selected")
{
    Rig r;
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().shift);
    r.press(Control::Pad6);
    CHECK(r.shell.selected == 0);
    r.release(Control::Pad6);
    r.release(Control::Shift);
}

TEST_CASE("PATTERN mode selects patterns; PATTERN + pad clears a track and keeps the mode (A p.23)")
{
    Rig r;
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Pattern);
    r.tap(Control::Step4);
    runBlocks(*r.engine, 2);
    const auto f = r.engine->uiFeed();
    r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    CHECK(r.perf.currentPattern() == 3);
    CHECK(r.shell.forwarded.empty()); // the step keys were PATTERN mode's
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);

    r.perf.toggleStep(0, 3, 5, 0);
    REQUIRE(r.perf.stepTrig(0, 3, 5, 0) == 1);
    r.press(Control::Pattern);
    r.tap(Control::Pad6);
    r.release(Control::Pattern);
    CHECK(r.perf.stepTrig(0, 3, 5, 0) == 0);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off); // a clear gesture, not a mode change
    CHECK(r.playedTracks().empty());
}

TEST_CASE("PATTERN + pad in SLICE or SCALE clears the selected track, not the pad's (stock); PLAY and TRACK the pad's")
{
    Rig r;
    const auto mode = GENERATE(PadMode::Scale, PadMode::Slice, PadMode::Play, PadMode::Track);
    const Control key = mode == PadMode::Scale   ? Control::PadModeScale
                        : mode == PadMode::Slice ? Control::PadModeSlice
                                                 : Control::PadModeTrack;
    r.shell.selected = 2;
    r.router.frame(r.now);
    if (mode != PadMode::Play)
        r.tap(key);
    REQUIRE(r.router.pads().mode() == mode);
    r.perf.toggleStep(0, 0, 0, 4); // the pad's track (pad 1)
    r.perf.toggleStep(0, 0, 2, 7); // the selected track
    REQUIRE(r.perf.stepTrig(0, 0, 0, 4) == 1);
    REQUIRE(r.perf.stepTrig(0, 0, 2, 7) == 1);
    r.press(Control::Pattern);
    r.press(Control::Pad1);
    r.release(Control::Pad1);
    r.release(Control::Pattern);
    const bool selectedCleared = mode == PadMode::Scale || mode == PadMode::Slice;
    CHECK(r.perf.stepTrig(0, 0, 2, 7) == (selectedCleared ? 0 : 1));
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == (selectedCleared ? 1 : 0));
    CHECK(r.router.pads().mode() == mode);                   // the pad mode stays
    CHECK(r.router.steps().mode() == surface::KeyMode::Off); // a clear gesture, not PATTERN mode
    CHECK(r.playedTracks().empty());
}

TEST_CASE("PATTERN mode CHAIN: the pattern keys held together play in turn and loop, from left to right",
          "[chain]")
{
    Rig r;
    std::vector<int> heard; // the patterns in the order they started to play
    auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k)
        {
            runBlocks(*r.engine, 1);
            const auto f = r.engine->uiFeed(); // followed as SurfaceHost does
            r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
            r.perf.observeQueued(f.pendingScene, f.pendingPattern);
            r.perf.observeChain(f.chainActive, f.chainNext);
            if (f.playing && (heard.empty() || heard.back() != f.pattern))
                heard.push_back(f.pattern);
        }
    };
    auto runUntil = [&](std::size_t passes) {
        for (int k = 0; k < 40000 && heard.size() < passes; ++k)
            run(1);
    };
    auto chainKeys = [&](std::initializer_list<Control> keys) { // all held together, let go in the same order
        for (const auto c : keys)
            r.press(c);
        for (const auto c : keys)
            r.release(c);
    };
    auto chainSet = [&] {
        std::vector<int> set;
        for (int q = 0; q < 16; ++q)
            if (r.perf.chained(0, q))
                set.push_back(q);
        return set;
    };
    auto shiftKey = [&](Control key) {
        r.press(Control::Shift);
        r.tap(key);
        r.release(Control::Shift);
    };
    r.tap(Control::Pattern);

    SECTION("stopped: the chain selects its first pattern at once and the keys show it; PLAY plays it in turn")
    {
        chainKeys({Control::Step6, Control::Step3, Control::Step5, Control::Step4}); // 3…6, in any order
        REQUIRE(r.perf.hasChain());
        CHECK(chainSet() == std::vector<int> {2, 3, 4, 5});
        run(40);
        CHECK(r.perf.currentPattern() == 2);
        CHECK(r.engine->chain().active());
        CHECK(r.perf.hasChain()); // the engine reports it: kept
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::On);
        for (const auto c : {Control::Step4, Control::Step5, Control::Step6})
        {
            CHECK(f[c].mode == surface::LampMode::Dim);
            CHECK(f[c].rgb == surface::lampcolour::white);
        }
        CHECK(f[Control::Step2].mode == surface::LampMode::Off);
        CHECK(f[Control::Step7].mode == surface::LampMode::Off);
        r.perf.play();
        runUntil(6);
        CHECK(heard == std::vector<int> {2, 3, 4, 5, 2, 3});
    }
    SECTION("playing: the chain's first pattern replaces the first key's; a single key ends the chain")
    {
        r.perf.play();
        run(100);
        REQUIRE(heard == std::vector<int> {0});
        r.press(Control::Step6); // queues 6
        CHECK(r.perf.pendingPattern() == 5);
        r.press(Control::Step3); // the chain queues 3 instead
        CHECK(r.perf.pendingPattern() == 2);
        r.press(Control::Step5);
        r.press(Control::Step4);
        CHECK(r.perf.pendingPattern() == 2);
        for (const auto c : {Control::Step3, Control::Step4, Control::Step5, Control::Step6})
            r.release(c);
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::BlinkSlow); // pending
        CHECK(f[Control::Step6].mode == surface::LampMode::Dim);
        runUntil(5);
        CHECK(heard == std::vector<int> {0, 2, 3, 4, 5});
        r.tap(Control::Step9);
        CHECK_FALSE(r.perf.hasChain());
        runUntil(6);
        REQUIRE(heard.size() == 6);
        CHECK(heard.back() == 8);
        CHECK_FALSE(r.engine->chain().active());
        run(3000); // more than a pass: 9 stays
        CHECK(heard.size() == 6);
    }
    SECTION("a switch from elsewhere (SCENE MANAGER, MIDI) ends the chain; the keys stop showing it")
    {
        chainKeys({Control::Step2, Control::Step3, Control::Step4});
        r.perf.play();
        runUntil(2);
        REQUIRE(heard == std::vector<int> {1, 2});
        engine::bridge::SwitchMsg other;
        other.pattern = 11;
        REQUIRE(r.bridge.post(other));
        runUntil(3);
        CHECK(heard.back() == 11);
        run(40);
        CHECK_FALSE(r.engine->chain().active());
        CHECK_FALSE(r.perf.hasChain());
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::Off);
    }
    SECTION("playing, SHIFT + a key of the chain: that pattern next, and the chain goes on from it")
    {
        chainKeys({Control::Step2, Control::Step3, Control::Step4, Control::Step5});
        r.perf.play();
        runUntil(1);
        REQUIRE(heard == std::vector<int> {1});
        shiftKey(Control::Step4);
        CHECK(r.perf.hasChain());
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::BlinkSlow); // next
        run(60); // the engine's feed says so too
        REQUIRE(heard == std::vector<int> {1});
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::BlinkSlow);
        runUntil(5);
        CHECK(heard == std::vector<int> {1, 3, 4, 1, 2});
        CHECK(r.engine->chain().active());
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::Dim); // played: one of the chain again
    }
    SECTION("playing, SHIFT + a key outside the chain: it plays once, then the chain resumes")
    {
        chainKeys({Control::Step2, Control::Step3, Control::Step4, Control::Step5});
        r.perf.play();
        runUntil(1);
        shiftKey(Control::Step10);
        runUntil(6);
        CHECK(heard == std::vector<int> {1, 9, 2, 3, 4, 1});
        CHECK(r.perf.hasChain());
    }
    SECTION("stopped, SHIFT + a key: selected at once, the chain kept; one outside plays once from PLAY")
    {
        chainKeys({Control::Step3, Control::Step4, Control::Step5, Control::Step6});
        run(40);
        shiftKey(Control::Step5);
        run(40);
        CHECK(r.perf.currentPattern() == 4);
        CHECK(r.perf.hasChain());
        shiftKey(Control::Step12);
        run(40);
        CHECK(r.perf.currentPattern() == 11);
        CHECK(r.engine->chain().active());
        r.perf.play();
        runUntil(4);
        CHECK(heard == std::vector<int> {11, 5, 2, 3}); // then the entry after 4, where the chain was
    }
    SECTION("only the keys held are in it: the patterns between them stay out")
    {
        chainKeys({Control::Step9, Control::Step2, Control::Step5});
        CHECK(chainSet() == std::vector<int> {1, 4, 8});
        surface::LampFrame f;
        run(40);
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step5].mode == surface::LampMode::Dim);
        CHECK(f[Control::Step5].rgb == surface::lampcolour::white);
        CHECK(f[Control::Step3].mode == surface::LampMode::Off);
        r.perf.play();
        runUntil(5);
        CHECK(heard == std::vector<int> {1, 4, 8, 1, 4});
    }
    SECTION("CHAIN ORDER at ORDER HELD: in the order the keys went down")
    {
        surface::SurfaceOptions o = r.router.options();
        o.chainAsHeld = true;
        r.router.setOptions(o);
        SECTION("stopped")
        {
            chainKeys({Control::Step9, Control::Step5, Control::Step2}); // (9, 2, 5 loops like 2, 5, 9)
            CHECK(chainSet() == std::vector<int> {1, 4, 8});
            run(40);
            CHECK(r.perf.currentPattern() == 8); // the first key held
            r.perf.play();
            runUntil(5);
            CHECK(heard == std::vector<int> {8, 4, 1, 8, 4});
        }
        SECTION("playing: the first key's pattern stays queued as the others join")
        {
            r.perf.play();
            run(100);
            chainKeys({Control::Step9, Control::Step5, Control::Step2});
            CHECK(r.perf.pendingPattern() == 8);
            runUntil(6);
            CHECK(heard == std::vector<int> {0, 8, 4, 1, 8, 4});
        }
        SECTION("back at LEFT TO RIGHT the next chain is sorted again")
        {
            o.chainAsHeld = false;
            r.router.setOptions(o);
            chainKeys({Control::Step9, Control::Step5, Control::Step2});
            r.perf.play();
            runUntil(4);
            CHECK(heard == std::vector<int> {1, 4, 8, 1});
        }
    }
    SECTION("keys join while any one is still held; a key pressed twice joins once; all let go, the next is alone")
    {
        r.press(Control::Step1);
        r.tap(Control::Step3);
        r.tap(Control::Step3);
        r.press(Control::Step5);
        r.release(Control::Step1); // 5 is still held
        r.tap(Control::Step7);
        r.release(Control::Step5);
        CHECK(chainSet() == std::vector<int> {0, 2, 4, 6});
        r.perf.play();
        runUntil(5);
        CHECK(heard == std::vector<int> {0, 2, 4, 6, 0});
        r.tap(Control::Step3);
        CHECK_FALSE(r.perf.hasChain());
        runUntil(6);
        CHECK(heard.back() == 2);
        run(3000); // more than a pass: 3 stays
        CHECK(heard.size() == 6);
    }
    SECTION("a chain that grows while it plays goes on from where it is; a key further left moves its start there")
    {
        r.press(Control::Step3);
        r.press(Control::Step5);
        r.perf.play();
        runUntil(2);
        REQUIRE(heard == std::vector<int> {2, 4});
        r.press(Control::Step8);
        CHECK(r.perf.pendingPattern() == -1); // no jump back to 3
        runUntil(4);
        CHECK(heard == std::vector<int> {2, 4, 7, 2});
        r.press(Control::Step1);
        CHECK(r.perf.pendingPattern() == 0);
        for (const auto c : {Control::Step1, Control::Step3, Control::Step5, Control::Step8})
            r.release(c);
        runUntil(9);
        CHECK(heard == std::vector<int> {2, 4, 7, 2, 0, 2, 4, 7, 0});
    }
    SECTION("SHIFT + a key is no part of a chain being held")
    {
        chainKeys({Control::Step2, Control::Step4});
        r.press(Control::Shift);
        r.press(Control::Step6); // plays next, the chain kept
        r.release(Control::Shift);
        r.tap(Control::Step9); // alone: 6 did not count as held
        r.release(Control::Step6);
        CHECK_FALSE(r.perf.hasChain());
        run(40);
        CHECK(r.perf.currentPattern() == 8);
    }
    SECTION("a chain that something else ended while a key is held: the next key chains with that key alone")
    {
        r.press(Control::Step3);
        r.tap(Control::Step5);
        r.perf.play();
        runUntil(2);
        REQUIRE(heard == std::vector<int> {2, 4});
        engine::bridge::SwitchMsg other;
        other.pattern = 11;
        REQUIRE(r.bridge.post(other));
        runUntil(3);
        run(40);
        REQUIRE_FALSE(r.perf.hasChain());
        SECTION("another key")
        {
            r.tap(Control::Step7);
            CHECK(chainSet() == std::vector<int> {2, 6}); // 5 was let go
        }
        SECTION("the same key again")
        {
            r.tap(Control::Step5);
            CHECK(chainSet() == std::vector<int> {2, 4});
        }
        r.release(Control::Step3);
        CHECK(r.perf.pendingPattern() == 2);
        runUntil(4);
        CHECK(heard.back() == 2);
    }
    SECTION("a key that joins at SHIFT's pattern from outside the chain: the chain starts on its first pattern")
    {
        r.press(Control::Step3);
        r.tap(Control::Step5);
        run(40);
        SECTION("stopped")
        {
            shiftKey(Control::Step10);
            run(40);
            REQUIRE(r.perf.currentPattern() == 9);
            r.tap(Control::Step8);
            run(40);
            CHECK(r.perf.currentPattern() == 2);
            r.perf.play();
            runUntil(4);
            CHECK(heard == std::vector<int> {2, 4, 7, 2});
        }
        SECTION("playing")
        {
            r.perf.play();
            runUntil(1);
            shiftKey(Control::Step10);
            runUntil(2);
            REQUIRE(heard == std::vector<int> {2, 9});
            r.tap(Control::Step8);
            runUntil(6);
            CHECK(heard == std::vector<int> {2, 9, 2, 4, 7, 2});
        }
        r.release(Control::Step3);
    }
    SECTION("all 16 keys, from right to left")
    {
        for (int k = 16; k >= 1; --k)
            r.press(hal::step(k));
        for (int k = 1; k <= 16; ++k)
            r.release(hal::step(k));
        r.perf.play();
        runUntil(17);
        CHECK(heard == std::vector<int> {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0});
    }
    SECTION("leaving PATTERN mode with a key held forgets it")
    {
        r.press(Control::Step2);
        r.tap(Control::Pattern);
        r.release(Control::Step2);
        r.tap(Control::Pattern);
        REQUIRE(r.router.steps().mode() == surface::KeyMode::Pattern);
        r.tap(Control::Step6);
        CHECK_FALSE(r.perf.hasChain());
    }
}

TEST_CASE("SCENE mode: a scene key shows its patterns, a pattern key commits (SCN-027)")
{
    Rig r;
    r.tap(Control::Scene);
    CHECK(r.router.steps().mode() == surface::KeyMode::Scene);
    r.tap(Control::Step3);
    CHECK(r.router.steps().mode() == surface::KeyMode::ScenePatterns);
    CHECK(r.router.steps().shownScene() == 2);
    r.tap(Control::Step2);
    CHECK(r.perf.pendingScene() == 2);
    CHECK(r.perf.pendingPattern() == 1);
    r.tap(Control::Scene);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
}

TEST_CASE("SCENE mode: SCENE BPM ASK takes the switch to another scene, not to a pattern of this one")
{
    Rig r;
    r.shell.asks = true;
    r.tap(Control::Scene);
    r.tap(Control::Step3);
    r.tap(Control::Step2);
    CHECK(r.shell.asked == std::vector<std::pair<int, int>> {{2, 1}});
    CHECK(r.perf.pendingScene() == -1); // the shell switches after the answer
    r.tap(Control::Scene);
    r.tap(Control::Scene);
    r.tap(Control::Step1);
    r.tap(Control::Step4);
    CHECK(r.shell.asked.size() == 1);
    CHECK(r.perf.pendingScene() == 0);
    CHECK(r.perf.pendingPattern() == 3);
}

TEST_CASE("SHIFT + PATTERN: pattern-length mode on the step and BAR keys (SCN-011)")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(0, 0) == 32);
    r.tap(Control::Step4); // the last bar of 2: 16 + 4
    CHECK(r.perf.patternLength(0, 0) == 20);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
}

TEST_CASE("LENGTH fills new bars with the active pattern on every track")
{
    const int targetBars = GENERATE(4, 5, 6, 7, 8);
    const int sourceBars = targetBars == 4 ? 1 : 4;
    const int sourceLength = sourceBars * base::kStepsPerBar;
    const int targetLength = targetBars * base::kStepsPerBar;
    CAPTURE(sourceBars, targetBars);

    Rig r;
    auto project = model::newProject();
    auto& pat = project->scenes[0].patterns[0];
    pat.length = sourceLength;
    for (int bar = 0; bar < sourceBars; ++bar)
    {
        const int step = bar * base::kStepsPerBar + bar + 1;
        pat.cells[bar][step] = {bar == 0 ? model::Trig::Full : model::Trig::Half, 93, -3, 2};
        pat.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(bar),
                     model::LockSlot::Volume, 70.0 + bar, model::LockChange::Hold});
    }
    pat.setLock({static_cast<std::uint8_t>(sourceLength), 0, model::LockSlot::Volume, 18.0});
    pat.cells[0][127].trig = model::Trig::Full;
    pat.setLock({127, 0, model::LockSlot::Volume, 13.0});
    const auto before = pat;
    r.bus.replaceProject(std::move(project));

    r.press(Control::Shift);
    r.tap(Control::Pattern);
    REQUIRE(r.router.steps().mode() == surface::KeyMode::Length);
    if (targetBars == 4)
        r.release(Control::Shift);
    constexpr Control buttons[] = {Control::Bar1, Control::Bar2, Control::Bar3, Control::Bar4};
    r.tap(buttons[(targetBars - 1) % 4]);

    const auto& filled = r.bus.project().scenes[0].patterns[0];
    REQUIRE(filled.length == targetLength);
    for (std::size_t track = 0; track < before.cells.size(); ++track)
        for (int step = 0; step < targetLength; ++step)
            CHECK(filled.cells[track][step] == before.cells[track][step % sourceLength]);
    CHECK(filled.lock(sourceLength, 0, model::LockSlot::Volume) == nullptr);
    for (int bar = sourceBars; bar < targetBars; ++bar)
    {
        const int from = bar % sourceBars;
        const auto* lock = filled.lock(bar * base::kStepsPerBar + from + 1, from, model::LockSlot::Volume);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == 70.0 + from);
        CHECK(lock->change == model::LockChange::Hold);
    }
    if (targetLength < base::kStepsPerPattern)
    {
        CHECK(filled.cells[0][127] == before.cells[0][127]);
        const auto* lock = filled.lock(127, 0, model::LockSlot::Volume);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == 13.0);
    }
    else
        CHECK(filled.lock(127, 0, model::LockSlot::Volume) == nullptr);
    REQUIRE(r.bus.undo());
    CHECK(r.bus.project().scenes[0].patterns[0] == before);
}

TEST_CASE("BAR and SHIFT + BAR set length, pin a page, and return to Follow")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::Bar1); // bar 5 is outside the initial length
    CHECK(r.shell.barSelection().following());
    CHECK(r.router.steps().shownBar() == 1);

    r.tap(Control::Pattern);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(0, 0) == 96);
    r.tap(Control::Bar4);
    CHECK(r.perf.patternLength(0, 0) == 128);
    r.release(Control::Shift);
    r.tap(Control::Step15);
    CHECK(r.perf.patternLength(0, 0) == 127);
    r.tap(Control::Back);

    r.router.setPlayStep(63);
    CHECK(r.router.steps().shownBar() == 4);
    r.router.setPlayStep(64);
    CHECK(r.router.steps().shownBar() == 5);
    r.press(Control::Shift);
    r.tap(Control::Bar4);
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 8);
    r.router.setPlayStep(0);
    CHECK(r.router.steps().shownBar() == 8);
    r.tap(Control::Step15);
    CHECK(r.perf.stepTrig(0, 0, 0, 126) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 14) == 0);
    r.tap(Control::Step16);
    CHECK(r.perf.stepTrig(0, 0, 0, 127) == 0);

    r.press(Control::Shift);
    r.tap(Control::Bar4);
    r.release(Control::Shift);
    CHECK(r.shell.barSelection().following());
    CHECK(r.router.steps().shownBar() == 1);
    r.tap(Control::Bar2);
    r.router.setPlayStep(100);
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Bar2);
    CHECK(r.router.steps().shownBar() == 7);
}

TEST_CASE("BAR MODE 4 BARS: BAR keys reach bars 1-4, LENGTH stops at 64 and the page stays where it was put",
          "[bar-mode]")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 128)); // made in 8 BARS
    r.perf.setBarMode(model::BarMode::Four);
    CHECK(r.perf.patternLength(0, 0) == 64); // plays the first four bars
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);

    r.press(Control::Shift);
    r.tap(Control::Bar2); // no SHIFT page: bar 2, not bar 6
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 2);
    CHECK_FALSE(r.shell.barSelection().following());
    r.router.setPlayStep(40); // bar 3 plays: the page does not follow
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Bar2); // the same bar again stays on it
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Step16);
    CHECK(r.perf.stepTrig(0, 0, 0, 31) == 1);

    r.press(Control::Shift);
    r.tap(Control::Pattern); // LENGTH
    REQUIRE(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar4); // four bars are already played: the stored eight stay
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);
    r.release(Control::Shift);
    r.tap(Control::Step16); // bar 4, step 16 at most
    CHECK(r.perf.patternLength(0, 0) == 64);
    CHECK_FALSE(r.perf.setPatternLength(0, 0, 96));
    r.tap(Control::Bar2);
    CHECK(r.bus.project().scenes[0].patterns[0].length == 32);
    r.tap(Control::Back);

    r.perf.setBarMode(model::BarMode::Eight); // back to 8 BARS: SHIFT + BAR reaches bars 5-8 again
    REQUIRE(r.perf.setPatternLength(0, 0, 128));
    r.press(Control::Shift);
    r.tap(Control::Bar2);
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 6);
}

TEST_CASE("step entry: press sets a trigger; hold + turn keeps the trigger; a screen may take the keys")
{
    Rig r;
    r.shell.selected = 2;
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.shell.forwardedControl(Control::Step5)); // the shell sees it too (UID-166)
    r.press(Control::Step6);
    r.ev(Kind::Turn, Control::Knob1, 1);
    r.release(Control::Step6);
    CHECK(r.perf.stepTrig(0, 0, 2, 5) == 1);
    r.shell.capture = surface::kCaptureSteps;
    r.tap(Control::Step7);
    CHECK(r.perf.stepTrig(0, 0, 2, 6) == 0);
    r.shell.capture = 0;
    r.tap(Control::Step16); // beyond the shown bar's length: nothing
    r.tap(Control::Bar2);   // the pattern has one bar: the shown bar stays 1
    CHECK(r.router.steps().shownBar() == 1);
}

TEST_CASE("step entry in SLICE mode puts the slice played last on the step, one undo step", "[step-slice]")
{
    Rig r;
    r.shell.selected = 2;
    r.shell.last = 5;
    r.shell.deferEntry = GENERATE(false, true); // a plug-in strip is open: entry waits for the release
    CAPTURE(r.shell.deferEntry);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    const auto before = pat;
    r.tap(Control::PadModeSlice);
    REQUIRE(r.perf.padMode() == PadMode::Slice);

    r.tap(Control::Step5);
    CHECK(pat.cells[2][4].trig == model::Trig::Full);
    REQUIRE(pat.lock(4, 2, model::LockSlot::Slice) != nullptr);
    CHECK(pat.lock(4, 2, model::LockSlot::Slice)->value == 5);
    CHECK(pat.locks.size() == 1);
    r.shell.last = 0; // slice 1 is a slice too
    r.tap(Control::Step6);
    REQUIRE(pat.lock(5, 2, model::LockSlot::Slice) != nullptr);
    CHECK(pat.lock(5, 2, model::LockSlot::Slice)->value == 0);
    REQUIRE(r.perf.undo());
    REQUIRE(r.perf.undo());
    CHECK(pat == before);
    REQUIRE(r.perf.redo());

    r.tap(Control::Step5); // a second tap takes the trigger and its slice away
    CHECK(pat == before);
}

TEST_CASE("step entry stays plain without a slice hit, outside SLICE mode and for HALF and PARAM", "[step-slice]")
{
    Rig r;
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    const auto plain = [&](model::Trig trig) {
        r.tap(Control::Step5);
        CHECK(pat.cells[0][4].trig == trig);
        CHECK(pat.locks.empty());
    };
    SECTION("no slice pad was hit on this track")
    {
        r.tap(Control::PadModeSlice);
        plain(model::Trig::Full);
    }
    SECTION("the pads are not in SLICE mode")
    {
        r.shell.last = 5;
        const auto key =
            GENERATE(Control::PadModeSlice, Control::PadModeTrack, Control::PadModeScale, Control::PadModeMute);
        r.tap(Control::PadModeSlice);
        r.tap(key); // SLICE again: PLAY
        REQUIRE(r.perf.padMode() != PadMode::Slice);
        plain(model::Trig::Full);
    }
    SECTION("the entry is not a FULL trigger")
    {
        r.shell.last = 5;
        r.shell.entry = GENERATE(1, 2);
        r.tap(Control::PadModeSlice);
        plain(r.shell.entry == 1 ? model::Trig::Half : model::Trig::Param);
    }
}

TEST_CASE("SLICE pads that a held step takes sound and stay out of the recording", "[step-slice]")
{
    const bool direct = GENERATE(false, true); // the panel's fast path plays the pads before the surface sees them
    CAPTURE(direct);
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(direct);
    r.tap(Control::PadModeSlice);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    runBlocks(*r.engine, 40);
    struct Heard
    {
        int played = 0, recorded = 0;
        bool operator==(const Heard&) const = default;
    };
    const auto pad = [&](int n) {
        engine::EngineEvent ev;
        while (r.engine->events().pop(ev)) {}
        if (direct)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        r.ev(Kind::Press, hal::pad(n), 100, hal::kSourcePanel);
        Heard heard {static_cast<int>(r.playedTracks().size())};
        while (r.engine->events().pop(ev))
            heard.recorded += ev.kind == engine::EngineEvent::Kind::RecordedHit ? 1 : 0;
        if (direct)
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(Kind::Release, hal::pad(n), 0, hal::kSourcePanel);
        runBlocks(*r.engine, 1);
        return heard;
    };
    CHECK(pad(5) == Heard {1, 1});
    r.shell.takesSlices = true;
    r.press(Control::Step3);
    runBlocks(*r.engine, 1);
    CHECK(pad(6) == Heard {1, 0});
    r.shell.takesSlices = false;
    r.release(Control::Step3);
    runBlocks(*r.engine, 1);
    CHECK(pad(7) == Heard {1, 1});

    r.shell.takesSlices = true; // a pad that plays its own track is recorded as ever
    r.tap(Control::PadModeSlice);
    r.press(Control::Step4);
    runBlocks(*r.engine, 1);
    CHECK(pad(8) == Heard {1, 1});
}

TEST_CASE("SHIFT + step copies once and replaces each destination with the cell and its locks", "[step-copy]")
{
    Rig r;
    auto project = model::newProject();
    auto& pat = project->scenes[0].patterns[0];
    pat.length = 128;
    pat.cells[2][4] = {model::Trig::Half, 93, -3, 2};
    pat.setLock({4, 2, model::LockSlot::Volume, 42, model::LockChange::Hold});
    pat.setLock({4, 2, model::LockSlot::Fx1P1, 55, model::LockChange::Ring});
    pat.cells[2][6].trig = model::Trig::Full;
    pat.setLock({6, 2, model::LockSlot::Pan, 12});
    pat.setLock({6, 3, model::LockSlot::Pan, 34});
    const auto before = pat;
    r.bus.replaceProject(std::move(project));
    r.shell.selected = 2;
    domain::EngineSync sync {r.bridge, r.engine->fx()};
    r.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });

    r.press(Control::Shift);
    r.tap(Control::Step5);
    r.tap(Control::Step5); // pasting onto itself changes nothing
    CHECK_FALSE(r.bus.canUndo());
    CHECK_FALSE(r.bus.dirty());
    CHECK_FALSE(r.shell.forwardedControl(Control::Step5));
    r.press(Control::Step7);
    CHECK(pat.cells[2][6] == before.cells[2][4]); // paste on press
    r.release(Control::Step7);
    CHECK(pat.lock(6, 2, model::LockSlot::Pan) == nullptr);
    REQUIRE(pat.lock(6, 3, model::LockSlot::Pan));
    CHECK(pat.lock(6, 3, model::LockSlot::Pan)->value == 34);
    REQUIRE(pat.lock(6, 2, model::LockSlot::Volume));
    CHECK(pat.lock(6, 2, model::LockSlot::Volume)->change == model::LockChange::Hold);

    r.shell.selected = 5;
    r.tap(Control::Bar4); // SHIFT + BAR 4 reaches bar 8
    r.press(Control::Step16);
    r.release(Control::Shift);
    r.release(Control::Step16);
    CHECK_FALSE(r.shell.forwardedControl(Control::Step16));
    CHECK(pat.cells[5][127] == before.cells[2][4]);
    REQUIRE(pat.lock(127, 5, model::LockSlot::Fx1P1));
    CHECK(*pat.lock(127, 5, model::LockSlot::Fx1P1) ==
          model::StepLock {127, 5, model::LockSlot::Fx1P1, 55, model::LockChange::Ring});
    CHECK(sync.stats().patterns == 2);
    CHECK(sync.stats().scenes == 0);
    runBlocks(*r.engine, 1);
    const auto* installed = r.engine->sequencer().installed(0, 0);
    REQUIRE(installed);
    CHECK(installed->cells[127][5].kind == engine::notes::NoteKind::Half);
    CHECK(installed->lockOf(installed->cells[127][5]) != nullptr);
    REQUIRE(r.perf.undo());
    CHECK(pat.cells[5][127].empty());
    CHECK(pat.cells[2][6] == before.cells[2][4]);
    REQUIRE(r.perf.undo());
    CHECK(pat == before);
    CHECK_FALSE(r.bus.canUndo());
    REQUIRE(r.perf.redo());
    CHECK(pat.cells[2][6] == before.cells[2][4]);
}

TEST_CASE("a tap of its key takes a lit step off, a long hold or a touch on the screen under it does not", "[step-hold]")
{
    constexpr double kHold = surface::StepKeys::kLongHoldMs;
    constexpr int kDown = 1; // a Touch on Control::Screen: 0 = lifted, 1 = down, 2 = moved
    const bool defer = GENERATE(false, true); // a plug-in strip is open: entry waits for the release
    CAPTURE(defer);
    Rig r;
    r.shell.deferEntry = defer;
    const auto lit = [&] { return r.perf.stepTrig(0, 0, 0, 4) == 1; };
    const auto hold = [&](double ms, int touch = -1) {
        r.press(Control::Step5);
        if (touch >= 0)
            r.ev(Kind::Touch, Control::Screen, touch, hal::kSourceVirtual);
        r.now += ms;
        r.release(Control::Step5);
        r.now += 1000;
    };
    hold(kHold * 10); // an empty step: a long press enters it as a tap does
    REQUIRE(lit());

    SECTION("held")
    {
        hold(kHold);
        CHECK(lit());
        hold(kHold * 10); // and again
        CHECK(lit());
        CHECK(r.bus.project().scenes[0].patterns[0].locks.empty());
        hold(kHold - 1);
        CHECK_FALSE(lit());
    }
    SECTION("a finger goes down on the screen")
    {
        hold(20, kDown);
        CHECK(lit());
        hold(20); // the touch counts for its own hold only
        CHECK_FALSE(lit());
        hold(20, kDown); // an empty step is entered under it
        CHECK(lit());
    }
    SECTION("a finger was down before the key")
    {
        hold(20, GENERATE(0, 2));
        CHECK_FALSE(lit());
    }
    SECTION("a late frame hands over a short tap")
    {
        const auto at = [&](Kind kind, double ms, double handledMs) {
            hal::ControlEvent e {.kind = kind, .control = Control::Step5, .value = 100, .source = hal::kSourcePanel};
            e.timeNs = static_cast<std::int64_t>(ms * 1e6);
            r.router.handle(e, handledMs);
        };
        at(Kind::Press, r.now, r.now);
        at(Kind::Release, r.now + 80, r.now + kHold * 3);
        CHECK_FALSE(lit());
    }
}

TEST_CASE("SHIFT + step skips keys past LENGTH and an empty source clears the whole destination", "[step-copy]")
{
    Rig r;
    auto project = model::newProject();
    auto& pat = project->scenes[0].patterns[0];
    pat.length = 6;
    pat.cells[0][0].trig = model::Trig::Param;
    pat.setLock({0, 0, model::LockSlot::Probability, 75});
    pat.cells[0][6].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(project));
    r.press(Control::Shift);
    r.tap(Control::Step7);
    r.tap(Control::Step1);
    r.tap(Control::Step7);
    CHECK_FALSE(r.bus.canUndo());
    r.tap(Control::Step6);
    r.release(Control::Shift);
    REQUIRE(pat.cells[0][5].trig == model::Trig::Param);
    REQUIRE(pat.lock(5, 0, model::LockSlot::Probability));

    r.press(Control::Shift);
    r.tap(Control::Step3);
    r.tap(Control::Step6);
    r.release(Control::Shift);
    CHECK(pat.cells[0][5] == model::StepCell {});
    CHECK(pat.lock(5, 0, model::LockSlot::Probability) == nullptr);
    CHECK(pat.cells[0][6].trig == model::Trig::Full);
    REQUIRE(r.perf.undo());
    CHECK(pat.cells[0][5].trig == model::Trig::Param);
    CHECK(pat.lock(5, 0, model::LockSlot::Probability) != nullptr);
}

TEST_CASE("a copied step key's release leaves another device's held step active", "[step-copy]")
{
    Rig r;
    r.tap(Control::Step1);
    r.ev(Kind::Press, Control::Step1, 100, hal::kSourceMidi);
    r.shell.forwarded.clear();

    r.ev(Kind::Press, Control::Shift, 100, hal::kSourcePanel);
    r.ev(Kind::Press, Control::Step1, 100, hal::kSourcePanel);
    r.ev(Kind::Release, Control::Step1, 0, hal::kSourcePanel);
    CHECK_FALSE(r.shell.forwardedControl(Control::Step1));
    REQUIRE(r.perf.stepTrig(0, 0, 0, 0) == 1);
    r.ev(Kind::Press, Control::Step2, 100, hal::kSourcePanel);
    r.ev(Kind::Release, Control::Step2, 0, hal::kSourcePanel);
    r.ev(Kind::Release, Control::Shift, 0, hal::kSourcePanel);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 1);

    r.ev(Kind::Release, Control::Step1, 0, hal::kSourceMidi);
    CHECK(r.shell.forwardedControl(Control::Step1));
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
}

TEST_CASE("SHIFT + step keeps a snapshot until SHIFT goes up or the project changes", "[step-copy]")
{
    Rig r;
    r.tap(Control::Step1);
    r.press(Control::Shift);
    r.tap(Control::Step1);
    REQUIRE(r.perf.undo()); // remove the original after copying it
    r.tap(Control::Step2);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 1) == 1);
    r.bus.replaceProject(model::newProject());
    r.tap(Control::Step3);
    r.release(Control::Shift);
    CHECK_FALSE(r.bus.canUndo());
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 0);
    r.tap(Control::Step3);
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 1);
}

namespace
{
// A track of the type with SCALE pads chromatic from its own pitch: pad n plays n − 1 semitones above it.
void scaleTrack(Rig& r, int track, model::TrackType type)
{
    auto p = model::newProject();
    auto& t = p->scenes[0].tracks[static_cast<std::size_t>(track)];
    t.type = type;
    t.midi.synthPreset = type == model::TrackType::As1 ? model::kAs1SynthPreset : "";
    r.bus.replaceProject(std::move(p));
    r.shell.selected = track;
    r.router.frame(r.now);
}
std::vector<model::StepLock> locksOf(const model::Pattern& pat, int step)
{
    std::vector<model::StepLock> out;
    for (const auto& l : pat.locks)
        if (l.step == step)
            out.push_back(l);
    return out;
}
} // namespace

TEST_CASE("step entry in SCALE mode puts the pitch of the pad hit last on the step, one undo step", "[step-scale]")
{
    using model::LockSlot;
    using model::TrackType;
    const auto type = GENERATE(TrackType::Sample, TrackType::Plugin, TrackType::Midi, TrackType::As1);
    const bool defer = GENERATE(false, true); // a plug-in strip is open: entry waits for the release
    const int entry = GENERATE(0, 1);         // FULL, HALF
    CAPTURE(static_cast<int>(type), defer, entry);
    Rig r;
    scaleTrack(r, 2, type);
    r.shell.deferEntry = defer;
    r.shell.entry = entry;
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    r.tap(Control::Step1); // before any pad: the track's own pitch
    CHECK(pat.locks.empty());
    const auto before = pat;

    r.tap(Control::PadModeScale);
    REQUIRE(r.perf.padMode() == PadMode::Scale);
    r.tap(Control::Pad8);
    r.tap(Control::Pad5);
    CHECK(pat == before); // the pad alone writes nothing
    r.tap(Control::Step9);
    CHECK(pat.cells[2][8].trig == (entry == 0 ? model::Trig::Full : model::Trig::Half));
    const auto slot = type == TrackType::Sample ? LockSlot::Pitch : LockSlot::MidiNote;
    REQUIRE(pat.lock(8, 2, slot) != nullptr);
    CHECK(pat.lock(8, 2, slot)->value == (type == TrackType::Sample ? 4.0 : 64.0));
    CHECK(pat.locks.size() == 1); // the pad's own note: the track's NOTE2–8 and STRUM are the track's
    const auto entered = pat;
    r.tap(Control::Step10); // the pad stays in hand
    REQUIRE(pat.lock(9, 2, slot) != nullptr);
    CHECK(pat.lock(9, 2, slot)->value == pat.lock(8, 2, slot)->value);
    REQUIRE(r.perf.undo());
    CHECK(pat == entered);
    REQUIRE(r.perf.undo());
    CHECK(pat == before); // the trigger and its pitch are one step
    REQUIRE(r.perf.redo());
    CHECK(pat == entered);

    r.tap(Control::Step9); // a lit step still turns off, and its pitch goes with it
    CHECK(pat == before);
}

TEST_CASE("each track keeps the SCALE pad hit last on it for its steps", "[step-scale]")
{
    using model::LockSlot;
    Rig r;
    auto p = model::newProject();
    for (auto& scene : p->scenes)
        for (const std::size_t t : {2u, 3u})
            scene.tracks[t].type = model::TrackType::Plugin;
    r.bus.replaceProject(std::move(p));
    const auto select = [&](int track) {
        r.shell.selected = track;
        r.router.frame(r.now);
    };
    const auto pitch = [&](int step, int track, int scene = 0) { // −1: the track's own
        const auto& pat = r.bus.project().scenes[static_cast<std::size_t>(scene)].patterns[0];
        CHECK(pat.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].trig == model::Trig::Full);
        const auto* lock = pat.lock(step, track, LockSlot::MidiNote);
        return lock != nullptr ? lock->value : -1.0;
    };
    select(2);
    r.tap(Control::PadModeScale);
    REQUIRE(r.perf.padMode() == PadMode::Scale);
    r.tap(Control::Pad5);
    SECTION("through the other pad modes, which enter the track's own pitch")
    {
        const auto mode = GENERATE(Control::PadModeScale, Control::PadModeMute); // SCALE again = PLAY
        r.tap(mode);
        REQUIRE(r.perf.padMode() != PadMode::Scale);
        r.tap(Control::Step3);
        CHECK(pitch(2, 2) == -1.0);
        r.tap(Control::PadModeScale); // MUTE off would be PLAY
        REQUIRE(r.perf.padMode() == PadMode::Scale);
        r.tap(Control::Step4);
        CHECK(pitch(3, 2) == 64.0);
    }
    SECTION("through other tracks, each with its own")
    {
        select(3);
        r.tap(Control::Step3); // no pad yet
        CHECK(pitch(2, 3) == -1.0);
        r.tap(Control::Pad8);
        r.tap(Control::Step4);
        CHECK(pitch(3, 3) == 67.0);
        select(2);
        r.tap(Control::Step4);
        CHECK(pitch(3, 2) == 64.0);
        select(3);
        r.tap(Control::Step5);
        CHECK(pitch(4, 3) == 67.0);
    }
    SECTION("through other scenes, each with its own")
    {
        r.perf.observe(false, 1, 0, 1);
        r.tap(Control::Step3);
        CHECK(pitch(2, 2, 1) == -1.0);
        r.tap(Control::Pad8);
        r.tap(Control::Step4);
        CHECK(pitch(3, 2, 1) == 67.0);
        r.perf.observe(false, 0, 0, 2);
        r.tap(Control::Step4);
        CHECK(pitch(3, 2) == 64.0);
    }
    SECTION("a pad let go on another track is not held here any more")
    {
        r.press(Control::Pad5);
        select(3);
        r.release(Control::Pad5);
        select(2);
        r.tap(Control::Pad8);
        r.tap(Control::Step3);
        CHECK(pitch(2, 2) == 67.0);
        CHECK(locksOf(r.bus.project().scenes[0].patterns[0], 2).size() == 1); // no chord with pad 5
    }
}

TEST_CASE("step entry forgets the SCALE pads when the project changes or a screen takes a pad", "[step-scale]")
{
    Rig r;
    scaleTrack(r, 2, model::TrackType::Plugin);
    r.tap(Control::PadModeScale);
    r.tap(Control::Pad5);
    SECTION("the project")
    {
        auto p = std::make_unique<model::Project>(r.bus.project());
        r.bus.replaceProject(std::move(p));
    }
    SECTION("the project, with a pad hit on another track of the new one")
    {
        auto p = std::make_unique<model::Project>(r.bus.project());
        r.bus.replaceProject(std::move(p));
        r.shell.selected = 3;
        r.router.frame(r.now);
        r.tap(Control::Pad8);
        r.shell.selected = 2;
    }
    SECTION("a screen's pad")
    {
        r.shell.capture = surface::kCapturePads;
        r.tap(Control::Pad8);
        r.shell.capture = 0;
    }
    SECTION("PARAM entry places no note")
    {
        r.shell.entry = 2;
    }
    r.router.frame(r.now);
    r.tap(Control::Step3);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    CHECK(pat.cells[2][2].trig == (r.shell.entry == 2 ? model::Trig::Param : model::Trig::Full));
    CHECK(pat.locks.empty());
}

TEST_CASE("a SCALE pad hit under a held step puts its pitch there, and the release keeps the step", "[step-scale]")
{
    using model::LockSlot;
    const bool defer = GENERATE(false, true);
    CAPTURE(defer);
    Rig r;
    scaleTrack(r, 2, model::TrackType::Plugin);
    r.shell.deferEntry = defer;
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    model::StepCell lit;
    lit.trig = model::Trig::Half;
    lit.velocity = 33;
    lit.offset = 5;
    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {2}, 3};
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(at, lit)));
    r.tap(Control::PadModeScale);
    const auto value = [&](int step, LockSlot slot) {
        const auto* lock = pat.lock(step, 2, slot);
        return lock != nullptr ? lock->value : -1.0;
    };

    r.press(Control::Step4); // lit
    r.tap(Control::Pad5);
    CHECK(value(3, LockSlot::MidiNote) == 64.0);
    r.release(Control::Step4);
    CHECK(pat.cells[2][3] == lit); // still lit, its own trigger, velocity and timing
    CHECK(locksOf(pat, 3).size() == 1);
    REQUIRE(r.perf.undo());
    CHECK(pat.locks.empty());
    CHECK(pat.cells[2][3] == lit);

    // Pads held together are the step's chord, on every step held. One hit after the others are up starts over.
    r.press(Control::Step6);
    r.press(Control::Step8);
    r.tap(Control::Pad2);
    CHECK(value(5, LockSlot::MidiNote) == 61.0);
    for (const auto pad : {Control::Pad8, Control::Pad1, Control::Pad5})
        r.press(pad);
    for (const auto pad : {Control::Pad8, Control::Pad1, Control::Pad5})
        r.release(pad);
    r.release(Control::Step6);
    r.release(Control::Step8);
    for (const int step : {5, 7})
    {
        CHECK(pat.cells[2][static_cast<std::size_t>(step)].trig == model::Trig::Full);
        CHECK(value(step, LockSlot::MidiNote) == 60.0);
        CHECK(value(step, LockSlot::Note2) == 4.0);
        CHECK(value(step, LockSlot::Note3) == 7.0);
        CHECK(value(step, LockSlot::Note4) == 0.0);
    }
    // A pad held since before the step is part of the chord.
    r.press(Control::Pad1);
    r.press(Control::Step10);
    r.tap(Control::Pad5);
    r.release(Control::Step10);
    r.release(Control::Pad1);
    CHECK(value(9, LockSlot::MidiNote) == 60.0);
    CHECK(value(9, LockSlot::Note2) == 4.0);
    // The next hold starts over.
    r.press(Control::Step6);
    r.tap(Control::Pad3);
    r.release(Control::Step6);
    CHECK(pat.cells[2][5].trig == model::Trig::Full);
    CHECK(value(5, LockSlot::MidiNote) == 62.0);
    CHECK(value(5, LockSlot::Note2) == -1.0);
    CHECK(value(7, LockSlot::Note2) == 4.0);

    r.press(Control::Shift); // SHIFT + pad pauses the track: no note for the step
    const auto now = pat;
    r.shell.held[5] = true;
    r.tap(Control::Pad9);
    r.shell.held[5] = false;
    r.release(Control::Shift);
    CHECK(pat == now);
}

TEST_CASE("SCALE pads held together put their chord on the next step; one after the other the last", "[step-scale]")
{
    using model::LockSlot;
    using model::TrackType;
    const auto type = GENERATE(TrackType::Midi, TrackType::As1, TrackType::Sample);
    CAPTURE(static_cast<int>(type));
    Rig r;
    scaleTrack(r, 2, type);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    r.tap(Control::PadModeScale);
    for (const auto pad : {Control::Pad8, Control::Pad5})
        r.press(pad);
    for (const auto pad : {Control::Pad8, Control::Pad5})
        r.release(pad);
    r.tap(Control::Step1);
    r.press(Control::Pad8);
    r.release(Control::Pad8);
    r.tap(Control::Pad5);
    r.tap(Control::Step2);
    const auto value = [&](int step, LockSlot slot) {
        const auto* lock = pat.lock(step, 2, slot);
        return lock != nullptr ? lock->value : -1.0;
    };
    if (type == TrackType::Sample)
    {
        CHECK(value(0, LockSlot::Pitch) == 4.0); // one voice: the pad hit last
        CHECK(value(1, LockSlot::Pitch) == 4.0);
        CHECK(pat.locks.size() == 2);
        return;
    }
    CHECK(value(0, LockSlot::MidiNote) == 64.0);
    CHECK(value(0, LockSlot::Note2) == (type == TrackType::Midi ? 3.0 : -1.0)); // the AS-1 plays one note
    CHECK(value(1, LockSlot::MidiNote) == 64.0);
    CHECK(locksOf(pat, 1).size() == 1);
}

TEST_CASE("steps of a DRUM MAP track take the pad's drum, and pad 1's before any pad", "[step-scale][foundry]")
{
    using model::LockSlot;
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[2];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "com.hdslave.foundry";
    track.midiScale = model::drums::foundryPadMap();
    track.midiScale.drumNotes[8] = model::scales::kDrumOff;
    r.bus.replaceProject(std::move(p));
    r.shell.selected = 2;
    r.router.frame(r.now);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    const auto note = [&](int step) {
        const auto* lock = pat.lock(step, 2, LockSlot::MidiNote);
        return lock != nullptr ? lock->value : -1.0;
    };
    const auto second = [&](int step) {
        const auto* lock = pat.lock(step, 2, LockSlot::Note2);
        return lock != nullptr ? lock->value : -1.0;
    };
    r.tap(Control::Step1); // in PLAY mode too
    CHECK(note(0) == 36.0);
    CHECK(second(0) == 0.0); // a drum sounds alone
    r.tap(Control::PadModeScale);
    r.tap(Control::Step2);
    CHECK(note(1) == 36.0);
    // A PARAM step made a note: it gets the drum too, but a NOTE of its own stays until a pad is hit.
    const auto param = [&](int step, std::optional<double> own) {
        model::StepCell cell;
        cell.trig = model::Trig::Param;
        const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {2}, step};
        REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(at, cell)));
        const edit::SetStepLock::Lock key {own.value_or(0.0)};
        if (own)
            REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(at, LockSlot::MidiNote, key)));
    };
    param(5, std::nullopt);
    param(6, 43.0);
    param(7, 43.0);
    r.tap(Control::Step6);
    r.tap(Control::Step7);
    CHECK(note(5) == 36.0);
    CHECK(note(6) == 43.0);
    CHECK(pat.cells[2][6].trig == model::Trig::Full);
    r.tap(Control::Pad9); // OFF: silent, and no drum for the step
    r.tap(Control::Step3);
    CHECK(note(2) == 36.0);
    r.tap(Control::Pad4);
    r.tap(Control::Step4);
    CHECK(note(3) == 39.0);
    CHECK(second(3) == 0.0);
    r.tap(Control::Step8);
    CHECK(note(7) == 39.0);

    // Under a hold: a drum the step had stays, as when a take is played over it; the default drum of a step this very
    // hold entered makes way.
    r.press(Control::Step4);
    r.tap(Control::Pad1);
    r.release(Control::Step4);
    CHECK(note(3) == 36.0);
    CHECK(second(3) == 3.0);
    r.press(Control::Step5);
    r.tap(Control::Pad2);
    r.release(Control::Step5);
    CHECK(note(4) == 37.0);
    CHECK(second(4) == 0.0);
    // An OFF pad takes nothing from the hold: a lit step stays, and an unlit one is entered.
    const bool defer = GENERATE(false, true);
    r.shell.deferEntry = defer;
    r.press(Control::Step5);
    r.tap(Control::Pad9);
    r.release(Control::Step5);
    CHECK(note(4) == 37.0);
    CHECK(pat.cells[2][4].trig == model::Trig::Full);
    r.press(Control::Step10);
    r.tap(Control::Pad9);
    r.release(Control::Step10);
    CHECK(pat.cells[2][9].trig == model::Trig::Full);
    // Two drums tapped one after the other under a hold both play.
    r.press(Control::Step11);
    r.tap(Control::Pad3);
    r.tap(Control::Pad1);
    r.release(Control::Step11);
    CHECK(note(10) == 36.0);
    CHECK(second(10) == 2.0);
}

TEST_CASE("a step of a DRUM MAP track keeps the track's NOTE while that is one of the drums", "[step-scale]")
{
    const int own = GENERATE(38, 60); // 60 is not on the map
    CAPTURE(own);
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[2];
    track.type = model::TrackType::Midi;
    track.midi.notes[0] = static_cast<std::uint8_t>(own);
    track.midiScale = model::drums::foundryPadMap();
    r.bus.replaceProject(std::move(p));
    r.shell.selected = 2;
    r.router.frame(r.now);
    r.tap(Control::Step1);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    CHECK(pat.cells[2][0].trig == model::Trig::Full);
    const auto* note = pat.lock(0, 2, model::LockSlot::MidiNote);
    CHECK((note != nullptr ? note->value : own) == (own == 60 ? 36 : own));
}

TEST_CASE("a pad the screen takes is the one hit last: the next step gets no pitch of an earlier SCALE pad",
          "[step-scale]")
{
    Rig r;
    scaleTrack(r, 2, model::TrackType::Plugin);
    r.tap(Control::PadModeScale);
    r.tap(Control::Pad5);
    r.shell.capture = surface::kCapturePads; // Chord Lock
    r.tap(Control::Pad3);
    r.shell.capture = surface::kCaptureNone;
    r.tap(Control::Step1);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    CHECK(pat.cells[2][0].trig == model::Trig::Full);
    CHECK(pat.locks.empty());
}

TEST_CASE("SCALE pads that a held step takes sound and stay out of the recording", "[step-scale]")
{
    const bool direct = GENERATE(false, true); // the panel's fast path plays the pads before the surface sees them
    CAPTURE(direct);
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(direct);
    r.tap(Control::PadModeScale);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    runBlocks(*r.engine, 40);
    struct Heard
    {
        int played = 0, recorded = 0;
        bool operator==(const Heard&) const = default;
    };
    const auto pad = [&](int n) {
        engine::EngineEvent ev;
        while (r.engine->events().pop(ev)) {}
        if (direct)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        r.ev(Kind::Press, hal::pad(n), 100, hal::kSourcePanel);
        Heard heard {static_cast<int>(r.playedTracks().size())};
        while (r.engine->events().pop(ev))
            heard.recorded += ev.kind == engine::EngineEvent::Kind::RecordedHit ? 1 : 0;
        if (direct)
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(Kind::Release, hal::pad(n), 0, hal::kSourcePanel);
        runBlocks(*r.engine, 1);
        return heard;
    };
    CHECK(pad(5) == Heard {1, 1});
    r.shell.takesPitch = true;
    r.press(Control::Step3);
    runBlocks(*r.engine, 1);
    CHECK(pad(6) == Heard {1, 0});
    REQUIRE(r.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Pitch) != nullptr);
    CHECK(r.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Pitch)->value == 5.0);
    r.shell.takesPitch = false;
    r.release(Control::Step3);
    runBlocks(*r.engine, 1);
    CHECK(pad(7) == Heard {1, 1});

    r.shell.takesPitch = true;
    r.tap(Control::PadModeScale); // PLAY: a pad that plays its own track is recorded as ever
    r.press(Control::Step4);
    runBlocks(*r.engine, 1);
    CHECK(pad(8) == Heard {1, 1});
}

TEST_CASE("encoders: the panel's fast turns accelerate, capped by the column; other sources never")
{
    Rig r;
    r.shell.steps = 1000;
    int total = 0;
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob2;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000; // 10 ms per detent
        r.router.handle(e, r.now);
        total += r.shell.forwarded.back().value;
    }
    CHECK(total > 40);
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
        r.ev(Kind::Turn, Control::Knob2, 1, hal::kSourceKeyboard);
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
    r.shell.steps = 0; // an enum column
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob3;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000;
        r.router.handle(e, r.now);
    }
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
}

TEST_CASE("USB CONNECT follows the mount, activity and plain USB STOP hold")
{
    Rig r;
    surface::LampFrame frame;
    surface::LampFeed feed;
    const auto lamp = [&] {
        frame[Control::UsbStop].mode = surface::LampMode::On;
        r.router.lamps(frame, feed, r.now);
        CHECK(frame[Control::UsbStop].mode == surface::LampMode::Off);
        return frame[Control::UsbConnect];
    };
    using surface::LampMode;
    CHECK(lamp().mode == LampMode::Off);
    feed.usbMounted = true;
    CHECK(lamp().mode == LampMode::On);
    feed.usbBusy = true;
    CHECK(lamp().mode == LampMode::BlinkFast);
    feed.usbBusy = false;
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    CHECK(lamp().mode == LampMode::On);
    r.release(Control::UsbStop);
    r.release(Control::Shift);
    r.press(Control::UsbStop);
    CHECK(lamp().mode == LampMode::BlinkFast);
    CHECK(lamp().sinceMs == r.now);
    r.release(Control::UsbStop);
    CHECK(lamp().mode == LampMode::On);
    r.press(Control::UsbStop);
    r.now += surface::InputRouter::kSafeEjectHoldMs;
    r.router.frame(r.now);
    CHECK(r.shell.ejects == 1);
    CHECK(lamp().mode == LampMode::On); // busy or protected media remains mounted
    feed.usbMounted = false;
    CHECK(lamp().mode == LampMode::Off);
    r.release(Control::UsbStop);
    feed.usbMounted = true;
    CHECK(lamp().mode == LampMode::On); // reinserted
}

TEST_CASE("USB STOP held 2 s asks for the safe eject once; the other keys go to the shell")
{
    Rig r;
    r.press(Control::UsbStop);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.shell.ejects == 0);
    r.now += 1000;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.ejects == 1);
    r.release(Control::UsbStop);
    r.tap(Control::Back);
    r.tap(Control::SelectorPush);
    CHECK(r.shell.forwardedControl(Control::Back));
    CHECK(r.shell.forwardedControl(Control::SelectorPush));
}

TEST_CASE("ext keys: undo / redo, TAP, NUDGE")
{
    Rig r;
    r.perf.toggleMute(0, 0);
    r.tap(Control::ExtUndo);
    CHECK_FALSE(r.track(0).mute);
    r.tap(Control::ExtRedo);
    CHECK(r.track(0).mute);
    r.tap(Control::ExtTap);
    r.now += 600;
    r.tap(Control::ExtTap);
    CHECK(r.bus.project().settings.tempo == Catch::Approx(100.0));
    r.press(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 1);
    r.release(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("pads released after screen capture still stop ribbon repeats", "[ribbon]")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    r.tap(Control::StripMode); // from PITCH to REPEAT
    r.tap(Control::StripHold);
    r.ev(Kind::Touch, Control::Strip, 112);
    r.ev(Kind::Release, Control::Strip, 112);
    r.press(Control::Pad1);
    r.press(Control::Pad2);
    CHECK(r.playedTracks() == std::vector<int> {0, 1});
    REQUIRE(r.engine->ribbon().heldTracks() == 0x3);
    r.shell.capture = surface::kCapturePads;
    r.release(Control::Pad1);
    r.release(Control::Pad2);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.forwardedControl(Control::Pad1));
    CHECK(r.shell.forwardedControl(Control::Pad2));
    CHECK(r.engine->ribbon().heldTracks() == 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->ribbon().repeating());
}

TEST_CASE("direct pads: the fast path sounds the pad, the surface only selects; PATTERN held or a capturing screen "
          "silence the engine's pads")
{
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    r.tap(Control::PadModeTrack);
    // A panel pad: the reader thread's hit first, then the event through the UI loop.
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    pad(5, true);
    CHECK(r.playedTracks() == std::vector<int> {4}); // once: the surface posted nothing of its own
    CHECK(r.shell.selected == 4);
    CHECK(r.shell.hits == std::vector<int> {4}); // the HOME flash still comes from the surface
    pad(5, false);
    CHECK(r.playedTracks().empty());

    r.press(Control::Pattern);
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    CHECK(r.perf.padsSilent());
    CHECK(r.perf.padMode() == PadMode::Track);
    pad(2, true);
    CHECK(r.playedTracks().empty());
    pad(2, false);
    r.release(Control::Pattern);
    CHECK_FALSE(r.perf.padsSilent());

    r.shell.capture = surface::kCapturePads;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    pad(3, true);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.forwardedControl(Control::Pad3)); // the screen's
    pad(3, false);
    r.shell.capture = 0;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);

    // A MIDI controller's pad never takes the fast path: the surface posts its note.
    r.ev(Kind::Press, Control::Pad7, 100, hal::kSourceMidi);
    CHECK(r.playedTracks() == std::vector<int> {6});
    r.ev(Kind::Release, Control::Pad7, 0, hal::kSourceMidi);

    r.router.setDirectPads(false);
    r.press(Control::Pad8);
    CHECK(r.playedTracks() == std::vector<int> {7});
    r.release(Control::Pad8);
}

TEST_CASE("touch strip: MODE cycles and cancels HOLD, the strip reaches the engine's ribbon, HOLD keeps the LEDs "
          "(RIB-001/005/006)")
{
    Rig r;
    const auto strip = [&](Kind k, int position) { r.ev(k, Control::Strip, position, hal::kSourceKeyboard); };
    strip(Kind::Touch, 100);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().contact());
    CHECK(r.engine->ribbon().position() == 100);
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask()); // the lamps and the engine agree
    CHECK(r.perf.stripLeds() == 0x7F);                          // PITCH: up to the touched segment
    strip(Kind::Value, 20);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->ribbon().contact());
    CHECK(r.perf.stripPosition() == -1); // no HOLD: springs back, LEDs off
    CHECK(r.perf.stripLeds() == 0);

    r.tap(Control::StripHold);
    strip(Kind::Touch, 40);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().hold());
    CHECK(r.perf.stripPosition() == 40); // HOLD keeps the value
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask());

    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.perf.stripMode() == 1);
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Repeat);
    CHECK_FALSE(r.perf.stripHold()); // MODE cancels HOLD
    CHECK_FALSE(r.engine->ribbon().hold());
    for (int k = 0; k < 3; ++k)
        r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 0); // USER2 → PITCH

    surface::LampFrame f {};
    strip(Kind::Touch, 127);
    r.router.lamps(f, surface::LampFeed {}, r.now);
    CHECK(f[Control::StripModePitch].mode == surface::LampMode::On);
    CHECK(f[Control::StripModeRepeat].mode == surface::LampMode::Off);
    CHECK(f[Control::StripLed8].mode == surface::LampMode::On);
    strip(Kind::Release, 0);
    CHECK(r.shell.forwarded.empty()); // the strip is the surface's

    r.ev(Kind::Value, Control::MainVolume, 700);
    r.ev(Kind::Value, Control::MainVolume, 2000); // clamped
    CHECK(r.bridge.dropped() == 0);
    CHECK_FALSE(r.shell.forwardedControl(Control::MainVolume));
}

TEST_CASE("analog filter: ACTIVE and the pots go to the app's handler, not the shell; the lamps follow the feed")
{
    Rig r;
    std::vector<hal::ControlEvent> seen;
    r.router.analogFilter = [&seen](const hal::ControlEvent& e) { seen.push_back(e); };
    r.tap(Control::AfsActive);
    r.ev(Kind::Value, Control::AfsDrive, 512);
    r.ev(Kind::Value, Control::AfsHpCutoff, 40);
    REQUIRE(seen.size() == 4); // ACTIVE press + release, DRIVE, HP CUTOFF
    CHECK(seen[0].control == Control::AfsActive);
    CHECK(seen[0].kind == Kind::Press);
    CHECK(seen[2].control == Control::AfsDrive);
    CHECK(seen[2].value == 512);
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsActive));
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsDrive));

    surface::LampFrame f {};
    r.router.lamps(f, surface::LampFeed {}, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::Off);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::Off);
    surface::LampFeed feed;
    feed.afsActive = true;
    feed.afsOver = true;
    r.router.lamps(f, feed, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::On);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::On);
}

TEST_CASE("SHIFT + BACK returns once after two seconds together in either panel order")
{
    for (bool shiftFirst : {false, true})
    {
        Rig r;
        r.shell.allowBackExit = true;
        const auto first = shiftFirst ? Control::Shift : Control::Back;
        const auto second = shiftFirst ? Control::Back : Control::Shift;
        r.press(first);
        r.now += 2100;
        r.router.frame(r.now);
        r.press(second);
        r.now += 1999;
        r.router.frame(r.now);
        CHECK(r.shell.bootmenuExits == 0);
        CHECK_FALSE(r.shell.forwardedControl(Control::Back));
        r.router.frame(++r.now);
        CHECK(r.shell.bootmenuExits == 1);
        r.now += 3000;
        r.router.frame(r.now);
        r.release(first);
        r.release(second);
        CHECK(r.shell.bootmenuExits == 1);
        CHECK(r.shell.ejects == 0);
        for (const auto& e : r.shell.forwarded)
            CHECK_FALSE((e.control == Control::Back && e.kind == Kind::Press));
    }
}

TEST_CASE("SHIFT + BACK cancels on either release, a dialog or a competing USB shortcut")
{
    for (auto up : {Control::Shift, Control::Back})
    {
        Rig r;
        r.shell.allowBackExit = true;
        r.press(Control::Shift);
        r.press(Control::Back);
        r.now += 1999;
        r.release(up);
        r.router.frame(r.now + 3000);
        CHECK(r.shell.bootmenuExits == 0);
        CHECK(r.shell.forwardedControl(Control::Back));
    }
    Rig r;
    r.shell.allowBackExit = true;
    r.press(Control::Shift);
    r.press(Control::Back);
    r.shell.allowBackExit = false;
    r.router.frame(r.now += 2100);
    r.release(Control::Back);
    CHECK(r.shell.bootmenuExits == 0);
    r.shell.allowBackExit = true;
    r.press(Control::Back);
    r.tap(Control::UsbStop);
    r.router.frame(r.now += 2100);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
}

TEST_CASE("SHIFT + USB STOP held 1.5 s calls exitToBootmenu once without safeEject; early release cancels")
{
    Rig r;
    // Releasing USB STOP before 1500 ms cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);

    // Releasing SHIFT before 1500 ms also cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);

    // Holding SHIFT + USB STOP for >= 1500 ms calls exitToBootmenu() exactly once and never safeEject().
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    r.now += 100;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.bootmenuExits == 1);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.release(Control::Shift);
}

TEST_CASE("mute latch: MUTE + TRACK picks pads without sound or solo; stopped, the release mutes at once", "[latch]")
{
    Rig r;
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().latching());
    CHECK(r.engine->router().padState().mode == engine::notes::PadMode::Play); // posted at the next drain
    r.tap(Control::Pad3);
    r.tap(Control::Pad5);
    r.tap(Control::Pad5); // a tap again drops the pad
    CHECK(r.router.pads().latchPicked() == (1u << 2));
    CHECK(r.playedTracks().empty());
    CHECK_FALSE(r.track(2).solo); // not the MUTE + pad solo chord
    CHECK_FALSE(r.track(2).mute);
    // Lamps: MUTE and TRACK blink fast, the picked pad blinks fast.
    surface::LampFrame f;
    r.router.lamps(f, {}, r.now);
    CHECK(f[Control::PadModeMute].mode == surface::LampMode::BlinkFast);
    CHECK(f[Control::PadModeTrack].mode == surface::LampMode::BlinkFast);
    CHECK(f[Control::Pad3].mode == surface::LampMode::BlinkFast);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().latching()); // MUTE still held
    r.release(Control::PadModeMute);
    CHECK_FALSE(r.router.pads().latching());
    CHECK(r.track(2).mute); // stopped: at once
    CHECK(r.router.pads().mode() == PadMode::Play); // the gesture is no mode change
}

TEST_CASE("mute latch: MUTE released first ends the gesture with TRACK; playing, the picked tracks are armed",
          "[latch]")
{
    Rig r;
    r.perf.play();
    runBlocks(*r.engine, 20);
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad8);
    r.release(Control::PadModeMute);
    CHECK(r.router.pads().latching());
    r.tap(Control::Pad9); // still picking while TRACK is held
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.router.pads().latching());
    CHECK(r.perf.armedToMute() == ((1u << 7) | (1u << 8)));
    CHECK_FALSE(r.track(7).mute); // waits for the pass end
    surface::LampFrame f;
    r.router.lamps(f, {}, r.now);
    CHECK(f[Control::Pad8].mode == surface::LampMode::BlinkSlow);
    CHECK(f[Control::Pad1].mode != surface::LampMode::BlinkSlow);
    // A new gesture starts from the armed set: tapping pad 8 drops it.
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().latchPicked() == ((1u << 7) | (1u << 8)));
    r.tap(Control::Pad8);
    r.release(Control::PadModeTrack);
    r.release(Control::PadModeMute);
    CHECK(r.perf.armedToMute() == (1u << 8));
}

TEST_CASE("SHIFT + PATTERN twice: TRACK LENGTH sets the selected track's loop; BACK leaves", "[polymeter]")
{
    Rig r;
    r.shell.selected = 3;
    r.press(Control::Shift);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.router.steps().mode() == surface::KeyMode::TrackLength);
    r.tap(Control::Step12); // a loop of steps 1–12
    CHECK(r.perf.trackLoop(0, 0, 3) == std::pair {0, 12});
    CHECK(r.perf.patternLength(0, 0) == 16); // the pattern keeps its length
    r.press(Control::Step5); // held + pressed: steps 5–8
    r.tap(Control::Step8);
    r.release(Control::Step5);
    CHECK(r.perf.trackLoop(0, 0, 3) == std::pair {4, 4});
    CHECK(r.perf.trackLoop(0, 0, 2) == std::pair {0, 16}); // other tracks untouched
    r.tap(Control::Step16); // the whole pattern again: stored as "no loop of its own"
    CHECK(r.bus.project().scenes[0].patterns[0].loops.length[3] == 0);
    const auto forwarded = r.shell.forwarded.size();
    r.tap(Control::Back);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
    CHECK(r.shell.backs == 0);
    CHECK(r.shell.forwarded.size() == forwarded + 1); // the release only: the press left the mode
    r.tap(Control::Back);
    CHECK(r.shell.forwardedControl(Control::Back));
}
