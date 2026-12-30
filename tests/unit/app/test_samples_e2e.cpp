// End to end in the application's wiring: a WAV in the library, a project whose track 1 plays it, the project
// installed through domain::EngineSync, the sample loaded by SampleHost (workers → pool → slot → EngineBridge), then a
// pad hit on the engine host's device callback must sound; clearing the model's sample silences the next hit.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "gui/core/Shell.h"
#include "gui/render/DrawList.h"
#include "gui/widgets/StepGrid.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/project/ProjectSource.h"
#include "app/views/track/SampleRender.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "domain/ProjectSamples.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

// A mono 16-bit 44.1 kHz WAV: a 220 Hz sine at half scale (little-endian host).
void writeTone(const fs::path& file, int frames)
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
        put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(
                     16000.0 * std::sin(2.0 * 3.14159265358979 * 220.0 * i / 44100.0))));
}

struct Rig
{
    explicit Rig(const fs::path& lib, std::function<fs::path()> bundle = [] { return fs::path {}; },
                 const fs::path& bootUsb = {})
        : samples(base::threads::ThreadMap {}, lib, std::move(bundle), bootUsb), engine(2, 0, 44100)
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    }
    ~Rig()
    {
        bus.setApplyHook({});
        samples.detach();
    }
    // Runs `periods` device periods; returns the peak of MAIN L.
    float run(int periods)
    {
        float peak = 0;
        std::vector<float> l(256), r(256);
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 256;
        for (int i = 0; i < periods; ++i)
        {
            engine.process(io);
            engine.collect();
            samples.frame();
            for (float v : l)
                peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
    // Pumps the sample workers until track 1 of scene 1 is installed (or a timeout).
    bool waitLoaded()
    {
        for (int i = 0; i < 2000; ++i)
        {
            samples.workers().drain();
            run(1);
            if (samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0)) != nullptr &&
                ! samples.tracks().loading(base::SceneIndex(0), base::TrackIndex(0)))
                return true;
        }
        return false;
    }
    app::SampleHost samples; // before the engine: the pool outlives the engine's references
    app::EngineHost engine;
    edit::CommandBus bus;
};

// Track 1 plays a one-second sample cut into 16 slices, and the pads are in SLICE mode: the panel, the shell and the
// engine together.
struct SliceRig
{
    using Control = hal::Control;
    using Kind = hal::ControlEvent::Kind;

    explicit SliceRig(const char* dir, model::TrackType type = model::TrackType::Sample) : rig(folder(dir))
    {
        auto project = std::make_unique<model::Project>(rig.bus.project());
        auto& track = project->scenes[0].tracks[0];
        track.type = type;
        if (type == model::TrackType::Deck)
            track.deck.hotCues = {{0, 100, {}}, {2, 200, {}}, {4, 300, {}}, {15, 400, {}}};
        if (type == model::TrackType::Sample)
        {
            project->samples.push_back({"tone", "$Lib/Samples/tone.wav", "tone", {}});
            track.playback.sample = "tone";
        }
        rig.bus.replaceProject(std::move(project));
        if (type == model::TrackType::Sample)
            REQUIRE(rig.waitLoaded());
        app::AppContext ctx;
        ctx.samples = &rig.samples;
        gui = std::make_unique<app::GuiHost>(rig.bus, &rig.engine, "", fs::path {}, ctx);
        frames(8);
        tap(Control::PadModeSlice);
        REQUIRE(gui->surface().performer().padMode() == domain::PadMode::Slice);
    }
    static fs::path folder(const char* dir)
    {
        const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / dir;
        fs::remove_all(lib);
        fs::create_directories(lib / "Samples");
        writeTone(lib / "Samples" / "tone.wav", 44100);
        return lib;
    }
    // UI frames, each after two device periods.
    void frames(int n)
    {
        for (int i = 0; i < n; ++i)
        {
            rig.run(2);
            const auto feed = rig.engine.feed();
            app::fillUiState(gui->shell().state(), rig.bus.project(), &feed);
            gui->surface().frame(now += 12, &feed);
        }
    }
    void ev(Kind k, Control c, int v)
    {
        gui->control({.kind = k, .control = c, .value = static_cast<std::int16_t>(v), .source = hal::kSourceKeyboard},
                     now += 5);
        frames(1);
    }
    void press(Control c) { ev(Kind::Press, c, 100); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c)
    {
        press(c);
        release(c);
    }
    const model::Pattern& pattern(int n = 0) const
    {
        return rig.bus.project().scenes[0].patterns[static_cast<std::size_t>(n)];
    }
    // The slice lock of a step (0-based) of track 1, -1 = none.
    int slice(int step, int track = 0) const
    {
        const auto* l = pattern().lock(step, track, model::LockSlot::Slice);
        return l != nullptr ? static_cast<int>(l->value) : -1;
    }
    int cueNote(int step) const
    {
        const auto* l = pattern().lock(step, 0, model::LockSlot::MidiNote);
        return l ? static_cast<int>(l->value) : -1;
    }
    // Steps 1-16 of a track: a letter for the slice a FULL step plays (a = slice 1), x for one without a slice.
    std::string row(int track = 0, int n = 0) const
    {
        std::string out(base::kStepsPerBar, '.');
        for (int s = 0; s < base::kStepsPerBar; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            if (pattern(n).cells[static_cast<std::size_t>(track)][i].trig != model::Trig::Full)
                continue;
            const auto* l = pattern(n).lock(s, track, model::LockSlot::Slice);
            out[i] = l != nullptr ? static_cast<char>('a' + static_cast<int>(l->value)) : 'x';
        }
        return out;
    }
    void record()
    {
        tap(Control::Rec);
        tap(Control::Play);
        frames(4);
        REQUIRE(gui->surface().performer().recArmed());
        REQUIRE(gui->surface().performer().playing());
    }

    Rig rig;
    std::unique_ptr<app::GuiHost> gui;
    double now = 1000.0;
};
} // namespace

TEST_CASE("app: samples go to the sampler's folder on the stick, and a link of every earlier version still plays",
          "[usb-folders]")
{
    const auto stick = fs::path(APP_ARTIFACT_DIR) / "app" / "root-samples";
    fs::remove_all(stick);
    const auto library = stick / "data" / "driftos";
    Rig rig(library, [] { return fs::path {}; }, stick);
    const auto usbFile = stick / "PIONEER DJ SAMPLER" / "Samples" / "USB Tone.wav";
    const auto olderFile = stick / "Samples" / "Older Tone.wav";
    const auto legacyFile = library / "Samples" / "Library Tone.wav";
    // The start makes no folder for what the user may save later, and BROWSE shows none that is not there.
    std::vector<std::string> top;
    for (const auto& entry : fs::directory_iterator(stick))
        top.push_back(entry.path().filename().string());
    CHECK(top == std::vector<std::string>{"data"});
    std::vector<std::string> made;
    for (const auto& entry : fs::directory_iterator(library))
        made.push_back(entry.path().filename().string());
    CHECK(made == std::vector<std::string>{"System"});
    const auto locations = [&]
    {
        std::vector<std::string> out;
        for (const auto& entry : rig.samples.library().listNow("", services::library::SortOrder::AToZ))
            out.push_back(entry.name);
        return out;
    };
    CHECK(locations().empty());
    fs::create_directories(usbFile.parent_path());
    CHECK(locations() == std::vector<std::string>{"USB SAMPLES"});
    fs::create_directories(olderFile.parent_path()); // filled by earlier versions
    fs::create_directories(legacyFile.parent_path());
    CHECK(locations() == std::vector<std::string>{"Library", "USB SAMPLES", "OLDER USB SAMPLES"});
    for (const auto& file : {usbFile, olderFile, legacyFile})
        writeTone(file, 44100);
    REQUIRE(rig.samples.setVolumes({{"$Ext:STICK", stick, "USB", true, true}}, nullptr));
    CHECK(rig.samples.samplesDirectory() == usbFile.parent_path());
    CHECK(rig.samples.recordingsDirectory() == usbFile.parent_path() / "Recordings");
    CHECK(rig.samples.rendersDirectory() == stick / "PIONEER DJ SAMPLER" / "RenderedAudio");
    CHECK_FALSE(rig.samples.library().isReadOnly(usbFile));
    CHECK(rig.samples.library().isReadOnly(stick / "other.wav"));
    const auto& roots = rig.samples.tracks().roots();
    namespace lib = services::library;
    CHECK(lib::modelPathOf(legacyFile, roots) == "$Lib/Samples/Library Tone.wav");
    const auto newPath = lib::modelPathOf(usbFile, roots);
    CHECK(newPath == "$Ext:DriftOSSamples/USB Tone.wav");
    CHECK(lib::modelPathOf(olderFile, roots) == "$Ext:DriftOSBootSamples/Older Tone.wav");
    CHECK(lib::resolveSamplePath(newPath, roots) == usbFile);
    CHECK(lib::resolveSamplePath("$Lib/Samples/Library Tone.wav", roots) == legacyFile);
    for (const auto& reference : {std::string("$Lib/Samples/Library Tone.wav"),
                                  std::string("$Ext:DriftOSBootSamples/Older Tone.wav"), newPath})
    {
        auto song = model::newProject();
        song->samples.push_back({"tone", reference, "Tone", {}});
        song->scenes[0].tracks[0].playback.sample = "tone";
        rig.bus.replaceProject(std::move(song));
        REQUIRE(rig.waitLoaded());
        CHECK(rig.samples.tracks().path(base::SceneIndex(0), base::TrackIndex(0)) == reference);
        REQUIRE(rig.engine.bridge().postNote({.pad = 0, .velocity = 100}));
        CHECK(rig.run(10) > 0.01f);
        REQUIRE(rig.engine.bridge().postNote({.pad = 0}));
    }
}

TEST_CASE("app: BROWSE installs a playable loop grid and keeps cuts only for the same sample", "[slice-load]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "browse-slice-pads";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "hit.wav", 4410);
    writeTone(lib / "Samples" / "Drum_LOOP.wav", 88200);
    writeTone(lib / "Samples" / "phrase.wav", 110250);
    Rig rig(lib);
    rig.engine.sync().installProject(rig.bus.project());
    rig.run(16);
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.engine = &rig.engine;
    ctx.samples = &rig.samples;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    auto row = [&](std::string_view name) {
        const auto* view = static_cast<const gui::screens::BrowseView*>(router.view("browse"));
        for (std::size_t i = 0; i < view->rows.size(); ++i)
            if (view->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    auto load = [&](std::string_view file, int mode = 0) {
        REQUIRE(router.command({"browse.load", 0, row(file), mode}));
        REQUIRE(rig.waitLoaded());
        rig.run(4);
    };
    REQUIRE(router.command({"browse.open", 0}));
    REQUIRE(router.command({"browse.toggle", 0}));
    REQUIRE(router.command({"browse.toggle", row("Samples")}));
    const auto& track = rig.bus.project().scenes[0].tracks[0];
    load("hit.wav");
    CHECK(track.playback.stretch == model::StretchMode::Off);
    REQUIRE(router.command({"slice.setCount", 0, 4}));
    REQUIRE(router.command({"slice.move", 0, 1, 800}));
    const auto custom = track.slices;
    load("hit.wav");
    CHECK(track.slices == custom);

    load("Drum_LOOP.wav");
    CHECK(track.playback.stretch == model::StretchMode::MasterTempo);
    const auto* slices = static_cast<const gui::screens::SliceView*>(router.view("slices"));
    REQUIRE(slices->starts.size() == base::kPads);
    auto& bridge = rig.engine.bridge();
    REQUIRE(bridge.control(engine::bridge::ControlId::PadMode, static_cast<float>(engine::notes::PadMode::Slice)));
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        CAPTURE(pad);
        CHECK(slices->starts[static_cast<std::size_t>(pad)] == pad * 88200 / base::kPads);
        REQUIRE(bridge.postNote({.pad = static_cast<std::int8_t>(pad), .velocity = 127}));
        CHECK(rig.run(8) > 0.01f);
        CHECK(rig.engine.engine().sources().sample(0).playingSlice() == pad);
        REQUIRE(bridge.postNote({.pad = static_cast<std::int8_t>(pad)}));
        rig.run(28);
    }
    REQUIRE(rig.bus.undo());
    CHECK(track.slices == custom);
    REQUIRE(rig.waitLoaded());
    load("phrase.wav", 1);
    CHECK(track.playback.stretch == model::StretchMode::MasterTempo);
    CHECK(track.slices == model::SliceSettings {});
    CHECK(rig.engine.sync().stats().failed == 0);
}

TEST_CASE("app: a project's sample loads, reaches the engine and sounds on a pad")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "samples-e2e";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);

    Rig rig(lib);
    auto project = std::make_unique<model::Project>(rig.bus.project());
    model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    project->scenes[0].tracks[0].playback.sample = ref.id;
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.run(8); // the install message drains
    CHECK(rig.run(4) < 1e-6f); // nothing plays before the pad

    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    CHECK(rig.run(16) > 0.01f);
    CHECK(rig.engine.sync().stats().failed == 0);
}


TEST_CASE("app: pad playback and the library queue remain usable during a Paul Stretch render", "[paulstretch]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "paul-playback";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 44100);
    Rig rig(lib);
    auto project = std::make_unique<model::Project>(rig.bus.project());
    project->samples.push_back({"tone", "$Lib/Samples/tone.wav", "tone", {}});
    project->scenes[0].tracks[0].playback.sample = "tone";
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.run(8);
    const auto* sample = rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0));
    auto& worker = rig.samples.edits();
    REQUIRE(worker.threads() == 1);
    REQUIRE(&worker != &rig.samples.workers());
    app::track::SampleRender edit{app::track::Edit::Paul, services::library::SampleHandle::retain(sample), 0,
                                  sample->frames, {16.0, 16384}};
    app::chop::Progress progress;
    bool saved = false;
    worker.run([&] { saved = static_cast<bool>(edit.write(lib / "Recordings", "Cloud", progress)); });
    bool libraryReady = false;
    rig.samples.workers().run([] {}, [&] { libraryReady = true; });
    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    rig.run(4);
    for (int period = 0; period < 64; ++period)
        CHECK(rig.run(1) > 0.01f);
    rig.samples.workers().drain();
    worker.drain();
    CHECK(libraryReady);
    CHECK(saved);
    CHECK(rig.engine.sync().stats().failed == 0);
    CHECK(rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0)) == sample);
}

TEST_CASE("app: OPEN holds PLAY until workers and the audio queue finish", "[project-ready]")
{
    enum class Action { Play, Stop, Cancel, Stalled };
    const auto action = GENERATE(Action::Play, Action::Stop, Action::Cancel, Action::Stalled);
    CAPTURE(static_cast<int>(action));
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "project-ready";
    fs::remove_all(dir);
    app::Document::Config cfg;
    cfg.dataDir = dir;
    cfg.autosave = false;
    app::Document doc(cfg);
    doc.start(0);
    const auto bundle = doc.projectsDir() / "One.sixteen";
    auto p = model::newProject();
    p->samples.push_back({"tone", "$Bundle/Tones/tone.wav", "tone", {}});
    p->scenes[0].tracks[0].playback.sample = "tone";
    p->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    REQUIRE(services::store::saveBundle(*p, bundle));
    fs::create_directories(bundle / "samples/Tones");
    writeTone(bundle / "samples/Tones/tone.wav", 44100);

    Rig rig(dir, [&doc] { return doc.bundle(); });
    doc.bus().setApplyHook([&rig](const edit::ChangeSet& change, const model::Project& project) {
        rig.engine.sync().apply(change, project);
    });
    rig.engine.sync().installProject(doc.bus().project());
    rig.run(16);
    app::AppContext ctx;
    ctx.document = &doc;
    ctx.samples = &rig.samples;
    app::GuiHost gui(doc.bus(), &rig.engine, "", {}, ctx);
    auto& source = *static_cast<const gui::screens::ProjectView*>(gui.router().view("project"))->source;
    const auto rows = source.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    bool finished = false;
    std::string warning;
    float progress = -1;
    source.open(rows.front(), [&](float f) { progress = f; },
                [&](bool ok, std::string why, std::vector<std::string> missing) {
                    CHECK(ok);
                    CHECK(missing.empty());
                    CHECK_FALSE(finished);
                    finished = true;
                    warning = std::move(why);
                });
    const auto press = [&](hal::Control key) {
        gui.control({.kind = hal::ControlEvent::Kind::Press, .control = key, .source = hal::kSourcePanel}, 100.0);
        gui.control({.kind = hal::ControlEvent::Kind::Release, .control = key, .source = hal::kSourcePanel}, 110.0);
    };
    press(hal::Control::Play);
    if (action == Action::Cancel)
        source.cancel();
    rig.samples.workers().drain();
    CHECK_FALSE(finished);
    if (action == Action::Cancel)
    {
        CHECK(doc.bundle().empty());
        CHECK_FALSE(doc.fileEditInProgress());
        rig.run(8);
        CHECK_FALSE(rig.engine.feed().playing);
        return;
    }
    CHECK(doc.fileEditInProgress());
    CHECK(progress == 0.5f);
    REQUIRE(rig.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}));
    gui.router().frame(120);
    CHECK_FALSE(finished); // decoded, but no block has consumed the new project
    if (action == Action::Stalled)
    {
        gui.router().frame(31000);
        CHECK(finished);
        CHECK_FALSE(warning.empty());
        CHECK_FALSE(doc.fileEditInProgress());
        rig.run(16);
        CHECK_FALSE(rig.engine.feed().playing);
        return;
    }
    press(hal::Control::Play); // two presses still request one start
    if (action == Action::Stop)
        press(hal::Control::Stop);
    rig.run(12);
    CHECK_FALSE(rig.engine.feed().playing);
    rig.samples.workers().run([] {}, [] {}); // a table build still has a completion to deliver
    gui.router().frame(150);
    CHECK_FALSE(finished);
    rig.samples.workers().drain();
    gui.router().frame(166);
    CHECK_FALSE(finished);
    rig.run(8);
    gui.router().frame(190);
    REQUIRE(finished);
    CHECK(progress == 1.0f);
    CHECK(warning.empty());
    CHECK_FALSE(doc.fileEditInProgress());
    const float peak = rig.run(12);
    CHECK(rig.engine.feed().playing == (action == Action::Play));
    CHECK((peak > 0.01f) == (action == Action::Play));
    doc.bus().setApplyHook({});
}

TEST_CASE("app: a saved copy plays its bundled sample after OPEN or resume", "[app][bundle-samples]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "save-as-audio";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto original = dir / "Original.sixteen", copy = dir / "Copy.sixteen";
    auto project = model::newProject();
    project->samples.push_back({"tone", "$Bundle/Tones/tone.wav", "tone", {}});
    project->scenes[0].tracks[0].playback.sample = "tone";
    REQUIRE(services::store::saveBundle(*project, original));
    fs::create_directories(original / "samples/Tones");
    writeTone(original / "samples/Tones/tone.wav", 44100);

    app::Document::Config cfg;
    cfg.dataDir = dir;
    {
        app::Document doc(cfg);
        REQUIRE(doc.open(original));
        REQUIRE(doc.saveAs(copy));
        doc.shutdown();
    }

    app::Document doc(cfg);
    Rig rig(dir, [&doc] { return doc.bundle(); });
    doc.bus().setApplyHook([&rig](const edit::ChangeSet& change, const model::Project& p) {
        rig.engine.sync().apply(change, p);
    });
    if (GENERATE(false, true))
        doc.start(0);
    else
        REQUIRE(doc.open(copy));
    REQUIRE(doc.bundle() == copy);
    REQUIRE(rig.waitLoaded());
    rig.run(8);
    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    CHECK(rig.run(12) > 0.01f);
}

namespace
{
// The document and the samples as Bootstrap.cpp joins them.
struct SavingRig
{
    explicit SavingRig(const fs::path& folder) : dir(folder)
    {
        app::Document::Config cfg;
        cfg.dataDir = dir;
        cfg.autosave = false;
        doc.emplace(cfg);
        rig.emplace(dir, [this] { return doc->bundle(); });
        doc->bus().setApplyHook([this](const edit::ChangeSet& change, const model::Project& p) {
            rig->engine.sync().apply(change, p);
        });
        doc->setSamples({.sources = [this](const model::Project& p)
                             -> std::optional<domain::projectSamples::Sources>
                         {
                             if (! copies)
                                 return std::nullopt;
                             return rig->samples.sources(p);
                         },
                         .saved = [this](const model::Project& p, const services::library::SavedPaths& paths)
                         { rig->samples.saved(p, paths); }});
    }
    ~SavingRig()
    {
        doc->setSamples({});
        doc->bus().setApplyHook({});
    }
    const dsp::SampleBuffer* loaded()
    {
        return rig->samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0));
    }
    std::string path() { return doc->bus().project().samples.at(0).path; }
    bool sounds()
    {
        rig->run(8);
        rig->engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
        return rig->run(12) > 0.01f;
    }
    fs::path dir;
    bool copies = true; // COPY SAMPLES INTO PROJECT
    std::optional<app::Document> doc;
    std::optional<Rig> rig;
};

fs::path savingFolder(const char* name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / name;
    fs::remove_all(dir);
    fs::create_directories(dir / "Samples");
    writeTone(dir / "Samples" / "tone.wav", 44100);
    return dir;
}

void playTone(SavingRig& r)
{
    REQUIRE(domain::assignSample(r.doc->bus(), 0, 0, {{"tone", "$Lib/Samples/tone.wav", "tone", {}}, 44100, {}}));
    r.doc->bus().flush();
    REQUIRE(r.rig->waitLoaded());
}
} // namespace

TEST_CASE("app: a saved project has its samples in it, and plays them wherever its folder goes", "[app][bundle-samples]")
{
    const auto dir = savingFolder("save-with-samples");
    const auto song = dir / "Song.sixteen";
    {
        SavingRig r(dir);
        playTone(r);
        const auto* buffer = r.loaded();
        REQUIRE(r.doc->saveAs(song));
        CHECK(fs::is_regular_file(song / "samples" / "tone.wav"));
        CHECK(r.path() == "$Bundle/tone.wav");
        CHECK_FALSE(r.doc->bus().dirty());
        CHECK(r.doc->missingInLastSave().empty());
        CHECK(services::store::openBundle(song)->project->samples.at(0).path == "$Bundle/tone.wav");
        r.rig->run(4);
        CHECK(r.loaded() == buffer); // nothing is loaded again
        CHECK(r.sounds());

        // Every project file of the next save is the same but the ones an edit touched.
        r.doc->bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
        REQUIRE(r.doc->save());
        CHECK(fs::is_regular_file(song / "samples" / "tone.wav"));
        CHECK(r.path() == "$Bundle/tone.wav");
        CHECK(r.loaded() == buffer);

        // SAVE AS takes it along, and the first project keeps its own.
        const auto other = dir / "Other.sixteen";
        REQUIRE(r.doc->saveAs(other));
        fs::remove_all(song / "samples");
        CHECK(fs::is_regular_file(other / "samples" / "tone.wav"));
        CHECK(r.loaded() == buffer);
        CHECK(r.sounds());
    }
    // As on another machine: only the folder.
    const auto there = savingFolder("save-with-samples-there");
    fs::remove_all(there / "Samples");
    fs::rename(dir / "Other.sixteen", there / "Moved.sixteen");
    fs::remove_all(dir);
    SavingRig r(there);
    REQUIRE(r.doc->open(there / "Moved.sixteen"));
    REQUIRE(r.rig->waitLoaded());
    CHECK(r.sounds());
}

TEST_CASE("app: SAVE keeps a sample whose file has gone while it was loaded", "[app][bundle-samples]")
{
    const auto dir = savingFolder("save-from-memory");
    const auto song = dir / "Song.sixteen";
    SavingRig r(dir);
    playTone(r);
    fs::remove(dir / "Samples" / "tone.wav");
    REQUIRE(r.doc->saveAs(song));
    CHECK(r.doc->missingInLastSave().empty());
    CHECK(r.path() == "$Bundle/tone.wav");
    CHECK(fs::file_size(song / "samples" / "tone.wav") == 44 + 2 * 44100);
    CHECK(r.sounds());
}

TEST_CASE("app: a sample that is nowhere does not stop a SAVE, which names it", "[app][bundle-samples]")
{
    const auto dir = savingFolder("save-without-sample");
    SavingRig r(dir);
    auto project = model::newProject();
    project->samples.push_back({"gone", "$Lib/Samples/gone.wav", "gone", {}});
    project->samples.push_back({"tone", "$Lib/Samples/tone.wav", "tone", {}});
    project->scenes[0].tracks[0].playback.sample = "gone";
    project->scenes[0].tracks[1].playback.sample = "tone";
    r.doc->bus().replaceProject(std::move(project));
    REQUIRE(r.doc->saveAs(dir / "Song.sixteen"));
    CHECK(r.doc->missingInLastSave() == std::vector<std::string> {"gone"});
    CHECK(r.path() == "$Lib/Samples/gone.wav");
    CHECK(r.doc->bus().project().samples.at(1).path == "$Bundle/tone.wav");
    // Found again: the next SAVE takes it, although nothing was edited.
    writeTone(dir / "Samples" / "gone.wav", 22050);
    REQUIRE(r.doc->save());
    CHECK(r.doc->missingInLastSave().empty());
    CHECK(r.path() == "$Bundle/gone.wav");
    CHECK(services::store::openBundle(dir / "Song.sixteen")->project->samples.at(0).path == "$Bundle/gone.wav");
}

TEST_CASE("app: with COPY SAMPLES INTO PROJECT off a SAVE leaves the samples where they are", "[app][bundle-samples]")
{
    const auto dir = savingFolder("save-links");
    const auto song = dir / "Song.sixteen";
    SavingRig r(dir);
    r.copies = false;
    playTone(r);
    REQUIRE(r.doc->saveAs(song));
    CHECK(r.path() == "$Lib/Samples/tone.wav");
    CHECK_FALSE(fs::exists(song / "samples" / "tone.wav"));
    r.copies = true; // turned on: the next SAVE copies
    REQUIRE(r.doc->save());
    CHECK(r.path() == "$Bundle/tone.wav");
    r.copies = false; // and off again: what is in the project stays in it
    REQUIRE(r.doc->save());
    CHECK(fs::is_regular_file(song / "samples" / "tone.wav"));
    REQUIRE(r.doc->saveAs(dir / "Copy.sixteen"));
    CHECK(fs::is_regular_file(dir / "Copy.sixteen" / "samples" / "tone.wav"));
    CHECK(r.sounds());
}

TEST_CASE("app: switching bundles reloads identical sample aliases at their new paths", "[app][bundle-samples]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "bundle-sample-alias";
    fs::remove_all(dir);
    fs::create_directories(dir / "First.sixteen/samples");
    fs::create_directories(dir / "Second.sixteen/samples");
    writeTone(dir / "First.sixteen/samples/tone.wav", 44100);
    writeTone(dir / "Second.sixteen/samples/tone.wav", 22050);

    auto p = model::newProject();
    p->samples.push_back({"first", "$Bundle/tone.wav", "tone", {}});
    p->scenes[0].tracks[0].playback.sample = "first";
    auto bundle = dir / "First.sixteen";
    Rig rig(dir, [&bundle] { return bundle; });
    rig.engine.sync().installProject(*p);
    if (GENERATE(false, true)) // switch during a pending load, and after it completed
    {
        REQUIRE(rig.waitLoaded());
        CHECK(rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0))->frames == 44100);
    }

    bundle = dir / "Second.sixteen";
    p->samples[0].id = "second";
    p->scenes[0].tracks[0].playback.sample = "second";
    rig.engine.sync().installProject(*p);
    REQUIRE(rig.waitLoaded());
    CHECK(rig.samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0))->frames == 22050);
}

TEST_CASE("app: TIME STRETCH follows each file's tempo even when decoded audio is shared", "[app][stretch]")
{
    using namespace services::interop::sp16;
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "stretch-samples";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    for (const char* name : {"tagged.wav", "bars.wav", "plain.wav"})
        writeTone(lib / "Samples" / name, 88200);
    auto tag = [&](const char* name, double bpm) {
        Node n;
        n.type = "SampleAdjunctData";
        n.props = {{"bar", Var::ofDouble(1.0)}, {"bpm", Var::ofDouble(bpm)}};
        const auto bytes = encodeTree(n);
        std::ofstream file(lib / "Samples" / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(file.good());
    };
    tag("tagged.wav.dat", 96.5); // explicit BPM takes precedence over the bar count
    tag("bars.wav.dat", 0.0);    // one bar in two seconds = 120 BPM
    Rig rig(lib);
    const base::SceneIndex scene {0};
    const base::TrackIndex track {0};
    auto& tracks = rig.samples.tracks();
    auto& bank = rig.engine.engine().stretchBank();
    auto load = [&](const char* name, float expected) {
        tracks.loadFile(scene, track, lib / "Samples" / name, 44100, {});
        REQUIRE(rig.waitLoaded());
        rig.run(4);
        CHECK(bank.sampleTempo(0, 0) == expected);
    };
    load("tagged.wav", 96.5f);
    const auto* shared = tracks.current(scene, track);
    load("bars.wav", 120.0f);
    CHECK(tracks.current(scene, track) == shared);
    load("plain.wav", 0.0f);
    CHECK(tracks.current(scene, track) == shared);
    load("tagged.wav", 96.5f); // pool cache hit
    tracks.clear(scene, track);
    rig.run(4);
    CHECK(bank.sampleTempo(0, 0) == 0.0f);
}

TEST_CASE("app: a manual source BPM follows project tempo on the original loop", "[app][stretch][source-bpm]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "source-bpm";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "one.wav", 88200);
    writeTone(lib / "Samples" / "two.wav", 44100);
    auto project = model::newProject();
    project->samples.push_back({"one", "$Lib/Samples/one.wav", "one", {}});
    project->samples.push_back({"two", "$Lib/Samples/two.wav", "two", {}});
    project->scenes[0].tracks[0].playback.sample = "one";
    project->scenes[0].tracks[0].playback.loop = true;
    project->scenes[0].tracks[1].playback.sample = "one";
    Rig rig(lib);
    rig.bus.replaceProject(std::move(project));
    REQUIRE(rig.waitLoaded());

    const auto playback = [&]() -> const auto& { return rig.bus.project().scenes[0].tracks[0].playback; };
    auto& engine = rig.engine.engine();
    const auto* buffer = engine.sources().sample(0).voice().sample();
    REQUIRE(buffer != nullptr);
    const auto& running = engine.sources().sample(0).voice();
    REQUIRE(rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127}));
    rig.run(4);
    REQUIRE(running.mainActive());
    const auto before = running.position();
    REQUIRE(domain::setSampleBpm(rig.bus, 0, 0, 80.0));
    rig.run(1);
    CHECK(running.stretching());
    CHECK(running.position() - before == 384); // in place, 120 / 80, no new pad hit
    REQUIRE(rig.bus.undo());
    rig.run(1);
    CHECK(running.playMode() == model::StretchMode::Off);
    REQUIRE(rig.bus.redo());
    rig.run(1);
    CHECK(running.stretching());
    CHECK(engine.playback(0, 0).stretch == model::StretchMode::MasterTempo);
    CHECK(engine.playback(0, 1).sourceBpm == 0.0f); // same audio, independent correction
    CHECK(engine.playback(0, 0).sourceBpm == 80.0f);
    CHECK(engine.sources().sample(0).voice().sample() == buffer);

    const auto track = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackStretch, track,
                                                           static_cast<int>(model::StretchMode::Resample))));
    rig.engine.bridge().postNote({.pad = 0, .track = 0, .velocity = 127});
    rig.run(2);
    const auto& voice = engine.sources().sample(0).voice();
    auto position = voice.position();
    rig.run(1);
    CHECK(voice.position() - position == 384); // 256 frames at 120 / 80
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 160)));
    rig.run(1);
    position = voice.position();
    rig.run(1);
    CHECK(voice.position() - position == 512); // same running voice at 160 / 80

    const auto bundle = lib / "Manual.sixteen";
    REQUIRE(services::store::saveBundle(rig.bus.project(), bundle));
    auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened);
    CHECK(reopened->project->scenes[0].tracks[0].playback.sourceBpm == 80.0);
    rig.bus.replaceProject(std::move(reopened->project));
    REQUIRE(rig.waitLoaded());
    CHECK(engine.playback(0, 0).sourceBpm == 80.0f);
    REQUIRE(domain::setSampleBpm(rig.bus, 0, 0, 0.0));
    CHECK(playback().stretch == model::StretchMode::Resample);
    rig.run(1);
    CHECK(engine.playback(0, 0).sourceBpm == 0.0f);
    REQUIRE(rig.bus.undo());
    rig.run(1);
    CHECK(engine.playback(0, 0).sourceBpm == 80.0f);
    REQUIRE(domain::assignSample(rig.bus, 0, 0, {rig.bus.project().samples[1], 44100, {}}));
    REQUIRE(rig.waitLoaded());
    CHECK(playback().sourceBpm == 0.0);
    CHECK(engine.playback(0, 0).sourceBpm == 0.0f);
}

TEST_CASE("SEQUENCE: edits from the panel and the heard step share the next view", "[app][sequence-refresh]")
{
    using Control = hal::Control;
    SliceRig r("sequence-refresh");
    r.tap(Control::Pad5);
    r.tap(Control::Step3);
    auto& shell = r.gui->shell();
    REQUIRE(shell.open("track.sequence"));
    const auto grid = [&]() -> const gui::screens::SequenceView& {
        return *static_cast<const gui::screens::SequenceView*>(r.gui->router().view("sequence"));
    };
    gui::DrawList draw;
    const auto screen = [&](int playing, std::string_view slice) {
        draw.clear();
        shell.frame(draw, r.now);
        const auto third = gui::StepGrid::cell(3);
        bool number = false;
        int cursor = 0;
        for (const auto& cmd : draw.commands())
        {
            if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.x >= third.x && cmd.rect.x < third.right() &&
                cmd.rect.y >= third.y && cmd.rect.y < third.bottom() && draw.textOf(cmd) == slice)
                number = true;
            if (cmd.op != gui::DrawCmd::Op::Stroke)
                continue;
            for (int i = 1; i <= base::kStepsPerBar; ++i)
            {
                const auto cell = gui::StepGrid::cell(i);
                if (cmd.rect.x == cell.x - 3 && cmd.rect.y == cell.y - 3 && cmd.rect.w == cell.w + 6)
                    cursor = i;
            }
        }
        CHECK(number);
        CHECK(cursor == playing);
    };
    REQUIRE(grid().cells[2].slice == 4);
    screen(0, "05");
    r.tap(Control::Play);
    r.frames(8);
    REQUIRE(r.rig.engine.feed().playing);
    r.press(Control::Step3);
    r.tap(Control::Pad7);
    CHECK(grid().cells[2].slice == 6);
    r.release(Control::Step3);
    CHECK(grid().cells[2].kind == gui::StepKind::Full);
    CHECK(grid().cells[2].slice == 6);
    REQUIRE(r.rig.bus.undo());
    CHECK(grid().cells[2].slice == 4); // before the next bus flush
    screen(grid().playStep, "05");
    REQUIRE(r.rig.bus.redo());
    CHECK(grid().cells[2].slice == 6);

    int previous = 0, advances = 0;
    for (int i = 0; i < 70; ++i)
    {
        r.frames(2);
        const auto feed = r.rig.engine.feed();
        const auto& live = grid();
        float fraction = 0;
        const int heard = app::heardPatternStep(feed, live.length, &fraction) + 1;
        CHECK(live.playStep == heard);
        CHECK(live.playFraction == fraction);
        screen(heard, "07");
        if (live.playStep != previous)
            ++advances;
        previous = live.playStep;
    }
    CHECK(advances >= 3);
    shell.selectTrack(2);
    CHECK_FALSE(grid().programmed[2]);
    shell.selectTrack(1);
    CHECK(grid().programmed[2]);
    CHECK(grid().cells[2].slice == 6);
    r.tap(Control::Stop);
    r.frames(4);
    CHECK(grid().playStep == 0);
    CHECK(grid().playFraction == 0.0f);
    screen(0, "07");
}

TEST_CASE("SEQUENCE: the first frame after a recorded hit shows its slice and target", "[app][sequence-refresh]")
{
    using Control = hal::Control;
    SliceRig r("sequence-record");
    auto& shell = r.gui->shell();
    REQUIRE(shell.open("track.sequence"));
    r.record();
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, r.now);
    };
    frame(); // start with the empty grid
    const auto hit = [&](Control pad, char letter, std::string_view label) {
        r.press(pad);
        for (int i = 0; i < 16 && r.row().find(letter) == std::string::npos; ++i)
        {
            frame();
            r.frames(1);
        }
        const auto step = r.row().find(letter);
        REQUIRE(step != std::string::npos);
        frame(); // the first draw after the recording reached the pattern
        const auto cell = gui::StepGrid::cell(static_cast<int>(step) + 1);
        CHECK(std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && cmd.rect.x >= cell.x && cmd.rect.x < cell.right() &&
                   cmd.rect.y >= cell.y && cmd.rect.y < cell.bottom() && draw.textOf(cmd) == label;
        }));
        r.release(pad);
        r.frames(12);
    };
    hit(Control::Pad5, 'e', "05");
    hit(Control::Pad7, 'g', "07");
    CHECK(std::ranges::count(r.row(), 'e') == 1);
    const auto before = r.row();
    const auto target = gui::StepGrid::cell(3);
    const auto selected = [&] {
        frame();
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.x == target.x - 4 && cmd.rect.y == target.y - 4 &&
                   cmd.rect.w == target.w + 8;
        });
    };
    CHECK_FALSE(selected());
    r.tap(Control::Step3);
    CHECK(selected());
    r.tap(Control::Step3);
    CHECK_FALSE(selected());
    CHECK(r.row() == before);
}

TEST_CASE("SEQUENCE: read an unchanged grid during playback", "[.sequence-reads]")
{
    using Clock = std::chrono::steady_clock;
    const bool notes = GENERATE(false, true);
    SliceRig r("sequence-reads");
    auto project = std::make_unique<model::Project>(r.rig.bus.project());
    auto& scene = project->scenes[0];
    if (notes)
        scene.tracks[0].type = model::TrackType::Midi;
    auto& pat = scene.patterns[0];
    for (int step = 0; step < pat.length; ++step)
    {
        const auto s = static_cast<std::uint8_t>(step);
        pat.cells[0][s] = {model::Trig::Full, 90, 1, 2};
        for (int t = 0; t < base::kTracks; ++t)
            pat.setLock({s, static_cast<std::uint8_t>(t), model::LockSlot::Volume, 65.0});
    }
    r.rig.bus.replaceProject(std::move(project));
    REQUIRE(r.gui->shell().open("track.sequence"));
    r.tap(hal::Control::Play);
    r.frames(8);
    const auto read = [&] {
        return static_cast<const gui::screens::SequenceView*>(r.gui->router().view("sequence"));
    };
    REQUIRE(read()->noteTrack == notes);
    REQUIRE(read()->playStep > 0);
    int count = 0;
    constexpr int reads = 4096;
    const auto start = Clock::now();
    for (int i = 0; i < reads; ++i)
    {
        const auto* grid = read();
        count += grid->cells[0].locked && grid->playStep > 0;
    }
    const auto elapsed = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    std::printf("SEQUENCE %s %d reads, %.3f us/read\n", notes ? "MIDI" : "SAMPLE", reads, elapsed / reads);
    CHECK(count == reads);
}

TEST_CASE("app: DECK steps take cue numbers from SLICE pads and display them on SEQUENCE", "[step-slice][deck-seq]")
{
    using Control = hal::Control;
    SliceRig r("step-deck", model::TrackType::Deck);
    r.tap(Control::Pad16);
    r.tap(Control::Step1);
    CHECK(r.cueNote(0) == 51);
    REQUIRE(r.gui->shell().open("track.sequence"));
    r.frames(2);
    r.press(Control::Step1);
    r.tap(Control::Pad1);
    r.release(Control::Step1);
    CHECK(r.cueNote(0) == 36);
    const auto* v = static_cast<const gui::screens::SequenceView*>(r.gui->router().view("sequence"));
    REQUIRE(v != nullptr);
    CHECK(v->cells[0].slice == 0);
    CHECK(v->sliceCount == 0); // no SAMPLE randomizer
    REQUIRE(v->notes.size() == 1);
    CHECK(v->notes[0].note == 36);
    CHECK(v->drumPadRoot == 36);
    REQUIRE(r.rig.bus.undo());
    CHECK(r.cueNote(0) == 51);
}

TEST_CASE("app: REC records a DECK pad once and skips pads assigned directly to held steps", "[step-slice][deck-seq]")
{
    using Control = hal::Control;
    SliceRig r("step-deck-rec", model::TrackType::Deck);
    r.record();
    r.tap(Control::Pad3);
    r.frames(4);
    const auto count = [&](int key) {
        return std::ranges::count_if(r.pattern().locks, [&](const model::StepLock& l) {
            return l.track == 0 && l.slot == model::LockSlot::MidiNote && l.value == key;
        });
    };
    CHECK(count(38) == 1);
    r.press(Control::Step14);
    r.tap(Control::Pad5);
    r.release(Control::Step14);
    r.frames(4);
    CHECK(r.cueNote(13) == 40);
    CHECK(count(40) == 1);
}

TEST_CASE("app: a slice pad and then a step key put that slice on the step", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-tap");
    r.tap(Control::Pad5);
    r.tap(Control::Step3);
    CHECK(r.pattern().cells[0][2].trig == model::Trig::Full);
    CHECK(r.slice(2) == 4);
    const auto* v = static_cast<const gui::screens::SequenceView*>(r.gui->router().view("sequence"));
    CHECK(v->cells[2].slice == 4);

    r.tap(Control::Pad16); // the last slice of 16
    r.tap(Control::Step4);
    CHECK(r.slice(3) == 15);

    auto& shell = r.gui->shell();
    REQUIRE(shell.command({"slice.setCount", 0, base::kSlices}));
    REQUIRE(shell.command({"slice.area", 0, 3}));
    r.tap(Control::Pad16); // the last slice of 64
    r.tap(Control::Step5);
    CHECK(r.slice(4) == base::kSlices - 1);

    shell.selectTrack(2); // its pads have played no slice
    r.frames(1);
    r.tap(Control::Step6);
    CHECK(r.pattern().cells[1][5].trig == model::Trig::Full);
    CHECK(r.slice(5, 1) == -1);
}

TEST_CASE("app: a slice pad hit while a step is held gives that step the slice", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-hold");
    const bool sequence = GENERATE(false, true); // HOME enters steps, SEQUENCE selects them
    CAPTURE(sequence);
    {
        auto project = std::make_unique<model::Project>(r.rig.bus.project());
        auto& pat = project->scenes[0].patterns[0];
        pat.cells[0][2] = {model::Trig::Full, 90, 5, 2};
        pat.setLock({2, 0, model::LockSlot::Volume, 40.0, model::LockChange::Hold});
        r.rig.bus.replaceProject(std::move(project));
        REQUIRE(r.rig.waitLoaded());
    }
    REQUIRE(r.gui->shell().open(sequence ? "track.sequence" : "home"));
    r.frames(4);
    const auto before = r.pattern();

    r.press(Control::Step3);
    r.tap(Control::Pad7);
    CHECK(r.slice(2) == 6);
    r.release(Control::Step3);
    CHECK(r.pattern().cells[0][2] == before.cells[0][2]); // still there, with its velocity, timing and repeats
    CHECK(r.slice(2) == 6);
    CHECK(r.pattern().locks.size() == 2);
    r.ev(hal::ControlEvent::Kind::Turn, Control::Knob1, 2); // no step was selected: the knob writes no step lock
    CHECK(r.pattern().locks.size() == 2);
    REQUIRE(r.rig.bus.undo());
    REQUIRE(r.rig.bus.undo());
    CHECK(r.pattern() == before);
}

TEST_CASE("app: a pad without a slice leaves the held step as it is", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-no-slice");
    const bool sequence = GENERATE(false, true);
    CAPTURE(sequence);
    auto& shell = r.gui->shell();
    REQUIRE(shell.command({"slice.setCount", 0, 8}));
    r.frames(2);
    r.tap(Control::Pad5);
    r.tap(Control::Step3);
    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 2};
    REQUIRE(r.rig.bus.execute(
        std::make_unique<edit::SetStepLock>(at, model::LockSlot::Volume, edit::SetStepLock::Lock {40.0})));
    shell.selectTrack(2); // no sample: none of its pads has a slice
    r.frames(1);
    r.tap(Control::Step4);
    const auto before = r.pattern();
    REQUIRE(r.row(0) == "..e.............");
    REQUIRE(r.row(1) == "...x............");

    REQUIRE(shell.open(sequence ? "track.sequence" : "home"));
    r.frames(2);
    r.press(Control::Step4);
    r.tap(Control::Pad1);
    r.release(Control::Step4);
    CHECK(r.pattern() == before);
    shell.selectTrack(1);
    r.frames(1);
    r.press(Control::Step3);
    r.tap(Control::Pad9); // the ninth pad of eight slices
    r.release(Control::Step3);
    CHECK(r.pattern() == before);
    r.press(Control::Step3); // a slice, then one pad too far
    r.tap(Control::Pad2);
    r.tap(Control::Pad9);
    r.release(Control::Step3);
    CHECK(r.row(0) == "..b.............");
}

TEST_CASE("app: every track keeps the slice its own pads played last", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-tracks");
    auto project = std::make_unique<model::Project>(r.rig.bus.project());
    for (const std::size_t t : {1u, 2u})
        project->scenes[0].tracks[t].playback.sample = "tone";
    r.rig.bus.replaceProject(std::move(project));
    REQUIRE(r.rig.waitLoaded());
    r.frames(8);
    auto& shell = r.gui->shell();
    const auto select = [&](int track) {
        shell.selectTrack(track);
        r.frames(1);
    };
    select(1);
    r.tap(Control::Pad5);
    r.tap(Control::Step1);
    select(2);
    r.tap(Control::Pad3);
    r.tap(Control::Step1);
    select(3); // same sample and slices, but its pads have played nothing
    r.tap(Control::Step1);
    select(1);
    r.tap(Control::Step3);
    select(2);
    r.tap(Control::Step3);
    CHECK(r.row(0) == "e.e.............");
    CHECK(r.row(1) == "c.c.............");
    CHECK(r.row(2) == "x...............");

    r.rig.bus.replaceProject(std::make_unique<model::Project>(r.rig.bus.project()));
    REQUIRE(r.rig.waitLoaded());
    r.frames(8);
    select(1);
    r.tap(Control::Step5); // another project was opened: the slices played in the last one are forgotten
    CHECK(r.row(0) == "e.e.x...........");
}

TEST_CASE("app: a slice pad leaves the next pattern alone when the pattern changed under a held step", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-switch");
    r.tap(Control::Step3);
    const auto first = r.pattern(0), second = r.pattern(1);
    r.press(Control::Step3);
    r.gui->surface().performer().requestPattern(0, 1);
    r.frames(80);
    REQUIRE(r.gui->shell().state().pattern == 2);
    r.tap(Control::Pad7);
    CHECK(r.pattern(1) == second);
    r.press(Control::Step5); // a key pressed in the new pattern does not bring the held one with it
    r.tap(Control::Pad8);
    CHECK(r.pattern(1).cells[0][2].empty());
    r.release(Control::Step5);
    r.release(Control::Step3);
    CHECK(r.pattern(0) == first); // nor does the release take the step away
}

TEST_CASE("app: REC gives a slice hit to the held step alone", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-rec");
    const auto triggers = [&] {
        return std::ranges::count(r.pattern().cells[0], model::Trig::Full, &model::StepCell::trig);
    };
    r.tap(Control::Step3);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    r.frames(8);
    REQUIRE(r.gui->surface().performer().recArmed());
    REQUIRE(r.gui->surface().performer().playing());
    r.press(Control::Step3);
    r.tap(Control::Pad7);
    r.frames(8);
    CHECK(r.slice(2) == 6);
    CHECK(triggers() == 1); // nothing at the playhead
    r.release(Control::Step3);
    r.frames(8);
    r.tap(Control::Pad8); // the step is up: recorded where it was played
    r.frames(8);
    CHECK(triggers() == 2);
    CHECK(r.slice(2) == 6);

    // A THRU track has no slices for its steps: the hit is recorded as without the hold, and the step is kept.
    const auto track = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(r.rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, track,
                                                               static_cast<int>(model::TrackType::Thru))));
    r.press(Control::Step3);
    r.tap(Control::Pad9);
    r.frames(8);
    r.release(Control::Step3);
    CHECK(triggers() == 3);
    CHECK(r.slice(2) == 6);
}

TEST_CASE("app: REC keeps a REPEAT roll whole when a step key goes down during it", "[step-slice]")
{
    using Control = hal::Control;
    const auto roll = [](bool step) {
        SliceRig r(step ? "step-slice-roll-step" : "step-slice-roll");
        r.gui->surface().performer().setStripMode(1); // REPEAT
        r.record();
        r.ev(hal::ControlEvent::Kind::Touch, Control::Strip, 100);
        r.press(Control::Pad5);
        r.frames(30);
        if (step)
            r.press(Control::Step16);
        else
            r.frames(1);
        r.frames(12);
        if (step)
            r.release(Control::Step16);
        else
            r.frames(1);
        r.frames(30);
        r.release(Control::Pad5);
        r.frames(8);
        return r.row();
    };
    const auto whole = roll(false), pressed = roll(true);
    CHECK(std::ranges::count(whole, 'e') >= 5);
    CHECK(pressed.substr(0, 15) == whole.substr(0, 15));
    CHECK(pressed.back() == 'e'); // the step takes the slice of the roll
}

TEST_CASE("app: REC leaves a REPEAT roll that a held step took out to its end", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-roll-out");
    r.gui->surface().performer().setStripMode(1); // REPEAT
    r.record();
    r.ev(hal::ControlEvent::Kind::Touch, Control::Strip, 100);
    r.press(Control::Step16);
    r.press(Control::Pad7);
    r.frames(10);
    r.release(Control::Step16);
    r.frames(30);
    r.release(Control::Pad7);
    r.frames(8);
    CHECK(r.row() == "...............g");
    r.press(Control::Pad8); // the next roll is played, not given
    r.frames(20);
    r.release(Control::Pad8);
    r.frames(8);
    CHECK(std::ranges::count(r.row(), 'h') > 0);
}

TEST_CASE("app: REC and LIVE QNT: a slice hit goes where it went when it was struck", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-live-quant");
    const int wait = GENERATE(2, 6, 10); // the grid lines are about 22 frames apart
    CAPTURE(wait);
    r.rig.engine.bridge().control(engine::bridge::ControlId::LiveQuant, 5.0f, true); // 1/8
    r.frames(2);
    r.record();
    r.frames(16 + wait);
    SECTION("a hit given to a step is not recorded on its line, though the step is up by then")
    {
        r.press(Control::Step16);
        r.tap(Control::Pad7);
        r.release(Control::Step16);
        r.frames(40);
        CHECK(r.row() == "...............g");
    }
    SECTION("a played hit is recorded on its line, though a step is held by then")
    {
        r.tap(Control::Pad5);
        r.press(Control::Step16);
        r.frames(20);
        r.release(Control::Step16);
        r.frames(20);
        CHECK(std::ranges::count(r.row().substr(0, 15), 'e') == 1);
        CHECK(r.row().back() == 'e');
    }
}

TEST_CASE("app: REC records a slice hit that no held step can take", "[step-slice]")
{
    using Control = hal::Control;
    SliceRig r("step-slice-rec-past");
    auto& perf = r.gui->surface().performer();
    SECTION("the held key is past the pattern's end")
    {
        REQUIRE(perf.setPatternLength(0, 0, 12));
        r.record();
        r.press(Control::Step14);
        for (const auto pad : {Control::Pad2, Control::Pad3, Control::Pad4})
        {
            r.tap(pad);
            r.frames(14);
        }
        r.release(Control::Step14);
        r.frames(6);
        CHECK(std::ranges::count_if(r.row(), [](char c) { return c >= 'b' && c <= 'd'; }) == 3);
        CHECK(r.row().substr(12) == "....");
        r.press(Control::Step14); // with a step it can go to, a hit goes there alone
        r.press(Control::Step12);
        r.tap(Control::Pad9);
        r.frames(14);
        r.release(Control::Step12);
        r.release(Control::Step14);
        r.frames(6);
        CHECK(std::ranges::count(r.row(), 'i') == 1);
        CHECK(r.row()[11] == 'i');
    }
    SECTION("the pattern changed under the hold")
    {
        r.tap(Control::Step3);
        r.record();
        r.press(Control::Step3);
        perf.requestPattern(0, 1);
        r.frames(200);
        REQUIRE(r.gui->shell().state().pattern == 2);
        r.tap(Control::Pad7);
        r.frames(8);
        r.release(Control::Step3);
        CHECK(r.row(0, 0) == "..x.............");
        CHECK(std::ranges::count(r.row(0, 1), 'g') == 1);
    }
}
