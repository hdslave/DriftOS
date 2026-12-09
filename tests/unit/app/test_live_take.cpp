// Takes keep their track (app/views/track/Sampling.cpp): an edit that would replace a slot holding an unsaved take, or
// one a take is on its way to, is refused — the Frame area's swaps, pastes and deletes, and the undo or redo of one;
// a take whose track plays another sample since is no longer that track's; LIVE SAMPLING's UNLOAD puts back the
// track's sample from before the take; OPEN / CREATE NEW wait for the live take, and a new project forgets the takes.
// No engine: the tests publish the capture hub's status as the SamplingStage and the LiveSampler would.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "dsp/SampleBuffer.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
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
    explicit Rig(const fs::path& lib, edit::CommandBus* external = nullptr, app::Document* doc = nullptr)
        : samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; })
    {
        ctx.bus = external != nullptr ? external : &own;
        ctx.samples = &samples;
        ctx.document = doc;
        app::registerAreas(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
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
        auto& st = status();
        st.liveTrack = t;
        st.liveScene = scene;
        st.liveState = static_cast<std::int32_t>(cap::LiveState::Armed);
        router.frame(0);
    }
    // The armed live take complete, and on its track.
    void finishLive(bool stereo = false)
    {
        auto& st = status();
        st.liveStart = 2000;
        st.liveLength = 4000;
        st.liveMargin = 500;
        st.ringChannels = stereo ? 2 : 1;
        st.liveSeq = st.liveSeq + 1;
        st.liveState = static_cast<std::int32_t>(cap::LiveState::Done);
        settle();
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
    r.status().liveState = static_cast<std::int32_t>(cap::LiveState::Recording);
    r.router.frame(0);
    CHECK_FALSE(r.cmd("track.delete", 2, 3, 0));
    REQUIRE(r.cmd("live.disarm"));
    r.status().liveState = static_cast<std::int32_t>(cap::LiveState::Idle); // stopped before any take
    r.router.frame(0);
    REQUIRE(r.bus().undo()); // nothing on its way any more
    CHECK(r.track(0, 3).playback.sample == "first");

    // Redo: the swap waits in the redo history while a take is armed on its scene.
    r.arm(0, 3);
    CHECK_FALSE(r.bus().redo());
    CHECK(r.track(0, 3).playback.sample == "first");
    REQUIRE(r.cmd("live.disarm"));
    r.status().liveState = static_cast<std::int32_t>(cap::LiveState::Idle);
    r.router.frame(0);
    CHECK(r.bus().redo());
    CHECK(r.track(2, 3).playback.sample == "first");

    // The arm sent but not reported by the engine yet holds the slot too.
    REQUIRE(r.cmd("live.arm", 2, 3));
    CHECK_FALSE(r.cmd("scene.swap", 2, 7));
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
        CHECK(fs::exists(lib / "Recordings" / "REC S01 T04 001.wav")); // the take stays in Recordings/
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

TEST_CASE("live take: OPEN and CREATE NEW wait for the live take; a new project forgets the takes")
{
    const auto dir = scratch("project");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    Rig r(dir, &doc.bus(), &doc);
    const auto* pv = static_cast<const gui::screens::ProjectView*>(r.router.view("project"));
    REQUIRE(pv != nullptr);
    REQUIRE(pv->source != nullptr);
    auto& src = *pv->source;
    bool ok = false;
    std::string error;
    src.create("First", [&](bool k, std::string e) { ok = k, error = std::move(e); });
    REQUIRE(ok);

    r.arm(0, 3); // on its way
    src.create("Second", [&](bool k, std::string e) { ok = k, error = std::move(e); });
    CHECK_FALSE(ok);
    CHECK(error == "Save or unload the live take before changing projects");
    r.finishLive(); // unsaved
    REQUIRE(r.view().liveUnsaved);
    src.create("Second", [&](bool k, std::string e) { ok = k, error = std::move(e); });
    CHECK_FALSE(ok);
    gui::screens::ProjectEntry first;
    first.name = "First";
    src.open(first, {}, [&](bool k, std::string e, std::vector<std::string>) { ok = k, error = std::move(e); });
    CHECK_FALSE(ok);
    CHECK(error == "Save or unload the live take before changing projects");
    CHECK(src.currentName() == "First");

    // A SAMPLING take (unsaved, not live) does not hold the project; the new one forgets it and the saved live take.
    REQUIRE(r.cmd("live.save", 0));
    REQUIRE(r.cmd("sampling.screen", 1));
    r.sampleTake(0, 1);
    REQUIRE((r.view().unsaved >> 1 & 1u) == 1u);
    src.create("Second", [&](bool k, std::string e) { ok = k, error = std::move(e); });
    REQUIRE(ok);
    doc.bus().flush();
    CHECK(r.view().unsaved == 0);
    CHECK(r.view().liveTrack == -1);
    CHECK_FALSE(r.cmd("sampling.discard", 1, 0));
    CHECK(r.cmd("scene.swap", 0, 2));
}

TEST_CASE("live take: NORMALIZE keeps the original and the selection and can be undone")
{
    const auto lib = scratch("normalize");
    Rig r(lib);
    r.arm(0, 3, true);
    r.finishLive(true);
    const auto original = r.track(0, 3).playback;
    REQUIRE(r.view().liveCanNormalize);
    REQUIRE(r.cmd("live.normalize"));
    CHECK_FALSE(r.cmd("live.normalize"));
    r.settle(); // write the copy
    r.settle(); // decode and install
    r.settle();
    const auto& normalized = r.track(0, 3).playback;
    REQUIRE(normalized.sample != original.sample);
    CHECK(normalized.start == original.start);
    CHECK(normalized.length == original.length);
    CHECK(normalized.loopStart == original.loopStart);
    CHECK(r.view().liveUnsaved);
    CHECK(fs::exists(lib / "Recordings" / "REC S01 T04 001.wav"));
    CHECK(fs::exists(lib / "Recordings" / "REC S01 T04 001 NORM.wav"));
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
void runBlock(app::EngineHost& host)
{
    std::vector<float> silence(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::array<const float*, engine::Engine::kInputs> in {};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = bufs[c].data();
    for (auto& i : in)
        i = silence.data();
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

    // RETRO off: LIVE SAMPLING allocates no ring (it comes with the first REC).
    REQUIRE(rig.cmd("live.screen", 1));
    CHECK(rig.view().hub == nullptr);

    // RETRO on: the ring at once, so the bars before REC are in it; the live sampler is told.
    REQUIRE(rig.cmd("sampling.set", kLiveRetro, 1));
    CHECK(rig.view().settings[kLiveRetro] == 1.0f);
    REQUIRE(rig.view().hub != nullptr);
    runBlock(host);
    CHECK(host.engine().sampling().live().retro());

    // Off again: the sampler is told; the ring stays (as after any REC).
    REQUIRE(rig.cmd("sampling.set", kLiveRetro, 0));
    runBlock(host);
    CHECK_FALSE(host.engine().sampling().live().retro());
    CHECK(rig.view().hub != nullptr);
    REQUIRE(rig.cmd("live.screen", 0));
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
