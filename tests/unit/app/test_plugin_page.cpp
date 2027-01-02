// The PLUGIN page's app side (app/views/track/PluginPage.cpp) over real plug-ins: the view follows the selected
// track's live instance; the encoders turn its parameters through the remote-controls page (SHIFT: slots 7–8, else
// fine); the host's pages of six for a plug-in without the extension; the org.sixteen.screen/2 canvas opens with the
// page, renders on request and hands over its dirty rectangles; input reaches it. BYPASS (plugin.bypass) is an undoable
// track value that reaches the live instrument without mounting it again and survives a save. A user SAVE / SAVE AS
// writes the live plug-in states first (app::Document's before-save hook → PluginHost::saveFor), with a knob turn the
// audio thread has not taken yet in them; one whose state cannot be written fails and says so.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/MidiHost.h"
#include "app/ModelParamSource.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/threads/ThreadMap.h"
#include "domain/PluginState.h"
#include "domain/SceneOps.h"
#include "domain/StepChord.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/screens/sequence/GenerateView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "platform/shared/midi/LoopbackMidi.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/clap/StateFiles.h"
#include "services/store/Bundle.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/Screen1Introspect.h"

#include "SynthCore.h"

#include <catch_amalgamated.hpp>
#include <sixteen/steps.h>

#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PluginPageView;
using Status = PluginPageView::Status;
constexpr const char* kSynth = "org.freesp16.example-synth";
constexpr const char* kTestSynth = "test.synth.clap";

// Track 1 (0-based 0) of scene 1: the track the Track area's parts read without a shell. The engine here is not
// synced with the bus: it is told the type itself, so it renders the plug-in (and the plug-in hears its edits).
void makePlugin(edit::CommandBus& bus, app::EngineHost& audio, const std::string& id, const std::string& name)
{
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                 static_cast<double>(model::TrackType::Plugin)));
    audio.engine().router().setTrackParam(0, 0, engine::notes::TrackField::Type,
                                          static_cast<float>(model::TrackType::Plugin));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 0, id, name));
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-page-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus ownBus;
    edit::CommandBus* bus = &ownBus;
    std::function<fs::path()> where = [this] { return bundle; };
    float audioLoad = 0.0f;
    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", clapDir / "example.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_screen1_fixture.clap", clapDir / "screen1.clap");
    }
    ~Rig() { fs::remove_all(dir); }
    std::unique_ptr<app::PluginHost> host()
    {
        app::PluginHost::Options o;
        o.scan.probeExe = CLAP_PROBE_TOOL;
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.audioLoad = [this] { return audioLoad; };
        o.autosaveMs = 1u << 30; // only the saves the test asks for
        o.sessionFolder = (dir / "session").string();
        return std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, *bus, where, o);
    }
    void blocks(int n = 2)
    {
        for (int k = 0; k < n; ++k)
            engine.engine().processBlock();
    }
    const model::PluginInstrument& slot() const { return bus->project().scenes[0].tracks[0].plugin; }
};

// The Track area's PLUGIN page part over a host, as the GUI reaches it.
struct Page
{
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router;
    Page(edit::CommandBus& bus, app::PluginHost& host)
    {
        ctx.bus = &bus;
        ctx.plugins = &host;
        shared = std::make_unique<app::track::Shared>(ctx);
        router = std::make_unique<app::UiRouter>();
        app::track::registerPlugins(*router, *shared);
        app::track::registerPluginPage(*router, *shared);
    }
    ~Page() { router.reset(); } // the part lets go of the instance before the host goes
    const PluginPageView* view() const { return static_cast<const PluginPageView*>(router->view("plugin.page")); }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0) const { return router->command({id, a, b, c}); }
};
} // namespace

TEST_CASE("quick sources: SHIFT reveals full keys, tap pins, tap again exits without learning MIDI",
          "[plugin-clips][quick-routes]")
{
    using Kind = hal::ControlEvent::Kind;
    using Key = hal::Control;
    Rig rig;
    app::SettingsValues settings;
    settings.attachProject(rig.bus);
    app::AppContext ctx;
    ctx.settings = &settings;
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    REQUIRE(shell.open("track.ampEnvelope"));
    platform::shared::MemorySurface screen({800, 480});
    gui.frame(screen, 1);
    const auto& header = shell.contextBar().model();
    const auto& tr = rig.bus->project().scenes[0].tracks[0];
    const auto attack = tr.ampEnv.attack;
    CHECK_FALSE(header.showSources);
    gui.control({Kind::Press, Key::Shift}, 2);
    gui.frame(screen, 40);
    REQUIRE(header.showSources);
    CHECK(header.activeSource == 0);
    gui.touch({hal::TouchEvent::Kind::Down, 436, 60}, 42);
    gui.touch({hal::TouchEvent::Kind::Up, 436, 60}, 51);
    gui.control({Kind::Release, Key::Shift}, 55);
    gui.frame(screen, 80);
    REQUIRE(header.activeSource == 1);
    CHECK(tr.lfo.aftertouchDestination.empty());
    gui.control({Kind::Turn, Key::Knob2, -8}, 90);
    CHECK(tr.lfo.aftertouchDestination == "env.attack");
    CHECK(tr.lfo.aftertouchDepth == -8);
    CHECK(tr.ampEnv.attack == attack);
    gui.control({Kind::Turn, Key::Knob3, 2}, 95);
    CHECK(tr.lfo.aftertouchDestination == "env.attack");
    gui.touch({hal::TouchEvent::Kind::Down, 485, 60}, 105);
    gui.touch({hal::TouchEvent::Kind::Up, 485, 60}, 115);
    gui.frame(screen, 140);
    REQUIRE(header.activeSource == 2);
    gui.control({Kind::Turn, Key::Knob2, 4}, 145);
    CHECK(tr.lfo.destination == "env.attack");
    CHECK(tr.lfo.depth == 4);
    gui.touch({hal::TouchEvent::Kind::Down, 485, 60}, 151);
    gui.touch({hal::TouchEvent::Kind::Up, 485, 60}, 160);
    gui.frame(screen, 190);
    CHECK_FALSE(header.showSources);
    CHECK_FALSE(shell.midiMap->active());
    CHECK(tr.ampEnv.attack == attack);
}

TEST_CASE("matrix: SHIFT links the displayed plugin bank, clips coexist and matrix edits preserve the patch",
          "[matrix][app]")
{
    Rig rig;
    auto plugins = rig.host();
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    plugins->frame(0, 0, -1);
    app::SettingsValues settings;
    settings.attachProject(rig.bus);
    app::AppContext ctx;
    ctx.settings = &settings;
    ctx.plugins = plugins.get();
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    REQUIRE(shell.open("track.plugin"));
    platform::shared::MemorySurface screen({800, 480});
    using Kind = hal::ControlEvent::Kind;
    using Key = hal::Control;
    using Matrix = gui::screens::MatrixView;
    const auto& scene = rig.bus->project().scenes[0];
    const auto& lfo = scene.tracks[0].lfo;
    auto& inst = plugins->tracks().node(0, 0)->instance();
    double t = 1;
    auto frame = [&] { gui.frame(screen, t += 50); };
    auto tap = [&](std::uint16_t x, std::uint16_t y) {
        gui.touch({hal::TouchEvent::Kind::Down, x, y}, t += 10);
        gui.touch({hal::TouchEvent::Kind::Up, x, y}, t += 10);
        frame();
    };
    frame();
    gui.control({Kind::Press, Key::Shift}, t += 10);
    frame();
    tap(436, 60);
    gui.control({Kind::Release, Key::Shift}, t += 10);
    frame();
    REQUIRE(lfo.links.empty());
    gui.control({Kind::Turn, Key::Knob1, 1}, t += 10); // stepped Wave is lock-only
    CHECK(lfo.links.empty());
    gui.control({Kind::Turn, Key::Knob2, 21}, t += 10);
    REQUIRE(lfo.links.size() == 1);
    CHECK(lfo.links[0].depth == 21);
    CHECK(lfo.links[0].paramId == sp16example::Cutoff);
    CHECK(lfo.links[0].source == 0);
    tap(485, 60);
    gui.control({Kind::Turn, Key::Knob2, -16}, t += 10);
    gui.control({Kind::Press, Key::Shift}, t += 10);
    gui.control({Kind::Turn, Key::Knob1, 12}, t += 10);
    gui.control({Kind::Release, Key::Shift}, t += 10);
    REQUIRE(lfo.links.size() == 3);
    CHECK(lfo.links[1].paramId == sp16example::Cutoff);
    CHECK(lfo.links[1].depth == -16);
    CHECK(lfo.links[1].source == 1);
    CHECK(lfo.links[2].paramId == sp16example::Width);
    gui.control({Kind::Press, Key::Step5}, t += 10);
    gui.control({Kind::Turn, Key::Knob2, 8}, t += 10);
    gui.control({Kind::Release, Key::Step5}, t += 10);
    CHECK(lfo.links[1].depth == -16);
    CHECK(inst.value(sp16example::Cutoff) == 4000.0);
    CHECK(inst.value(sp16example::Width) == 0.5);
    const auto& pat = scene.patterns[0];
    REQUIRE(pat.pluginClips.size() == 1);
    CHECK(pat.cells[0][4].empty());
    REQUIRE(shell.open("track.motion"));
    frame();
    CHECK_FALSE(shell.contextBar().model().showSources);
    tap(228, 112); // CLIPS > MATRIX
    auto* view = shell.viewAs<Matrix>("mod.matrix");
    REQUIRE(view);
    const auto rows = view->rows();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].target == rows[1].target);
    CHECK(rows[0].target != rows[2].target);
    CHECK(rows[0].locks == 1);
    CHECK(rows[0].available);
    tap(370, 185); // LFO to Cutoff
    gui.control({Kind::Turn, Key::Knob1, -3}, t += 10);
    CHECK(lfo.links[1].depth == -19);
    tap(530, 375); // via AT
    CHECK(lfo.links[1].via == 100);
    gui.control({Kind::Turn, Key::Knob3, -25}, t += 10);
    CHECK(lfo.links[1].via == 75);
    tap(642, 375); // mute
    CHECK_FALSE(lfo.links[1].enabled);
    CHECK(lfo.links[0].enabled);
    tap(293, 111); // LIST keeps selection
    tap(642, 375);
    CHECK(lfo.links[1].enabled);
    tap(226, 111); // grid
    tap(558, 185); // empty velocity slot, cancel
    REQUIRE(shell.popupOpen());
    shell.back();
    frame();
    REQUIRE(lfo.links.size() == 3);
    tap(558, 185);
    REQUIRE(shell.popupOpen());
    gui.control({Kind::Turn, Key::Selector, 1}, t += 10);
    gui.control({Kind::Press, Key::SelectorPush}, t += 10);
    gui.control({Kind::Release, Key::SelectorPush}, t += 10);
    frame();
    REQUIRE(lfo.links.size() == 4);
    CHECK(lfo.links[3].source == 3);
    gui.control({Kind::Turn, Key::Knob1, 3}, t += 10);
    CHECK(lfo.links[3].depth == 23);
    CHECK(lfo.links[1].depth == -19);
    REQUIRE(rig.bus->undo());
    REQUIRE(rig.bus->undo());
    CHECK(lfo.links.size() == 3);
    frame();
    tap(370, 185);
    tap(740, 375); // DETAILS
    const auto chooseSecond = [&] {
        REQUIRE(shell.popupOpen());
        gui.control({Kind::Turn, Key::Selector, 1}, t += 10);
        gui.control({Kind::Press, Key::SelectorPush}, t += 10);
        gui.control({Kind::Release, Key::SelectorPush}, t += 10);
        frame();
    };
    chooseSecond(); // UNLINK leads to a separate named confirmation
    CHECK(lfo.links.size() == 3);
    chooseSecond();
    REQUIRE(lfo.links.size() == 2);
    CHECK(lfo.links[0].source == 0);
    CHECK(pat.pluginClips.size() == 1);
    REQUIRE(rig.bus->undo());
    CHECK(lfo.links.size() == 3);
    CHECK(lfo.links[1].via == 75);
    frame();
    tap(199, 186); // gold count opens the exact clip
    gui.control({Kind::Turn, Key::Knob2, 1}, t += 10);
    CHECK(lfo.links[1].via == 75);
    CHECK(pat.pluginClips.front().points.size() == 1);
    CHECK(pat.pluginClips.front().points[0].value == Catch::Approx(5431.0));
    CHECK_FALSE(shell.midiMap->active());
    shell.home();
}

TEST_CASE("plugin clips: held encoders, SHIFT, editing and undo never edit the preset or triggers",
          "[plugin-clips][app]")
{
    Rig rig;
    auto plugins = rig.host();
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    plugins->frame(0, 0, -1);
    app::SettingsValues settings;
    settings.attachProject(rig.bus);
    app::AppContext ctx;
    ctx.settings = &settings;
    ctx.plugins = plugins.get();
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    REQUIRE(shell.open("track.plugin"));
    platform::shared::MemorySurface screen({800, 480});
    gui.frame(screen, 1);
    using Kind = hal::ControlEvent::Kind;
    using Key = hal::Control;
    using Editor = gui::screens::ClipEditor;
    auto& inst = plugins->tracks().node(0, 0)->instance();
    const auto& pat = rig.bus->project().scenes[0].patterns[0];
    auto lock = [&](Key step, Key knob, double ms, bool shifted = false) {
        gui.control({Kind::Press, step}, ms);
        if (shifted)
            gui.control({Kind::Press, Key::Shift}, ms + 0.5);
        gui.control({Kind::Turn, knob, 5}, ms + 1);
        gui.control({Kind::Turn, knob, 1}, ms + 2);
        CHECK(shell.state().stepKeyHold(hal::indexOf(step)).edited);
        gui.control({Kind::Release, step}, ms + 3);
    };
    lock(Key::Step7, Key::Knob2, 10);
    lock(Key::Step12, Key::Knob2, 20);
    REQUIRE(pat.pluginClips.size() == 1);
    REQUIRE(pat.pluginClips[0].points.size() == 2);
    CHECK(pat.pluginClips[0].points[0].step == 6);
    CHECK(pat.pluginClips[0].points[1].step == 11);
    CHECK(pat.pluginClips[0].points[0].value == Catch::Approx(4954.0));
    CHECK(pat.cells[0][6].empty());
    CHECK(pat.cells[0][11].empty());
    CHECK(inst.value(sp16example::Cutoff) == 4000.0);
    REQUIRE(rig.bus->undo());
    REQUIRE(pat.pluginClips[0].points.size() == 1);
    REQUIRE(rig.bus->redo());
    // SHIFT then step is the existing clipboard shortcut. A held step followed by SHIFT reaches the upper bank.
    lock(Key::Step1, Key::Knob1, 31, true);
    gui.control({Kind::Release, Key::Shift}, 40);
    REQUIRE(pat.pluginClips.size() == 2);
    CHECK(pat.pluginClips[1].paramId == sp16example::Width);
    CHECK(inst.value(sp16example::Width) == 0.5);
    CHECK_FALSE(shell.midiMap->active());
    CHECK(pat.cells[0][0].empty());
    // SHIFT + tap on a readout. Where SHIFT brings the upper bank's control (Width), it sets how that lock ends …
    const auto lanes = pat.pluginClips;
    const auto shiftTap = [&](int knob0, double ms) {
        const int x =
            static_cast<int>((gui::layout::columnX(knob0) + gui::layout::columnW / 2) / gui::touch::kToCanvas);
        gui.touch({hal::TouchEvent::Kind::Down, x, 450}, ms);
        gui.touch({hal::TouchEvent::Kind::Up, x, 450}, ms + 0.1);
    };
    gui.control({Kind::Press, Key::Step1}, 41);
    gui.control({Kind::Press, Key::Shift}, 41.1);
    shiftTap(0, 41.2);
    REQUIRE(pat.pluginClips.size() == 2);
    REQUIRE(pat.pluginClips[1].points.size() == 1);
    CHECK(pat.pluginClips[1].points[0].latch);
    REQUIRE(rig.bus->undo());
    CHECK(pat.pluginClips == lanes);
    // … and where the knob keeps its control (Attack), it takes the lock off. The same hold may set it anew.
    gui.control({Kind::Turn, Key::Knob3, 1}, 42);
    CHECK(pat.pluginClips.size() == 3);
    shiftTap(2, 42.2);
    CHECK(pat.pluginClips == lanes);
    CHECK(inst.value(sp16example::Width) == 0.5);
    gui.control({Kind::Turn, Key::Knob3, 1}, 42.6);
    CHECK(pat.pluginClips.size() == 3);
    for (int n = 0; n < 3; ++n)
        REQUIRE(rig.bus->undo());
    CHECK(pat.pluginClips == lanes);
    gui.control({Kind::Release, Key::Step1}, 43);
    gui.control({Kind::Release, Key::Shift}, 43.5);
    CHECK(pat.cells[0][0].empty());
    gui.control({Kind::Press, Key::Step7}, 45);
    CHECK(pat.cells[0][6].empty());
    gui.control({Kind::Release, Key::Step7}, 50);
    REQUIRE_FALSE(pat.cells[0][6].empty());
    lock(Key::Step7, Key::Knob2, 55);
    CHECK_FALSE(pat.cells[0][6].empty());
    gui.control({Kind::Press, Key::Step7}, 65);
    gui.control({Kind::Release, Key::Step7}, 70);
    CHECK(pat.cells[0][6].empty());
    REQUIRE(shell.open("track.motion"));
    gui.frame(screen, 100);
    auto* ui = shell.viewAs<Editor>("plugin.clips");
    REQUIRE(ui);
    CHECK(ui->count() == 2);
    CHECK(ui->row(0).available);
    CHECK(ui->row(0).name == "Cutoff");
    CHECK(shell.viewAs<gui::screens::MotionView>("motion")->pluginLanes == 2);
    // Step 7, row 1. A tap only selects, CLEAR STEP acts on that selection.
    const auto beforeTap = pat.pluginClips;
    gui.touch({hal::TouchEvent::Kind::Down, 389, 181}, 110);
    gui.touch({hal::TouchEvent::Kind::Up, 389, 181}, 120);
    gui.frame(screen, 140);
    CHECK(pat.pluginClips == beforeTap);
    gui.touch({hal::TouchEvent::Kind::Down, 588, 375}, 150);
    gui.touch({hal::TouchEvent::Kind::Up, 588, 375}, 160);
    REQUIRE(ui->row(0).count == 1);
    CHECK(ui->row(0).points[6].value < 0);
    REQUIRE(rig.bus->undo());
    CHECK(pat.pluginClips == beforeTap);
    gui.frame(screen, 180);
    // A tap on the bin opens a confirmation with Cancel selected.
    gui.touch({hal::TouchEvent::Kind::Down, 763, 181}, 190);
    gui.touch({hal::TouchEvent::Kind::Up, 763, 181}, 200);
    gui.frame(screen, 220);
    REQUIRE(shell.popupOpen());
    gui.control({Kind::Press, Key::SelectorPush}, 230);
    gui.control({Kind::Release, Key::SelectorPush}, 240);
    gui.frame(screen, 260);
    CHECK_FALSE(shell.popupOpen());
    CHECK(pat.pluginClips == beforeTap);
    ui->edit(0, 6, Editor::End);
    CHECK(ui->row(0).points[6].latch);
    for (int s = 8; s <= 10; ++s)
        ui->edit(0, s, Editor::Draw, 700, 33);
    CHECK(ui->row(0).count == 5);
    REQUIRE(rig.bus->undo());
    CHECK(ui->row(0).count == 2);
    ui->edit(0, 6, Editor::Toggle);
    CHECK_FALSE(ui->row(0).enabled);
    ui->edit(0, 6, Editor::Clear);
    ui->edit(0, 11, Editor::Clear);
    CHECK(ui->count() == 1);
    REQUIRE(rig.bus->undo());
    CHECK(ui->count() == 2);
    CHECK_FALSE(ui->row(0).enabled);
    CHECK(ui->row(0).points[11].value > 0);

    // A recorded mixer move is the third clip. FOCUS and the next-clip arrow keep the step and target distinct.
    const auto& track = rig.bus->project().scenes[0].tracks[0];
    if (! track.motionRec)
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetParam>(params::ParamId::TrackMotionRec,
            base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0)));
    REQUIRE(rig.bus->execute(domain::scenes::recordMotionPoint(rig.bus->project(), 0, 0, 0, "track.pan", 0, 5)));
    const auto originalClips = pat.pluginClips;
    gui.frame(screen, 300);
    const auto tap = [&](int x, int y, double ms) {
        gui.touch({hal::TouchEvent::Kind::Down, x, y}, ms);
        gui.touch({hal::TouchEvent::Kind::Up, x, y}, ms + 1);
        gui.frame(screen, ms + 10);
    };
    tap(203, 226, 320); // first step, second plug-in clip
    tap(425, 112, 340); // FOCUS
    tap(760, 112, 360); // next clip, the PAN recording
    gui.control({Kind::Turn, Key::Knob2, 1}, 380);
    gui.frame(screen, 400);
    REQUIRE(track.motion.size() == 1);
    REQUIRE(track.motion[0].points.size() == 1);
    CHECK(track.motion[0].points[0].value > 5);
    CHECK(pat.pluginClips == originalClips);
    tap(490, 112, 420); // UNDO
    REQUIRE(track.motion.size() == 1);
    REQUIRE(track.motion[0].points.size() == 1);
    CHECK(track.motion[0].points[0].value == 5);
    CHECK(pat.pluginClips == originalClips);
}

TEST_CASE("Touch-n-Turn: plug-in targets keep parameter identity across SHIFT pages", "[midi-map]")
{
    Rig rig;
    auto plugins = rig.host();
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    plugins->frame(0, 0, -1);
    app::SettingsValues settings;
    settings.attachProject(rig.bus);
    base::threads::ThreadMap threads;
    platform::shared::LoopbackMidiSystem system(1);
    app::MidiHost midi(system, rig.engine, threads, settings, rig.bus);
    midi.frame(0);
    REQUIRE(midi.ports().hasInput(0));
    app::AppContext ctx;
    ctx.settings = &settings;
    ctx.plugins = plugins.get();
    ctx.midi = &midi;
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    REQUIRE(shell.open("track.plugin"));
    platform::shared::MemorySurface screen({800, 480});
    gui.frame(screen, 1);
    using Kind = hal::ControlEvent::Kind;
    for (int i = 0; i < 3; ++i)
    {
        gui.control({Kind::Press, hal::Control::Shift}, 2 + 100 * i);
        gui.control({Kind::Release, hal::Control::Shift}, 52 + 100 * i);
    }
    auto& map = *shell.midiMap;
    REQUIRE(map.active());
    gui.touch({hal::TouchEvent::Kind::Down, 204, 450}, 300);
    gui.touch({hal::TouchEvent::Kind::Up, 204, 450}, 301);
    CHECK(map.mark("plugin.k2", 0).state == gui::MidiMap::Mark::Waiting);
    gui.control({Kind::Press, hal::Control::Shift}, 350);
    CHECK(map.mark("plugin.k2", 0).state == gui::MidiMap::Mark::Free);
    gui.control({Kind::Release, hal::Control::Shift}, 400);
    CHECK(map.mark("plugin.k2", 0).state == gui::MidiMap::Mark::Waiting);
    auto& inst = plugins->tracks().node(0, 0)->instance();
    const auto send = [&](std::uint8_t v, int start, auto received) {
        const std::uint8_t cc[] = {0xb0, 16, v};
        REQUIRE(midi.ports().port(0)->write(cc) == 3);
        for (int k = 0; k < 100 && ! received(); ++k)
        {
            base::os::sleepForNs(1'000'000);
            gui.frame(screen, start + k);
        }
        REQUIRE(received());
    };
    send(0, 420, [&] { return map.mark("plugin.k2", 0).state == gui::MidiMap::Mark::Linked; });
    CHECK(inst.value(sp16example::Cutoff) == 4000.0);
    map.finish();
    REQUIRE(rig.bus->project().midiLearn.size() == 1);
    CHECK(rig.bus->project().midiLearn.front().pluginId == kSynth);
    shell.home();
    shell.selectTrack(2);
    send(127, 530, [&] { return inst.value(sp16example::Cutoff) == 16000.0; });
}

TEST_CASE("GENERATE hands its notes to a plug-in that was playing its own pattern", "[app][plugin][generative]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    app::track::registerSequence(*page.router, *page.shared);
    const auto own = [&]
    { return static_cast<const gui::screens::GenerateControls*>(page.router->view("generate.controls"))->ownPattern; };
    const auto settle = [&] // the screen hears an edit once per frame, the plug-in in the next block
    {
        rig.bus->flush();
        rig.blocks();
    };
    const auto generate = [&](bool on)
    {
        rig.bus->execute(std::make_unique<edit::SetParam>(
            params::ParamId::SeqGenOn, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}), on ? 1.0 : 0.0,
            edit::Coalesce::No));
        settle();
    };
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth");
    host->frame(0, 0, -1);
    generate(true);
    CHECK(own().empty()); // it has no sequencer: there is nothing to hand over
    CHECK_FALSE(page.command("seq.gen.playNotes"));
    generate(false);

    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, "test.synth.sequencer", "Sequencer"));
    host->frame(16, 0, -1);
    REQUIRE(host->tracks().live(0, 0));
    auto& inst = host->tracks().node(0, 0)->instance();
    constexpr clap_id kMode = 7;
    REQUIRE(inst.value(kMode) == 0.0);
    CHECK(own() == "Synth (own sequencer)");
    generate(true);
    CHECK(inst.value(kMode) == 1.0);
    CHECK(own().empty());
    generate(false); // nothing else plays it: its own pattern comes back
    CHECK(inst.value(kMode) == 0.0);

    generate(true);
    REQUIRE(rig.bus->undo());
    settle();
    CHECK(inst.value(kMode) == 0.0);
    REQUIRE(rig.bus->redo());
    settle();
    CHECK(inst.value(kMode) == 1.0);

    // Put back by hand, as an older project has it: the key on the screen hands the notes over again.
    REQUIRE(inst.setValue(kMode, 0.0));
    rig.blocks();
    CHECK(own() == "Synth (own sequencer)");
    REQUIRE(page.command("seq.gen.playNotes"));
    CHECK(own().empty());
    CHECK_FALSE(page.command("seq.gen.playNotes"));
    CHECK_FALSE(page.command("seq.gen.playNotes", base::kTracks));

    // With steps on the track the plug-in keeps the notes, so what WRITE STEPS left behind is heard.
    REQUIRE(page.command("seq.toggleStep", 0, 4));
    generate(false);
    CHECK(inst.value(kMode) == 1.0);

    // UNDO past the steps gives it back all the same.
    REQUIRE(rig.bus->undo());
    settle();
    CHECK(inst.value(kMode) == 1.0);
    REQUIRE(rig.bus->undo()); // the step
    settle();
    CHECK(inst.value(kMode) == 1.0);
    REQUIRE(rig.bus->undo()); // GENERATE on
    settle();
    CHECK(inst.value(kMode) == 0.0);

    // Notes chosen by hand before GENERATE stay chosen.
    REQUIRE(inst.setValue(kMode, 1.0));
    rig.blocks();
    generate(true);
    generate(false);
    CHECK(inst.value(kMode) == 1.0);
}

TEST_CASE("plugin page: a plug-in opens BROWSE for a file, gets the one the player loads and is returned to",
          "[app][plugin][page][sample-menu]")
{
    using gui::screens::BrowseView;
    using Kind = hal::ControlEvent::Kind;
    // On the unit the library is a folder of the boot stick under another name: the plug-in keeps the stick's.
    const bool unit = GENERATE(false, true);
    CAPTURE(unit);
    Rig rig;
    const auto stick = rig.dir / "stick", onStick = stick / "data" / "driftos";
    const auto lib = unit ? rig.dir / "data" / "driftos" : rig.dir / "lib";
    if (unit)
    {
        fs::create_directories(onStick);
        fs::create_directory_symlink(stick / "data", rig.dir / "data"); // (a bind mount there)
    }
    fs::create_directories(lib / "Samples" / "Drums");
    const auto wav = [](const fs::path& file) { // 100 frames, mono, 16 bits, 44.1 kHz
        std::string bytes(
            "RIFF\xec\0\0\0WAVEfmt \x10\0\0\0\1\0\1\0\x44\xac\0\0\x88\x58\1\0\2\0\x10\0data\xc8\0\0\0", 44);
        bytes.resize(244);
        std::ofstream(file, std::ios::binary) << bytes;
    };
    for (const char* name : {"clap.wav", "kick.wav", "loop.mp3", "snare.wav"}) // (readable: only its type is wrong)
        wav(lib / "Samples" / "Drums" / name);
    std::ofstream(lib / "Samples" / "Drums" / "broken.wav") << "RIFF";
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; }, unit ? stick : fs::path {});
    CHECK(samples.pathOnStick("/elsewhere/a.wav") == "/elsewhere/a.wav");
    CHECK(samples.pathInLibrary(rig.dir / "library/a.wav") == rig.dir / "library/a.wav");
    CHECK(samples.pathInLibrary(samples.pathOnStick(lib / "Samples/a.wav")) == lib / "Samples/a.wav");
    auto plugins = rig.host();
    makePlugin(*rig.bus, rig.engine, "test.screen1", "Screen one");
    plugins->frame(0, 0, -1);
    app::AppContext ctx;
    ctx.plugins = plugins.get();
    ctx.samples = &samples;
    std::vector<fs::path> trashed;
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    gui.context().trashSample = [&](const fs::path& file, const std::function<void()>&) { // (in place of its own)
        trashed.push_back(file);
        return true;
    };
    auto& shell = gui.shell();
    platform::shared::MemorySurface screen({800, 480});
    double now = 10;
    const auto draw = [&](int frames = 3) { // the folders are read on the library's worker
        while (frames-- > 0)
        {
            samples.workers().drain();
            samples.frame();
            gui.frame(screen, now += 32);
        }
    };
    const auto key = [&](hal::Control control) {
        gui.control({Kind::Press, control}, now += 10);
        gui.control({Kind::Release, control}, now += 10);
        draw();
    };
    const auto browser = [&] { return shell.viewAs<BrowseView>("browse"); };
    const auto rowOf = [&](std::string_view name) {
        const auto rows = browser()->rows;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    const auto at = [&](std::string_view id) { return shell.current().id == id; };
    auto& fx = *static_cast<Screen1Introspect*>(
        const_cast<void*>(plugins->tracks().node(0, 0)->instance().extension(SCREEN1_EXT_INTROSPECT)));
    fx.reset();
    const auto drums = (unit ? onStick : lib) / "Samples" / "Drums"; // as the plug-in names it
    const auto kick = (drums / "kick.wav").string(), snare = (drums / "snare.wav").string();

    REQUIRE(shell.open("track.menu"));
    CHECK_FALSE(fx.askMenu(2, "KICK", kick.c_str(), "wav")); // its page is not open
    REQUIRE(shell.open("track.plugin"));
    draw();
    const auto before = rig.bus->project();
    REQUIRE(fx.askMenu(2, "Kick", kick.c_str(), "wav"));
    CHECK(at("track.plugin")); // never inside the plug-in's call
    draw();
    REQUIRE(at("plugin.browse"));

    // The tree is open down to the drum's file, which is marked; files the plug-in cannot read are greyed out.
    const auto* v = browser();
    CHECK(v->title == "LOAD TO KICK");
    REQUIRE(rowOf("kick.wav") >= 0);
    CHECK(v->focusRow == rowOf("kick.wav"));
    CHECK(v->rows[static_cast<std::size_t>(rowOf("kick.wav"))].assigned);
    CHECK_FALSE(v->assignedEmpty);
    REQUIRE(rowOf("loop.mp3") >= 0);
    CHECK(v->rows[static_cast<std::size_t>(rowOf("loop.mp3"))].disabled);
    CHECK_FALSE(v->info[static_cast<std::size_t>(rowOf("loop.mp3"))].loadable);
    CHECK(v->info[static_cast<std::size_t>(rowOf("loop.mp3"))].otherType);
    CHECK_FALSE(shell.command({"browse.loadPick", rowOf("loop.mp3"), 0, 0}));
    REQUIRE(rowOf("broken.wav") >= 0); // the right type, but nothing to read
    CHECK_FALSE(v->info[static_cast<std::size_t>(rowOf("broken.wav"))].loadable);
    CHECK_FALSE(v->info[static_cast<std::size_t>(rowOf("broken.wav"))].otherType);
    CHECK(fx.menuLoads == 0);

    // A push hands the file over. The menu stays for the next try and the track itself is untouched.
    gui.control({Kind::Turn, hal::Control::Selector, 1}, now += 10);
    draw();
    REQUIRE(rowOf("snare.wav") > rowOf("loop.mp3"));
    gui.control({Kind::Turn, hal::Control::Selector, 1}, now += 10);
    draw();
    key(hal::Control::SelectorPush);
    CHECK(fx.menuLoads == 1);
    CHECK(fx.menuTarget == 2u);
    CHECK(std::string(fx.menuPath) == snare);
    CHECK(at("plugin.browse"));
    CHECK(browser()->rows[static_cast<std::size_t>(rowOf("snare.wav"))].assigned);
    CHECK_FALSE(browser()->rows[static_cast<std::size_t>(rowOf("kick.wav"))].assigned);
    CHECK(rig.slot().id == "test.screen1");
    CHECK(rig.bus->project().scenes[0].tracks[0].playback.sample.empty());
    CHECK(rig.bus->project() == before);
    CHECK_FALSE(shell.command({"browse.trash", rowOf("snare.wav"), 0, 0})); // the plug-in plays it
    CHECK(trashed.empty());
    CHECK(shell.command({"browse.trash", rowOf("kick.wav"), 0, 0}));
    CHECK(trashed == std::vector<fs::path> {lib / "Samples/Drums/kick.wav"});

    // A refusal says why and changes nothing.
    fx.menuRefuses = true;
    REQUIRE(shell.command({"browse.loadPick", rowOf("clap.wav"), 0, 0}));
    draw();
    CHECK(shell.popupOpen());
    CHECK(browser()->rows[static_cast<std::size_t>(rowOf("snare.wav"))].assigned);
    shell.back();
    draw();
    REQUIRE_FALSE(shell.popupOpen());

    // The BACK button returns to the plug-in, and its own BACK does not come here again.
    CHECK(fx.menuCloses == 0);
    shell.backFromButton();
    draw();
    CHECK(at("track.plugin"));
    CHECK(fx.menuCloses == 1);
    shell.back();
    draw();
    CHECK(at("track.menu"));

    // HOME ends the choice too; BACK from HOME is the plug-in's page.
    REQUIRE(shell.open("track.plugin"));
    draw();
    REQUIRE(fx.askMenu(5, nullptr, nullptr, nullptr));
    draw();
    REQUIRE(at("plugin.browse"));
    CHECK(browser()->assignedEmpty);
    CHECK_FALSE(browser()->rows[static_cast<std::size_t>(rowOf("loop.mp3"))].disabled); // it reads every type
    shell.selectTrack(3); // a pad plays, the file still goes to track 1's plug-in
    CHECK(shell.state().selectedTrack == 1);
    shell.home();
    draw();
    CHECK(fx.menuCloses == 2);
    CHECK(fx.menuTarget == 5u);
    shell.back();
    draw();
    CHECK(at("track.plugin"));

    // BROWSE was left on a text search: the plug-in's menu still opens at its own file.
    REQUIRE(shell.open("track.browse"));
    draw();
    REQUIRE(shell.command({"browse.search.clap"}));
    draw();
    REQUIRE(browser()->title == "SEARCH: \"clap\"");
    REQUIRE(shell.open("track.plugin"));
    draw();
    REQUIRE(fx.askMenu(2, "Kick", kick.c_str(), "wav"));
    draw();
    REQUIRE(at("plugin.browse"));
    CHECK(browser()->title == "LOAD TO KICK");
    REQUIRE(rowOf("kick.wav") >= 0);
    CHECK(browser()->focusRow == rowOf("kick.wav"));
    shell.backFromButton();
    draw();
    REQUIRE(at("track.plugin"));
    CHECK(fx.menuCloses == 3);

    // The plug-in goes while the menu is open: the menu goes with it.
    REQUIRE(fx.askMenu(6, "SNARE", nullptr, "wav"));
    draw();
    REQUIRE(at("plugin.browse"));
    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, {}, {}));
    plugins->frame(now, 0, -1);
    draw();
    CHECK(at("track.plugin"));
    CHECK(fx.menuCloses == 4);

    // The track's own BROWSE is what it was.
    REQUIRE(shell.open("track.browse"));
    draw();
    CHECK(browser()->title.empty());
    CHECK_FALSE(shell.command({"browse.loadPick", rowOf("kick.wav"), 0, 0}));
    CHECK(fx.menuLoads == 2);

    // The player opens another page and the plug-in goes before the next frame is drawn: that page stays.
    makePlugin(*rig.bus, rig.engine, "test.screen1", "Screen one");
    plugins->frame(now, 0, -1);
    REQUIRE(shell.open("track.plugin"));
    draw();
    auto& again = *static_cast<Screen1Introspect*>(
        const_cast<void*>(plugins->tracks().node(0, 0)->instance().extension(SCREEN1_EXT_INTROSPECT)));
    // An instrument picker opens at its bank, loads a mapping and restores audio browsing.
    if (GENERATE(false, true))
    {
        std::ofstream(lib / "Samples" / "Drums" / "Kit.SF2") << "bank";
        std::ofstream(lib / "Samples" / "Drums" / "Kit.sfz") << "<region> sample=kick.wav";
        const auto bank = (drums / "Kit.SF2").string();
        again.reset(); // clear the refusal used by the earlier audio picker
        REQUIRE(again.askMenu(3, "Keys", bank.c_str(), "sf2;SFZ"));
        draw();
        REQUIRE(at("plugin.browse"));
        REQUIRE(rowOf("Kit.SF2") >= 0);
        REQUIRE(rowOf("Kit.sfz") >= 0);
        CHECK(rowOf("kick.wav") == -1);
        CHECK(browser()->focusRow == rowOf("Kit.SF2"));
        CHECK(browser()->instrumentsOnly);
        const int mapping = rowOf("Kit.sfz");
        CHECK(browser()->info[static_cast<std::size_t>(mapping)].instrument);
        CHECK_FALSE(shell.command({"browse.load", 0, mapping, 0}));
        CHECK_FALSE(shell.command({"browse.chop", mapping, 0, 0}));
        REQUIRE(shell.command({"browse.loadPick", mapping, 0, 0}));
        CHECK(std::string(again.menuPath) == (drums / "Kit.sfz").string());
        CHECK(browser()->rows[static_cast<std::size_t>(mapping)].assigned);
        shell.backFromButton();
        draw();
        REQUIRE(at("track.plugin"));
        REQUIRE(shell.open("track.browse"));
        draw();
        CHECK_FALSE(browser()->instrumentsOnly);
        CHECK(rowOf("Kit.sfz") == -1);
        CHECK(rowOf("Kit.SF2") == -1);
        CHECK(rowOf("kick.wav") >= 0);
        return;
    }
    REQUIRE(again.askMenu(1, nullptr, nullptr, nullptr));
    draw();
    REQUIRE(at("plugin.browse"));
    REQUIRE(shell.open("sampling.edit"));
    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, {}, {}));
    plugins->frame(now, 0, -1);
    CHECK_FALSE(shell.command({"plugin.reset", 0, 0, 0})); // the page's part notices, and the choice ends
    draw();
    CHECK(at("sampling.edit"));
}

namespace
{
// The host's steps as the plug-in calls them.
struct HostSteps
{
    const clap_host_t* host = nullptr;
    const sixteen_host_steps_t* ext = nullptr;
    explicit HostSteps(const Screen1Introspect& fx)
    {
        const void* h = nullptr;
        ext = static_cast<const sixteen_host_steps_t*>(fx.hostSteps(&h));
        host = static_cast<const clap_host_t*>(h);
        REQUIRE(ext != nullptr);
        REQUIRE(ext->struct_size == sizeof(*ext));
        REQUIRE(ext->version == SIXTEEN_STEPS_VERSION);
    }
    std::optional<sixteen_steps_info_t> info() const
    {
        sixteen_steps_info_t i {};
        i.struct_size = sizeof(i);
        return ext->info(host, &i) ? std::optional {i} : std::nullopt;
    }
    std::optional<sixteen_step_t> read(std::uint32_t step) const
    {
        sixteen_step_t s {};
        return ext->read(host, step, &s) ? std::optional {s} : std::nullopt;
    }
    bool write(std::uint32_t first, std::vector<sixteen_step_t> values, std::uint32_t edit = 0) const
    {
        return ext->write(host, first, static_cast<std::uint32_t>(values.size()), values.data(), edit);
    }
};
sixteen_step_t stepOf(std::initializer_list<sixteen_step_note_t> notes, float chance = 1.0f, std::uint32_t repeats = 1)
{
    sixteen_step_t s {};
    s.chance = chance;
    s.repeats = repeats;
    for (const auto& n : notes)
        s.notes[s.count++] = n;
    return s;
}
} // namespace

TEST_CASE("plugin page: a plug-in's own page reads and writes the steps that play it", "[app][plugin][page][steps]")
{
    using Slot = model::LockSlot;
    using Catch::Matchers::WithinAbs;
    Rig rig;
    auto plugins = rig.host();
    makePlugin(*rig.bus, rig.engine, "test.screen1", "Screen one");
    plugins->frame(0, 0, -1);
    app::AppContext ctx;
    ctx.plugins = plugins.get();
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    platform::shared::MemorySurface screen({800, 480});
    double now = 10;
    const auto draw = [&] { gui.frame(screen, now += 32); };
    auto& fx = *static_cast<Screen1Introspect*>(
        const_cast<void*>(plugins->tracks().node(0, 0)->instance().extension(SCREEN1_EXT_INTROSPECT)));
    fx.reset();
    const HostSteps steps(fx);
    const domain::TrackPattern at {0, 0, 0};
    const auto pattern = [&]() -> const model::Pattern& { return rig.bus->project().scenes[0].patterns[0]; };
    const auto& track = rig.bus->project().scenes[0].tracks[0];
    const auto setTrack = [&](params::ParamId id, double value) {
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetParam>(
            id, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), value, edit::Coalesce::No)));
    };
    const auto lockStep = [&](int step, Slot slot, double value) {
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetStepLock>(
            edit::StepAt {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, step}, slot,
            edit::SetStepLock::Lock {value}, edit::Coalesce::No)));
    };
    draw();
    auto& recorder = gui.surface().recorder();
    REQUIRE(recorder.keepsNote); // also while its page is closed
    CHECK(recorder.keepsNote(0, 0, 24, 60));
    CHECK_FALSE(recorder.keepsNote(0, 0, 62, 60));
    CHECK_FALSE(recorder.keepsNote(0, 1, 24, 60)); // no plug-in there
    CHECK_FALSE(recorder.keepsNote(0, 0, 60, 24));
    CHECK(gui.surface().performer().keepsNote(0, 0, 24, 60));
    CHECK_FALSE(steps.info()); // its page is closed
    CHECK_FALSE(steps.read(0));
    CHECK_FALSE(steps.write(0, {stepOf({{60, 1, 0, 0.25f}})}));
    CHECK(fx.stepChanges == 0);

    REQUIRE(shell.open("track.plugin"));
    draw();
    draw();
    CHECK(fx.stepChanges == 1); // it opened
    auto info = steps.info();
    REQUIRE(info);
    CHECK(info->length == static_cast<std::uint32_t>(pattern().length));
    CHECK(info->first == 0);
    CHECK(info->loop_first == 0);
    CHECK(info->loop_length == info->length);
    CHECK(info->playing == -1);
    CHECK(info->beats == 0.25);
    REQUIRE(steps.read(0));
    CHECK(steps.read(0)->count == 0);
    CHECK_FALSE(steps.read(info->length));

    SECTION("the open instrument focuses the step lamps on its selected drum")
    {
        using Mode = surface::LampMode;
        auto& router = gui.surface().router();
        auto lamps = [&](int play = -1) {
            surface::LampFrame frame;
            surface::LampFeed feed;
            feed.playing = play >= 0;
            feed.playStep = play;
            router.lamps(frame, feed, now);
            return frame;
        };
        const auto colour = [&](int index) { return surface::ledColour(index, router.options().padPalette).rgb; };
        const auto hit = [](int key) { return stepOf({{key, 1, 0, 0.25f}}); };
        REQUIRE(steps.write(0, {hit(36), hit(37), stepOf({{36, 1, 0, 0.25f}, {37, 0.5f, 0, 0.25f}}),
                                hit(52), hit(35), hit(36)}));
        lockStep(4, Slot::Pitch, 1);
        lockStep(5, Slot::Velocity, 0);
        const auto all = lamps();
        const auto before = pattern();
        fx.focusKey = 36;
        fx.focusColour = 2;
        auto one = lamps();
        CHECK(one[hal::step(1)].rgb == colour(2));
        CHECK(one[hal::step(1)].mode == Mode::On);
        CHECK(one[hal::step(2)].mode == Mode::Off);
        CHECK(one[hal::step(3)].rgb == colour(2));
        CHECK(one[hal::step(4)].rgb == colour(2)); // alias
        fx.aliasOffset = 0; // same pad and colour, different key map
        CHECK(lamps()[hal::step(4)].mode == Mode::Off);
        fx.aliasOffset = 16;
        CHECK(lamps()[hal::step(4)].rgb == colour(2));
        REQUIRE(steps.write(3, {hit(37)}));
        CHECK(lamps()[hal::step(4)].mode == Mode::Off);
        REQUIRE(rig.bus->undo());
        CHECK(lamps()[hal::step(4)].rgb == colour(2));
        REQUIRE(rig.bus->redo());
        CHECK(lamps()[hal::step(4)].mode == Mode::Off);
        REQUIRE(rig.bus->undo());
        CHECK(one[hal::step(5)].rgb == colour(2)); // PITCH
        CHECK(one[hal::step(6)].mode == Mode::Off); // silenced
        CHECK(lamps(1)[hal::step(2)].mode == Mode::On);
        CHECK(lamps(1)[hal::step(2)].rgb == surface::lampcolour::white);
        fx.focusKey = 37;
        fx.focusColour = 9;
        auto two = lamps();
        CHECK(two[hal::step(1)].mode == Mode::Off);
        CHECK(two[hal::step(2)].rgb == colour(9));
        CHECK(two[hal::step(3)].rgb == colour(9)); // the second note on a shared step
        CHECK(pattern() == before);
        fx.focusColour = 16;
        CHECK(lamps()[hal::step(1)] == all[hal::step(1)]);
        fx.focusColour = 9;
        fx.focusKey = 128;
        CHECK(lamps()[hal::step(1)] == all[hal::step(1)]);
        fx.focusKey = 37;
        setTrack(params::ParamId::SeqTranspose, 1);
        CHECK(lamps()[hal::step(1)].rgb == colour(9));
        CHECK(lamps()[hal::step(2)].mode == Mode::Off);
        setTrack(params::ParamId::SeqTranspose, 0);
        shell.home();
        draw();
        for (int key = 1; key <= base::kStepsPerBar; ++key)
            CHECK(lamps()[hal::step(key)] == all[hal::step(key)]);
        REQUIRE(shell.open("track.plugin"));
        draw();
        CHECK(lamps()[hal::step(1)].mode == Mode::Off);
        CHECK(lamps()[hal::step(2)].rgb == colour(9));
        REQUIRE(gui.surface().performer().setPatternLength(0, 0, 32));
        draw();
        REQUIRE(steps.write(16, {hit(37), hit(36)}));
        shell.state().bars.select(1);
        CHECK(lamps()[hal::step(1)].rgb == colour(9));
        CHECK(lamps()[hal::step(2)].mode == Mode::Off);
        shell.selectTrack(2); // a non-instrument pad plays without taking over the page
        REQUIRE(shell.state().selectedTrack == 1);
        CHECK(lamps()[hal::step(1)].rgb == colour(9));
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}),
            static_cast<double>(model::TrackType::Plugin))));
        draw();
        shell.selectTrack(2);
        REQUIRE(shell.state().selectedTrack == 2);
        CHECK(lamps()[hal::step(1)].mode == Mode::Off);
        CHECK_FALSE(steps.info()); // even before the next frame the previous instance has lost its steps
    }
    SECTION("a focused hit on an empty step starts fresh without reviving old locks")
    {
        auto old = pattern();
        old.cells[0][6] = {model::Trig::Off, 3, -35, 4};
        old.setLock({6, 0, Slot::Pitch, 1});
        old.setLock({6, 0, Slot::Probability, 0});
        old.setLock({6, 0, Slot::Offset, -24});
        old.setLock({7, 0, Slot::Pan, -8});
        old.cells[0][7].trig = model::Trig::Param;
        REQUIRE(rig.bus->execute(edit::makeExchange("PATTERN", edit::patternSlot(base::SceneIndex {0}, base::PatternIndex {0}),
                                                    std::make_unique<model::Pattern>(old))));
        fx.focusKey = 36;
        const auto tap = [&](int n) {
            gui.control({hal::ControlEvent::Kind::Press, hal::step(n)}, now += 10);
            gui.control({hal::ControlEvent::Kind::Release, hal::step(n)}, now += 10);
        };
        tap(7);
        const auto hit = steps.read(6);
        REQUIRE(hit);
        REQUIRE(hit->count == 1);
        CHECK(hit->notes[0].key == 36);
        CHECK(hit->notes[0].start == 0);
        CHECK(hit->chance == 1);
        CHECK(hit->repeats == 1);
        CHECK_FALSE(pattern().lock(6, 0, Slot::Pitch));
        CHECK_FALSE(pattern().lock(6, 0, Slot::Probability));
        REQUIRE(rig.bus->undo());
        CHECK(pattern() == old);
        tap(8);
        REQUIRE(steps.read(7)->count == 1);
        REQUIRE(pattern().lock(7, 0, Slot::Pan));
        CHECK(pattern().lock(7, 0, Slot::Pan)->value == -8);
    }
    SECTION("a tap toggles only the selected part and a hold cannot clear a different part")
    {
        using Kind = hal::ControlEvent::Kind;
        const auto down = [&](int n) { gui.control({Kind::Press, hal::step(n)}, now += 10); };
        const auto up = [&](int n) { gui.control({Kind::Release, hal::step(n)}, now += 10); };
        const auto tap = [&](int n) { down(n); up(n); };
        fx.focusKey = 36;
        fx.focusColour = 2;
        tap(1);
        REQUIRE(steps.read(0)->count == 1);
        CHECK(steps.read(0)->notes[0].key == 36);
        tap(1);
        CHECK(steps.read(0)->count == 0);
        REQUIRE(steps.write(1, {stepOf({{37, 1, 0.125f, 0.5f}}, 0.5f, 3)}));
        const auto before = pattern();
        tap(2);
        auto shared = *steps.read(1);
        REQUIRE(shared.count == 2);
        CHECK(shared.notes[0].key == 37);
        CHECK(shared.notes[0].start == 0.125f);
        CHECK(shared.notes[0].length == 0.5f);
        CHECK(shared.notes[1].key == 36);
        CHECK(shared.chance == 0.5f);
        CHECK(shared.repeats == 3);
        REQUIRE(rig.bus->undo());
        CHECK(pattern() == before);
        REQUIRE(rig.bus->redo());
        tap(2);
        REQUIRE(steps.read(1)->count == 1);
        CHECK(steps.read(1)->notes[0].key == 37);
        CHECK(steps.read(1)->notes[0].start == 0.125f);
        REQUIRE(steps.write(2, {stepOf({{36, 1, 0, 0.25f}, {37, 1, 0, 0.25f}, {52, 1, 0, 0.25f}})}));
        tap(3);
        REQUIRE(steps.read(2)->count == 1); // both aliases gone, the snare stays
        CHECK(steps.read(2)->notes[0].key == 37);
        setTrack(params::ParamId::SeqTranspose, 1);
        lockStep(2, Slot::Pitch, -2);
        fx.focusKey = 38;
        tap(3);
        REQUIRE(steps.read(2)->count == 2);
        CHECK(steps.read(2)->notes[1].key == 37); // before track transpose
        REQUIRE(pattern().lock(2, 0, Slot::Pitch));
        CHECK(pattern().lock(2, 0, Slot::Pitch)->value == -2);
        setTrack(params::ParamId::SeqTranspose, 0);
        fx.focusKey = 36;
        REQUIRE(steps.write(3, {stepOf({{40, 1, 0, 1}, {41, 1, 0, 1}, {42, 1, 0, 1}, {43, 1, 0, 1},
                                       {44, 1, 0, 1}, {45, 1, 0, 1}, {46, 1, 0, 1}, {47, 1, 0, 1}})}));
        lockStep(1, Slot::Velocity, 0);
        const auto kept = pattern();
        tap(2); // muted
        tap(4); // full
        down(1);
        fx.aliasOffset = 0;
        up(1); // the old key map cannot write to the new one
        down(3);
        fx.focusKey = 37;
        up(3);
        down(1);
        shell.home();
        draw();
        up(1);
        CHECK(pattern() == kept);
    }
    SECTION("what the player puts on the steps reaches the plug-in")
    {
        const auto serial = info->serial;
        REQUIRE(domain::addStepNote(*rig.bus, at, 4, 48, model::Trig::Full));
        REQUIRE(domain::addStepNote(*rig.bus, at, 4, 60, model::Trig::Full));
        REQUIRE(domain::setNoteVelocity(*rig.bus, at, 4, 1, 50));
        CHECK(steps.info()->serial != serial);
        draw();
        CHECK(fx.stepChanges == 2);
        draw();
        CHECK(fx.stepChanges == 2);
        auto step = steps.read(4);
        REQUIRE(step);
        REQUIRE(step->count == 2);
        CHECK(step->notes[0].key == 48);
        CHECK(step->notes[1].key == 60);
        CHECK_THAT(step->notes[0].velocity, WithinAbs(100 / 127.0, 1e-6));
        CHECK_THAT(step->notes[1].velocity, WithinAbs(50 / 127.0, 1e-6));
        CHECK_THAT(step->notes[0].length, WithinAbs(track.midi.length / 4, 1e-6));
        CHECK(step->notes[0].start == 0);
        CHECK(step->chance == 1);
        CHECK(step->repeats == 1);
        setTrack(params::ParamId::SeqProbability, 70); // the track's own value plays on every step without one
        CHECK_THAT(steps.read(4)->chance, WithinAbs(0.7, 1e-6));
        lockStep(4, Slot::Pitch, -5);
        CHECK(steps.read(4)->notes[0].key == 43);
        lockStep(4, Slot::Velocity, 0); // silenced
        CHECK(steps.read(4)->count == 0);
        draw();
        CHECK(fx.stepChanges == 3);
    }
    SECTION("what the plug-in writes are the track's steps, one step to undo")
    {
        const auto before = pattern();
        const auto wanted = stepOf({{48, 0.5f, 0.05f, 0.5f}, {31, 1.0f, -0.05f, 0.125f}}, 0.5f, 3);
        REQUIRE(steps.write(6, {wanted}));
        const auto& cell = pattern().cells[0][6];
        CHECK(cell.trig == model::Trig::Full);
        const auto chord = domain::chordOf(pattern(), track, 0, 6, 0);
        REQUIRE(chord.count == 2);
        REQUIRE(chord.find(48) != nullptr);
        CHECK_THAT(chord.find(48)->velocity, WithinAbs(63.5, 0.01));
        CHECK_THAT(chord.find(48)->length, WithinAbs(2, 1e-6));
        CHECK_THAT(chord.find(48)->at, WithinAbs(0.2, 0.005));
        CHECK_THAT(chord.find(31)->at, WithinAbs(-0.2, 0.005));
        CHECK(pattern().lock(6, 0, Slot::Probability)->value == 50);
        CHECK(pattern().lock(6, 0, Slot::RetriggerCount)->value == 3);
        CHECK(pattern().lock(6, 0, Slot::RetriggerSpeed)->value == 3); // thirds of the step
        const auto read = steps.read(6);
        REQUIRE(read->count == 2);
        CHECK(read->repeats == 3);
        CHECK(read->chance == 0.5f);
        const auto mine = pattern();
        REQUIRE(steps.write(6, {*read}));
        CHECK(pattern() == mine); // the same again changes nothing and leaves nothing to undo
        draw();
        CHECK(fx.stepChanges == 2);
        REQUIRE(rig.bus->undo());
        CHECK(pattern() == before);
        CHECK_FALSE(steps.read(6)->count);
    }
    SECTION("the rest of a step stays, and a step without notes is cleared")
    {
        REQUIRE(domain::addStepNote(*rig.bus, at, 2, 60, model::Trig::Full));
        lockStep(2, Slot::Pan, 20);
        lockStep(2, Slot::Pitch, 12);
        auto step = *steps.read(2);
        REQUIRE(step.count == 1);
        CHECK(step.notes[0].key == 72);
        step.notes[0].velocity = 0.25f;
        REQUIRE(steps.write(2, {step}));
        CHECK(pattern().lock(2, 0, Slot::Pan)->value == 20);
        CHECK(pattern().lock(2, 0, Slot::Pitch) == nullptr); // the note holds it now
        CHECK(steps.read(2)->notes[0].key == 72);
        REQUIRE(steps.write(2, {stepOf({})}));
        CHECK(pattern().cells[0][2].empty());
        CHECK(pattern().lock(2, 0, Slot::Pan) == nullptr);
        // A PARAM step has no notes to clear, and keeps its locks when it gets some.
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetStepCell>(
            edit::StepAt {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 3},
            model::StepCell {.trig = model::Trig::Param}, edit::Coalesce::No)));
        lockStep(3, Slot::Pan, -8);
        REQUIRE(steps.write(3, {stepOf({})}));
        CHECK(pattern().cells[0][3].trig == model::Trig::Param);
        REQUIRE(steps.write(3, {stepOf({{40, 1, 0, 0.25f}})}));
        CHECK(pattern().cells[0][3].trig == model::Trig::Full);
        CHECK(pattern().lock(3, 0, Slot::Pan)->value == -8);
        REQUIRE(steps.write(0, {stepOf({{40, 1, -0.1f, 0.25f}})})); // nothing starts before the loop
        CHECK(steps.read(0)->notes[0].start == 0);
    }
    SECTION("all steps or none, and a drag is one step to undo")
    {
        const auto before = pattern();
        const auto good = stepOf({{40, 1, 0, 0.25f}});
        CHECK_FALSE(steps.write(4, {good, stepOf({{60, 1, 0, 0.25f}, {60, 1, 0, 0.25f}})}));
        CHECK_FALSE(steps.write(4, {good, stepOf({{128, 1, 0, 0.25f}})}));
        CHECK_FALSE(steps.write(4, {good, stepOf({{120, 1, 0, 0.25f}})})); // a step needs one note up to 119
        CHECK_FALSE(steps.write(4, {good, stepOf({{60, 0, 0, 0.25f}})}));
        CHECK_FALSE(steps.write(4, {good, stepOf({{60, std::numeric_limits<float>::quiet_NaN(), 0, 0.25f}})}));
        CHECK_FALSE(steps.write(info->length - 1, {good, good}));
        CHECK_FALSE(steps.write(0xffffffffu, {good}));
        CHECK_FALSE(steps.ext->write(steps.host, 0, 0, &good, 0));
        CHECK_FALSE(steps.ext->write(steps.host, 0, 1, nullptr, 0));
        CHECK(pattern() == before);
        for (const float velocity : {0.3f, 0.4f, 0.5f})
            REQUIRE(steps.write(5, {stepOf({{40, velocity, 0, 0.25f}})}, 9));
        REQUIRE(steps.write(5, {stepOf({{40, 0.6f, 0, 0.25f}})}, 10));
        REQUIRE(rig.bus->undo());
        CHECK_THAT(steps.read(5)->notes[0].velocity, WithinAbs(0.5, 0.005));
        REQUIRE(rig.bus->undo());
        CHECK(pattern() == before);
        REQUIRE(steps.write(5, {good}));
        REQUIRE(steps.write(7, {good}));
        REQUIRE(rig.bus->undo());
        CHECK(steps.read(5)->count == 1);
        CHECK(steps.read(7)->count == 0);
    }
    SECTION("a drag that pauses is still one step to undo, and its number ends with the page")
    {
        double ms = 0;
        rig.bus->setClock([&] { return ms; });
        const auto before = pattern();
        const auto put = [&](float velocity) { REQUIRE(steps.write(5, {stepOf({{40, velocity, 0, 0.25f}})}, 1)); };
        put(0.3f);
        ms += 60000;
        put(0.4f);
        REQUIRE(rig.bus->undo());
        CHECK(pattern() == before);
        REQUIRE(rig.bus->redo());
        put(0.5f); // after an undo it is another one
        REQUIRE(rig.bus->undo());
        CHECK_THAT(steps.read(5)->notes[0].velocity, WithinAbs(0.4, 0.005));
        put(0.6f);
        shell.home();
        draw();
        REQUIRE(shell.open("track.plugin"));
        draw();
        put(0.7f); // the plug-in counts from 1 again
        REQUIRE(rig.bus->undo());
        CHECK_THAT(steps.read(5)->notes[0].velocity, WithinAbs(0.6, 0.005));
        rig.bus->setClock({});
    }
    SECTION("a drag ends where the pattern under it changes")
    {
        const auto step = stepOf({{40, 1, 0, 0.25f}});
        REQUIRE(steps.write(5, {step}, 1));
        shell.state().pattern = 2; // counted from 1. A drawing would take the project's again.
        CHECK(steps.read(5)->count == 0);
        CHECK_FALSE(steps.write(5, {step}, 1));
        CHECK(rig.bus->project().scenes[0].patterns[1].cells[0][5].empty());
        REQUIRE(steps.write(5, {step}, 2)); // the next one goes to the pattern on screen
        CHECK_FALSE(rig.bus->project().scenes[0].patterns[1].cells[0][5].empty());
        REQUIRE(steps.write(6, {step}));
        REQUIRE(steps.write(7, {step}, 1));
        shell.state().pattern = 1;
        REQUIRE(steps.write(5, {step})); // each its own
    }
    SECTION("a step written back as it was read stays exactly as it is")
    {
        for (const int step : {1, 2, 3, 4})
            REQUIRE(domain::addStepNote(*rig.bus, at, step, 60, model::Trig::Full));
        REQUIRE(domain::addStepNote(*rig.bus, at, 3, 110, model::Trig::Full));
        lockStep(1, Slot::Pitch, 12);
        lockStep(2, Slot::Pitch, -24);
        lockStep(3, Slot::Pitch, 24); // 84, and one off the keys
        REQUIRE(rig.bus->execute(std::make_unique<edit::SetStepCell>(
            edit::StepAt {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 4},
            model::StepCell {.trig = model::Trig::Half}, edit::Coalesce::No)));
        lockStep(4, Slot::Velocity, 0);
        std::vector<sixteen_step_t> bar;
        for (std::uint32_t s = 0; s < 8; ++s)
            bar.push_back(*steps.read(s));
        CHECK(bar[2].notes[0].key == 36);
        REQUIRE(bar[3].count == 1); // the other one does not sound
        CHECK(bar[3].notes[0].key == 84);
        CHECK(bar[4].count == 1); // a HALF step sounds at VELOCITY 0, too
        const auto before = pattern();
        const auto undos = rig.bus->history().undoDepth();
        REQUIRE(steps.write(0, bar));
        CHECK(pattern() == before);
        CHECK(rig.bus->history().undoDepth() == undos);
        bar[6] = stepOf({{40, 1, 0, 0.25f}});
        REQUIRE(steps.write(0, bar));
        CHECK(steps.read(6)->count == 1);
        for (const int step : {1, 2, 3, 4})
            CHECK(pattern().lock(step, 0, step < 4 ? Slot::Pitch : Slot::Velocity) != nullptr);
        bar[4].notes[0].key = 62;
        REQUIRE(steps.write(4, {bar[4]}));
        CHECK(pattern().cells[0][4].trig == model::Trig::Half);
        CHECK(steps.read(4)->notes[0].key == 62);
    }
    SECTION("the bar the step keys show, the track's loop and rate")
    {
        auto longer = pattern();
        longer.length = 40;
        longer.loops.start[0] = 8;
        longer.loops.length[0] = 24;
        longer.loops.rate[0] = model::TrackRate::Eighth;
        REQUIRE(rig.bus->execute(edit::makeExchange("LENGTH", edit::patternSlot(base::SceneIndex {0}, base::PatternIndex {0}),
                                                    std::make_unique<model::Pattern>(std::move(longer)))));
        draw();
        const int heard = fx.stepChanges;
        shell.state().bars.select(2);
        draw();
        CHECK(fx.stepChanges == heard + 1);
        info = steps.info();
        CHECK(info->length == 40);
        CHECK(info->first == 32);
        CHECK(info->loop_first == 8);
        CHECK(info->loop_length == 24);
        CHECK(info->beats == 0.5);
        REQUIRE(steps.write(39, {stepOf({{40, 1, 0, 0.5f}})}));
        CHECK_FALSE(pattern().cells[0][39].empty());
    }
    shell.home();
    draw();
    CHECK_FALSE(steps.info());
    CHECK_FALSE(steps.write(0, {stepOf({{40, 1, 0, 0.25f}})}));
}

TEST_CASE("plugin page: the encoders turn the live plug-in's remote-controls page; SHIFT turns slots 7 and 8",
          "[app][plugin][page]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    const auto* v = page.view();
    REQUIRE(v != nullptr);
    CHECK(v->status == Status::None); // a SAMPLE track
    CHECK_FALSE(page.command("plugin.turn", 0, 1, 0));

    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    page.router->frame(0);
    v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->name == "Example Synth");
    CHECK(v->vendor == "freesp16 SDK");
    CHECK(v->pages == 1);
    CHECK(v->pageName == "Main");
    CHECK(v->slots[0].name == "Wave");
    CHECK(v->slots[0].stepped);
    CHECK(v->slots[1].name == "Cutoff");
    CHECK(v->slots[5].name == "Volume");
    CHECK(v->slots[6].name == "Width");
    CHECK(v->slots[7].name == "Octave");
    CHECK(v->slots[7].bipolar);
    CHECK(v->shiftSlots);
    CHECK(v->hasScreen);
    CHECK_FALSE(v->screenOpen);
    auto& inst = host->tracks().node(0, 0)->instance();

    // Encoder 2 = Cutoff: 1/100 of its range per detent, the text as the plug-in writes it.
    const auto changes = v->changes;
    const auto cutoffText = std::string(v->slots[1].value);
    REQUIRE(page.command("plugin.turn", 1, 5, 0));
    CHECK(inst.value(sp16example::Cutoff) == Catch::Approx(4000.0 + 5 * 159.0));
    v = page.view();
    CHECK(v->changes != changes);
    CHECK(v->slots[1].value != cutoffText);
    CHECK(v->slots[1].norm == Catch::Approx((4795.0 - 100.0) / 15900.0));
    // SHIFT: encoder 1 turns slot 7 (Width); encoder 4 has no slot of its own there, so it turns finely.
    REQUIRE(page.command("plugin.turn", 0, 1, 1));
    CHECK(inst.value(sp16example::Width) == Catch::Approx(0.51));
    CHECK(inst.value(sp16example::Wave) == 0.0);
    REQUIRE(page.command("plugin.turn", 3, 10, 1)); // Release (1–4000 ms): 10 fine detents of 3.999
    CHECK(inst.value(sp16example::Release) == Catch::Approx(200.0 + 39.99));
    REQUIRE(page.command("plugin.turn", 3, 10, 0)); // 10 coarse detents of 39.99
    CHECK(inst.value(sp16example::Release) == Catch::Approx(200.0 + 39.99 + 399.9));
    CHECK_FALSE(page.command("plugin.page", 1, 0, 0)); // one page only
    CHECK_FALSE(page.command("plugin.turn", 2, 0, 0)); // no detents

    // Another track, or the plug-in removed: the view lets go.
    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, {}, {}));
    host->frame(16, 0, -1);
    page.router->frame(16);
    CHECK(page.view()->status == Status::None);
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0));
}

TEST_CASE("plugin page: HOME follows distinct edits and pins each knob independently", "[app][plugin][page][home]")
{
    Rig rig;
    auto host = rig.host();
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    app::AppContext ctx;
    ctx.plugins = host.get();
    app::GuiHost gui(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    platform::shared::MemorySurface screen({800, 480});
    double now = 10;
    const auto draw = [&] { gui.frame(screen, now += 32); };
    using Kind = hal::ControlEvent::Kind;
    using Touch = hal::TouchEvent::Kind;
    const auto tap = [&](int x) {
        gui.touch({Touch::Down, x, 432}, ++now);
        gui.touch({Touch::Up, x, 432}, ++now);
        draw();
    };
    const auto& columns = shell.strip().model().columns;
    draw();
    CHECK(columns[4].spec == nullptr);
    CHECK(columns[5].spec == nullptr);
    REQUIRE(shell.open("track.plugin"));
    draw();
    REQUIRE(shell.command({"plugin.turn", 1, 5}));
    REQUIRE(shell.command({"plugin.turn", 1, 1}));
    shell.home();
    draw();
    REQUIRE(columns[4].spec);
    CHECK(columns[4].spec->label == "Cutoff");
    CHECK(columns[4].valueText == "4954 Hz");
    CHECK(columns[5].spec == nullptr);
    REQUIRE(shell.command({"plugin.turn", 0, 1, 1})); // SHIFT slot 7
    draw();
    REQUIRE(columns[5].spec);
    CHECK(columns[5].spec->label == "Width");
    gui.control({Kind::Turn, hal::Control::Knob5, 1}, ++now);
    CHECK(inst.value(sp16example::Cutoff) == Catch::Approx(5113.0));
    gui.touch({Touch::Down, 741, 432}, ++now); // Width is still displayed
    REQUIRE(shell.command({"plugin.turn", 2, 2})); // Width was least recently adjusted
    draw();
    gui.touch({Touch::Up, 741, 432}, ++now);
    CHECK(rig.slot().homePins[1].empty());
    CHECK(columns[4].spec->label == "Cutoff");
    CHECK(columns[5].spec->label == "Attack");
    tap(605);
    CHECK(columns[4].pinned);
    CHECK_FALSE(columns[4].locked);
    CHECK_FALSE(columns[5].pinned);
    REQUIRE(shell.command({"plugin.turn", 3, 2}));
    draw();
    CHECK(columns[4].spec->label == "Cutoff");
    CHECK(columns[5].spec->label == "Release");
    gui.touch({Touch::Down, 741, 450}, ++now);
    gui.touch({Touch::Move, 741, 434}, ++now);
    gui.touch({Touch::Up, 741, 434}, ++now);
    CHECK(inst.value(sp16example::Release) == Catch::Approx(200 + 4 * 39.99));
    CHECK(rig.slot().homePins[1].empty());
    gui.touch({Touch::Down, 741, 432}, ++now);
    gui.touch({Touch::Move, 605, 432}, ++now);
    gui.touch({Touch::Up, 741, 432}, ++now);
    CHECK(rig.slot().homePins[1].empty());
    tap(741);
    CHECK(columns[5].pinned);
    REQUIRE(shell.command({"plugin.turn", 0, 1}));
    draw();
    CHECK(columns[4].spec->label == "Cutoff");
    CHECK(columns[5].spec->label == "Release");
    gui.control({Kind::Press, hal::Control::Shift}, ++now);
    gui.control({Kind::Turn, hal::Control::Knob5, 1}, ++now);
    CHECK(inst.value(sp16example::Cutoff) == Catch::Approx(5128.9));
    tap(605); // SHIFT tap resets the value and keeps the pin
    gui.control({Kind::Release, hal::Control::Shift}, ++now);
    CHECK(inst.value(sp16example::Cutoff) == 4000.0);
    CHECK(columns[4].pinned);
    shell.selectTrack(2);
    draw();
    CHECK_FALSE(columns[4].pinned);
    shell.selectTrack(1);
    draw();
    CHECK(columns[4].pinned);
    tap(605);
    CHECK_FALSE(columns[4].pinned);
    CHECK(columns[5].pinned);
    REQUIRE(shell.command({"plugin.turn", 2, 1}));
    draw();
    CHECK(columns[4].spec->label == "Attack");
    CHECK(columns[5].spec->label == "Release");
    REQUIRE(rig.bus->undo());
    draw();
    CHECK(columns[4].pinned);
    CHECK(columns[4].spec->label == "Cutoff");
}

TEST_CASE("plugin page: the host's pages of six for a plug-in without remote controls; a missing plug-in says so",
          "[app][plugin][page]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, "no.such.plugin", "Gone");
    host->frame(0, 0, -1);
    const auto* v = page.view();
    REQUIRE(v->status == Status::Missing);
    CHECK(v->name == "Gone");
    CHECK(v->error == "NOT INSTALLED");

    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, kTestSynth, "Synth (CLAP notes)"));
    host->frame(16, 0, -1);
    page.router->frame(16);
    v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->pages == 1);
    CHECK(v->slots[0].name == "Gain"); // the one automatable, writable, visible parameter
    CHECK(v->slots[1].name.empty());
    CHECK_FALSE(v->shiftSlots);
    CHECK_FALSE(v->hasScreen);
    auto& fx = plugintest::introspect(host->tracks().node(0, 0)->instance());
    fx.reset();
    REQUIRE(page.command("plugin.turn", 0, 10, 0));
    REQUIRE(page.command("plugin.turn", 0, 10, 1)); // no SHIFT slots: fine
    CHECK(host->tracks().node(0, 0)->instance().value(1) == Catch::Approx(1.0 + 0.2 + 0.02));
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0)); // an empty slot
    rig.blocks();
    CHECK(fx.gestures == 1); // one gesture for the turns
    page.router->frame(16 + plugin::clap::RemoteControls::kGestureEndMs);
    rig.blocks();
    CHECK(fx.gestures == 2); // ended after the pause
    REQUIRE(page.command("plugin.screen", 1));
    CHECK_FALSE(page.view()->screenOpen); // no canvas to open
}

TEST_CASE("plugin page: the canvas opens with the page, renders on request with its dirty rectangles, takes input",
          "[app][plugin][page][screen]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    page.router->frame(0);
    REQUIRE(page.view()->status == Status::Live);
    CHECK_FALSE(page.command("plugin.touch", 0, 10, 10)); // closed: nothing to touch

    REQUIRE(page.command("plugin.screen", 1));
    const auto* v = page.view();
    REQUIRE(v->screenOpen);
    const auto opened = v->screen.serial;
    page.router->frame(100); // the first frame paints everything
    v = page.view();
    REQUIRE(v->screen.pixels != nullptr);
    CHECK(v->screen.width == SIXTEEN_SCREEN_DEFAULT_WIDTH);
    CHECK(v->screen.height == SIXTEEN_SCREEN_DEFAULT_HEIGHT);
    CHECK(v->screen.stride >= v->screen.width);
    CHECK(v->screen.serial == opened + 1);
    REQUIRE(v->screen.dirty.size() == 1);
    CHECK(v->screen.dirty[0].w == v->screen.width);
    CHECK(v->screen.pixels[0] == 0xff101418u);
    page.router->frame(200); // nothing asked for: the same picture
    CHECK(page.view()->screen.serial == opened + 1);

    // A parameter edit: the plug-in asks for a redraw from process(); one bar changes.
    REQUIRE(page.command("plugin.turn", 1, 100, 0));
    rig.blocks();
    page.router->frame(300);
    v = page.view();
    CHECK(v->screen.serial == opened + 2);
    REQUIRE(v->screen.dirty.size() == 1);
    CHECK(v->screen.dirty[0].x > 0);
    CHECK(v->screen.dirty[0].w < v->screen.width / 4);

    // The rotary and a touch reach the plug-in (they move its highlight: two bars change); a push it ignores.
    CHECK(page.command("plugin.selector", 1));
    page.router->frame(400);
    CHECK(page.view()->screen.dirty.size() == 2);
    CHECK(page.command("plugin.touch", 0, v->screen.width - 1, 10));
    CHECK_FALSE(page.command("plugin.push"));

    // The screen saver blanks the screen: nothing is drawn, so the plug-in is not asked to render until it wakes.
    app::PowerHost power(nullptr, nullptr, 500);
    page.ctx.power = &power;
    power.frame(500 + domain::PowerPolicy::kScreenSaverMs + 1000, nullptr);
    REQUIRE(power.dimmed());
    const auto shown = page.view()->screen.serial;
    REQUIRE(page.command("plugin.turn", 1, 50, 0));
    rig.blocks();
    page.router->frame(600);
    page.router->frame(700);
    CHECK(page.view()->screen.serial == shown);
    REQUIRE_FALSE(power.operation(800)); // the waking operation
    page.router->frame(900);
    CHECK(page.view()->screen.serial == shown + 1); // what it asked for meanwhile
    page.ctx.power = nullptr;

    // Leaving the page closes it; the next view starts over (a new serial run, drawn whole).
    REQUIRE(page.command("plugin.screen", 0));
    v = page.view();
    CHECK_FALSE(v->screenOpen);
    CHECK(v->screen.pixels == nullptr);
    CHECK_FALSE(page.command("plugin.selector", 1));
}

TEST_CASE("plugin page: the program closes with the page and its presets open", "[app][plugin][page][shutdown]")
{
    // Bootstrap's order. An open page closes its canvas through the plug-in host, so the GUI goes first.
    for (const bool presets : {false, true})
    {
        Rig rig;
        auto host = rig.host();
        makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
        host->frame(0, 0, -1);
        app::SettingsValues settings;
        settings.attachProject(rig.bus);
        app::AppContext ctx;
        ctx.settings = &settings;
        ctx.plugins = host.get();
        auto gui = std::make_unique<app::GuiHost>(*rig.bus, nullptr, APP_SOURCE_DIR "/resources/atlas",
                                                  fs::path {}, ctx);
        auto& shell = gui->shell();
        REQUIRE(shell.open("track.plugin"));
        platform::shared::MemorySurface screen({800, 480});
        gui->frame(screen, 1);
        const auto* v = static_cast<const PluginPageView*>(gui->router().view("plugin.page"));
        REQUIRE(v != nullptr);
        REQUIRE(v->status == Status::Live);
        REQUIRE(v->screenOpen);
        if (presets)
        {
            REQUIRE(shell.open("plugin.presets"));
            gui->frame(screen, 40);
            REQUIRE(shell.popupOpen());
        }
        gui.reset();
        host.reset();
    }
}

TEST_CASE("plugin page: a busy audio period slows painting without deferring encoder edits",
          "[app][plugin][page][screen]")
{
    using Screen = plugin::clap::PluginScreen;
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    page.router->frame(0);
    REQUIRE(page.view()->status == Status::Live);
    rig.audioLoad = 0.8f;
    REQUIRE(page.command("plugin.screen", 1));
    page.router->frame(1);
    REQUIRE(page.view()->screenOpen);
    const auto first = page.view()->screen.serial;
    const std::string before(page.view()->slots[1].value);
    REQUIRE(page.command("plugin.turn", 1, 100, 0));
    rig.blocks();
    page.router->frame(1 + Screen::kMinFrameMs);
    CHECK(page.view()->slots[1].value != before);
    CHECK(page.view()->screen.serial == first);
    page.router->frame(Screen::kLoadedFrameMs);
    CHECK(page.view()->screen.serial == first);
    page.router->frame(1 + Screen::kLoadedFrameMs);
    CHECK(page.view()->screen.serial == first + 1);

    REQUIRE(page.command("plugin.turn", 1, -100, 0));
    rig.blocks();
    rig.audioLoad = 0.79f;
    page.router->frame(1 + Screen::kLoadedFrameMs + Screen::kMinFrameMs);
    CHECK(page.view()->screen.serial == first + 2);
}

TEST_CASE("plugin page: an org.sixteen.screen/1 plug-in's knob bank names the encoders; its screen input switches it",
          "[app][plugin][page][screen]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, "test.screen1", "Screen one");
    host->frame(0, 0, -1);
    page.router->frame(0);
    const auto* v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->hasScreen);
    CHECK(v->pages == 1);
    CHECK(v->pageName == "FILTER"); // the bank's tab
    CHECK(v->slots[0].name == "Cutoff");
    CHECK(v->slots[3].name == "Mode");
    CHECK(v->slots[5].name == "Pan");
    CHECK_FALSE(v->shiftSlots);
    REQUIRE(page.command("plugin.screen", 1));
    page.router->frame(100);
    v = page.view();
    REQUIRE(v->screenOpen);
    CHECK(v->screen.width == 780);
    CHECK(v->screen.height == 285);
    REQUIRE(page.command("plugin.touch", 0, 587, 83));
    REQUIRE(page.view()->home[0].name == "Cutoff");
    CHECK(page.view()->home[1].name.empty()); // the read-only meter also changed
    // A turn of the plug-in's own selector steps its tab: the encoders follow at once, without waiting for a frame.
    REQUIRE(page.command("plugin.selector", 1));
    v = page.view();
    CHECK(v->pageName == "FX");
    CHECK(v->slots[0].name == "Delay");
    CHECK(v->slots[1].name.empty());
    REQUIRE(page.command("plugin.turn", 0, 10, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(16) == Catch::Approx(0.1 + 0.1));
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0)); // an empty knob
    REQUIRE(page.view()->home[1].name == "Delay");
    REQUIRE(page.command("plugin.home.turn", 0, 1));
    CHECK(page.view()->home[0].name == "Cutoff");
    CHECK(page.view()->home[0].norm == Catch::Approx(587.0 / 779 + 0.01));
    CHECK(page.view()->pageName == "FX");
}

TEST_CASE("plugin page: BYPASS is an undoable track value that reaches the live instrument and survives a save",
          "[app][plugin][bypass]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto* node = host->tracks().node(0, 0);
    REQUIRE(node != nullptr);
    CHECK_FALSE(node->bypassed());

    app::ModelParamSource values(*rig.bus);
    REQUIRE(values.spec("plugin.bypass") != nullptr);
    const auto scope = static_cast<std::uint16_t>(0); // scene 1, track 1
    values.set("plugin.bypass", scope, 1.0f);
    CHECK(rig.slot().bypass);
    host->frame(16, 0, -1);
    CHECK(host->tracks().node(0, 0) == node); // the same instance: not mounted again
    CHECK(node->bypassed());
    CHECK(host->tracks().ref(0, 0)->bypass);
    REQUIRE(rig.bus->undo());
    CHECK_FALSE(rig.slot().bypass);
    host->frame(32, 0, -1);
    CHECK_FALSE(node->bypassed());
    REQUIRE(rig.bus->redo());
    host->frame(48, 0, -1);
    CHECK(node->bypassed());

    // Saved and opened again: still bypassed, and a plug-in mounted from it starts bypassed.
    REQUIRE(doc.save().ok());
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[0].tracks[0].plugin.bypass);
    CHECK_FALSE(opened.value().project->scenes[0].tracks[1].plugin.bypass);
    host.reset();
    rig.blocks(4);
    rig.engine.bridge().collect();
    host = rig.host(); // a host that mounts the project afresh: bypassed from the start
    host->frame(64, 0, -1);
    REQUIRE(host->tracks().node(0, 0) != nullptr);
    CHECK(host->tracks().node(0, 0)->bypassed());
    host->detach(doc);
}

TEST_CASE("plugin page: a user SAVE writes the live plug-in states first; SAVE AS takes them along",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    const auto savedId = [&](const fs::path& bundle)
    {
        auto opened = services::store::openBundle(bundle);
        REQUIRE(opened);
        return opened.value().project->scenes[0].tracks[0].plugin.state;
    };

    // The first SAVE of a new project, right after a knob turn: the state goes into the new bundle with it.
    REQUIRE(inst.setValue(1, 0.5));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto first = savedId(doc.bundle());
    CHECK(first.rfind("sha256:", 0) == 0);
    CHECK(first == rig.slot().state);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((doc.bundle() / "plugins").string()).pathOf(first)));
    CHECK_FALSE(doc.bus().dirty()); // nothing left for later

    // SAVE again right after another turn (no autosave in between): the new state, not the old one.
    REQUIRE(inst.setValue(1, 0.25));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto second = savedId(doc.bundle());
    CHECK(second != first);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((doc.bundle() / "plugins").string()).pathOf(second)));

    // SAVE AS: the state the project names is in the new bundle too; the old file keeps its own.
    const auto copy = doc.projectsDir() / "Copy.sixteen";
    REQUIRE(doc.saveAs(copy).ok());
    CHECK(doc.bundle() == copy);
    CHECK(savedId(copy) == second);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((copy / "plugins").string()).pathOf(second)));
    auto reopened = plugin::clap::StateStore((copy / "plugins").string()).get(second);
    CHECK(reopened); // whole and verified against its id
    host->detach(doc);
}

TEST_CASE("plugin page: a failed first SAVE AS keeps the plug-in snapshot for retry", "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config cfg;
    cfg.dataDir = rig.dir / "data";
    cfg.resume = false;
    app::Document doc(cfg);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    REQUIRE(inst.setValue(1, 0.25));
    rig.blocks();
    const auto bad = doc.projectsDir() / (std::string(240, 'a') + ".sixteen");
    const auto failed = doc.saveAs(bad);
    REQUIRE_FALSE(failed);
    INFO(failed.error().message);
    CHECK_FALSE(fs::exists(bad));
    CHECK(doc.bundle().empty());
    const auto snapshot = rig.slot().state;
    REQUIRE(snapshot.starts_with("sha256:"));
    REQUIRE(doc.save());
    const plugin::clap::StateStore store((doc.bundle() / "plugins").string());
    const auto saved = services::store::openBundle(doc.bundle());
    REQUIRE(saved);
    CHECK(saved.value().project->scenes[0].tracks[0].plugin.state == snapshot);
    CHECK(store.get(snapshot));
    host->detach(doc);
}

TEST_CASE("plugin page: a user SAVE right after a knob turn, with no audio block in between, keeps it",
          "[app][plugin][save][queued]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    REQUIRE(doc.save().ok()); // a bundle
    rig.blocks();
    REQUIRE(page.command("plugin.turn", 2, 25, 0)); // Attack, queued for the audio thread
    REQUIRE(page.command("plugin.home.pin", 0, sp16example::Attack));
    const double turned = host->tracks().node(0, 0)->instance().value(sp16example::Attack);
    REQUIRE(turned != 5.0);
    REQUIRE(doc.save().ok()); // SAVE in the same frame: nothing rendered the turn yet
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    const auto& saved = opened.value().project->scenes[0].tracks[0].plugin;
    CHECK(saved.homePins[0] == std::to_string(sp16example::Attack));
    CHECK(saved.homePins[1].empty());
    const auto id = saved.state;
    auto st = plugin::clap::StateStore((doc.bundle() / "plugins").string()).get(id);
    REQUIRE(st);
    auto check = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "example.clap").string(), kSynth,
                                                plugin::clap::Role::Instrument);
    REQUIRE(check);
    REQUIRE(check.value()->loadState(st.value()));
    CHECK(check.value()->value(sp16example::Attack) == Catch::Approx(turned));
    host->detach(doc);
}
TEST_CASE("plugin page: a SAVE whose plug-in state cannot be written fails and says why; the file keeps its own",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    REQUIRE(inst.setValue(1, 0.5));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto saved = rig.slot().state;

    // The store cannot take a state now (the session store's folder is a file).
    const fs::path session = rig.dir / "session", plugins = doc.bundle() / "plugins";
    fs::remove_all(session);
    std::ofstream(session) << "x";
    REQUIRE(inst.setValue(1, 0.25));
    rig.blocks();
    const auto r = doc.save();
    REQUIRE_FALSE(r.ok());
    CHECK_FALSE(r.error().message.empty());
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[0].tracks[0].plugin.state == saved); // not a state that is not there

    // The turn is not lost: once the store can take it, the next SAVE writes it.
    fs::remove(session);
    REQUIRE(doc.save().ok());
    opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    const auto id = opened.value().project->scenes[0].tracks[0].plugin.state;
    CHECK(id != saved);
    auto st = plugin::clap::StateStore(plugins.string()).get(id);
    REQUIRE(st);
    auto check = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(), kTestSynth,
                                                plugin::clap::Role::Instrument);
    REQUIRE(check);
    REQUIRE(check.value()->loadState(st.value()));
    CHECK(check.value()->value(1) == 0.25);
    host->detach(doc);
}
TEST_CASE("plugin page: OPEN mounts the project's own state, also where the one before held the same plug-in and state",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.5));
    REQUIRE(domain::plugins::setHomePin(*rig.bus, 0, 0, 1, "1"));
    rig.blocks();
    REQUIRE(doc.save().ok()); // Song: gain 0.5
    const auto song = doc.bundle();
    REQUIRE(doc.saveAs(doc.projectsDir() / "Copy.sixteen").ok()); // the copy names the same state
    // Turned in the copy and not saved, then the user goes back to Song (discarding the turn).
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.25));
    rig.blocks();
    REQUIRE(doc.open(song).ok());
    REQUIRE(rig.slot().state == host->tracks().ref(0, 0)->stateFile);
    for (std::uint32_t now = 16; now < 200; now += 16)
    {
        rig.blocks();
        host->frame(now, 0, -1);
    }
    REQUIRE(host->tracks().live(0, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(1) == 0.5); // Song's own state, not the copy's live turn
    CHECK(host->save() == 0);                                     // nothing of the copy written into Song
    Page page(*rig.bus, *host);
    const auto* view = page.view();
    CHECK(view->home[0].name.empty()); // no transient history from the previous project
    CHECK(view->home[1].name == "Gain");
    CHECK(view->home[1].pinned);
    host->detach(doc);
}
#endif
