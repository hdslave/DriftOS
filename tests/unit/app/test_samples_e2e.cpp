// End to end in the application's wiring: a WAV in the library, a project whose track 1 plays it, the project
// installed through domain::EngineSync, the sample loaded by SampleHost (workers → pool → slot → EngineBridge), then a
// pad hit on the engine host's device callback must sound; clearing the model's sample silences the next hit.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/project/ProjectSource.h"
#include "app/views/track/SampleRender.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
} // namespace

TEST_CASE("app: the USB Samples folder is writable and legacy library links still play", "[usb-folders]")
{
    const auto stick = fs::path(APP_ARTIFACT_DIR) / "app" / "root-samples";
    fs::remove_all(stick);
    const auto library = stick / "app-data";
    Rig rig(library, [] { return fs::path {}; }, stick);
    const auto usbFile = stick / "Samples" / "USB Tone.wav";
    const auto legacyFile = library / "Samples" / "Library Tone.wav";
    REQUIRE(fs::is_directory(usbFile.parent_path()));
    writeTone(usbFile, 44100);
    writeTone(legacyFile, 44100);
    REQUIRE(rig.samples.setVolumes({{"$Ext:STICK", stick, "USB", true, true}}, nullptr));
    CHECK(rig.samples.samplesDirectory() == stick / "Samples");
    CHECK(rig.samples.recordingsDirectory() == stick / "Samples" / "Recordings");
    CHECK_FALSE(rig.samples.library().isReadOnly(usbFile));
    CHECK(rig.samples.library().isReadOnly(stick / "other.wav"));
    const auto& roots = rig.samples.tracks().roots();
    namespace lib = services::library;
    CHECK(lib::modelPathOf(legacyFile, roots) == "$Lib/Samples/Library Tone.wav");
    const auto newPath = lib::modelPathOf(usbFile, roots);
    CHECK(newPath == "$Ext:DriftOSBootSamples/USB Tone.wav");
    CHECK(lib::resolveSamplePath(newPath, roots) == usbFile);
    CHECK(lib::resolveSamplePath("$Lib/Samples/Library Tone.wav", roots) == legacyFile);
    for (const auto& reference : {lib::modelPathOf(legacyFile, roots), newPath})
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
