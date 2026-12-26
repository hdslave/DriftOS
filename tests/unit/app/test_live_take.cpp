// Takes keep their track (app/views/track/Sampling.cpp): an edit that would replace a slot holding an unsaved take, or
// one a take is on its way to, is refused — the Frame area's swaps, pastes and deletes, and the undo or redo of one;
// a take whose track plays another sample since is no longer that track's; LIVE SAMPLING's UNLOAD puts back the
// track's sample from before the take; OPEN / CREATE NEW wait for a take still armed, recording or finishing, and a new
// project forgets the takes that have landed (their files stay in Recordings/).
// No engine: the tests publish the capture hub's status as the SamplingStage and the LiveSampler would.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "services/store/Bundle.h"
#include "app/SampleHost.h"
#include "dsp/SampleBuffer.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/sampling/SamplingView.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/Locations.h"
#include "model/Project.h"
#include "HeldWorkers.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace cap = base::capture;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("live-take-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

// The Frame and Track areas on one bus, as the app registers them.
struct Rig
{
    explicit Rig(const fs::path& lib, edit::CommandBus* external = nullptr, app::Document* doc = nullptr,
                 std::shared_ptr<const app::SavePlace> place = {})
        : samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; }, doc ? doc->bootUsbRoot() : fs::path {}, {},
                  std::move(place))
    {
        ctx.bus = external != nullptr ? external : &own;
        ctx.samples = &samples;
        ctx.document = doc;
        app::registerAreas(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0)
    {
        const bool ok = router.command({id, a, b, c});
        if (ok && id == "live.arm")
            armIds[static_cast<std::size_t>(b & 15)] = ++armsSent; // the session numbers its requests 1, 2, …
        return ok;
    }
    // The engine has every arm sent so far, taken or refused: each track's lane echoes its last one's id.
    void engineHasArms()
    {
        for (int t = 0; t < 16; ++t)
            lane(t).liveArmAck = armIds[static_cast<std::size_t>(t)];
    }
    cap::LiveLaneStatus& lane(int t) { return status().lane(t); }
    // The engine's next take number (CaptureStatus::lastLiveSeq), given to track t's lane.
    std::uint32_t nextSeq(int t)
    {
        auto& st = status();
        st.lastLiveSeq = st.lastLiveSeq + 1;
        lane(t).liveSeq = st.lastLiveSeq.load();
        return st.lastLiveSeq.load();
    }
    edit::CommandBus& bus() { return *ctx.bus; }
    const model::Track& track(int scene, int t)
    {
        return bus().project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
    }
    const gui::screens::SamplingView& view()
    {
        const auto* v = static_cast<const gui::screens::SamplingView*>(router.view("sampling"));
        REQUIRE(v != nullptr);
        return *v;
    }
    cap::CaptureStatus& status()
    {
        REQUIRE(view().hub != nullptr);
        return const_cast<cap::CaptureHub*>(view().hub)->status; // test only: the engine's side
    }
    void fillRing(bool stereoWithLoudMargins = false)
    {
        auto* hub = const_cast<cap::CaptureHub*>(view().hub);
        std::vector<float> block(4096), right(4096);
        for (int b = 0; b < 4; ++b)
        {
            for (std::size_t i = 0; i < block.size(); ++i)
            {
                const auto frame = b * 4096 + static_cast<int>(i);
                const double x = 0.01 * static_cast<double>(frame);
                const float gain = stereoWithLoudMargins && (frame < 2000 || frame >= 6000) ? 0.8f : 0.25f;
                block[i] = gain * static_cast<float>(std::sin(x));
                right[i] = 0.5f * block[i];
            }
            hub->ring.write(block.data(), stereoWithLoudMargins ? right.data() : nullptr, 4096);
        }
    }
    // The frame hook, then the take decoded and assigned (the workers, the sample host's frame).
    void settle()
    {
        router.frame(0);
        samples.workers().drain();
        samples.frame();
        router.frame(0);
    }
    // A finished SAMPLING take on (scene, track).
    void sampleTake(int scene, int t)
    {
        REQUIRE(cmd("sampling.record", t, scene));
        endTake(scene, t);
    }
    void endTake(int scene, int t)
    {
        fillRing();
        auto& st = status();
        st.takeStart = 100;
        st.takeEnd = 10100;
        st.takeTrack = t;
        st.takeScene = scene;
        st.takeChannels = 1;
        st.takeSeq = st.takeSeq + 1;
        st.state = static_cast<std::int32_t>(cap::RecState::Done);
        settle();
    }
    // LIVE SAMPLING armed on (scene, track), as the engine reports it.
    void arm(int scene, int t, bool stereoWithLoudMargins = false)
    {
        REQUIRE(cmd("live.screen", 1));
        REQUIRE(cmd("live.arm", scene, t));
        fillRing(stereoWithLoudMargins);
        auto& l = lane(t);
        l.liveTrack = t;
        l.liveScene = scene;
        l.liveState = static_cast<std::int32_t>(cap::LiveState::Armed);
        armed = t;
        engineHasArms();
        router.frame(0);
    }
    // The armed live take complete, and on its track.
    void finishLive(bool stereo = false)
    {
        auto& st = status();
        auto& l = lane(armed);
        l.liveStart = 2000;
        l.liveLength = 4000;
        l.liveMargin = 500;
        st.ringChannels = stereo ? 2 : 1;
        const auto seq = nextSeq(armed);
        l.liveState = static_cast<std::int32_t>(cap::LiveState::Done);
        st.writeFinished({seq, 2000, 4000, 500, armed, l.liveScene.load(), stereo ? 2 : 1, 0, 0, 120.0f});
        settle();
    }
    // The engine's record of a finished take (as LiveSampler::afterWrite writes it), the live state Done.
    void finished(std::int64_t start, std::int64_t length, int t, int channels = 2, float bpm = 120.0f)
    {
        const auto seq = nextSeq(t);
        auto& l = lane(t);
        l.liveTrack = t;
        l.liveScene = 0;
        l.liveState = static_cast<std::int32_t>(cap::LiveState::Done);
        status().writeFinished({seq, start, length, 500, t, 0, channels, 0, 0, bpm});
    }
    // Another sample onto a track (as BROWSE loads one).
    bool load(int scene, int t, const std::string& id)
    {
        domain::SampleLoad l;
        l.ref.id = id;
        l.ref.path = "$Lib/Samples/" + id + ".wav";
        l.ref.name = id;
        l.frames = 2000;
        return domain::assignSample(bus(), scene, t, l);
    }

    edit::CommandBus own;
    app::SampleHost samples;
    app::AppContext ctx;
    app::UiRouter router;
    std::uint32_t armsSent = 0;
    std::array<std::uint32_t, 16> armIds {}; // each track's last arm sent
    int armed = 0;                           // arm()'s track: finishLive's
};
} // namespace

TEST_CASE("live take: swaps, pastes and deletes that would replace an unsaved take's track are refused")
{
    Rig r(scratch("unsaved"));
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    const auto take = r.track(0, 1).playback.sample;
    REQUIRE_FALSE(take.empty());
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    REQUIRE(r.load(0, 5, "other"));

    CHECK_FALSE(r.cmd("scene.swap", 0, 2)); // the take's scene
    CHECK_FALSE(r.cmd("scene.swap", 3, 0));
    REQUIRE(r.cmd("track.copy", 0, 5, 1));
    CHECK_FALSE(r.cmd("track.paste", 0, 1, 1)); // onto the take's track
    CHECK_FALSE(r.cmd("track.delete", 0, 1, 1));
    CHECK_FALSE(r.cmd("scene.delete", 0));
    REQUIRE(r.cmd("scene.copy", 4));
    CHECK_FALSE(r.cmd("scene.paste", 0));
    CHECK(r.track(0, 1).playback.sample == take); // still the take, on its track
    CHECK(r.track(0, 5).playback.sample == "other");

    // Other slots are not held: a paste onto another track of the scene, a swap of other scenes.
    REQUIRE(r.cmd("track.copy", 0, 5, 1));
    CHECK(r.cmd("track.paste", 0, 6, 1));
    CHECK(r.track(0, 6).playback.sample == "other");
    CHECK(r.cmd("scene.swap", 3, 4));

    // Saved (the leave question's SAVE…): the track is an ordinary one again.
    REQUIRE(r.cmd("sampling.keep", 1, 0));
    CHECK(r.cmd("scene.swap", 0, 2));
    CHECK(r.track(2, 1).playback.sample == take);
}

TEST_CASE("live take: an armed or recording take holds its slot, also against undo and redo")
{
    Rig r(scratch("pending"));
    REQUIRE(r.load(0, 3, "first"));
    REQUIRE(r.cmd("scene.swap", 0, 2)); // a swap in the history, made before the take
    r.arm(2, 3);                        // scene 3 (index 2) now holds what was scene 1
    CHECK_FALSE(r.bus().undo());        // undoing the swap would move the armed take's track away
    CHECK(r.track(2, 3).playback.sample == "first");
    CHECK_FALSE(r.cmd("scene.swap", 2, 5));
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Recording);
    r.router.frame(0);
    CHECK_FALSE(r.cmd("track.delete", 2, 3, 0));
    REQUIRE(r.cmd("live.disarm", 2, 3));
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Idle); // stopped before any take
    r.router.frame(0);
    REQUIRE(r.bus().undo()); // nothing on its way any more
    CHECK(r.track(0, 3).playback.sample == "first");

    // Redo: the swap waits in the redo history while a take is armed on its scene.
    r.arm(0, 3);
    CHECK_FALSE(r.bus().redo());
    CHECK(r.track(0, 3).playback.sample == "first");
    REQUIRE(r.cmd("live.disarm", 0, 3));
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Idle);
    r.router.frame(0);
    CHECK(r.bus().redo());
    CHECK(r.track(2, 3).playback.sample == "first");

    // The arm sent but not reported by the engine yet holds the slot too.
    REQUIRE(r.cmd("live.arm", 2, 3));
    CHECK_FALSE(r.cmd("scene.swap", 2, 7));
}

TEST_CASE("live take: a take finished in the engine holds its slot before the next frame notes it, also once the "
          "next take is armed")
{
    Rig r(scratch("finished-gap"));
    REQUIRE(r.load(0, 5, "other"));
    r.arm(0, 3);
    REQUIRE(r.cmd("track.copy", 0, 5, 1));
    // The engine: track 4's take complete and, REC again, track 7 armed; no frame since.
    auto& st = r.status();
    st.writeFinished({r.nextSeq(3), 2000, 4000, 500, 3, 0});
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    r.lane(6).liveScene = 0;
    r.lane(6).liveState = static_cast<std::int32_t>(cap::LiveState::Armed);
    CHECK_FALSE(r.cmd("track.paste", 0, 3, 1));
    CHECK(r.cmd("track.paste", 0, 7, 1)); // a slot nothing is on its way to
    r.settle();                           // noted and, its trailing beat in the ring, built
    CHECK(r.view().liveTrack == 3);
    CHECK(r.view().liveUnsaved);
    CHECK_FALSE(r.cmd("track.paste", 0, 6, 1)); // the armed take's slot
}

TEST_CASE("live take: takes that finish between two frames are all built, oldest first, each with its own channels")
{
    Rig r(scratch("two-finished"));
    r.arm(0, 3); // the ring: 16,384 frames
    r.finished(2000, 4000, 3, 1); // a mono input's
    r.finished(8000, 4000, 4, 2); // another track's, a stereo input's, finished too before the app's next frame
    r.status().ringChannels = 2;
    r.settle();
    CHECK(r.view().liveTrack == 4); // the newest is the live take now
    CHECK((r.view().unsaved >> 3 & 1u) == 1u);
    CHECK((r.view().unsaved >> 4 & 1u) == 1u);
    const auto* first = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3});
    const auto* second = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {4});
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first->frames == 4000 + 2 * 500);
    CHECK(first->channels == 1);
    CHECK(second->frames == 4000 + 2 * 500);
    CHECK(second->channels == 2);
}

TEST_CASE("live take: with the sample host on an engine, takes built in one frame all land on their tracks, though "
          "each assignment re-syncs every track from the model; a take whose load a new choice of its track "
          "superseded no longer holds the project")
{
    const auto lib = scratch("resync");
    Rig r(lib);
    app::EngineHost host {2, 0, 44100.0};
    r.samples.attach(host);
    r.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    struct Detach // before the engine goes, also when a check stops the test
    {
        Rig& rig;
        ~Detach()
        {
            rig.bus().setApplyHook({});
            rig.samples.detach();
        }
    } detach {r};
    host.sync().installProject(r.bus().project());
    r.arm(0, 3); // the ring: 16,384 frames
    r.finished(2000, 4000, 3, 1);
    r.finished(8000, 4000, 4, 2);
    r.settle();
    for (const int t : {3, 4})
    {
        CAPTURE(t);
        const auto& id = r.track(0, t).playback.sample;
        REQUIRE_FALSE(id.empty());
        const auto* ref = r.bus().project().sample(id);
        REQUIRE(ref != nullptr);
        CHECK(fs::path(ref->path).filename().string() == "bpm120_" + std::to_string(t - 3) + ".wav"); // built in order
        const auto* buffer = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {t});
        REQUIRE(buffer != nullptr);
        CHECK(buffer->frames == 4000 + 2 * 500);
    }
    // Track 6's take is built and decoding when a BROWSE load lands there: its load never arrives.
    r.finished(12000, 2000, 5, 2);
    r.router.frame(0);
    REQUIRE(r.samples.tracks().loading(base::SceneIndex {0}, base::TrackIndex {5}));
    CHECK((r.view().unsaved >> 5 & 1u) == 1u); // on its way
    CHECK_FALSE(r.ctx.projectChangeBlocked().empty());
    REQUIRE(r.load(0, 5, "other"));
    REQUIRE(r.samples.tracks().loading(base::SceneIndex {0}, base::TrackIndex {5})); // other.wav now
    CHECK((r.view().unsaved >> 5 & 1u) == 0u);
    CHECK(r.ctx.projectChangeBlocked().empty()); // the two takes that landed do not hold it either
    r.settle();
    CHECK(r.track(0, 5).playback.sample == "other");
    CHECK((r.view().unsaved >> 5 & 1u) == 0u);
}

TEST_CASE("live take: a take lands on its track looped, with TIME STRETCH on (the track's own, else MASTER TEMPO) and "
          "its tempo beside its file, which the track's slot reads; DISCARD puts the track's LOOP and TIME STRETCH "
          "back")
{
    const auto lib = scratch("lands-looped");
    Rig r(lib);
    r.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackStretch,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {4}),
                                                     static_cast<int>(model::StretchMode::Resample)));
    r.arm(0, 3); // the ring: 16,384 frames
    r.finished(2000, 4000, 3, 2, 120.0f);
    r.finished(8000, 4000, 4, 2, 93.5f);
    r.settle();
    CHECK(r.track(0, 3).playback.loop);
    CHECK(r.track(0, 3).playback.stretch == model::StretchMode::MasterTempo); // OFF before: MASTER TEMPO
    CHECK(r.track(0, 4).playback.loop);
    CHECK(r.track(0, 4).playback.stretch == model::StretchMode::Resample); // its own
    for (const auto& [t, bpm] : {std::pair {3, 120.0}, std::pair {4, 93.5}})
    {
        CAPTURE(t);
        const auto dat = lib / "Recordings" / (t == 3 ? "bpm120_0.wav.dat" : "bpm94_0.wav.dat"); // 93.5 rounds up
        std::ifstream in(dat, std::ios::binary);
        REQUIRE(in);
        std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<std::byte> bytes(raw.size());
        std::memcpy(bytes.data(), raw.data(), raw.size());
        const auto parsed = services::interop::sp16::parseWavDat(bytes);
        REQUIRE(parsed);
        CHECK(parsed.value().bpm == bpm);
        CHECK(parsed.value().sampleNum == 5000); // the take with its margins
        CHECK(parsed.value().bar == Catch::Approx(5000.0 / 44100.0 * bpm / 240.0));
        CHECK(r.samples.tracks().tempo(base::SceneIndex {0}, base::TrackIndex {t}).bpm == bpm); // TIME STRETCH's
    }
    REQUIRE(r.cmd("sampling.discard", 3, 0));
    CHECK_FALSE(r.track(0, 3).playback.loop);
    CHECK(r.track(0, 3).playback.stretch == model::StretchMode::Off);
    CHECK_FALSE(fs::exists(lib / "Recordings" / "bpm120_0.wav"));
    CHECK_FALSE(fs::exists(lib / "Recordings" / "bpm120_0.wav.dat")); // no tempo left for a later file
    CHECK(fs::exists(lib / "Recordings" / "bpm94_0.wav.dat"));
}

TEST_CASE("live take: a blocked tempo path is preserved and the new pair uses the next free name")
{
    const auto lib = scratch("blocked-sidecar");
    const auto reserved = lib / "Recordings" / "bpm120_0.wav.dat";
    fs::create_directories(reserved);
    Rig r(lib);
    r.arm(0, 3);
    r.finished(2000, 4000, 3, 2, 120.0f);
    r.settle();
    REQUIRE(fs::is_directory(reserved));
    CHECK_FALSE(fs::exists(lib / "Recordings" / "bpm120_0.wav"));
    CHECK(fs::is_regular_file(lib / "Recordings" / "bpm120_1.wav"));
    CHECK(fs::is_regular_file(lib / "Recordings" / "bpm120_1.wav.dat"));
    CHECK(r.samples.tracks().tempo(base::SceneIndex {0}, base::TrackIndex {3}).bpm == 120.0);
}

TEST_CASE("live take: a take without usable tempo lands looped with TIME STRETCH OFF, as recorded")
{
    const auto lib = scratch("no-sidecar");
    Rig r(lib);
    r.arm(0, 3);
    r.finished(2000, 4000, 3, 2, 0.0f);
    r.settle();
    REQUIRE(fs::exists(lib / "Recordings" / "bpm120_0.wav"));
    CHECK_FALSE(fs::is_regular_file(lib / "Recordings" / "bpm120_0.wav.dat"));
    CHECK(r.track(0, 3).playback.loop);
    CHECK(r.track(0, 3).playback.stretch == model::StretchMode::Off);
    CHECK_FALSE(r.samples.tracks().tempo(base::SceneIndex {0}, base::TrackIndex {3}).bpm > 0.0);
}

TEST_CASE("live take: takes that finish between two frames, the record slots wrapped, are built oldest first")
{
    const auto lib = scratch("slots-wrapped");
    Rig r(lib);
    r.arm(0, 3); // the ring: 16,384 frames
    for (int t = 0; t < 14; ++t)
        r.finished(2000, 4000, t);
    r.settle(); // built: the slots hold takes 1 … 14
    REQUIRE(r.view().liveTrack == 13);
    for (const int t : {14, 15, 0, 1}) // takes 15 … 18: the 16 slots wrap (17 and 18 replace 1 and 2)
        r.finished(2000, 4000, t);
    r.settle();
    CHECK(r.view().liveTrack == 1); // the newest, built last
    r.settle();
    std::vector<std::string> files; // each built once: one recording each, none twice
    for (const auto& e : fs::directory_iterator(lib / "Recordings"))
        if (e.path().extension() != ".dat") // the tempo beside each
            files.push_back(e.path().filename().string());
    std::sort(files.begin(), files.end());
    std::vector<std::string> want;
    for (int k = 0; k < 18; ++k)
        want.push_back("bpm120_" + std::to_string(k) + ".wav");
    std::sort(want.begin(), want.end());
    CHECK(files == want);
    for (const auto& name : files)
        CHECK(fs::exists(lib / "Recordings" / (name + ".dat")));
    for (int t = 0; t < 16; ++t)
    {
        CAPTURE(t);
        CHECK((r.view().unsaved >> t & 1u) == 1u);
        CHECK(r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {t}) != nullptr);
    }
}

TEST_CASE("live take: takes on several tracks are each built when they finish, whatever order they started in; each "
          "mono one is its own ring channel")
{
    const auto lib = scratch("out-of-order");
    Rig r(lib);
    REQUIRE(r.cmd("live.source", 11, model::input::kCodeLineL));
    REQUIRE(r.cmd("live.source", 12, model::input::kCodeLineR));
    r.arm(0, 11, true); // the ring: L at 1 × sin, R at 0.5 × sin
    REQUIRE(r.cmd("live.arm", 0, 12));
    r.lane(12).liveScene = 0;
    r.lane(12).liveState = static_cast<std::int32_t>(cap::LiveState::Armed);
    r.engineHasArms();
    // Both record; track 13's (started second) is the shorter and finishes first.
    const auto first = r.nextSeq(11);
    const auto second = r.nextSeq(12);
    r.lane(11).liveState = static_cast<std::int32_t>(cap::LiveState::Recording);
    r.lane(12).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    r.status().writeFinished({second, 2000, 2000, 500, 12, 0, 1, 0, 0, 120.0f, 0.0f, 1});
    r.settle();
    REQUIRE(r.view().liveTrack == 12);
    CHECK((r.view().liveTakes >> 12 & 1u) == 1u);
    CHECK_FALSE(r.cmd("track.delete", 0, 11, 1)); // track 12's take still on its way
    r.lane(11).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    r.status().writeFinished({first, 2000, 4000, 500, 11, 0, 1, 0, 0, 120.0f, 0.0f, 0});
    r.settle();
    CHECK(r.view().liveTrack == 11); // built too, though older than the take noted before it
    CHECK((r.view().liveTakes >> 11 & 1u) == 1u);
    CHECK((r.view().liveTakes >> 12 & 1u) == 1u);
    const auto* left = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {11});
    const auto* right = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {12});
    REQUIRE(left != nullptr);
    REQUIRE(right != nullptr);
    CHECK(left->channels == 1);
    CHECK(right->channels == 1);
    CHECK(left->frames == 4000 + 2 * 500);
    CHECK(right->frames == 2000 + 2 * 500);
    // Each is its own channel of the ring (fillRing: R is half of L): frame i of the file is ring frame 1500 + i.
    int wrong = 0;
    for (int i = 0; i < 3000; ++i)
    {
        const int frame = 1500 + i;
        const double gain = frame < 2000 || frame >= 6000 ? 0.8 : 0.25;
        const double l = gain * std::sin(0.01 * frame);
        if (std::abs(static_cast<double>(dsp::sampleAt(*left, 0, i)) - l) > 0.0001 ||
            std::abs(static_cast<double>(dsp::sampleAt(*right, 0, i)) - 0.5 * l) > 0.0001)
            ++wrong;
    }
    CHECK(wrong == 0);
    // Both are live takes of their own: NUDGE and NORMALIZE per track.
    CHECK((r.view().normalizeTracks >> 11 & 1u) == 1u);
    CHECK((r.view().normalizeTracks >> 12 & 1u) == 1u);
    REQUIRE(r.cmd("live.nudge", -100, 13)); // track 13's
    r.router.frame(0);
    CHECK(r.track(0, 12).playback.start == 400);
    CHECK(r.track(0, 11).playback.start == 500);
}

TEST_CASE("live take: REC again in a take's trailing beat holds the new slot until the engine has the arm; an arm the "
          "engine refused ends when the engine echoes it, before any take is built")
{
    Rig r(scratch("arm-request"));
    REQUIRE(r.load(0, 5, "other"));
    REQUIRE(r.cmd("track.copy", 0, 5, 1));
    r.arm(0, 3);
    // Track 4's take complete, REC for track 7 in its trailing beat; the engine has not taken the arm yet, and the
    // frame that builds track 4's take comes first.
    r.finished(2000, 4000, 3);
    REQUIRE(r.cmd("live.arm", 0, 6));
    r.settle();
    REQUIRE(r.view().liveTrack == 3);
    CHECK_FALSE(r.cmd("track.paste", 0, 6, 1)); // still on its way
    CHECK(r.cmd("live.disarm", 0, 6));
    CHECK(r.cmd("track.paste", 0, 6, 1));

    // REC while another take records: the engine refuses an arm of another input pair (one pair at a time). Its echo
    // ends the request at once, not the recording take's end.
    REQUIRE(r.cmd("live.arm", 0, 2));
    auto& st = r.status();
    const auto seq = r.nextSeq(2);
    r.lane(2).liveScene = 0;
    r.lane(2).liveState = static_cast<std::int32_t>(cap::LiveState::Recording);
    r.engineHasArms();
    r.settle();
    REQUIRE(r.cmd("live.arm", 0, 7));
    r.settle();
    CHECK_FALSE(r.cmd("track.paste", 0, 7, 1)); // on its way: the engine has not had it yet
    r.engineHasArms(); // refused: track 8's lane stays idle
    r.settle();
    CHECK(r.cmd("track.paste", 0, 7, 1));
    CHECK_FALSE(r.cmd("track.paste", 0, 2, 1)); // the recording take's own slot stays held
    st.writeFinished({seq, 8000, 4000, 500, 2, 0});
    r.lane(2).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    r.settle();
    REQUIRE(r.view().liveTrack == 2);

    // REC in the frame OVERDUB is sent: the status does not show the overdub yet, so the session sends the arm, and
    // the engine refuses it (an overdub armed). No take is recording to end the request: the echo does.
    REQUIRE(r.cmd("live.arm", 0, 4));
    r.settle();
    CHECK_FALSE(r.cmd("track.paste", 0, 4, 1));
    r.engineHasArms();
    r.settle();
    CHECK(r.cmd("track.paste", 0, 4, 1));
}

TEST_CASE("live take: a new project forgets a finished take that is not built yet")
{
    Rig r(scratch("queued-forget"));
    r.arm(0, 3); // the ring: 16,384 frames
    r.finished(20000, 4000, 3); // its trailing beat not in the ring yet
    r.settle();
    REQUIRE(r.view().liveTrack == -1);
    REQUIRE_FALSE(r.cmd("track.delete", 0, 3, 1)); // on its way
    static_cast<void>(r.bus().replaceProject(model::newProject()));
    r.bus().flush();
    r.fillRing(); // 32,768 frames: the take's end and its beat are in the ring now
    r.settle();
    CHECK(r.view().liveTrack == -1);
    CHECK(r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3}) == nullptr);
}

TEST_CASE("live take: UNLOAD puts back the track's sample from before the take; one that replaced the take stays")
{
    const auto lib = scratch("unload");
    {
        Rig r(lib);
        REQUIRE(r.load(0, 3, "before"));
        r.arm(0, 3);
        r.finishLive();
        const auto take = r.track(0, 3).playback.sample;
        REQUIRE(take != "before");
        REQUIRE(r.view().liveTrack == 3);
        REQUIRE(r.view().liveUnsaved);
        REQUIRE(r.cmd("live.unload", 0, 3));
        CHECK(r.track(0, 3).playback.sample == "before");
        CHECK(r.track(0, 3).playback.length == 2000);
        CHECK(fs::exists(lib / "Recordings" / "bpm120_0.wav")); // the take stays in Recordings/
        CHECK(r.view().liveTrack == -1);
        CHECK_FALSE(r.cmd("live.unload", 0, 3));
    }
    {
        // Another sample loaded onto the take's track: the live take is off it (no badge, no loop triggers), and
        // UNLOAD leaves that sample where it is.
        Rig r(scratch("displaced"));
        r.arm(0, 3);
        r.finishLive();
        REQUIRE(r.view().liveTrack == 3);
        REQUIRE(r.load(0, 3, "later"));
        r.router.frame(0);
        CHECK(r.view().liveTrack == -1);
        CHECK_FALSE(r.view().liveUnsaved);
        CHECK(r.view().unsaved == 0);
        CHECK_FALSE(r.cmd("live.unload", 0, 3));
        CHECK(r.track(0, 3).playback.sample == "later");
        CHECK(r.cmd("scene.swap", 0, 1)); // not held any more
    }
}

TEST_CASE("live take: a take whose track plays another sample since is not unsaved; DISCARD leaves that sample")
{
    Rig r(scratch("discard"));
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    REQUIRE(r.load(0, 1, "later"));
    r.router.frame(0);
    CHECK(r.view().unsaved == 0);
    CHECK_FALSE(r.cmd("sampling.discard", 1, 0));
    CHECK(r.track(0, 1).playback.sample == "later");
    CHECK(r.cmd("track.delete", 0, 1, 0)); // not held
}

// A project on disk with its PROJECT source, over the takes' rig.
struct ProjectRig
{
    explicit ProjectRig(const std::string& name) : dir(scratch(name)), doc(config(dir))
    {
        (void) doc.start(0);
        r.emplace(dir, &doc.bus(), &doc);
        const auto* view = static_cast<const gui::screens::ProjectView*>(r->router.view("project"));
        REQUIRE(view != nullptr);
        REQUIRE(view->source != nullptr);
        src = view->source;
        REQUIRE(create("First"));
        doc.bus().flush();
    }
    static app::Document::Config config(const fs::path& dir)
    {
        app::Document::Config c;
        c.dataDir = dir;
        c.autosave = false;
        return c;
    }
    bool create(const std::string& name)
    {
        bool ok = false;
        src->create(name, [&](bool k, std::string e) { ok = k, error = std::move(e); });
        return ok;
    }
    // OPEN's read is on the workers: `reading` runs before it is taken in.
    template <class Reading> bool open(const std::string& name, Reading reading)
    {
        gui::screens::ProjectEntry entry;
        entry.name = name;
        std::optional<bool> ok;
        src->open(entry, {}, [&](bool k, std::string e, std::vector<std::string>) { ok = k, error = std::move(e); });
        if (! ok)
            reading();
        r->samples.workers().drain();
        r->samples.frame();
        r->router.frame(0);
        REQUIRE(ok);
        return *ok;
    }
    bool open(const std::string& name)
    {
        return open(name, [] {});
    }
    bool importScene(int scene, const std::function<void()>& reading = {})
    {
        const auto packs = src->scenePacks();
        REQUIRE(packs.size() == 1);
        std::optional<bool> ok;
        src->importScene(packs.front(), [&](bool k, std::string e) { ok = k, error = std::move(e); }, scene);
        if (reading)
            reading();
        r->samples.workers().drain();
        REQUIRE(ok);
        return *ok;
    }

    fs::path dir;
    app::Document doc;
    std::optional<Rig> r;
    gui::screens::ProjectSource* src = nullptr;
    std::string error;
};
constexpr const char* kTakeRunning = "A take is armed or recording. Stop or finish it first";

TEST_CASE("live take: CREATE NEW waits only for a take still armed, recording or finishing; one that has landed stays "
          "in Recordings/ and the new project forgets it",
          "[take-project]")
{
    ProjectRig p("project");
    auto& r = *p.r;
    const auto refused = [&] {
        CHECK(p.src->blocked() == kTakeRunning); // what the screens ask before their question
        CHECK_FALSE(p.create("Second"));
        CHECK(p.error == kTakeRunning);
        CHECK(p.src->currentName() == "First");
    };
    CHECK(p.src->blocked().empty());
    r.arm(0, 3);
    refused();
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Recording);
    refused();
    r.finished(2000, 4000, 3, 2); // its trailing beat is in the ring, no frame has built it yet
    refused();
    r.router.frame(0); // written, and being read onto its track
    REQUIRE(r.samples.tracks().loading(base::SceneIndex {0}, base::TrackIndex {3}));
    refused();
    r.settle();
    const auto file = p.dir / "Recordings" / "bpm120_0.wav";
    REQUIRE(r.view().liveUnsaved);
    REQUIRE(fs::exists(file));
    CHECK(p.src->unsavedTakes());
    CHECK(p.src->blocked().empty());

    // An OVERDUB pass of the landed take that has ended and is not mixed yet is a take still finishing.
    r.lane(3).overdubSeq = 1;
    r.lane(3).overdubState = static_cast<std::int32_t>(cap::OverdubState::Done);
    refused();
    r.router.frame(0);
    CHECK(p.src->blocked().empty());

    REQUIRE(p.create("Second"));
    r.settle();
    CHECK(fs::exists(file));
    CHECK(fs::exists(p.dir / "Recordings" / "bpm120_0.wav.dat"));
    CHECK_FALSE(p.src->unsavedTakes());
    CHECK(r.view().unsaved == 0);
    CHECK(r.view().liveTrack == -1);
    CHECK(r.view().liveTakes == 0);
    CHECK_FALSE(r.cmd("live.saveAll"));
    CHECK(r.cmd("scene.swap", 0, 2)); // nothing holds the new project's track

    // A SAMPLING/EDIT take: the same rule.
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    CHECK(p.src->unsavedTakes());
    REQUIRE(p.create("Third"));
    r.settle();
    CHECK(fs::exists(p.dir / "Recordings" / "REC S01 T02 001.wav"));
    CHECK(r.view().unsaved == 0);
    CHECK_FALSE(r.cmd("sampling.discard", 1, 0));
}

TEST_CASE("live take: OPEN goes ahead over a landed take, whose saved project plays it when it is opened again",
          "[take-project]")
{
    ProjectRig p("project-open");
    auto& r = *p.r;
    REQUIRE(p.create("Second"));
    p.doc.bus().flush();
    r.arm(0, 3);
    r.finishLive();
    REQUIRE(r.view().liveUnsaved);
    const auto take = r.track(0, 3).playback.sample;
    REQUIRE_FALSE(take.empty());
    REQUIRE(p.doc.save());
    REQUIRE(p.src->unsavedTakes()); // SAVE of the project leaves the take's own mark
    REQUIRE(p.open("First"));
    CHECK(p.src->currentName() == "First");
    CHECK_FALSE(p.src->unsavedTakes());
    CHECK(r.track(0, 3).playback.sample.empty());
    CHECK(fs::exists(p.dir / "Recordings" / "bpm120_0.wav"));

    REQUIRE(p.open("Second"));
    CHECK(r.track(0, 3).playback.sample == take);
    CHECK(r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3}) != nullptr);
}

TEST_CASE("live take: a take that starts, or finishes, while OPEN reads keeps its project open", "[take-project]")
{
    ProjectRig p("project-open-race");
    auto& r = *p.r;
    REQUIRE(p.create("Second"));
    p.doc.bus().flush();
    SECTION("armed")
    {
        CHECK_FALSE(p.open("First", [&] { r.arm(0, 3); }));
        CHECK(p.error == kTakeRunning);
        CHECK(p.src->currentName() == "Second");
        CHECK(p.src->blocked() == kTakeRunning);
    }
    SECTION("a SAMPLING/EDIT take written, and being read onto its track")
    {
        CHECK_FALSE(p.open("First", [&] {
            REQUIRE(r.cmd("sampling.record", 1, 0));
            r.fillRing();
            auto& st = r.status();
            st.takeStart = 100;
            st.takeEnd = 10100;
            st.takeTrack = 1;
            st.takeScene = 0;
            st.takeSeq = st.takeSeq + 1;
            st.state = static_cast<std::int32_t>(cap::RecState::Done);
            r.router.frame(0);
            REQUIRE(r.samples.tracks().loading(base::SceneIndex {0}, base::TrackIndex {1}));
            CHECK(r.ctx.projectChangeBlocked() == kTakeRunning); // OPEN's read can end before the take's
        }));
        CHECK(p.src->currentName() == "Second");
        r.settle();
        CHECK((r.view().unsaved >> 1 & 1u) == 1u); // on its track, in the project it was recorded in
        CHECK(fs::exists(p.dir / "Recordings" / "REC S01 T02 001.wav"));
    }
}

TEST_CASE("live take: IMPORT SCENE waits only for a take in its scene, and says which", "[take-project]")
{
    ProjectRig p("project-import");
    auto& r = *p.r;
    bool exported = false;
    p.src->exportScene("Intro", [&](bool k, std::string e) { exported = k, p.error = std::move(e); });
    r.samples.workers().drain();
    INFO(p.error);
    REQUIRE(exported);

    r.arm(0, 3);
    constexpr const char* kArmed = "Stop or finish the take in SCENE 1 first";
    CHECK(p.src->importBlocked(0) == kArmed);
    CHECK(p.src->importBlocked() == kArmed); // the scene on screen
    CHECK_FALSE(p.importScene(0));
    CHECK(p.error == kArmed);
    CHECK(p.importScene(2)); // another scene: the take is not in its way
    r.finishLive();
    REQUIRE(r.view().liveUnsaved);
    const auto take = r.track(0, 3).playback.sample;
    constexpr const char* kUnsaved = "Save or unload the take in SCENE 1 first";
    CHECK(p.src->importBlocked(0) == kUnsaved);
    CHECK_FALSE(p.importScene(0));
    CHECK(p.error == kUnsaved);
    CHECK(r.track(0, 3).playback.sample == take);
    CHECK(p.src->importBlocked(4).empty());
    CHECK(p.importScene(4));

    REQUIRE(r.cmd("live.save"));
    CHECK_FALSE(p.importScene(0, [&] { r.arm(0, 5); })); // armed while the file was read
    CHECK(p.error == kArmed);
    REQUIRE(r.cmd("live.disarm", 0, 5));
    r.lane(5).liveState = static_cast<std::int32_t>(cap::LiveState::Idle);
    r.router.frame(0);
    CHECK(p.importScene(0));
    CHECK(r.track(0, 3).playback.sample != take);
    CHECK(fs::exists(p.dir / "Recordings" / "bpm120_0.wav"));
}

TEST_CASE("live take: leaving to the boot menu waits for a take on its way; a landed one gets the recovery copy's "
          "question",
          "[take-project]")
{
    int exits = 0;
    app::AppContext launcher;
    launcher.exitToBootmenu = [&] { ++exits; };
    Rig r(scratch("bootmenu"));
    app::GuiHost ui(r.bus(), nullptr, "", {}, launcher);
    ui.context().projectChangeBlocked = r.ctx.projectChangeBlocked; // this rig's takes
    const auto leave = [&] { ui.context().exitToBootmenu(); };
    r.arm(0, 3);
    leave();
    CHECK_FALSE(ui.shell().popupOpen());
    CHECK(exits == 0);
    r.finishLive();
    REQUIRE(r.view().liveUnsaved);
    REQUIRE(r.bus().dirty());
    leave();
    REQUIRE(ui.shell().popupOpen());
    CHECK(exits == 0);
    REQUIRE(ui.shell().textKey(gui::TextKey::Right)); // CANCEL → OK
    REQUIRE(ui.shell().textKey(gui::TextKey::Return));
    CHECK(exits == 1);
    r.bus().checkpoint(); // the project saved with the take on its track: nothing to ask
    leave();
    CHECK_FALSE(ui.shell().popupOpen());
    CHECK(exits == 2);
}

TEST_CASE("live take: NORMALIZE keeps the original and the selection and can be undone")
{
    const auto lib = scratch("normalize");
    Rig r(lib);
    r.arm(0, 3, true);
    r.finishLive(true);
    const auto original = r.track(0, 3).playback;
    REQUIRE((r.view().normalizeTracks >> 3 & 1u) == 1u);
    CHECK_FALSE(r.cmd("sampling.paulStretch", 3, 0)); // the unsaved take stays protected
    CHECK_FALSE(r.cmd("live.normalize", 3)); // track 3: no take there
    REQUIRE(r.cmd("live.normalize", 4));
    CHECK_FALSE(r.cmd("live.normalize", 4));
    r.samples.edits().drain(); // write the copy
    r.settle(); // decode and install
    r.settle();
    const auto& normalized = r.track(0, 3).playback;
    REQUIRE(normalized.sample != original.sample);
    CHECK(normalized.start == original.start);
    CHECK(normalized.length == original.length);
    CHECK(normalized.loopStart == original.loopStart);
    CHECK(r.view().liveUnsaved);
    CHECK(fs::exists(lib / "Recordings" / "bpm120_0.wav"));
    CHECK(fs::exists(lib / "Recordings" / "bpm120_0 NORM.wav"));
    CHECK(fs::exists(lib / "Recordings" / "bpm120_0 NORM.wav.dat")); // the take's tempo, as the original's
    CHECK(r.samples.tracks().tempo(base::SceneIndex {0}, base::TrackIndex {3}).bpm == 120.0);
    const auto* buffer = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3});
    REQUIRE(buffer != nullptr);
    REQUIRE(buffer->channels == 2);
    REQUIRE(buffer->frames == 5000);
    float peak = 0.0f, rightPeak = 0.0f, marginPeak = 0.0f;
    for (int i = 500; i < 4500; ++i)
    {
        peak = std::max(peak, std::abs(dsp::sampleAt(*buffer, 0, i)));
        rightPeak = std::max(rightPeak, std::abs(dsp::sampleAt(*buffer, 1, i)));
    }
    for (int i = 0; i < 500; ++i)
        marginPeak = std::max(marginPeak, std::abs(dsp::sampleAt(*buffer, 0, i)));
    CHECK(peak > 0.999f);
    CHECK(rightPeak == Catch::Approx(0.5).margin(0.001));
    CHECK(marginPeak == Catch::Approx(0.8).margin(0.001));
    r.bus().undo();
    r.router.frame(0);
    CHECK(r.track(0, 3).playback.sample == original.sample);
    CHECK(r.view().liveUnsaved);
}

namespace
{
// One engine block on the test's thread (the bridge's messages are applied at its start).
void runBlock(app::EngineHost& host, float level = 0.0f)
{
    std::vector<float> input(engine::kBlockFrames, level);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::array<const float*, engine::Engine::kInputs> in {};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = bufs[c].data();
    for (auto& i : in)
        i = input.data();
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    base::rt::ScopedRealtimeThread rt;
    host.engine().process(io);
}
} // namespace

TEST_CASE("live take: RETRO (knob 5) reaches the live sampler and, with LIVE SAMPLING open, starts the capture ring "
          "before REC")
{
    using gui::screens::kLiveRetro;
    Rig rig(scratch("retro"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    CHECK(rig.view().settings[kLiveRetro] == 0.0f); // OFF by default

    // RETRO off: LIVE SAMPLING meters input without allocating the capture ring.
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.view().hub != nullptr);
    CHECK(rig.view().hub->ring.capacity() == 0);
    runBlock(host, 0.5f); // the engine reads the preceding block's device input
    runBlock(host, 0.5f);
    CHECK(rig.status().peakL == Catch::Approx(0.5f));
    CHECK(rig.status().peakR == Catch::Approx(0.5f));

    // RETRO on: the ring at once, in the engine and filling, so the bars before REC are in it; the sampler is told.
    REQUIRE(rig.cmd("sampling.set", kLiveRetro, 1));
    CHECK(rig.view().settings[kLiveRetro] == 1.0f);
    REQUIRE(rig.view().hub != nullptr);
    runBlock(host);
    CHECK(host.engine().sampling().hub() == rig.view().hub);
    CHECK(rig.view().hub->ring.head() == engine::kBlockFrames);
    CHECK(host.engine().sampling().lane(0).retro());
    CHECK(host.engine().sampling().lane(15).retro()); // every track's lane

    // Off again: the sampler is told; the ring stays (as after any REC).
    REQUIRE(rig.cmd("sampling.set", kLiveRetro, 0));
    runBlock(host);
    CHECK_FALSE(host.engine().sampling().lane(0).retro());
    CHECK(rig.view().hub != nullptr);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: Sampling/Edit meters before recording and upgrades the ring when REC starts")
{
    Rig rig(scratch("meter-before-recording"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(rig.cmd("sampling.screen", 1));
    REQUIRE(rig.view().hub != nullptr);
    CHECK(rig.view().hub->ring.capacity() == 0);
    runBlock(host, 0.25f); // the engine reads the preceding block's device input
    runBlock(host, 0.25f);
    CHECK(rig.status().peakL == Catch::Approx(0.25f));
    CHECK(rig.status().peakR == Catch::Approx(0.25f));

    REQUIRE(rig.cmd("sampling.record", 0, 0));
    runBlock(host, 0.25f);
    CHECK(rig.view().hub->ring.head() == engine::kBlockFrames);
    CHECK(rig.status().state == static_cast<std::int32_t>(cap::RecState::Recording));
}

TEST_CASE("live take: RETRO set with LIVE SAMPLING closed starts the capture ring when it opens")
{
    using gui::screens::kLiveRetro;
    Rig rig(scratch("retro-closed"));
    REQUIRE(rig.cmd("sampling.set", kLiveRetro, 1));
    CHECK(rig.view().hub == nullptr); // closed: no ring yet
    REQUIRE(rig.cmd("live.screen", 1));
    CHECK(rig.view().hub != nullptr);
    REQUIRE(rig.cmd("live.screen", 0));
}

namespace
{
constexpr std::int64_t kBeatFrames = 22050;          // one beat at 120 BPM, 44.1 kHz
constexpr std::int64_t kBarFrames = 4 * kBeatFrames; // REC LENGTH 1 BAR (the default)

// LINE IN for the end-to-end takes: one level a beat, 40 levels (10 bars, more than an 8-bar take and its margins), so
// a take's frames tell where they came from.
float marker(std::int64_t frame)
{
    return 0.02f * static_cast<float>(1 + (frame / kBeatFrames) % 40);
}

// One engine block with LINE IN L = R = marker(frame of the first block + i); frame advances by the block.
void runMarked(app::EngineHost& host, std::int64_t& frame)
{
    std::vector<float> line(engine::kBlockFrames), silence(engine::kBlockFrames);
    for (int i = 0; i < engine::kBlockFrames; ++i)
        line[static_cast<std::size_t>(i)] = marker(frame + i);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::array<const float*, engine::Engine::kInputs> in {};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = bufs[c].data();
    for (auto& i : in)
        i = silence.data();
    in[model::input::kInLineL] = line.data();
    in[model::input::kInLineR] = line.data();
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    {
        base::rt::ScopedRealtimeThread rt;
        host.engine().process(io);
    }
    frame += engine::kBlockFrames;
}

struct RetroRun
{
    std::int64_t retroFrame = 0, armFrame = 0, builtFrame = -1, start = 0, length = 0, margin = 0, latency = 0;
};

// The transport plays from the first block; RETRO goes on (the ring starts) at retroAt, REC is pressed at armAt;
// blocks run, with the frame hook after each, until the take is on track 4 (or 3 bars after REC). retro false: RETRO
// stays off and the ring starts with REC (the first arm allocates it); retroFrame is then the arm's frame. length:
// REC LENGTH's setting (live.length, the live sampler's index: 0 = 1/4 BEAT … 7 = 32 BEATS; 4 = 4 BEATS, the default).
RetroRun retroTake(Rig& rig, app::EngineHost& host, std::int64_t retroAt, std::int64_t armAt, bool retro = true,
                   int length = 4)
{
    RetroRun r;
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, length));
    std::int64_t frame = 0;
    while (frame < retroAt)
        runMarked(host, frame);
    r.retroFrame = frame; // the ring's frame 0 is this input frame
    if (retro)
        REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, 1));
    while (frame < armAt)
        runMarked(host, frame);
    r.armFrame = frame;
    if (! retro)
        r.retroFrame = frame;
    REQUIRE(rig.cmd("live.arm", 0, 3));
    while (frame < armAt + 3 * kBarFrames && r.builtFrame < 0)
    {
        runMarked(host, frame);
        rig.settle();
        if (rig.view().liveTrack == 3 && rig.view().liveUnsaved)
            r.builtFrame = frame;
    }
    const auto& l = rig.status().lane(3);
    r.start = l.liveStart.load();
    r.length = l.liveLength.load();
    r.margin = l.liveMargin.load();
    r.latency = rig.status().latency.load();
    return r;
}

// Frames of the take on track 4 (or `track` + 1) that are not the input frame first + j (silence before the ring's
// first frame, ring).
std::int64_t misplaced(Rig& rig, std::int64_t first, std::int64_t ring, std::int64_t& frames, int track = 3)
{
    const auto* b = rig.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {track});
    REQUIRE(b != nullptr);
    frames = b->frames;
    std::int64_t bad = 0;
    for (std::int64_t j = 0; j < b->frames; ++j)
        for (int c = 0; c < b->channels; ++c)
            if (std::abs(dsp::sampleAt(*b, c, j) - (first + j < ring ? 0.0f : marker(first + j))) > 2e-3f)
                ++bad;
    return bad;
}
} // namespace

TEST_CASE("live take: a RETRO take through the engine grabs the latest completed bar, frame-exact, with a "
          "beat either side")
{
    Rig rig(scratch("retro-engine"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    // RETRO on from the first block (the ring starts with the transport); REC halfway through the third bar.
    const auto r = retroTake(rig, host, 0, 2 * kBarFrames + kBarFrames / 2);
    REQUIRE(r.builtFrame > 0);
    CAPTURE(r.armFrame, r.builtFrame, r.start, r.length, r.margin, r.latency);
    CHECK(r.length == kBarFrames);
    CHECK(r.margin == kBeatFrames);
    // The window ends at the preceding bar line, with the input latency compensated.
    CHECK(r.start + r.length - r.latency == 2 * kBarFrames);
    CHECK(r.start < r.armFrame);
    // The trailing beat is already buffered when REC is pressed.
    CHECK(r.builtFrame >= r.armFrame);
    CHECK(r.builtFrame < r.armFrame + 2 * engine::kBlockFrames);
    // The take on the track: the margin, the window and the margin, every frame from where the ring says.
    // LINE IN reaches the ring one block late (the latency compensated above), so the take is what the transport
    // played: the bar before the bar line, a beat either side.
    REQUIRE(r.retroFrame == 0);
    REQUIRE(r.latency == engine::kBlockFrames);
    std::int64_t frames = 0;
    CHECK(misplaced(rig, kBarFrames - kBeatFrames, 0, frames) == 0);
    CHECK(frames == r.length + 2 * r.margin);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: REC LENGTH 8 BARS through the engine is the 8 bars that end at the next bar line, frame-exact")
{
    Rig rig(scratch("retro-8-bars"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    // RETRO on from the first block; REC halfway through the ninth bar: the window is bars 2 … 9.
    const auto r = retroTake(rig, host, 0, 8 * kBarFrames + kBarFrames / 2, true, 7);
    REQUIRE(r.builtFrame > 0);
    CAPTURE(r.armFrame, r.builtFrame, r.start, r.length, r.margin, r.latency);
    CHECK(r.length == 8 * kBarFrames);
    CHECK(rig.status().lane(3).liveBars.load() == 8.0f);
    CHECK(r.start + r.length - r.latency == 9 * kBarFrames);
    std::int64_t frames = 0;
    CHECK(misplaced(rig, kBarFrames - kBeatFrames, 0, frames) == 0);
    CHECK(frames == r.length + 2 * r.margin);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: REC again in a finished take's trailing beat keeps that take; the next take records too; REC "
          "from another input pair while it records is refused and holds no slot")
{
    Rig rig(scratch("rec-twice"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(rig.load(0, 5, "other")); // for a paste
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    while (frame < kBarFrames / 2)
        runMarked(host, frame);
    const auto ring = frame; // RETRO off: the first REC starts the ring (its first frame is LINE IN's a block earlier)
    REQUIRE(rig.cmd("live.arm", 0, 3)); // 1 BAR on track 4: the second bar
    const auto state = [&](int t) { return static_cast<cap::LiveState>(rig.status().lane(t).liveState.load()); };
    while (frame < 3 * kBarFrames && state(3) != cap::LiveState::Done)
    {
        runMarked(host, frame);
        rig.settle();
    }
    REQUIRE(state(3) == cap::LiveState::Done);
    runMarked(host, frame);
    rig.settle();
    REQUIRE(rig.view().liveTrack != 3); // complete, in its trailing beat: not built yet
    // REC again, for track 5: the next take arms at once; the finished one's slot is still held.
    REQUIRE(rig.cmd("live.arm", 0, 4));
    runMarked(host, frame);
    rig.settle();
    CHECK(state(4) == cap::LiveState::Armed);
    REQUIRE(rig.cmd("track.copy", 0, 5, 1));
    CHECK_FALSE(rig.cmd("track.paste", 0, 3, 1));
    CHECK(rig.cmd("track.paste", 0, 7, 1)); // another track takes the paste
    // Both are built: track 4's a beat after its bar, while track 5's is still armed (not when that one ends);
    // track 5's (the bar after the next bar line) a beat after its own bar.
    std::int64_t firstBuilt = -1;
    bool refused = false;
    while (frame < 6 * kBarFrames && ! (rig.view().liveTrack == 4 && rig.view().liveUnsaved))
    {
        if (! refused && state(4) == cap::LiveState::Recording)
        {
            // REC for track 7, its SOURCE USB 1/2, while track 5's take records from LINE IN: refused (tracks record
            // at once from one input pair), nothing sent, its slot free.
            REQUIRE(rig.cmd("live.source", 6, model::input::kCodeUsbFirst));
            CHECK_FALSE(rig.cmd("live.arm", 0, 6));
            CHECK(rig.cmd("track.paste", 0, 6, 1));
            runMarked(host, frame);
            rig.settle();
            CHECK(state(4) == cap::LiveState::Recording);
            CHECK(state(6) == cap::LiveState::Idle);
            refused = true;
        }
        runMarked(host, frame);
        rig.settle();
        if (firstBuilt < 0 && rig.view().liveTrack == 3)
            firstBuilt = frame;
    }
    CHECK(refused);
    CAPTURE(firstBuilt);
    CHECK(firstBuilt >= 2 * kBarFrames + kBeatFrames);
    CHECK(firstBuilt <= 2 * kBarFrames + kBeatFrames + 3 * engine::kBlockFrames);
    REQUIRE(rig.view().liveTrack == 4);
    CHECK((rig.view().unsaved >> 3 & 1u) == 1u); // the first take is still an unsaved take of its track
    std::int64_t frames = 0;
    CHECK(misplaced(rig, kBarFrames - kBeatFrames, ring - engine::kBlockFrames, frames, 3) == 0);
    CHECK(frames == kBarFrames + 2 * kBeatFrames);
    CHECK(misplaced(rig, 3 * kBarFrames - kBeatFrames, ring - engine::kBlockFrames, frames, 4) == 0);
    CHECK(frames == kBarFrames + 2 * kBeatFrames);
    REQUIRE(rig.cmd("live.screen", 0));
}

namespace
{
// One engine block with LINE IN L = marker(frame + i), R = −0.5 × that: each channel tells its own side.
void runSplit(app::EngineHost& host, std::int64_t& frame)
{
    std::vector<float> left(engine::kBlockFrames), right(engine::kBlockFrames), silence(engine::kBlockFrames);
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        left[static_cast<std::size_t>(i)] = marker(frame + i);
        right[static_cast<std::size_t>(i)] = -0.5f * marker(frame + i);
    }
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::array<const float*, engine::Engine::kInputs> in {};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = bufs[c].data();
    for (auto& i : in)
        i = silence.data();
    in[model::input::kInLineL] = left.data();
    in[model::input::kInLineR] = right.data();
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    {
        base::rt::ScopedRealtimeThread rt;
        host.engine().process(io);
    }
    frame += engine::kBlockFrames;
}
} // namespace

TEST_CASE("live take: LINE IN L on track 12 and LINE IN R on track 13, both REC'd, record at once through the engine: "
          "two mono takes, each its own side, frame-exact; a stereo track beside them records both sides")
{
    Rig rig(scratch("split-inputs"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("live.source", 11, model::input::kCodeLineL));
    REQUIRE(rig.cmd("live.source", 12, model::input::kCodeLineR));
    std::int64_t frame = 0;
    while (frame < kBarFrames / 2)
        runSplit(host, frame);
    const auto ring = frame; // RETRO off: the first REC starts the ring (its first frame is LINE IN's a block earlier)
    REQUIRE(rig.cmd("live.arm", 0, 11)); // both in the same half bar: both take the second bar (1 BAR)
    REQUIRE(rig.cmd("live.arm", 0, 12));
    REQUIRE(rig.cmd("live.arm", 0, 4)); // track 5: LINE IN (stereo), the same pair
    const auto state = [&](int t) { return static_cast<cap::LiveState>(rig.status().lane(t).liveState.load()); };
    runSplit(host, frame);
    rig.settle();
    CHECK(state(11) == cap::LiveState::Armed);
    CHECK(state(12) == cap::LiveState::Armed);
    CHECK(state(4) == cap::LiveState::Armed);
    // Another pair while they are on their way: refused in the session, nothing sent.
    REQUIRE(rig.cmd("live.source", 7, model::input::kCodeUsbFirst + 1));
    CHECK_FALSE(rig.cmd("live.arm", 0, 7));
    CHECK_FALSE(rig.cmd("live.source", 11, model::input::kCodeLineR)); // fixed while its take is on its way
    CHECK(rig.view().liveSources[11] == model::input::kCodeLineL);
    CHECK(rig.view().liveSources[12] == model::input::kCodeLineR);
    const auto built = [&](int t) { return (rig.view().liveTakes >> t & 1u) == 1u; };
    while (frame < 4 * kBarFrames && ! (built(11) && built(12) && built(4)))
    {
        runSplit(host, frame);
        rig.settle();
    }
    REQUIRE(built(11));
    REQUIRE(built(12));
    REQUIRE(built(4));
    CHECK(state(7) == cap::LiveState::Idle);
    for (const int t : {11, 12, 4})
    {
        CAPTURE(t);
        CHECK(rig.status().lane(t).liveStart.load() == rig.status().lane(11).liveStart.load()); // the same bar
        const auto* b = rig.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {t});
        REQUIRE(b != nullptr);
        CHECK(b->channels == (t == 4 ? 2 : 1));
        CHECK(b->frames == kBarFrames + 2 * kBeatFrames);
        // The bar before the next bar line, a beat either side, as on a single take: track 12's L, 13's R (−0.5 ×
        // L), track 5's both.
        const auto first = kBarFrames - kBeatFrames, silent = ring - engine::kBlockFrames;
        std::int64_t bad = 0;
        for (std::int64_t j = 0; j < b->frames; ++j)
            for (int c = 0; c < b->channels; ++c)
            {
                const float l = first + j < silent ? 0.0f : marker(first + j);
                const float want = t == 11 || (t == 4 && c == 0) ? l : -0.5f * l;
                if (std::abs(dsp::sampleAt(*b, c, j) - want) > 2e-3f)
                    ++bad;
            }
        CHECK(bad == 0);
    }
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: PATTERN QUANTIZE as the menu sets it places the take and the window the ring view draws, in "
          "an 8-bar pattern")
{
    const int unit = GENERATE(1, 3, 4); // the menu's STEP, BAR, PATTERN (project.patternQuantize)
    CAPTURE(unit);
    Rig rig(scratch("pattern-quantize"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    // The project reaches the engine as in the app: every edit through the bus's apply hook.
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    auto pattern = std::make_unique<model::Pattern>(rig.bus().project().scenes[0].patterns[0]);
    pattern->length = 128; // 8 bars (PATTERN LENGTH's edit)
    const auto slot = edit::patternSlot(base::SceneIndex {0}, base::PatternIndex {0});
    rig.bus().execute(edit::makeExchange("PATTERN LENGTH", slot, std::move(pattern)));
    rig.bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize, base::Scope::project(), unit));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    const std::int64_t armAt = 2 * kBarFrames + kBarFrames / 2 + 5612; // just past step 41 (of 128) in bar 3
    while (frame < armAt)
        runMarked(host, frame);
    const auto ring = frame; // RETRO off: the ring starts with REC
    // The transport's PPQ 0 in input frames: here it starts a block late (the block that installs the project).
    const auto origin = frame - std::llround(host.feed().ppq * static_cast<double>(kBeatFrames));
    REQUIRE(origin >= 0);
    REQUIRE(origin <= engine::kBlockFrames);
    REQUIRE(rig.cmd("live.arm", 0, 3)); // 1 BAR on track 4
    // The take's first frame, in input frames: the next step (42: a whole frame), bar line, or the pattern's end.
    const std::int64_t boundary =
        origin + (unit == 1 ? std::int64_t {231525} : unit == 3 ? 3 * kBarFrames : 8 * kBarFrames);
    const auto state = [&] { return static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()); };
    std::vector<std::int64_t> predicted, predictedLength;
    while (frame < boundary + 2 * kBarFrames && ! (rig.view().liveTrack == 3 && rig.view().liveUnsaved))
    {
        if (state() == cap::LiveState::Armed)
        {
            predicted.push_back(rig.status().liveNextAt.load());
            predictedLength.push_back(rig.status().liveNextLength.load());
        }
        runMarked(host, frame);
        rig.settle();
    }
    REQUIRE(rig.view().liveTrack == 3);
    const auto& st = rig.status().lane(3);
    REQUIRE_FALSE(predicted.empty());
    CAPTURE(origin, predicted.front(), predicted.back(), predicted.size(), st.liveStart.load(), st.liveLength.load());
    CHECK(st.liveLength.load() == kBarFrames);
    CHECK(predicted.back() == st.liveStart.load()); // the window the ring view drew while armed …
    std::int64_t off = 0; // … every frame it was armed (to the frame's rounding)
    for (const auto at : predicted)
        off = std::max<std::int64_t>(off, std::llabs(at - st.liveStart.load()));
    CHECK(off <= 1);
    CHECK(std::ranges::all_of(predictedLength, [](std::int64_t n) { return n == kBarFrames; }));
    std::int64_t frames = 0;
    CHECK(misplaced(rig, boundary - kBeatFrames, ring - engine::kBlockFrames, frames) == 0);
    CHECK(frames == kBarFrames + 2 * kBeatFrames);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: TRACK CYCLE waits for the selected track and records its step length", "[live-cycle]")
{
    const int grid = GENERATE(0, 1, 2); // pattern, track free-run, track reset every pattern
    const bool ownGrid = grid != 0;
    const bool resets = grid == 2;
    const bool retro = GENERATE(false, true);
    CAPTURE(grid, retro);
    Rig rig(scratch("live-cycle"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    auto pattern = std::make_unique<model::Pattern>(rig.bus().project().scenes[0].patterns[0]);
    pattern->length = ownGrid ? 16 : 5;
    if (ownGrid)
    {
        pattern->loops.length[3] = 5;
        pattern->loops.rate[3] = resets ? model::TrackRate::Sixteenth : model::TrackRate::Eighth;
        if (resets)
            pattern->loops.reset = model::PhaseReset::Pattern;
    }
    REQUIRE(rig.bus().execute(edit::makeExchange("PATTERN LENGTH", edit::patternSlot(base::SceneIndex {0},
                                                  base::PatternIndex {0}), std::move(pattern))));
    REQUIRE(rig.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize,
                                                            base::Scope::project(), 0)));
    constexpr double bpm = 126.0;
    constexpr std::int64_t framesPerBeat = 21000; // each sequencer step is an integer number of frames
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, bpm));
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, cap::kLiveTrackCycle));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, retro ? 1 : 0));
    std::int64_t frame = 0;
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    // Arm mid-cycle with PATTERN QUANTIZE OFF. A final partial cycle cannot hold the full take.
    const auto span = std::llround((grid == 1 ? 2.5 : 1.25) * framesPerBeat);
    const auto armAt = resets ? 13 * framesPerBeat / 4 : span / 2;
    while (frame < armAt)
        runMarked(host, frame);
    const auto origin = frame - std::llround(host.feed().ppq * static_cast<double>(framesPerBeat));
    const auto next = origin + (resets ? 4 * framesPerBeat : span);
    REQUIRE(rig.router.command({"live.arm", 0, 3, 1}));
    runMarked(host, frame);
    // Forward REC allocates its ring at arm time. RETRO already had an input history.
    const auto ringOrigin = frame - rig.view().hub->ring.head();
    const auto latency = rig.status().latency.load(); // LINE IN reaches the capture ring one block late.
    REQUIRE(latency == engine::kBlockFrames);
    const auto cycleInRing = next - ringOrigin + latency;
    auto& lane = rig.status().lane(3);
    CHECK(static_cast<cap::LiveState>(lane.liveState.load()) == cap::LiveState::Armed);
    CHECK(std::abs(lane.next.at.load() - cycleInRing) <= 1);
    CHECK(lane.next.length.load() == span);
    while (frame < next + span + 2 * engine::kBlockFrames)
        runMarked(host, frame);
    CHECK(lane.liveLength.load() == span);
    const auto edge = lane.liveStart.load() + (retro ? span : 0);
    CHECK(std::abs(edge - cycleInRing) <= 1);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: TRACK CYCLE cancels an armed take when its scene is left", "[live-cycle]")
{
    Rig rig(scratch("cycle-scene"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    REQUIRE(rig.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize,
                                                            base::Scope::project(), 0)));
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, cap::kLiveTrackCycle));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    std::int64_t frame = 0;
    while (frame < kBeatFrames)
        runMarked(host, frame);

    REQUIRE(rig.cmd("live.arm", 0, 3));
    runMarked(host, frame);
    auto& lane = rig.status().lane(3); // arming upgrades the meter-only hub to the recording ring
    REQUIRE(static_cast<cap::LiveState>(lane.liveState.load()) == cap::LiveState::Armed);
    const auto ack = lane.liveArmAck.load();
    REQUIRE(ack != 0);
    namespace br = engine::bridge;
    REQUIRE(host.bridge().post(br::SwitchMsg {br::SwitchOp::Request, 1, 0, true, 0.0f}));
    while (frame < kBarFrames + 2 * kBeatFrames)
        runMarked(host, frame);
    CHECK(host.engine().switcher().state().scene == 1);
    CHECK(static_cast<cap::LiveState>(lane.liveState.load()) == cap::LiveState::Idle);
    CHECK(lane.liveArmAck.load() == ack);
    CHECK(lane.liveSeq.load() == 0);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: TRACK CYCLE uses the Follow Action source grid at the takeover and later", "[live-cycle]")
{
    const bool after = GENERATE(false, true);
    CAPTURE(after);
    Rig rig(scratch("cycle-follow"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    const auto replace = [&](int index, auto update) {
        auto pattern = std::make_unique<model::Pattern>(
            rig.bus().project().scenes[0].patterns[static_cast<std::size_t>(index)]);
        update(*pattern);
        REQUIRE(rig.bus().execute(edit::makeExchange("TRACK FOLLOW", edit::patternSlot(base::SceneIndex {0},
                                                            base::PatternIndex {index}), std::move(pattern))));
    };
    replace(0, [](model::Pattern& p) { p.trackFollow[3] = {model::FollowAction::Goto, 1, 100, 1}; });
    replace(1, [](model::Pattern& p) {
        p.loops.length[3] = 5;
        p.loops.rate[3] = model::TrackRate::Eighth;
    });
    constexpr double bpm = 126.0;
    constexpr std::int64_t beat = 21000, pass = 4 * beat, span = 5 * beat / 2;
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, bpm));
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, cap::kLiveTrackCycle));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    std::int64_t frame = 0;
    while (frame < (after ? pass + beat : beat))
        runMarked(host, frame);
    const auto origin = frame - std::llround(host.feed().ppq * static_cast<double>(beat));
    const auto edge = origin + pass + (after ? span : 0);
    REQUIRE(rig.router.command({"live.arm", 0, 3, 1}));
    runMarked(host, frame);
    const auto ringOrigin = frame - rig.view().hub->ring.head();
    const auto latency = rig.status().latency.load();
    while (frame < edge + 2 * engine::kBlockFrames)
        runMarked(host, frame);
    auto& lane = rig.status().lane(3);
    CHECK(static_cast<cap::LiveState>(lane.liveState.load()) == cap::LiveState::Recording);
    CHECK(lane.liveLength.load() == span);
    CHECK(std::abs(lane.liveStart.load() - (edge - ringOrigin + latency)) <= 1);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: armed in the pre-count, the take starts on playback's first frame, where the ring view drew it "
          "all along, with PATTERN QUANTIZE OFF too, also where PPQ 0 falls between two frames")
{
    const int unit = GENERATE(0, 4); // the menu's OFF, PATTERN (project.patternQuantize)
    // 120: PPQ 0 on a frame; 100.9: in the last frame of a block (63.94 frames in); 93.3: halfway into a frame.
    const double bpm = GENERATE(120.0, 100.9, 93.3);
    CAPTURE(unit, bpm);
    const double beat = 60.0 * 44100.0 / bpm;
    Rig rig(scratch("pre-count"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    rig.bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize, base::Scope::project(), unit));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, bpm));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 1.0)); // a 1-bar count-in, then PPQ 0
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    while (frame < kBarFrames / 2)
        runMarked(host, frame);
    REQUIRE_FALSE(host.feed().playing); // counting in
    const auto ring = frame;
    REQUIRE(rig.cmd("live.arm", 0, 3)); // 1 BAR on track 4
    const auto state = [&] { return static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()); };
    std::vector<std::int64_t> predicted;
    while (frame < 4 * kBarFrames && ! (rig.view().liveTrack == 3 && rig.view().liveUnsaved))
    {
        if (state() == cap::LiveState::Armed)
            predicted.push_back(rig.status().liveNextAt.load());
        runMarked(host, frame);
        rig.settle();
    }
    REQUIRE(rig.view().liveTrack == 3);
    REQUIRE(host.feed().playing);
    // Playback's first frame, as the transport starts it (model/MusicTime.h frameOf: the first frame at or after PPQ 0,
    // a bar of the count-in after frame 0), in input frames: LINE IN arrives a block later (its latency).
    const auto latency = static_cast<std::int64_t>(rig.status().latency.load());
    REQUIRE(latency == engine::kBlockFrames);
    const auto origin = static_cast<std::int64_t>(std::ceil(4.0 * beat - 1e-4)) + latency;
    CAPTURE(origin, rig.status().lane(3).liveStart.load(), predicted.size());
    CHECK(rig.status().lane(3).liveStart.load() + ring - engine::kBlockFrames == origin); // the ring began a block before REC
    REQUIRE(predicted.size() > 100); // most of the count-in
    for (const auto at : predicted) // drawn there the whole count-in, to the frame, not at NOW
        CHECK(at == rig.status().lane(3).liveStart.load());
    const auto margin = static_cast<std::int64_t>(beat + 0.5), length = static_cast<std::int64_t>(4.0 * beat + 0.5);
    std::int64_t frames = 0;
    CHECK(misplaced(rig, origin - margin, ring - engine::kBlockFrames, frames) == 0);
    CHECK(frames == length + 2 * margin);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: a LIVE ARM the engine's message queue has no room for is refused and holds no slot; the next "
          "arm's id follows the last one sent")
{
    Rig rig(scratch("lost-arm"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(rig.load(0, 5, "other"));
    REQUIRE(rig.cmd("track.copy", 0, 5, 1));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    while (frame < 8 * engine::kBlockFrames)
        runMarked(host, frame);
    rig.settle();
    // The queue full (the engine's blocks late): the arm is lost, so no echo could ever free its slot.
    int posted = 0;
    while (posted < 10000 && host.bridge().transport(engine::TransportCmd::SetTempo, 120.0))
        ++posted;
    REQUIRE(posted < 10000);
    CHECK_FALSE(rig.router.command({"live.arm", 0, 3, 0}));
    rig.settle();
    CHECK(rig.cmd("track.paste", 0, 3, 1)); // nothing held
    // Room again: the next REC is sent, numbered 1 (the lost one took no number), and the engine echoes it.
    while (frame < 16 * engine::kBlockFrames)
        runMarked(host, frame);
    REQUIRE(rig.cmd("live.arm", 0, 4));
    CHECK_FALSE(rig.cmd("track.paste", 0, 4, 1)); // on its way
    runMarked(host, frame);
    rig.settle();
    CHECK(rig.status().lane(4).liveArmAck.load() == 1);
    CHECK(static_cast<cap::LiveState>(rig.status().lane(4).liveState.load()) == cap::LiveState::Armed);
    REQUIRE(rig.cmd("live.disarm", 0, 4));
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: a full queue at screen open retries LIVE mode and RETRO before REC")
{
    Rig rig(scratch("retro-resume"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(rig.load(0, 5, "other"));
    REQUIRE(rig.cmd("track.copy", 0, 5, 1));
    const auto& live = host.engine().sampling().lane(3);
    const auto fill = [&] {
        int posted = 0;
        while (posted < 10000 && host.bridge().transport(engine::TransportCmd::SetTempo, 120.0))
            ++posted;
        REQUIRE(posted < 10000);
    };
    fill();
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, 1));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, 2));
    CHECK_FALSE(rig.cmd("live.arm", 0, 3));
    for (int i = 0; i < 8; ++i)
        runBlock(host);
    rig.settle();
    runBlock(host);
    REQUIRE(host.engine().sampling().hub() == rig.view().hub);
    CHECK(live.mode());
    CHECK(live.retro());
    CHECK(live.lengthIndex() == 2);

    // With a hub already installed, a setting lost on the way to the engine must reach it before the next arm,
    // even when REC arrives before the next UI frame.
    fill();
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, 0));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, 6));
    for (int i = 0; i < 8; ++i)
        runBlock(host);
    REQUIRE(rig.cmd("live.arm", 0, 3));
    runBlock(host);
    CHECK_FALSE(live.retro());
    CHECK(live.lengthIndex() == 6);
    CHECK(rig.status().lane(3).liveArmAck.load() == 1);
    CHECK(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Armed);

    // A missed STOP goes through before the next REC, once there is space in the queue.
    fill();
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    for (int i = 0; i < 8; ++i)
        runBlock(host);
    rig.settle();
    runBlock(host);
    CHECK(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Idle);
    // Close and immediately reopen before the queued arm reaches the engine. Keep its slot until the echo.
    REQUIRE(rig.cmd("live.arm", 0, 4));
    fill();
    REQUIRE(rig.cmd("live.screen", 0));
    REQUIRE(rig.cmd("live.screen", 1));
    CHECK_FALSE(rig.cmd("track.paste", 0, 4, 1));
    for (int i = 0; i < 8; ++i)
        runBlock(host);
    rig.settle();
    runBlock(host);
    rig.settle();
    CHECK(live.mode());
    CHECK(static_cast<cap::LiveState>(rig.status().lane(4).liveState.load()) == cap::LiveState::Idle);
    CHECK(rig.status().lane(4).liveArmAck.load() == 2); // the engine had the arm, and the close's STOP after it
    REQUIRE(rig.cmd("track.paste", 0, 4, 1));
    REQUIRE(rig.cmd("live.arm", 0, 3));
    runBlock(host);
    CHECK(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Armed);

    // Closing the screen must still cancel the arm if the queue was full when the user left.
    fill();
    REQUIRE(rig.cmd("live.screen", 0));
    for (int i = 0; i < 8; ++i)
        runBlock(host);
    rig.settle();
    runBlock(host);
    CHECK_FALSE(live.mode());
    CHECK(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Idle);
}

TEST_CASE("live take: following AUDIO IN, the ring view's bars run at the followed tempo the BPM readout shows, steady "
          "while the follower steers the block's tempo")
{
    Rig rig(scratch("followed-tempo"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    runMarked(host, frame);
    rig.settle();
    CHECK(rig.view().bpm == 120.0); // INTERNAL: the stored tempo
    host.engine().midi().setSyncSource(engine::midi_rt::SyncSource::AudioIn);
    engine::midi_rt::BeatGrid g;
    g.valid = true;
    g.bpm = 90.0;
    g.beatFrame = 0.0;
    g.beatInBar = 1;
    g.mode = engine::midi_rt::BeatGrid::Beat;
    host.engine().midi().hub().publishAudioGrid(g);
    while (frame < 3 * 44100) // locked on
        runMarked(host, frame);
    // 10 ms later beats: steered over the next second and a half, the block's tempo off 90 by up to 2 %.
    g.beatFrame = 0.010 * 44100.0;
    host.engine().midi().hub().publishAudioGrid(g);
    double lo = 1e9, hi = 0.0;
    int frames = 0, steady = 0;
    for (int b = 0; b < 1000; ++b)
    {
        runMarked(host, frame);
        const double block = host.engine().transport().effectiveBpm();
        lo = std::min(lo, block);
        hi = std::max(hi, block);
        if (b % 8 == 0)
        {
            rig.settle();
            ++frames;
            steady += rig.view().bpm == 90.0 ? 1 : 0;
        }
    }
    CAPTURE(lo, hi);
    REQUIRE(hi - lo > 0.05); // the follower did steer
    CHECK(steady == frames);
    CHECK(host.feed().bpm == 120.0f); // the stored tempo, not what the view runs at
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: following AUDIO IN, a take lasts its bar at the followed tempo, not at the tempo the follower "
          "steered the block it started in to; the ring view's window had that length all along")
{
    Rig rig(scratch("followed-length"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    rig.bus().execute( // PATTERN QUANTIZE BEAT: the take starts within a beat, while the follower still steers
        std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize, base::Scope::project(), 2));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    runMarked(host, frame);
    host.engine().midi().setSyncSource(engine::midi_rt::SyncSource::AudioIn);
    engine::midi_rt::BeatGrid g;
    g.valid = true;
    g.bpm = 90.0;
    g.beatFrame = 0.0;
    g.beatInBar = 1;
    g.mode = engine::midi_rt::BeatGrid::Beat;
    host.engine().midi().hub().publishAudioGrid(g);
    while (frame < 3 * 44100) // locked on
        runMarked(host, frame);
    g.beatFrame = 0.010 * 44100.0; // 10 ms later beats: the follower steers the block's tempo off 90
    host.engine().midi().hub().publishAudioGrid(g);
    runMarked(host, frame);
    const auto state = [&] { return static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()); };
    REQUIRE(rig.cmd("live.arm", 0, 3)); // 1 BAR on track 4
    std::vector<std::int64_t> predictedLength;
    double startBpm = 0.0;
    while (frame < 6 * 44100 && state() != cap::LiveState::Recording)
    {
        if (state() == cap::LiveState::Armed)
            predictedLength.push_back(rig.status().liveNextLength.load());
        runMarked(host, frame);
        rig.settle();
        startBpm = host.engine().transport().effectiveBpm(); // the tempo of the block just run
    }
    REQUIRE(state() == cap::LiveState::Recording);
    CAPTURE(startBpm);
    REQUIRE(std::fabs(startBpm - 90.0) > 0.05); // the take started in a steered block
    constexpr std::int64_t kBar = 117600;        // 4 × 60 / 90 × 44,100 frames
    const auto& st = rig.status().lane(3);
    CHECK(st.liveLength.load() == kBar);
    CHECK(st.liveMargin.load() == 29400); // a beat at 90
    CHECK(st.liveBpm.load() == 90.0f);
    REQUIRE_FALSE(predictedLength.empty());
    CHECK(std::ranges::all_of(predictedLength, [](std::int64_t n) { return n == kBar; }));
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: a take that starts at a scene switch with a SCENE BPM lasts its bar at that BPM, as the ring "
          "view's window showed while it was armed")
{
    Rig rig(scratch("scene-bpm"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    rig.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(rig.bus().project());
    rig.bus().execute( // PATTERN QUANTIZE BEAT: the switch and the take both land on the next beat
        std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize, base::Scope::project(), 2));
    rig.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::SceneBpm,
                                                       base::Scope::ofScene(base::SceneIndex {1}), 90));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    REQUIRE(rig.cmd("live.screen", 1));
    std::int64_t frame = 0;
    while (frame < kBarFrames + kBeatFrames / 2)
        runMarked(host, frame);
    namespace br = engine::bridge;
    REQUIRE(host.bridge().post(br::SwitchMsg {br::SwitchOp::Request, 1, 0, true, 0.0f})); // scene 2, its BPM applied
    REQUIRE(rig.cmd("live.arm", 0, 3));                                                    // 1 BAR on track 4
    const auto state = [&] { return static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()); };
    std::vector<std::int64_t> predictedLength;
    while (frame < 3 * kBarFrames && state() != cap::LiveState::Recording)
    {
        if (state() == cap::LiveState::Armed)
            predictedLength.push_back(rig.status().liveNextLength.load());
        runMarked(host, frame);
        rig.settle();
    }
    REQUIRE(state() == cap::LiveState::Recording);
    CHECK(host.engine().switcher().state().scene == 1);
    CHECK(host.engine().transport().bpm() == 90.0);
    constexpr std::int64_t kBar90 = 117600; // 4 × 60 / 90 × 44,100 frames
    const auto& st = rig.status().lane(3);
    CHECK(st.liveLength.load() == kBar90);
    CHECK(st.liveBpm.load() == 90.0f);
    CHECK(st.liveMargin.load() == 29400);
    REQUIRE_FALSE(predictedLength.empty());
    CHECK(std::ranges::all_of(predictedLength, [](std::int64_t n) { return n == kBar90; }));
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: REC LENGTH 1/4 BEAT … 32 BEATS and MANUAL reach the live sampler as they read, from 4 BEATS "
          "as on the stock unit")
{
    Rig rig(scratch("length"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("live.arm", 0, 3)); // the hub, and with it the session's values, reach the engine
    runBlock(host);
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    runBlock(host);
    const auto& live = host.engine().sampling().lane(9); // every lane's
    CHECK(engine::taps::kLiveBeats[static_cast<std::size_t>(live.lengthIndex())] == 4.0);
    constexpr std::array<double, 8> kBeats {0.25, 0.5, 1, 2, 4, 8, 16, 32};
    for (int v = 8; v >= 0; --v)
    {
        REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, v));
        runBlock(host);
        const int index = live.lengthIndex();
        if (v == 8)
        {
            CHECK(index == engine::taps::kLiveManual);
            continue;
        }
        REQUIRE(index >= 0);
        REQUIRE(index < engine::taps::kLiveManual);
        CHECK(engine::taps::kLiveBeats[static_cast<std::size_t>(index)] == kBeats[static_cast<std::size_t>(v)]);
    }
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: REC LENGTH reversals during playback leave the capture and transport responsive",
          "[app][length-sweep]")
{
    Rig rig(scratch("length-sweep"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    host.sync().installProject(rig.bus().project());
    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    runBlock(host);
    const auto dropped = host.bridge().dropped();
    const auto sweep = [&] {
        for (int pass = 0; pass < 6; ++pass)
            for (int j = 0; j <= cap::kLiveTrackCycle; ++j)
            {
                const int value = pass % 2 ? cap::kLiveTrackCycle - j : j;
                const auto block = host.bridge().engineBlock();
                REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, value));
                runBlock(host, 0.2f);
                REQUIRE(host.bridge().engineBlock() > block);
                REQUIRE(host.engine().sampling().lane(3).lengthIndex() == value);
                REQUIRE(host.feed().playing);
            }
    };
    sweep(); // The first turns can precede allocation of the recording ring.
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, 1));
    sweep();
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveRetro, 0));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveStart, static_cast<int>(cap::LiveStart::Bar)));
    REQUIRE(rig.cmd("live.arm", 0, 3));
    sweep();
    REQUIRE(static_cast<cap::LiveState>(rig.lane(3).liveState.load()) == cap::LiveState::Armed);
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    runBlock(host);
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveStart, static_cast<int>(cap::LiveStart::Free)));
    REQUIRE(rig.cmd("sampling.set", gui::screens::kLiveLength, engine::taps::kLiveManual));
    REQUIRE(rig.cmd("live.arm", 0, 3));
    runBlock(host);
    sweep();
    CHECK(static_cast<cap::LiveState>(rig.lane(3).liveState.load()) == cap::LiveState::Recording);
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    REQUIRE(rig.cmd("live.screen", 0));
    for (int i = 0; i < 36; ++i)
    {
        REQUIRE(rig.cmd("sampling.set", gui::screens::kSmpLength, i % 9));
        runBlock(host);
    }
    CHECK(host.bridge().dropped() == dropped);
    REQUIRE(host.bridge().transport(engine::TransportCmd::Stop, 0.0));
    runBlock(host);
    CHECK_FALSE(host.feed().playing);
}

TEST_CASE("live take: a RETRO take pressed before the ring holds a bar still ends at the bar line; the frames from "
          "before the ring are silent")
{
    Rig rig(scratch("retro-short"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    // RETRO on (the ring starts) three quarters into the first bar, REC at once: the bar line is a beat away.
    const auto r = retroTake(rig, host, 3 * kBeatFrames, 3 * kBeatFrames + 2 * engine::kBlockFrames);
    REQUIRE(r.builtFrame > 0);
    const auto ring = r.retroFrame; // input frame of the ring's frame 0
    CAPTURE(ring, r.armFrame, r.builtFrame, r.start, r.length, r.margin, r.latency);
    // The window still ends at the bar line, so it begins before the ring did; complete a beat past the bar line.
    CHECK(r.length == kBarFrames);
    CHECK(ring + r.start + r.length - r.latency == kBarFrames);
    CHECK(r.builtFrame >= ring + r.start + r.length + r.margin);
    CHECK(r.builtFrame < ring + r.start + r.length + r.margin + 2 * engine::kBlockFrames);
    // Before the ring started there is nothing: those frames are silence; the rest are the input, in place (the ring's
    // first frame is LINE IN's of a block earlier).
    std::int64_t frames = 0;
    CHECK(misplaced(rig, -kBeatFrames, ring - engine::kBlockFrames, frames) == 0);
    CHECK(frames == r.length + 2 * r.margin);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: a first take whose window starts less than a beat into the ring keeps its window a beat into "
          "the take")
{
    Rig rig(scratch("first-take"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    // RETRO off: REC three and a half beats in allocates the ring; the bar line is half a beat later.
    const auto r = retroTake(rig, host, 0, 7 * kBeatFrames / 2, false);
    REQUIRE(r.builtFrame > 0);
    const auto ring = r.retroFrame;
    CAPTURE(ring, r.builtFrame, r.start, r.length, r.margin, r.latency);
    CHECK(ring + r.start - r.latency == kBarFrames); // the window starts at the bar line
    CHECK(r.start < r.margin);                       // less than a beat into the ring
    // The leading beat before the ring is silence; the window is the second bar, a beat into the take, where the
    // loop's START (margin + nudge) and NORMALIZE look for it.
    std::int64_t frames = 0;
    CHECK(misplaced(rig, kBarFrames - kBeatFrames, ring - engine::kBlockFrames, frames) == 0);
    CHECK(frames == r.length + 2 * r.margin);
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: a source change silences only the unavailable history and trailing margin in the written WAV")
{
    Rig r(scratch("source-history"));
    r.arm(0, 3, true);
    auto& st = r.status();
    st.changeSource(3200);
    const auto seq = r.nextSeq(3);
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    st.writeFinished({seq, 2000, 4000, 500, 3, 0, 2, 3200});
    st.changeSource(6200);
    st.changeSource(6400); // returning to the original source cannot restore a continuous margin
    r.settle();
    const auto* b = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3});
    REQUIRE(b != nullptr);
    REQUIRE(b->frames == 5000);
    for (int channel = 0; channel < 2; ++channel)
    {
        int wrong = 0;
        for (int i = 0; i < 5000; ++i)
        {
            const int frame = 1500 + i;
            const double gain = frame < 3200 || frame >= 6200 ? 0.0 : (frame < 6000 ? 0.25 : 0.8);
            const double want = gain * (channel == 0 ? 1.0 : 0.5) * std::sin(0.01 * frame);
            if (std::abs(static_cast<double>(dsp::sampleAt(*b, channel, i)) - want) > 0.0001)
                ++wrong;
        }
        CHECK(wrong == 0);
    }
}

TEST_CASE("live take: a nudge chosen while armed follows the margin when the take lands")
{
    Rig r(scratch("armed-nudge"));
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveTrack, 3));
    r.arm(0, 3);
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveNudge, 700));
    CHECK(r.view().settings[gui::screens::kLiveNudge] == 700.0f);
    r.finishLive();
    CHECK(r.track(0, 3).playback.start == 1000);
    CHECK(r.view().settings[gui::screens::kLiveNudge] == 500.0f);
}

TEST_CASE("live take: the stored region, engine and reopened project play just the nudged window")
{
    const auto dir = scratch("window");
    app::Document::Config config;
    config.dataDir = dir;
    config.autosave = false;
    app::Document doc(config);
    (void) doc.start(0);
    Rig r(dir, &doc.bus(), &doc);
    app::EngineHost host {2, 0, 44100.0};
    r.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    // RESAMPLE, which the take keeps (the track's own TIME STRETCH): at the take's tempo the head moves a frame a
    // frame, with no stretcher between it and the region.
    r.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackStretch,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {3}),
                                                     static_cast<int>(model::StretchMode::Resample)));
    r.arm(0, 3);
    r.finishLive();
    CHECK(r.track(0, 3).playback.loop); // landed looped
    CHECK(r.track(0, 3).playback.stretch == model::StretchMode::Resample);
    const auto check = [&](std::int64_t start) {
        r.router.frame(0);
        runBlock(host);
        const auto& p = r.track(0, 3).playback;
        CHECK(p.start == start);
        CHECK(p.loopStart == start);
        CHECK(p.length == 4000);
        const auto& region = host.engine().playback(0, 3).region;
        CHECK(region.start == start);
        CHECK(region.loopStart == start);
        CHECK(region.length == 4000);
    };
    check(500);
    const auto* sample = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3});
    REQUIRE(sample != nullptr);
    REQUIRE(sample->frames == 5000);
    const float bpm = r.samples.sourceBpm(base::SceneIndex {0}, base::TrackIndex {3}); // the take's, from its sidecar
    CHECK(bpm == 120.0f);
    REQUIRE(host.bridge().installSample(0, 3, sample, false, bpm)); // as SampleHost::attach installs it
    runBlock(host);
    const auto playPad = [&](std::int64_t start) {
        REQUIRE(host.bridge().postNote({.pad = 3, .track = 3, .velocity = 127}));
        runBlock(host);
        const auto& voice = host.engine().sources().sample(3).voice();
        REQUIRE(voice.mainActive());
        CHECK(voice.position() == start + engine::kBlockFrames);
        for (int k = 1; k < 63; ++k)
            runBlock(host);
        // 4032 frames, past the region and still inside the padded file: the take landed looped, so the voice is back
        // at the window's start, not in the file's trailing margin.
        REQUIRE(voice.mainActive());
        CHECK(voice.position() == start + 4032 - 4000);
    };
    playPad(500);
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveTrack, 3)); // the screen's track: NUDGE's knob is its take's
    REQUIRE(r.cmd("live.nudge", -700));
    check(0);
    CHECK(r.view().settings[gui::screens::kLiveNudge] == -500.0f);
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveNudge, 100));
    check(600);
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveNudge, 125)); // one knob gesture after the direct nudge
    check(625);
    REQUIRE(r.bus().undo());
    check(0);
    CHECK(r.view().settings[gui::screens::kLiveNudge] == -500.0f);
    REQUIRE(r.bus().redo());
    check(625);
    CHECK(r.view().settings[gui::screens::kLiveNudge] == 125.0f);
    playPad(625);
    REQUIRE(r.cmd("live.save"));
    const auto saved = doc.projectsDir() / "Take.sixteen";
    REQUIRE(doc.saveAs(saved));
    REQUIRE(doc.open(saved));
    REQUIRE_FALSE(r.track(0, 3).playback.sample.empty());
    for (int i = 0; i < 8; ++i)
    {
        runBlock(host);
        host.collect();
    }
    check(625);
    playPad(625);
    r.bus().setApplyHook({});
}

TEST_CASE("live take: takes on two tracks built together land each with its own track's NUDGE; the second does not "
          "change the first one's region during decoding")
{
    Rig r(scratch("two-windows"));
    r.arm(0, 3);
    REQUIRE(r.cmd("live.nudge", -125, 4)); // track 4's NUDGE (the engine's record carries it too)
    auto& st = r.status();
    const auto first = r.nextSeq(3), second = r.nextSeq(4);
    r.lane(3).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    r.lane(4).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
    st.writeFinished({first, 2000, 4000, 500, 3, 0, 2, 0, -125});
    st.writeFinished({second, 8000, 1000, 250, 4, 0, 1});
    r.settle();
    CHECK(r.track(0, 3).playback.start == 375);
    CHECK(r.track(0, 3).playback.loopStart == 375);
    CHECK(r.track(0, 3).playback.length == 4000);
    CHECK(r.track(0, 4).playback.start == 250);
    CHECK(r.track(0, 4).playback.length == 1000);
}

TEST_CASE("live take: CREATE NEW invalidates RETRO audio including both WAV margins", "[retro]")
{
    const auto dir = scratch("retro-project-history");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::EngineHost host {2, 0, 44100.0};
    Rig r(dir, &doc.bus(), &doc);
    r.ctx.engine = &host;
    r.bus().setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    host.sync().installProject(r.bus().project());
    const auto* pv = static_cast<const gui::screens::ProjectView*>(r.router.view("project"));
    REQUIRE(pv != nullptr);
    REQUIRE(pv->source != nullptr);
    auto& src = *pv->source;
    const auto create = [&](const std::string& name) {
        bool ok = false;
        src.create(name, [&](bool k, std::string) { ok = k; });
        REQUIRE(ok);
        doc.bus().flush();
        r.router.frame(0);
        for (int i = 0; i < 8; ++i)
        {
            runBlock(host);
            host.collect();
        }
    };
    create("First");
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveRetro, 1));
    REQUIRE(r.cmd("live.screen", 1));
    std::int64_t frame = 0;
    while (frame < 2 * kBarFrames)
        runMarked(host, frame);
    const auto* hub = r.view().hub;
    REQUIRE(hub != nullptr);
    const auto cut = hub->ring.head();
    REQUIRE(cut >= 2 * kBarFrames);
    REQUIRE(r.cmd("live.screen", 0));
    create("Second");
    REQUIRE(r.view().hub == hub);
    // Project installation is spread over several blocks. The capture reset follows the last
    // install in the bridge queue, after the old project's input and before the next arm.
    const auto first = r.status().sourceStart.load();
    REQUIRE(first >= cut);
    REQUIRE(first < hub->ring.head());
    REQUIRE(r.cmd("live.screen", 1));
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveLength, 5)); // 8 beats, more than Second has played
    REQUIRE(r.cmd("live.arm", 0, 3));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));
    frame = 0;
    while (frame < kBarFrames / 2)
        runMarked(host, frame);
    r.settle();
    REQUIRE(r.lane(3).liveState.load() == static_cast<int>(cap::LiveState::Armed));
    while (frame < kBarFrames + kBeatFrames + 2 * engine::kBlockFrames)
        runMarked(host, frame);
    r.settle();
    REQUIRE(r.view().liveUnsaved);
    // The first completed bar and trailing margin come from Second. The earlier bar and leading margin
    // are silent despite the marked audio from First still in the ring.
    std::int64_t frames = 0;
    CHECK(misplaced(r, -kBarFrames - kBeatFrames, 0, frames) == 0);
    CHECK(frames == 2 * kBarFrames + 2 * kBeatFrames);
    // The landed take loops, unsaved. A new project goes ahead and stops its loop; the file stays.
    while (frame < 3 * kBarFrames)
        runMarked(host, frame);
    REQUIRE(r.lane(3).liveState.load() == static_cast<int>(cap::LiveState::Looping));
    create("Third");
    CHECK(r.lane(3).liveState.load() == static_cast<int>(cap::LiveState::Idle));
    CHECK(r.view().liveTakes == 0);
    CHECK(fs::exists(dir / "Recordings" / "bpm120_8beat_0.wav"));
    r.bus().setApplyHook({});
}

TEST_CASE("live take: saving the last pad leaves earlier takes unsaved until SAVE ALL LIVE TAKES", "[retro]")
{
    Rig r(scratch("retro-many"));
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    REQUIRE(r.cmd("sampling.set", gui::screens::kLiveRetro, 1));
    for (const int track : {3, 4})
    {
        r.arm(0, track);
        r.finishLive();
        REQUIRE(r.view().liveUnsaved);
    }
    REQUIRE(r.cmd("live.save"));
    CHECK_FALSE(r.view().liveUnsaved);
    CHECK(r.view().otherLiveUnsaved);
    CHECK(r.view().unsaved == ((1u << 1) | (1u << 3)));
    REQUIRE(r.cmd("live.saveAll"));
    CHECK_FALSE(r.view().otherLiveUnsaved);
    CHECK(r.view().unsaved == (1u << 1)); // SAMPLING/EDIT is independent
    CHECK_FALSE(r.cmd("live.saveAll"));
}

TEST_CASE("Recordings can be named without breaking project links or interrupting live takes", "[file-workflows]")
{
    // Exercise immediate reuse on the host's native temporary filesystem. A shared
    // artifact mount can cache .DAT aliases after the corresponding .dat is gone.
    const auto dir = fs::absolute(fs::temp_directory_path()) /
                     ("driftos-naming-" + std::to_string(base::os::processId()) + "-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    REQUIRE(fs::create_directory(dir));
    struct Cleanup
    {
        const fs::path& root;
        ~Cleanup()
        {
            std::error_code ignored;
            fs::remove_all(root, ignored);
        }
    } cleanup {dir};
    app::Document doc({.dataDir = dir, .resume = false, .autosave = false});
    (void) doc.start(0);
    doc.bus().flush(); // deliver the startup project replacement before recording, as on the first frame
    edit::CommandBus uiBus;
    app::GuiHost ui(uiBus, nullptr, "");
    auto& shell = ui.shell();
    shell.state().reduceMotion = true;
    Rig r(dir, &doc.bus(), &doc);
    r.ctx.host = &shell;
    const auto pump = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (! ready() && std::chrono::steady_clock::now() < deadline)
        {
            r.router.frame(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(ready());
    };
    const auto file = dir / "Recordings" / "REC S01 T01 001.wav";
    SECTION("SAVE can be cancelled, refuses collisions and accepts the suggested name")
    {
        r.sampleTake(0, 0);
        REQUIRE(fs::exists(file));
        REQUIRE(r.cmd("sampling.keep"));
        REQUIRE(shell.topPopup());
        REQUIRE(shell.textKey(gui::TextKey::Escape));
        CHECK(r.view().unsaved == 1);
        std::ofstream(file.parent_path() / "Taken.wav") << "protected";
        REQUIRE(r.cmd("sampling.keep"));
        REQUIRE(shell.typeText("Taken.wav"));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        CHECK_FALSE(shell.topPopup());
        CHECK(r.view().unsaved == 1);
        CHECK(fs::file_size(file.parent_path() / "Taken.wav") == 9);
        REQUIRE(r.cmd("sampling.keep"));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        CHECK_FALSE(shell.topPopup());
        CHECK(r.view().unsaved == 0);
        CHECK(fs::exists(file));
    }
    SECTION("Saving under a new name follows the take and clears its temporary status only on Apply")
    {
        r.sampleTake(0, 0);
        const auto id = r.track(0, 0).playback.sample;
        for (bool apply : {false, true})
        {
            REQUIRE(r.cmd("sampling.keep"));
            REQUIRE(shell.typeText("Break 02"));
            REQUIRE(shell.textKey(gui::TextKey::Return));
            pump([&] { return ! shell.topPopup() || ! shell.topPopup()->blocksHome(); });
            REQUIRE(shell.topPopup());
            CHECK(r.view().unsaved == 1);
            if (apply)
                REQUIRE(shell.textKey(gui::TextKey::Right));
            REQUIRE(shell.textKey(apply ? gui::TextKey::Return : gui::TextKey::Escape));
            pump([&] { return ! doc.fileEditInProgress(); });
            CHECK(fs::exists(file) == ! apply);
            CHECK(fs::exists(file.parent_path() / "Break 02.wav") == apply);
            CHECK(r.view().unsaved == (apply ? 0 : 1));
        }
        REQUIRE(r.bus().project().sample(id));
        CHECK(r.bus().project().sample(id)->path == "$Lib/Recordings/Break 02.wav");
        CHECK_FALSE(r.cmd("sampling.discard"));
    }
    SECTION("Discard restores a pad but keeps a recording referenced by a saved project")
    {
        r.sampleTake(0, 0);
        const auto id = r.track(0, 0).playback.sample;
        const auto saved = doc.projectsDir() / "Demo.sixteen";
        REQUIRE(doc.saveAs(saved));
        REQUIRE(r.cmd("sampling.discard"));
        CHECK(r.track(0, 0).playback.sample.empty());
        const auto reopened = services::store::openBundle(saved);
        REQUIRE(reopened);
        REQUIRE(reopened->project->sample(id));
        CHECK(reopened->project->sample(id)->path == "$Lib/Recordings/REC S01 T01 001.wav");
        CHECK(fs::exists(file));
    }
    SECTION("New takes avoid leftover mixed-case metadata and preserve unrelated partial files")
    {
        const auto recording = dir / "Recordings" / "bpm120_0.wav";
        fs::create_directories(recording.parent_path());
        std::ofstream(recording.string() + ".DaT") << "protected";
        const auto next = recording.parent_path() / "bpm120_1.wav";
        std::ofstream(next.string() + ".part") << "keep";
        r.arm(0, 0);
        r.finishLive();
        CHECK_FALSE(fs::exists(recording));
        CHECK(fs::file_size(recording.string() + ".DaT") == 9);
        CHECK(fs::file_size(next.string() + ".part") == 4);
        CHECK(fs::exists(next));
        CHECK(fs::exists(next.string() + ".dat"));
        CHECK_FALSE(shell.topPopup());
    }
    SECTION("Changing a recording during confirmation cannot move a different file")
    {
        r.sampleTake(0, 0);
        REQUIRE(r.cmd("sampling.keep"));
        REQUIRE(shell.typeText("Intro"));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        pump([&] { return ! shell.topPopup() || ! shell.topPopup()->blocksHome(); });
        REQUIRE(shell.topPopup());
        std::ofstream(file, std::ios::app) << "different";
        REQUIRE(shell.textKey(gui::TextKey::Right));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        CHECK_FALSE(doc.fileEditInProgress());
        CHECK(fs::exists(file));
        CHECK_FALSE(fs::exists(file.parent_path() / "Intro.wav"));
        CHECK(r.view().unsaved == 1);
        REQUIRE(r.cmd("sampling.discard"));
        CHECK(fs::exists(file)); // no longer the temporary recording DISCARD owns
    }
    SECTION("Live save is immediate. Rename carries the tempo, sample identity and saved project")
    {
        const auto liveFile = dir / "Recordings" / "bpm120_0.wav";
        r.arm(0, 0);
        r.finishLive();
        REQUIRE(fs::exists(liveFile));
        REQUIRE(fs::exists(liveFile.string() + ".dat"));
        REQUIRE(r.cmd("live.save"));
        CHECK_FALSE(shell.topPopup());
        REQUIRE((r.view().renameTracks & 1u) != 0);
        const auto id = r.track(0, 0).playback.sample;
        const auto saved = doc.projectsDir() / "Take.sixteen";
        REQUIRE(doc.saveAs(saved));
        REQUIRE((r.view().renameTracks & 1u) != 0);
        // Rename the selected lane while a different lane holds the newest take.
        r.arm(0, 1);
        r.finished(2000, 5000, 1, 1, 105.0f);
        r.settle();
        REQUIRE(r.view().liveTrack == 1);
        REQUIRE(r.cmd("live.rename", 1));
        REQUIRE(shell.typeText("Intro.wav"));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        pump([&] { return ! shell.topPopup() || ! shell.topPopup()->blocksHome(); });
        REQUIRE(shell.topPopup());
        REQUIRE(shell.textKey(gui::TextKey::Right));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        pump([&] { return ! doc.fileEditInProgress(); });
        REQUIRE_FALSE(fs::exists(liveFile));
        CHECK_FALSE(fs::exists(liveFile.string() + ".dat"));
        CHECK(fs::exists(liveFile.parent_path() / "Intro.wav"));
        CHECK(fs::exists(liveFile.parent_path() / "Intro.wav.dat"));
        CHECK(r.track(0, 0).playback.sample == id);
        CHECK(fs::exists(liveFile.parent_path() / "bpm105_0.wav"));
        REQUIRE(r.bus().project().sample(id));
        CHECK(r.bus().project().sample(id)->path == "$Lib/Recordings/Intro.wav");
        const auto reopened = services::store::openBundle(saved);
        REQUIRE(reopened);
        REQUIRE(reopened.value().project->sample(id));
        CHECK(reopened.value().project->sample(id)->path == "$Lib/Recordings/Intro.wav");
        CHECK_FALSE(r.cmd("sampling.discard"));
        r.arm(0, 0);
        r.finished(2000, 3000, 0, 1);
        r.settle();
        REQUIRE(fs::exists(liveFile));
        const auto* buffer = r.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
        REQUIRE(buffer);
        CHECK(buffer->frames == 4000); // 3000 plus two 500-frame margins, not the first take's 5000
        REQUIRE(r.cmd("live.saveAll"));
        CHECK_FALSE(shell.topPopup());
    }
}

namespace
{
// One engine block with LINE IN L = `left`, R = `right`.
void runLevel(app::EngineHost& host, float left, float right)
{
    std::vector<float> l(engine::kBlockFrames, left), r(engine::kBlockFrames, right), silence(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::array<const float*, engine::Engine::kInputs> in {};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = bufs[c].data();
    for (auto& i : in)
        i = silence.data();
    in[model::input::kInLineL] = l.data();
    in[model::input::kInLineR] = r.data();
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    base::rt::ScopedRealtimeThread rt;
    host.engine().process(io);
}
} // namespace

TEST_CASE("live take: SAMPLING/EDIT and LIVE SAMPLING get LINE IN's level for the INPUT meter from the engine, before "
          "any REC and with no capture ring")
{
    for (const std::string_view screen : {"sampling.screen", "live.screen"})
    {
        CAPTURE(screen);
        Rig rig(scratch("input-meter"));
        app::EngineHost host {2, 0, 44100.0};
        rig.ctx.engine = &host;
        REQUIRE(rig.cmd(screen, 1));
        for (int k = 0; k < 3; ++k) // LINE IN reaches the engine one block late
            runLevel(host, 0.5f, 0.25f);
        REQUIRE(rig.view().hub != nullptr);
        CHECK(rig.view().hub->ring.capacity() == 0);
        const auto stereo = rig.status().takePeaks();
        CHECK(stereo[0] == Catch::Approx(0.5f));
        CHECK(stereo[1] == Catch::Approx(0.25f));
        const auto clips = rig.status().clips.load();
        for (int k = 0; k < 3; ++k) // full scale on L: a raw clip in each block
            runLevel(host, 1.0f, 0.25f);
        CHECK(rig.status().clips.load() > clips);
        CHECK(rig.status().takePeaks()[0] == Catch::Approx(1.0f));
        // SOURCE R (mono): the monitored input is the right channel on both sides. LIVE SAMPLING monitors its screen
        // track's own input (track 1 here).
        if (screen == "live.screen")
            REQUIRE(rig.cmd("live.source", 0, model::input::kCodeLineR));
        else
            REQUIRE(rig.cmd("sampling.set", gui::screens::kSmpSource, model::input::kCodeLineR));
        for (int k = 0; k < 3; ++k)
            runLevel(host, 0.5f, 0.25f);
        const auto mono = rig.status().takePeaks();
        CHECK(mono[0] == Catch::Approx(0.25f));
        CHECK(mono[1] == Catch::Approx(0.25f));
        CHECK(rig.view().hub->ring.capacity() == 0);
        REQUIRE(rig.cmd(screen, 0));
    }
}

TEST_CASE("live take: recordings and named sample copies go in the sampler's folder on the boot stick", "[usb-folders]")
{
    const auto stick = scratch("boot-usb-recording");
    const auto lib = stick / "data" / "driftos";
    app::Document::Config cfg;
    cfg.dataDir = lib;
    cfg.bootUsbRoot = stick;
    cfg.resume = false;
    cfg.autosave = false;
    app::Document doc(cfg);
    (void) doc.start(0);
    Rig r(lib, &doc.bus(), &doc);
    r.sampleTake(0, 1);
    const auto recording = stick / "PIONEER DJ SAMPLER" / "Samples" / "Recordings" / "REC S01 T02 001.wav";
    REQUIRE(fs::is_regular_file(recording));
    REQUIRE(r.cmd("sampling.saveRecording.USB COPY", 1, 0, 1));
    r.samples.edits().drain();
    r.settle();
    CHECK(fs::is_regular_file(recording.parent_path() / "USB COPY.wav"));
    const auto* ref = r.bus().project().sample(r.track(0, 1).playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Ext:DriftOSSamples/Recordings/USB COPY.wav");
    CHECK_FALSE(fs::exists(stick / "Samples"));
    CHECK_FALSE(fs::exists(lib / "Recordings")); // no second folder for the same thing
}

namespace
{
// DriftOS started from the internal storage, with SAVE TO on USB STICK.
struct InsideRig
{
    explicit InsideRig(const std::string& name)
        : root(scratch(name)), emmc(root / "emmc"), inside(emmc / "sp16boot"), stick(root / "usb1")
    {
        fs::create_directories(stick);
        place = std::make_shared<const app::SavePlace>(inside, [this] {
            std::vector<hal::Volume> all {{"internal", "INTERNAL", emmc.string(), "vfat"}};
            if (in)
                all.push_back({"sda1", "STICK", stick.string(), "vfat", true});
            return all;
        }, [this] { return internal; }, stick);
        app::Document::Config cfg;
        cfg.dataDir = inside / "data" / "driftos";
        cfg.bootUsbRoot = inside;
        cfg.place = place;
        cfg.resume = false;
        cfg.autosave = false;
        doc.emplace(cfg);
        (void) doc->start(0);
        rig.emplace(cfg.dataDir, &doc->bus(), &*doc, place);
    }
    static fs::path recordings(const fs::path& disk) { return disk / "PIONEER DJ SAMPLER" / "Samples" / "Recordings"; }
    static std::vector<std::string> wavs(const fs::path& disk)
    {
        std::vector<std::string> names;
        std::error_code ec;
        for (fs::directory_iterator it(recordings(disk), ec), end; ! ec && it != end; it.increment(ec))
            if (it->path().extension() == ".wav")
                names.push_back(it->path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }
    void pull() // the empty mount point is left, and the mount table still has the stick
    {
        fs::rename(stick, root / "pulled");
        fs::create_directories(stick);
    }
    void edits()
    {
        rig->samples.edits().drain();
        rig->settle();
    }
    fs::path root, emmc, inside, stick;
    bool in = true, internal = false; // the stick; SAVE TO
    std::shared_ptr<const app::SavePlace> place;
    std::optional<app::Document> doc;
    std::optional<Rig> rig;
};
} // namespace

TEST_CASE("live take: a stick that cannot be written costs no take", "[save-to]")
{
    InsideRig t("save-to-failed");
    auto& r = *t.rig;
    fs::create_directories(t.recordings(t.stick).parent_path());
    std::ofstream(t.recordings(t.stick)) << "a file where the folder goes: every write fails";
    r.sampleTake(0, 1);
    CHECK(t.wavs(t.inside) == std::vector<std::string> {"REC S01 T02 001.wav"});
    const auto* ref = r.bus().project().sample(r.track(0, 1).playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Ext:DriftOSInternalSamples/Recordings/REC S01 T02 001.wav");
}

TEST_CASE("live take: an edit whose stick goes out is not reported as saved", "[save-to]")
{
    InsideRig t("save-to-edit");
    auto& r = *t.rig;
    r.sampleTake(0, 1);
    REQUIRE(t.wavs(t.stick).size() == 1);
    const auto take = r.track(0, 1).playback.sample;
    SECTION("while it is written")
    {
        HeldWorkers held(r.samples.edits());
        REQUIRE(r.cmd("sampling.saveRecording.COPY", 1, 0, 1));
        t.pull();
        held.release();
        t.edits();
        CHECK(fs::is_empty(t.stick));
    }
    SECTION("before it is written: another name for a take goes where a take can go now")
    {
        t.in = false;
        CHECK_FALSE(r.cmd("sampling.saveRecording.COPY", 1, 0, 1));
        CHECK_FALSE(r.cmd("sampling.reverse", 1, 0));
        t.edits();
    }
    CHECK(r.track(0, 1).playback.sample == take);
    CHECK_FALSE(fs::exists(t.inside / "PIONEER DJ SAMPLER"));
}

TEST_CASE("live take: a take whose file is gone is not reported as saved, and SAVE in EDIT writes it again", "[save-to]")
{
    InsideRig t("save-to-lost");
    auto& r = *t.rig;
    r.sampleTake(0, 1);
    const auto file = t.stick / "PIONEER DJ SAMPLER" / "Samples" / "Recordings" / "REC S01 T02 001.wav";
    REQUIRE(fs::is_regular_file(file));
    REQUIRE(r.view().unsaved == 1u << 1); // track 2's
    const auto take = r.track(0, 1).playback.sample;
    fs::remove(file); // it never reached the stick
    REQUIRE(r.cmd("live.saveTrack", 0, 1));
    CHECK(r.view().unsaved == 1u << 1); // still a take that needs saving
    REQUIRE(r.cmd("sampling.saveRecording.REC S01 T02 001", 1, 0, 1));
    t.edits();
    CHECK(t.wavs(t.stick) == std::vector<std::string> {"REC S01 T02 001.wav"});
    CHECK(r.view().unsaved == 0);
    CHECK(r.track(0, 1).playback.sample == take);
    const auto written = services::library::contentIdOfFile(file); // what the project expects when it opens
    CHECK((written && written.value() == take));
}

TEST_CASE("live take: a take on the internal storage gets its name there while the stick is out", "[save-to]")
{
    InsideRig t("save-to-named");
    auto& r = *t.rig;
    REQUIRE(r.cmd("sampling.record", 1, 0));
    t.in = false; // pulled while it is recorded
    r.endTake(0, 1);
    REQUIRE(t.wavs(t.inside).size() == 1);
    REQUIRE(r.cmd("sampling.saveRecording.KICK", 1, 0, 1));
    t.edits();
    CHECK(t.wavs(t.inside) == std::vector<std::string> {"KICK.wav", "REC S01 T02 001.wav"});
}

TEST_CASE("live take: with SAVE TO on INTERNAL a take on a stick that is out gets its new name there", "[save-to]")
{
    InsideRig t("save-to-switched");
    auto& r = *t.rig;
    r.sampleTake(0, 1);
    REQUIRE(t.wavs(t.stick).size() == 1);
    const auto take = r.track(0, 1).playback.sample;
    t.in = false;
    t.internal = true;
    r.samples.followPlace(); // as the program's loop does
    REQUIRE(r.cmd("sampling.saveRecording.KICK", 1, 0, 1));
    t.edits();
    CHECK(t.wavs(t.inside) == std::vector<std::string> {"KICK.wav"});
    CHECK(r.track(0, 1).playback.sample != take);
}

TEST_CASE("live take: ZERO SNAP writes no file and needs no stick", "[save-to]")
{
    const bool in = GENERATE(true, false);
    CAPTURE(in);
    InsideRig t("save-to-snap");
    auto& r = *t.rig;
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 0);
    REQUIRE(r.cmd("sampling.select", 0, 1000, 5000));
    t.in = in;
    CHECK(r.cmd("sampling.zeroSnap", 0, 0));
}

TEST_CASE("live take: an overdub pass is kept when the stick goes out", "[save-to]")
{
    enum class Out { No, Before, Unwritable };
    const auto out = GENERATE(Out::No, Out::Before, Out::Unwritable);
    CAPTURE(static_cast<int>(out));
    InsideRig t("save-to-overdub");
    auto& r = *t.rig;
    r.arm(0, 3);
    r.finishLive();
    const auto take = r.track(0, 3).playback.sample;
    REQUIRE_FALSE(take.empty());
    if (out == Out::Before)
        t.in = false;
    else if (out == Out::Unwritable)
    {
        fs::remove_all(t.recordings(t.stick));
        std::ofstream(t.recordings(t.stick)) << "every write fails";
    }
    auto& l = r.lane(3);
    l.overdubStart = 2000;
    l.overdubNudge = 0;
    l.overdubChannels = 1;
    l.overdubSide = 0;
    l.overdubSeq = l.overdubSeq + 1;
    l.overdubState = static_cast<std::int32_t>(cap::OverdubState::Done);
    r.settle();
    r.settle();
    CHECK(r.track(0, 3).playback.sample != take); // the pass is on the track
    const auto& disk = out == Out::No ? t.stick : t.inside;
    CHECK(std::ranges::count(t.wavs(disk), "LIVE OVERDUB.wav") == 1);
    CHECK(fs::exists(t.inside / "PIONEER DJ SAMPLER") == (out != Out::No));
}

TEST_CASE("live take: without SAVE TO's stick no recording starts, and a stick pulled meanwhile loses no take",
          "[save-to]")
{
    InsideRig t("save-to");
    auto& r = *t.rig;
    const auto &inside = t.inside, &stick = t.stick;
    auto& in = t.in;
    in = false;
    CHECK_FALSE(r.cmd("live.arm", 0, 1));
    CHECK_FALSE(r.cmd("sampling.record", 1, 0));
    in = true;
    CHECK(r.cmd("live.arm", 0, 1));
    REQUIRE(r.cmd("live.disarm", 0, 1));
    r.sampleTake(0, 1);
    const auto name = fs::path("PIONEER DJ SAMPLER") / "Samples" / "Recordings" / "REC S01 T02 001.wav";
    CHECK(fs::is_regular_file(stick / name));
    CHECK_FALSE(fs::exists(inside / "PIONEER DJ SAMPLER"));
    REQUIRE(r.cmd("sampling.record", 2, 0));
    in = false; // pulled while it is recorded
    r.endTake(0, 2);
    const auto kept = inside / "PIONEER DJ SAMPLER" / "Samples" / "Recordings" / "REC S01 T03 001.wav";
    CHECK(fs::is_regular_file(kept));
    const auto* ref = r.bus().project().sample(r.track(0, 2).playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Ext:DriftOSInternalSamples/Recordings/REC S01 T03 001.wav");
}

TEST_CASE("live take: SAVE RECORDING under the take's own name keeps its file; another name writes and loads a copy")
{
    const auto lib = scratch("save-recording");
    Rig r(lib);
    const auto files = [&] {
        std::vector<std::string> names;
        for (const auto& e : fs::directory_iterator(lib / "Recordings"))
            names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    };
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    const auto take = r.track(0, 1).playback.sample;
    REQUIRE_FALSE(take.empty());
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    const auto before = files();
    REQUIRE(before.size() == 1);
    const auto stem = fs::path(before.front()).stem().string();

    // The take's own name (what the dialog proposes): kept as recorded, no second file.
    REQUIRE(r.cmd(std::string("sampling.saveRecording.") + stem, 1, 0, 1));
    r.settle();
    CHECK((r.view().unsaved >> 1 & 1u) == 0u);
    CHECK(r.track(0, 1).playback.sample == take);
    CHECK(files() == before);

    // Another name with SAVE & REPLACE: the recording is written under it and the track plays that file.
    r.sampleTake(0, 2);
    const auto second = r.track(0, 2).playback.sample;
    REQUIRE((r.view().unsaved >> 2 & 1u) == 1u);
    REQUIRE(r.cmd("sampling.saveRecording.KICK LOOP", 2, 0, 1));
    r.samples.edits().drain();
    r.settle();
    CHECK(fs::exists(lib / "Recordings" / "KICK LOOP.wav"));
    CHECK((r.view().unsaved >> 2 & 1u) == 0u);
    const auto* ref = r.bus().project().sample(r.track(0, 2).playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->name == "KICK LOOP"); // the copy gets its own path and name
    CHECK(fs::path(ref->path).filename() == "KICK LOOP.wav");
    CHECK(r.track(0, 2).playback.sample != second);
    CHECK(files().size() == 3);
    REQUIRE(r.bus().undo()); // one step: the take's own name and file again
    const auto* back = r.bus().project().sample(r.track(0, 2).playback.sample);
    REQUIRE(back != nullptr);
    CHECK(back->name != "KICK LOOP");
    CHECK(r.track(0, 2).playback.sample == second);
    REQUIRE(r.cmd("sampling.screen", 0));
}

TEST_CASE("live take: takes are named as on the stock unit: bpm<tempo>_<n>beat_<k>, Qbeat and Hbeat under a beat, no "
          "beat tag for MANUAL or a take ended early, the tempo rounded, k the first free number")
{
    const auto lib = scratch("stock-names");
    Rig r(lib);
    r.arm(0, 0);
    fs::create_directories(lib / "Recordings");
    const auto take = [&](int t, float bpm, float beats) {
        const auto seq = r.nextSeq(t);
        r.lane(t).liveScene = 0;
        r.lane(t).liveState = static_cast<std::int32_t>(cap::LiveState::Done);
        r.status().writeFinished({seq, 2000, 4000, 500, t, 0, 1, 0, 0, bpm, beats});
        std::vector<std::string> before; // the recordings (each has its tempo beside it: <name>.wav.dat)
        for (const auto& e : fs::directory_iterator(lib / "Recordings"))
            if (e.path().extension() == ".wav")
                before.push_back(e.path().stem().string());
        r.settle();
        r.settle();
        REQUIRE_FALSE(r.track(0, t).playback.sample.empty()); // on its track
        std::string added; // identical audio can still have separate recording names
        for (const auto& e : fs::directory_iterator(lib / "Recordings"))
        {
            const auto stem = e.path().stem().string();
            if (e.path().extension() == ".wav" && std::find(before.begin(), before.end(), stem) == before.end())
                added = stem;
        }
        const auto* ref = r.bus().project().sample(r.track(0, t).playback.sample);
        REQUIRE(ref != nullptr);
        CHECK(ref->name == added);
        return added;
    };
    CHECK(take(1, 121.5f, 0.25f) == "bpm122_Qbeat_0");
    CHECK(take(2, 121.5f, 0.5f) == "bpm122_Hbeat_0");
    CHECK(take(3, 120.4f, 4.0f) == "bpm120_4beat_0");
    CHECK(take(4, 120.4f, 4.0f) == "bpm120_4beat_1");
    CHECK(take(5, 120.9f, 32.0f) == "bpm121_32beat_0");
    CHECK(take(6, 99.5f, 0.0f) == "bpm100_0"); // MANUAL, or ended early
    CHECK(take(7, 120.0f, 1.0f) == "bpm120_1beat_0");
    fs::remove(lib / "Recordings" / "bpm120_4beat_0.wav"); // the first free number, as SAVE gives it on the unit
    fs::remove(lib / "Recordings" / "bpm120_4beat_0.wav.dat");
    CHECK(take(8, 120.4f, 4.0f) == "bpm120_4beat_0");
}

TEST_CASE("live take: SAVE of a track keeps its unsaved take at once; UNLOAD of a track takes its sample off, the "
          "live take's own as live.unload does")
{
    const auto lib = scratch("track-save-unload");
    Rig r(lib);
    REQUIRE(r.load(0, 3, "before"));
    r.arm(0, 3);
    r.finishLive();
    const auto take = r.track(0, 3).playback.sample;
    REQUIRE(take != "before");
    REQUIRE((r.view().unsaved >> 3 & 1u) == 1u);
    CHECK_FALSE(r.cmd("live.saveTrack", 0, 2)); // no take there
    REQUIRE(r.cmd("live.saveTrack", 0, 3));
    CHECK((r.view().unsaved >> 3 & 1u) == 0u);
    CHECK_FALSE(r.view().liveUnsaved);
    CHECK(r.track(0, 3).playback.sample == take); // kept as it is
    CHECK_FALSE(r.cmd("live.saveTrack", 0, 3));   // saved already

    // The live take's own track: the sample from before the take comes back, as live.unload.
    REQUIRE(r.cmd("live.unloadTrack", 0, 3));
    CHECK(r.track(0, 3).playback.sample == "before");
    CHECK(r.view().liveTrack == -1);
    // Another track's sample: off at once, its playback settings kept; undoable.
    REQUIRE(r.load(0, 5, "other"));
    const auto length = r.track(0, 5).playback.length;
    REQUIRE(r.cmd("live.unloadTrack", 0, 5));
    CHECK(r.track(0, 5).playback.sample.empty());
    CHECK(r.track(0, 5).playback.length == length);
    REQUIRE(r.bus().undo());
    CHECK(r.track(0, 5).playback.sample == "other");
    CHECK_FALSE(r.cmd("live.unloadTrack", 0, 6)); // nothing there

    // An unsaved SAMPLING/EDIT take: SAVE keeps it; UNLOAD drops it with its badge.
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    REQUIRE(r.cmd("live.unloadTrack", 0, 1));
    CHECK(r.track(0, 1).playback.sample.empty());
    CHECK((r.view().unsaved >> 1 & 1u) == 0u);
    r.sampleTake(0, 2);
    REQUIRE((r.view().unsaved >> 2 & 1u) == 1u);
    REQUIRE(r.cmd("live.saveTrack", 0, 2));
    CHECK((r.view().unsaved >> 2 & 1u) == 0u);
    REQUIRE(r.cmd("sampling.screen", 0));
}

TEST_CASE("live take: INPUT MONITOR starts OFF; with LIVE SAMPLING open the input monitor follows it, and goes off "
          "when the screen closes")
{
    using gui::screens::kLiveMonitor;
    Rig rig(scratch("monitor"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    const auto blocks = [&](int n) {
        for (int i = 0; i < n; ++i)
            runBlock(host);
        rig.router.frame(0);
    };
    CHECK(rig.view().settings[kLiveMonitor] == 0.0f);
    REQUIRE(rig.cmd("live.screen", 1));
    blocks(4);
    CHECK_FALSE(host.engine().outputs().input().on()); // OFF: the input is not heard
    REQUIRE(rig.cmd("sampling.set", kLiveMonitor, 1));
    blocks(4);
    CHECK(host.engine().outputs().input().on());
    REQUIRE(rig.cmd("live.screen", 0)); // closed: off, whatever INPUT MONITOR says
    blocks(64);
    CHECK_FALSE(host.engine().outputs().input().on());
    REQUIRE(rig.cmd("live.screen", 1)); // open again with ON: on
    blocks(4);
    CHECK(host.engine().outputs().input().on());
    REQUIRE(rig.cmd("sampling.set", kLiveMonitor, 0));
    blocks(64);
    CHECK_FALSE(host.engine().outputs().input().on());
    REQUIRE(rig.cmd("sampling.screen", 1)); // SAMPLING/EDIT monitors as before
    blocks(4);
    CHECK(host.engine().outputs().input().on());
    REQUIRE(rig.cmd("sampling.screen", 0));
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: SAMPLING/EDIT hears its input, but not with SOURCE on RESAMPLE or a track: RESAMPLE would "
          "record the microphone with the song", "[track-source]")
{
    using gui::screens::kSmpSource;
    Rig rig(scratch("monitor-source"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    const auto hears = [&] {
        for (int i = 0; i < 64; ++i)
            runBlock(host);
        rig.router.frame(0);
        return host.engine().outputs().input().on();
    };
    REQUIRE(rig.cmd("sampling.screen", 1));
    CHECK(hears()); // LINE IN
    REQUIRE(rig.cmd("sampling.set", kSmpSource, model::input::kCodeSpecial));
    CHECK_FALSE(hears());
    REQUIRE(rig.cmd("sampling.set", kSmpSource, model::input::kCodeLineL));
    CHECK(hears());
    REQUIRE(rig.cmd("sampling.set", kSmpSource, model::input::kCodeTrackFirst + 4));
    CHECK_FALSE(hears());
    CHECK(rig.view().settings[kSmpSource] == static_cast<float>(model::input::kCodeTrackFirst + 4));
    REQUIRE(rig.cmd("sampling.screen", 0));
    REQUIRE(rig.cmd("sampling.screen", 1)); // open again on a track: still not heard
    CHECK_FALSE(hears());
    REQUIRE(rig.cmd("sampling.screen", 0));
}

TEST_CASE("live take: one track sampled to a pad while the whole song plays, begun and ended on the bar lines",
          "[track-source][live-stop]")
{
    using gui::screens::kLiveLength;
    using gui::screens::kLiveMonitor;
    using Buf = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;
    const auto tone = [](float level) {
        constexpr int frames = 10 * 88200;
        Buf b(dsp::allocateSampleBuffer(frames, 1, 44100.0));
        REQUIRE(b);
        std::fill_n(dsp::writableChannel(b.get(), 0), frames, level);
        return b;
    };
    const Buf song = tone(0.10f), vocoder = tone(0.30f); // freed after the engine, which holds them
    Rig rig(scratch("track-source"));
    app::EngineHost host {2, 0, 44100.0};
    rig.ctx.engine = &host;
    const auto run = [&](std::int64_t frames) {
        for (std::int64_t f = 0; f < frames; f += engine::kBlockFrames)
        {
            runBlock(host, 0.05f); // the microphone
            rig.settle();
        }
    };
    run(16 * engine::kBlockFrames);
    REQUIRE(host.bridge().installSample(0, 0, song.get()));
    REQUIRE(host.bridge().installSample(0, 1, vocoder.get()));
    run(8 * engine::kBlockFrames);
    REQUIRE(host.bridge().postNote({.pad = 1, .track = 1, .velocity = 127}));
    run(40 * engine::kBlockFrames);
    const float alone = host.engine().outputs().resampleTap(0)[engine::kBlockFrames - 1]; // the vocoder's level
    REQUIRE(alone > 0.05f);
    REQUIRE(host.bridge().postNote({.pad = 0, .track = 0, .velocity = 127}));
    REQUIRE(host.bridge().transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play, 0.0));

    REQUIRE(rig.cmd("live.screen", 1));
    REQUIRE(rig.cmd("sampling.set", kLiveMonitor, 1)); // the player hears the microphone too
    REQUIRE(rig.cmd("sampling.set", kLiveLength, engine::taps::kLiveManual));
    REQUIRE(rig.cmd("live.source", 3, model::input::kCodeTrackFirst + 1)); // track 4 records TRACK 2 OUT
    CHECK(rig.view().liveSources[3] == model::input::kCodeTrackFirst + 1);
    run(kBarFrames / 2);
    const float master = host.engine().outputs().resampleTap(0)[engine::kBlockFrames - 1];
    CHECK(master > alone + 0.05f); // the song and the microphone are in the master
    REQUIRE(rig.cmd("live.arm", 0, 3));
    run(2 * kBarFrames); // into the take's second bar
    REQUIRE(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Recording);
    REQUIRE(rig.cmd("live.disarm", 0, 3));
    run(kBeatFrames);
    CHECK(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Recording);
    run(kBarFrames);
    REQUIRE(rig.view().liveTrack == 3);
    CHECK(rig.status().lane(3).liveLength.load() == 2 * kBarFrames);
    const auto* take = rig.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {3});
    REQUIRE(take != nullptr);
    CHECK(take->frames == 2 * kBarFrames + 2 * kBeatFrames); // a beat of margin either side
    std::int64_t other = 0;
    for (std::int64_t i = 0; i < take->frames; ++i)
        for (int c = 0; c < take->channels; ++c)
            other += std::abs(dsp::sampleAt(*take, c, i) - alone) > 2e-3f ? 1 : 0;
    CHECK(other == 0); // the vocoder and nothing else
    // The take loops on its track now: OVERDUB from its own track would record it again, from the vocoder's it adds one.
    run(kBarFrames / 2);
    REQUIRE(static_cast<cap::LiveState>(rig.status().lane(3).liveState.load()) == cap::LiveState::Looping);
    REQUIRE(rig.cmd("live.source", 3, model::input::kCodeTrackFirst + 3));
    CHECK_FALSE(rig.cmd("live.overdub", 4));
    REQUIRE(rig.cmd("live.source", 3, model::input::kCodeTrackFirst + 1));
    CHECK(rig.cmd("live.overdub", 4));
    REQUIRE(rig.cmd("live.screen", 0));
}

TEST_CASE("live take: discard and project replacement revisit a lower free recording number",
          "[file-workflows]")
{
    const auto lib = scratch("counter");
    Rig r(lib);
    REQUIRE(r.cmd("sampling.screen", 1));
    const auto first = lib / "Recordings" / "REC S01 T02 001.wav";
    const auto second = lib / "Recordings" / "REC S01 T02 002.wav";
    r.sampleTake(0, 1);
    REQUIRE(fs::exists(first));
    REQUIRE(r.cmd("sampling.keep", 1, 0));
    r.sampleTake(0, 1);
    REQUIRE(fs::exists(second));
    REQUIRE(fs::remove(first)); // a lower number is free while the cache still points at 002

    SECTION("discard rewinds the slot cache")
    {
        REQUIRE(r.cmd("sampling.discard", 1, 0));
        REQUIRE_FALSE(fs::exists(second));
    }
    SECTION("a new project resets the cache and preserves kept recordings")
    {
        REQUIRE(r.cmd("sampling.keep", 1, 0));
        static_cast<void>(r.bus().replaceProject(model::newProject()));
        r.bus().flush();
        REQUIRE(fs::exists(second));
    }
    r.sampleTake(0, 1);
    CHECK(fs::exists(first));
}
