// RENDER AUDIO through the router: the "render" view's host renders the current pattern (MIX) and a stem on offline
// engines in the frame hook and writes the WAV files into RenderedAudio; render.* preferences are router values;
// refusals report why; TO TRACK puts the files on the free tracks, the samples load, one undo step; EXTERNAL writes them
// to the USB stick chosen and to no other; a batch ends once the project's recovery copy is written.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/os/Memory.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"

#include "gui/screens/render/RenderHost.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "unit/app/SlowDrive.h"
#include "unit/app/StickPlatform.h"
#include "unit/services/FileSizeLimit.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace
{
// The files are completed on a thread of their own: a frame with nothing else to do leaves it a moment.
void nextFrame(app::UiRouter& router, int frame)
{
    router.frame(frame);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
} // namespace

TEST_CASE("Frame area: RENDER AUDIO writes the batch's files")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render";
    fs::remove_all(dir);
    fs::create_directories(dir);
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    doc.bus().replaceProject(std::move(p));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);

    const auto* view = static_cast<const gui::screens::RenderView*>(router.view("render"));
    REQUIRE(view != nullptr);
    REQUIRE(view->host != nullptr);
    auto& host = *view->host;
    auto& values = router.values();
    REQUIRE(values.spec("render.bitDepth") != nullptr);
    CHECK(values.get("render.bitDepth", 0) == 1.0f); // 24-bit
    values.set("render.bitDepth", 0, 0.0f);         // 16-bit

    gui::screens::RenderRequest req;
    CHECK_FALSE(host.start(req));
    CHECK_FALSE(host.status().error.empty());
    req.mix = true;
    req.destination = 1;
    CHECK_FALSE(host.start(req)); // no USB stick
    CHECK(host.status().error == "No USB stick: insert one to render to it");
    req.destination = 0;
    req.arrangement = true;
    CHECK_FALSE(host.start(req)); // the arrangement is empty
    req.arrangement = false;
    req.tracks = 1u << 2; // + track 3
    REQUIRE(host.start(req));
    CHECK(host.status().busy);
    CHECK(host.status().count == 2);
    CHECK_FALSE(host.start(req)); // busy
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        nextFrame(router, frame);
    const auto& s = host.status();
    CHECK_FALSE(s.busy);
    CHECK_FALSE(s.failed);
    CHECK(s.written == 2);
    CHECK(s.finished == 1);
    CHECK(s.bars == 1.0);
    CHECK(s.bpm == Catch::Approx(120.0));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_1.wav"));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_T03_1.wav"));
    CHECK(fs::file_size(dir / "RenderedAudio" / "Untitled_01_01_1.wav") == 44 + 88200 * 4); // 16-bit stereo, 1 bar
    CHECK(s.lastFile.find("T03") != std::string::npos);

    // Cancel stops the batch.
    REQUIRE(host.start(req));
    host.cancel();
    router.frame(0);
    CHECK_FALSE(host.status().busy);
    CHECK(host.status().cancelled);
    CHECK(host.status().finished == 2);
}

TEST_CASE("Frame area: RENDER AUDIO TO TRACK")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render-to-track";
    fs::remove_all(lib);
    fs::create_directories(lib);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    p->samples.push_back(model::SampleRef {"sha256:x", "$Lib/x.wav", "x", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:x"; // track 1 is taken: the file goes to track 2
    bus.replaceProject(std::move(p));
    const auto original = bus.project();

    app::AppContext context;
    context.bus = &bus;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;

    gui::screens::RenderRequest req;
    req.mix = true;
    req.destination = 2;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
    {
        samples.workers().drain(); // track 1's file is not there: the render waits until that is known
        samples.frame();
        nextFrame(router, frame);
    }
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    CHECK(host.status().missing.empty()); // no step plays it
    const auto& t2 = bus.project().scenes[0].tracks[1];
    REQUIRE_FALSE(t2.playback.sample.empty());
    const auto* ref = bus.project().sample(t2.playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Lib/RenderedAudio/Untitled_01_01_1.wav");
    CHECK(ref->id.rfind("sha256:", 0) == 0);
    bool loaded = false;
    for (int i = 0; i < 2000 && ! loaded; ++i)
    {
        samples.workers().drain();
        samples.frame();
        loaded = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {1}) != nullptr;
    }
    CHECK(loaded);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Every SAMPLE track taken: refused before rendering.
    auto full = std::make_unique<model::Project>(bus.project());
    for (auto& t : full->scenes[0].tracks)
        t.playback.sample = "sha256:x";
    bus.replaceProject(std::move(full));
    CHECK_FALSE(host.start(req));
    CHECK(host.freeTracks(0) == 0);
    CHECK(host.status().error == "Not enough empty tracks without steps");

    // The only empty track has a step: the step would play the file.
    auto stepped = std::make_unique<model::Project>(bus.project());
    stepped->scenes[0].tracks[5].playback.sample.clear();
    stepped->scenes[0].patterns[3].cells[5][2].trig = model::Trig::Full;
    bus.replaceProject(std::move(stepped));
    CHECK_FALSE(host.start(req));
    CHECK(host.status().error == "Not enough empty tracks without steps");
    bus.setApplyHook({});
    samples.detach();
}

// A sample still on its way in when RENDER was pressed was silent in the whole file, and nothing said so.
TEST_CASE("Frame area: a render waits for the samples of its scenes and names the ones that never come", "[render][song]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render-loading";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    const std::vector<float> tone(12000, 0.5f);
    for (const char* name : {"a.wav", "b.wav"})
    {
        platform::shared::WavWriter wav;
        REQUIRE(wav.open((lib / "Samples" / name).string(), 44100, 1, platform::shared::WavSampleFormat::Float32));
        REQUIRE(wav.write(std::span<const float>(tone)));
        REQUIRE(wav.close());
    }
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto p = model::newProject();
    for (const char* name : {"a", "b", "gone"})
        p->samples.push_back({name, "$Lib/Samples/" + std::string(name) + ".wav", name, {}});
    p->scenes[0].tracks[0].playback.sample = "a";
    p->scenes[1].tracks[0].playback.sample = "b";
    p->scenes[1].tracks[6].playback.sample = "gone"; // its file is not there
    p->scenes[1].patterns[0].cells[6][0].trig = model::Trig::Full;
    p->scenes[1].tracks[7].playback.sample = "gone"; // no step plays it
    p->scenes[5].tracks[0].playback.sample = "gone"; // in no row of the song
    for (int s = 0; s < 2; ++s)
        p->scenes[static_cast<std::size_t>(s)].patterns[0].cells[0][0].trig = model::Trig::Full;
    for (auto& scene : p->scenes)
        scene.patterns[0].length = 16;
    p->arrangement.sections.push_back({1, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    bus.replaceProject(std::move(p)); // the loads start here

    app::AppContext context;
    context.bus = &bus;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
    gui::screens::RenderRequest req;
    req.mix = true;
    req.arrangement = true;
    router.values().set("render.bitDepth", 0, 0); // 16-bit
    const auto& s = host.status();

    REQUIRE(host.start(req));
    CHECK(s.loading);
    for (int frame = 0; frame < 5; ++frame)
        router.frame(frame);
    CHECK(s.busy);
    CHECK(s.loading);
    CHECK(s.written == 0);

    // CANCEL works while it waits.
    host.cancel();
    router.frame(5);
    CHECK_FALSE(s.busy);
    CHECK_FALSE(s.loading);
    CHECK(s.cancelled);
    CHECK(s.missing.empty());

    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && s.busy; ++frame)
    {
        samples.workers().drain();
        samples.frame();
        nextFrame(router, frame);
    }
    REQUIRE(s.written == 1);
    CHECK_FALSE(s.loading);
    CHECK(s.missing == std::vector<std::string> {"Scene 2, track 7: gone"});
    std::ifstream in(s.lastFile, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto left = [&](std::size_t frame) {
        std::int16_t v = 0;
        std::memcpy(&v, bytes.data() + 44 + frame * 4, sizeof v);
        return std::abs(static_cast<int>(v));
    };
    REQUIRE(bytes.size() > 44 + (88200 + 2000) * 4);
    CHECK(left(2000) > 1000);         // the first row
    CHECK(left(88200 + 2000) > 1000); // and the second

    // INDIVIDUAL TRACKS render the song too: track 1 is all there is to hear in it.
    req.tracks = 1u << 0 | 1u << 7;
    REQUIRE(host.start(req));
    CHECK(s.count == 3);
    for (int frame = 0; frame < 10000 && s.busy; ++frame)
        nextFrame(router, frame);
    REQUIRE(s.written == 3);
    CHECK(s.bars == 2.0);
    const auto file = [&](const char* name) {
        std::ifstream wav(lib / "RenderedAudio" / name, std::ios::binary);
        return std::vector<char>((std::istreambuf_iterator<char>(wav)), std::istreambuf_iterator<char>());
    };
    CHECK(file("Untitled_ARR_T01_1.wav") == bytes);
    const auto silent = file("Untitled_ARR_T08_1.wav");
    REQUIRE(silent.size() == bytes.size());
    CHECK(std::all_of(silent.begin() + 44, silent.end(), [](char v) { return v == 0; }));
    req.tracks = 0;

    // A pattern whose samples are all there has nothing to tell, and the last batch's gaps are forgotten.
    req.arrangement = false;
    REQUIRE(host.start(req));
    CHECK_FALSE(s.loading);
    for (int frame = 0; frame < 10000 && s.busy; ++frame)
        nextFrame(router, frame);
    CHECK(s.missing.empty());

    // The page shows WRAP as LEAVE with ARRANGEMENT, and a track's file of that batch keeps its tail at its end too.
    auto stem = std::make_unique<model::Project>(bus.project());
    stem->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Off;
    stem->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    bus.replaceProject(std::move(stem));
    router.values().set("render.remainder", 0, 1);
    req.mix = false;
    req.tracks = 1;
    std::array<std::uintmax_t, 2> sizes {};
    for (const bool song : {false, true})
    {
        req.arrangement = song;
        REQUIRE(host.start(req));
        for (int frame = 0; frame < 10000 && s.busy; ++frame)
        {
            samples.workers().drain();
            samples.frame();
            nextFrame(router, frame);
        }
        REQUIRE(s.written == 1);
        sizes[song ? 1 : 0] = fs::file_size(s.lastFile);
    }
    CHECK(sizes[0] == 44 + 88200 * 4); // the pattern alone, its tail on its start
    CHECK(sizes[1] > sizes[0] + 4000 * 4);

    // TO TRACK asks for the memory first: two bars of 16-bit stereo are 0.7 MB a file.
    router.values().set("render.remainder", 0, 0);
    auto& pool = samples.pool();
    pool.setConfig({pool.residentBytes() - pool.cachedBytes() + 1'000'000, 0});
    REQUIRE(pool.availableBytes() == 1'000'000);
    req.destination = 2;
    req.tracks = 1u << 0 | 1u << 7;
    CHECK_FALSE(host.start(req));
    CHECK(s.error == "Not enough memory to load the files on tracks");
    CHECK_FALSE(s.busy);
    req.tracks = 1;
    REQUIRE(host.start(req));
    const base::SceneIndex scene {0};
    const base::TrackIndex placed {1};
    for (int frame = 0; frame < 10000 && (s.busy || samples.tracks().loading(scene, placed)); ++frame)
    {
        samples.workers().drain();
        samples.frame();
        nextFrame(router, frame);
    }
    CHECK(s.error.empty());
    REQUIRE_FALSE(bus.project().scenes[0].tracks[1].playback.sample.empty());
    CHECK(samples.tracks().current(scene, placed) != nullptr); // it did fit
    bus.setApplyHook({});
    samples.detach();
}

namespace
{
struct StickRig
{
    fs::path dir;
    std::unique_ptr<StickPlatform> platform;
    app::Document doc;
    app::AppContext context;
    app::UiRouter router;
    gui::screens::RenderHost* host = nullptr;
    gui::screens::RenderRequest request; // the mix and track 3, to EXTERNAL

    static fs::path scratch(const std::string& name)
    {
        const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("frame-render-" + name);
        fs::remove_all(dir);
        fs::create_directories(dir / "stick");
        fs::create_directories(dir / "internal");
        return dir;
    }
    static app::Document::Config config(const fs::path& dir)
    {
        app::Document::Config c;
        c.dataDir = dir / "data";
        c.autosave = false;
        return c;
    }
    explicit StickRig(const std::string& name, bool stick = true, bool readOnly = false)
        : dir(scratch(name)), doc(config(dir))
    {
        auto base = hal::createPlatform({{"data_root", (dir / "root").string()}});
        REQUIRE(base.ok());
        platform = std::make_unique<StickPlatform>(
            std::move(base.value()), stick ? std::vector<fs::path> {dir / "stick"} : std::vector<fs::path> {}, readOnly,
            dir / "internal"); // the stock disk, which is no place for EXTERNAL
        (void) doc.start(0);
        auto p = model::newProject();
        p->scenes[0].patterns[0].length = 16;
        doc.bus().replaceProject(std::move(p));
        context.bus = &doc.bus();
        context.document = &doc;
        context.platform = platform.get();
        app::registerFrameArea(router, context);
        host = static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
        request.mix = true;
        request.tracks = 1u << 2;
        request.destination = 1;
    }
    fs::path stick() const { return dir / "stick"; }
    void choose()
    {
        std::string why;
        REQUIRE(host->usbTargets(why) == std::vector<std::string> {"STICK 1"});
        CHECK(why.empty());
        host->chooseUsbTarget(0);
    }
    void run(int files)
    {
        for (int frame = 0; frame < 10000 && host->status().busy && host->status().written < files; ++frame)
            nextFrame(router, frame);
    }
};
} // namespace

TEST_CASE("Frame area: RENDER AUDIO to EXTERNAL writes the files on the USB stick", "[render][external]")
{
    StickRig rig("external");
    CHECK_FALSE(rig.host->start(rig.request)); // none chosen yet
    rig.choose();
    for (int batch = 1; batch <= 2; ++batch)
    {
        REQUIRE(rig.host->start(rig.request));
        rig.run(99);
        const auto& s = rig.host->status();
        CHECK_FALSE(s.busy);
        CHECK_FALSE(s.failed);
        CHECK(s.written == 2);
        // The second batch keeps the first one's files.
        const auto number = std::to_string(batch);
        const auto folder = rig.stick() / "PIONEER DJ SAMPLER" / "RenderedAudio";
        const auto stem = folder / ("Untitled_01_01_T03_" + number + ".wav");
        CHECK(fs::file_size(folder / ("Untitled_01_01_" + number + ".wav")) == 44 + 88200 * 6);
        CHECK(fs::file_size(stem) == 44 + 88200 * 6); // 24-bit stereo, 1 bar
        CHECK(s.lastFile == stem.string());
    }
    // nothing half-written
    CHECK(std::distance(fs::directory_iterator(rig.stick() / "PIONEER DJ SAMPLER" / "RenderedAudio"), {}) == 4);
    CHECK_FALSE(fs::exists(rig.dir / "data" / "RenderedAudio"));

    rig.request.destination = 0; // LIBRARY is where it was
    REQUIRE(rig.host->start(rig.request));
    rig.run(99);
    CHECK(fs::exists(rig.dir / "data" / "RenderedAudio" / "Untitled_01_01_1.wav"));
}

TEST_CASE("Frame area: RENDER AUDIO to EXTERNAL uses the folder as the stick has it", "[render][external]")
{
    StickRig rig("external-case");
    const auto folder = rig.stick() / "Pioneer DJ Sampler" / "renderedaudio"; // FAT opens it by any case
    fs::create_directories(folder);
    rig.choose();
    REQUIRE(rig.host->start(rig.request));
    rig.run(99);
    CHECK_FALSE(rig.host->status().failed);
    CHECK(rig.host->status().lastFile == (folder / "Untitled_01_01_T03_1.wav").string());
    CHECK(std::distance(fs::directory_iterator(folder), {}) == 2);
    CHECK(std::distance(fs::directory_iterator(rig.stick()), {}) == 1);
}

TEST_CASE("Frame area: RENDER AUDIO to EXTERNAL says why it cannot", "[render][external]")
{
    std::string why;
    SECTION("no stick")
    {
        StickRig rig("external-none", false);
        CHECK(rig.host->usbTargets(why).empty());
        CHECK(why == "No USB stick: insert one to render to it");
        CHECK_FALSE(rig.host->start(rig.request));
        CHECK(rig.host->status().error == why);
    }
    SECTION("read-only")
    {
        StickRig rig("external-locked", true, true);
        rig.choose();
        CHECK_FALSE(rig.host->start(rig.request));
        CHECK(rig.host->status().error == "The USB stick is read-only");
        CHECK(fs::is_empty(rig.stick()));
    }
    SECTION("the stick was taken out after it was chosen")
    {
        StickRig rig("external-gone");
        rig.choose();
        fs::rename(rig.stick(), rig.dir / "first");
        CHECK_FALSE(rig.host->start(rig.request));
        CHECK(rig.host->status().error == "The selected USB stick is no longer available");
        CHECK_FALSE(rig.host->status().busy);
    }
    SECTION("another stick came in its place during the render")
    {
        StickRig rig("external-swapped");
        rig.choose();
        REQUIRE(rig.host->start(rig.request));
        rig.run(1);
        REQUIRE(rig.host->status().written == 1);
        fs::rename(rig.stick(), rig.dir / "first");
        fs::create_directories(rig.stick());
        rig.run(99);
        const auto& s = rig.host->status();
        CHECK_FALSE(s.busy);
        CHECK(s.failed);
        CHECK(s.written == 1);
        CHECK(s.error == "The selected USB stick is no longer available");
        CHECK(fs::is_empty(rig.stick()));
        CHECK(fs::exists(rig.dir / "first" / "PIONEER DJ SAMPLER" / "RenderedAudio" / "Untitled_01_01_1.wav"));
    }
    SECTION("the folder cannot be made")
    {
        StickRig rig("external-blocked");
        fs::create_directories(rig.stick() / "PIONEER DJ SAMPLER");
        std::ofstream(rig.stick() / "PIONEER DJ SAMPLER" / "RenderedAudio") << "a file with the folder's name";
        rig.choose();
        REQUIRE(rig.host->start(rig.request));
        rig.run(99);
        CHECK(rig.host->status().failed);
        CHECK(rig.host->status().written == 0);
        CHECK(rig.host->status().error == "The USB stick has a file where the folder RenderedAudio goes");
        CHECK_FALSE(rig.host->status().busy);
    }
}

TEST_CASE("Frame area: a cancelled render frees the page at once and is backed up all the same", "[render][cut-off]")
{
    StickRig rig("cut-off-cancelled");
    app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "data", [&] { return rig.doc.bundle(); });
    rig.context.samples = &samples;
    rig.doc.bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 133.0));
    rig.request.destination = 0;
    REQUIRE(rig.host->start(rig.request));
    rig.run(1);
    const auto& s = rig.host->status();
    REQUIRE(s.written == 1);
    rig.host->cancel();
    rig.router.frame(0);
    CHECK(s.cancelled);
    CHECK_FALSE(s.busy);
    CHECK(s.finished == 1);
    const auto copied = [folder = rig.dir / "data" / "System" / "autosave"] {
        std::error_code ec;
        const fs::recursive_directory_iterator files(folder, ec);
        return ! ec && std::any_of(begin(files), end(files), [](const auto& f) { return f.is_regular_file(); });
    };
    for (int i = 0; i < 2000 && ! copied(); ++i)
    {
        rig.doc.frame(100, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(copied());
}

TEST_CASE("Frame area: a render is done once the project it came from can come back", "[render][cut-off]")
{
    const int destination = GENERATE(0, 1);
    CAPTURE(destination);
    fs::path data;
    {
        StickRig rig("cut-off");
        data = rig.dir;
        app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "data", [&] { return rig.doc.bundle(); });
        rig.context.samples = &samples;
        rig.doc.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 133.0));
        rig.request.destination = destination;
        if (destination == 1)
            rig.choose();
        REQUIRE(rig.host->start(rig.request));
        rig.run(2);
        const auto& s = rig.host->status();
        REQUIRE(s.written == 2);
        CHECK(s.busy); // the recovery copy is still being written
        CHECK(s.finished == 0);
        CHECK_FALSE(rig.host->start(rig.request));
        for (int i = 0; i < 2000 && s.busy; ++i)
        {
            rig.doc.frame(100, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK_FALSE(s.busy);
        CHECK(s.finished == 1);
        CHECK_FALSE(s.failed);
        // The stick is taken out here.
    }
    app::Document doc(StickRig::config(data));
    (void) doc.start(0);
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(doc.bus().dirty());
}

namespace
{
struct MemoryLeft
{
    explicit MemoryLeft(std::uint64_t bytes) { base::os::assumeAvailableMemory(bytes); }
    ~MemoryLeft() { base::os::assumeAvailableMemory(0); }
};
std::vector<std::string> namesIn(const fs::path& dir)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(dir, ec))
        out.push_back(f.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}
// An unfinished file goes in the background, after the page is free.
bool soon(const std::function<bool()>& so)
{
    for (int i = 0; i < 10000 && ! so(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return so();
}
} // namespace

// Linux ends a program that uses more memory than there is, with everything that is not saved.
TEST_CASE("Frame area: a render that memory has no room for says so and leaves nothing", "[render][room]")
{
    StickRig rig("no-memory");
    rig.request.destination = 0;
    const auto renders = rig.dir / "data" / "RenderedAudio";
    const auto& s = rig.host->status();
    {
        const MemoryLeft little(80u << 20);
        REQUIRE(rig.host->start(rig.request));
        rig.run(99);
        CHECK_FALSE(s.busy);
        CHECK(s.failed);
        CHECK(s.finished == 1);
        CHECK(s.written == 0);
        CHECK(s.error == "Not enough memory: remove samples or plug-ins from the project");
        CHECK(namesIn(renders).empty());
    }
    {
        // WRAP holds the pattern until its tail is on its start: here 40 bars of 6 s, 81 MB more.
        const MemoryLeft some(160u << 20);
        auto p = model::newProject();
        p->settings.tempo = 40.0;
        p->scenes[0].patterns[0].length = 16;
        rig.doc.bus().replaceProject(std::move(p));
        rig.request.repeats = 40;
        rig.request.tracks = 0;
        rig.router.values().set("render.remainder", 0, 1);
        REQUIRE(rig.host->start(rig.request));
        CHECK(s.failed);
        CHECK(s.finished == 2);
        rig.router.values().set("render.remainder", 0, 0);
        REQUIRE(rig.host->start(rig.request));
        CHECK_FALSE(s.failed);
        rig.host->cancel();
        rig.router.frame(0);
        CHECK(s.cancelled);
        CHECK(soon([&] { return namesIn(renders).empty(); })); // what was written so far is gone
    }
}

TEST_CASE("Frame area: a disk that fills up during a render keeps the files that are whole", "[render][room]")
{
    const bool normalize = GENERATE(false, true);
    CAPTURE(normalize);
    StickRig rig("disk-full");
    rig.request.destination = 0;
    rig.request.tracks = 0;
    rig.router.values().set("render.normalize", 0, normalize ? 1 : 0);
    const auto renders = rig.dir / "data" / "RenderedAudio";
    const auto& s = rig.host->status();
    REQUIRE(rig.host->start(rig.request));
    rig.run(99);
    REQUIRE(s.written == 1);
    CHECK(namesIn(renders) == std::vector<std::string> {"Untitled_01_01_1.wav"});
    const auto size = fs::file_size(renders / "Untitled_01_01_1.wav");
    bool started = false;
    {
        const FileSizeLimit full(200'000);
        started = rig.host->start(rig.request);
        rig.run(99);
    }
    REQUIRE(started);
    CHECK_FALSE(s.busy);
    CHECK(s.failed);
    CHECK(s.written == 0);
    CHECK(s.error == "File too large"); // the system's words for this refusal; ENOSPC is "the disk is full"
    CHECK(soon([&] { return namesIn(renders) == std::vector<std::string> {"Untitled_01_01_1.wav"}; }));
    CHECK(fs::file_size(renders / "Untitled_01_01_1.wav") == size);
}

TEST_CASE("Frame area: a batch starts only with room for all of its files", "[render][room]")
{
    StickRig rig("no-room");
    rig.request.destination = 0;
    const auto renders = rig.dir / "data" / "RenderedAudio";
    // What a power cut left of an earlier render goes; the user's files stay.
    fs::create_directories(renders);
    std::ofstream(renders / "Old_ARR_1.wav.tmp-12-0123abcd") << "x";
    std::ofstream(renders / "mine.wav") << "x";
    REQUIRE(rig.host->start(rig.request));
    rig.run(99);
    CHECK(namesIn(renders) == std::vector<std::string> {"Untitled_01_01_1.wav", "Untitled_01_01_T03_1.wav", "mine.wav"});

    app::Document::Config full;
    full.dataDir = "/proc/self/driftos"; // /proc has no free space; qemu-arm puts the sysroot's folder in place of /proc
    full.autosave = false;
    app::Document doc(full);
    doc.bus().replaceProject(model::newProject());
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
    gui::screens::RenderRequest req;
    req.mix = true;
    REQUIRE(host.start(req)); // a drive can take seconds to say how much is free: not asked here
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        nextFrame(router, frame);
    CHECK_FALSE(host.status().busy);
    CHECK(host.status().failed);
    CHECK(host.status().written == 0);
    CHECK(host.status().error == "Not enough space: 33 MB needed, 0 MB free");
}

// A stick can take seconds for a write, and whoever waits for it stands still.
TEST_CASE("Frame area: a drive that does not answer holds up the render, not the screen", "[render][slow-drive]")
{
    if (! slowdrive::Hold::works())
        SKIP("the drive cannot be held up here");
    StickRig rig("slow-writes");
    rig.request.destination = 0;
    rig.request.tracks = 0;
    rig.request.repeats = 10; // 20 s: more than may wait to be written
    const auto renders = rig.dir / "data" / "RenderedAudio";
    const auto& s = rig.host->status();
    slowdrive::Hold drive;
    REQUIRE(rig.host->start(rig.request));
    int still = 0;
    for (int frame = 0; frame < 10000 && still < 50; ++frame)
    {
        const auto before = s.fraction;
        nextFrame(rig.router, frame);
        still = s.fraction > before || drive.waiting() == 0 ? 0 : still + 1;
    }
    CHECK(still == 50);
    CHECK(s.busy);
    CHECK(s.written == 0);
    CHECK(s.fraction > 0.5f);
    CHECK(s.fraction < 0.75f); // it pauses: what waits takes no more memory

    rig.host->cancel();
    rig.router.frame(0);
    CHECK_FALSE(s.busy); // at once, whatever the drive does
    CHECK(s.cancelled);
    CHECK(drive.waiting() == 1);
    REQUIRE(rig.host->start(rig.request)); // the next batch follows
    for (int frame = 0; frame < 20; ++frame)
        nextFrame(rig.router, frame);
    CHECK(s.busy);
    CHECK(namesIn(renders).size() == 1); // still the cancelled one's

    drive.release();
    rig.run(99);
    CHECK_FALSE(s.busy);
    CHECK_FALSE(s.failed);
    CHECK(s.written == 1);
    CHECK(soon([&] { return namesIn(renders) == std::vector<std::string> {"Untitled_01_01_1.wav"}; }));
    CHECK(fs::file_size(renders / "Untitled_01_01_1.wav") == 44 + 10 * 88200 * 6);
    CHECK(drive.ownCalls() == 0); // the screen's thread asked nothing of the drive
}

TEST_CASE("Frame area: a file that takes long to complete does not hold up the screen", "[render][slow-drive]")
{
    if (! slowdrive::Hold::works())
        SKIP("the drive cannot be held up here");
    const int destination = GENERATE(0, 1);
    const bool normalize = GENERATE(false, true);
    CAPTURE(destination, normalize);
    StickRig rig("slow-end");
    rig.request.destination = destination;
    rig.router.values().set("render.normalize", 0, normalize ? 1 : 0);
    if (destination == 1)
        rig.choose();
    const auto renders = destination == 1 ? rig.stick() / "PIONEER DJ SAMPLER" / "RenderedAudio" : rig.dir / "data" / "RenderedAudio";
    const auto& s = rig.host->status();
    slowdrive::Hold drive(slowdrive::What::Syncs);
    REQUIRE(rig.host->start(rig.request));
    for (int frame = 0; frame < 10000 && drive.waiting() == 0; ++frame)
        nextFrame(rig.router, frame);
    REQUIRE(drive.waiting() == 1);
    for (int frame = 0; frame < 50; ++frame)
        nextFrame(rig.router, frame);
    CHECK(s.busy);
    CHECK(s.written == 0); // not before it is on the medium
    CHECK(s.index == 0);
    const bool cancel = GENERATE(false, true);
    CAPTURE(cancel);
    if (cancel)
    {
        rig.host->cancel();
        rig.router.frame(0);
        CHECK_FALSE(s.busy);
        drive.release();
        CHECK(soon([&] { return namesIn(renders).empty(); })); // it does not get its name after all
        CHECK(s.written == 0);
    }
    else
    {
        drive.release();
        rig.run(99);
        CHECK_FALSE(s.busy);
        CHECK_FALSE(s.failed);
        CHECK(s.written == 2);
        CHECK(namesIn(renders) == std::vector<std::string> {"Untitled_01_01_1.wav", "Untitled_01_01_T03_1.wav"});
    }
    CHECK(drive.ownCalls() == 0);
}
