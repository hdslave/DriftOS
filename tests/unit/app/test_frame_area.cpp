// The Frame area through app::UiRouter (no GUI, no engine): ARRANGER, SCENE MANAGER, MIXER / AFS and BPM/QUANTIZE
// commands reach the model as undoable domain edits, and their views read it back.
#include "app/AnalogFilterCv.h"
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "fx/EffectRegistryOrder.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/Layout.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/theme/Theme.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    Rig()
    {
        context.bus = &bus;
        app::registerFrameArea(router, context);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    template <class T>
    const T& view(std::string_view name)
    {
        const auto* v = static_cast<const T*>(router.view(name));
        REQUIRE(v != nullptr);
        return *v;
    }
    const model::Project& p() const { return bus.project(); }
};
} // namespace

TEST_CASE("Frame area: ARRANGER commands and view")
{
    Rig r;
    CHECK(r.view<gui::screens::ArrangerView>("arranger").rows.empty());
    REQUIRE(r.cmd("scene.queue", 2, 5)); // no engine: the selection changes at once
    CHECK(r.p().settings.currentScene == 2);
    REQUIRE(r.cmd("arranger.insertCurrent", 0));
    REQUIRE(r.cmd("arranger.append", 2, 4)); // END OF ARRANGEMENT, REPEAT turned to 4
    CHECK_FALSE(r.cmd("arranger.insertCurrent", 5)); // past the end
    REQUIRE(r.cmd("arranger.edit", 0, 3, 1255)); // BPM 125.5
    const auto& v = r.view<gui::screens::ArrangerView>("arranger");
    REQUIRE(v.rows.size() == 2);
    CHECK(v.rows[0].scene == 2);
    CHECK(v.rows[0].pattern == 5);
    CHECK(v.rows[0].bpm == 125.5f);
    CHECK(v.rows[1].repeats == 4);
    CHECK(v.rows[1].length16 == 4 * 16);
    CHECK(v.playing == -1);

    REQUIRE(r.cmd("arranger.copy", 1));
    CHECK(r.view<gui::screens::ArrangerView>("arranger").clipboardHasRow);
    REQUIRE(r.cmd("arranger.paste", 0));
    REQUIRE(r.cmd("arranger.move", 0, 2));
    REQUIRE(r.cmd("arranger.duplicate", 0));
    REQUIRE(r.cmd("arranger.delete", 0));
    CHECK(r.p().arrangement.sections.size() == 3);
    REQUIRE(r.cmd("arranger.clear"));
    CHECK(r.p().arrangement.sections.empty());
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().arrangement.sections.size() == 3);
    REQUIRE(r.cmd("edit.redo"));
    CHECK(r.p().arrangement.sections.empty());
    CHECK_FALSE(r.cmd("arranger.start", 0)); // no rows, no engine
}

TEST_CASE("Frame area: COPY CURRENT SCENE TO is undoable and leaves the clipboard alone")
{
    Rig r;
    auto project = model::newProject();
    project->scenes[1].patterns[0].cells[3][0].trig = model::Trig::Full;
    project->scenes[2].patterns[0].cells[5][7].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(project));
    REQUIRE(r.cmd("pattern.copy", 2, 0));
    REQUIRE(r.cmd("scene.copyTo", 1, 2));
    CHECK(r.p().scenes[2] == r.p().scenes[1]);
    CHECK(r.view<gui::screens::SceneManagerView>("sceneManager").clipboard.kind ==
          gui::screens::SceneClipboard::Kind::Pattern);
    CHECK_FALSE(r.cmd("scene.copyTo", 1, 1));
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().scenes[2].patterns[0].cells[5][7].trig == model::Trig::Full);
}

TEST_CASE("Frame area: SCENE MANAGER commands and view")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].patterns[0].cells[3][0].trig = model::Trig::Full;
    p->scenes[0].patterns[0].cells[3][9].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(p));

    const auto& v = r.view<gui::screens::SceneManagerView>("sceneManager");
    const auto revision = v.revision;
    REQUIRE(v.scenes.size() == 16);
    CHECK(v.scenes[0].patterns[0].hasContent);
    CHECK(v.scenes[0].patterns[0].triggers[3] == ((1ull << 0) | (1ull << 9)));
    CHECK_FALSE(v.scenes[1].hasContent);
    const auto unrelatedSceneRevision = v.scenes[1].revision;
    const auto destinationRevision = v.scenes[4].revision;
    REQUIRE(r.cmd("scene.queue", 2, 1));
    CHECK(r.view<gui::screens::SceneManagerView>("sceneManager").revision == revision);

    REQUIRE(r.cmd("scene.copy", 0));
    REQUIRE(r.cmd("scene.paste", 4));
    CHECK(r.p().scenes[4].patterns[0].cells[3][9].trig == model::Trig::Full);
    const auto& updated = r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(updated.scenes[1].revision == unrelatedSceneRevision);
    CHECK(updated.scenes[4].revision != destinationRevision);
    CHECK(updated.scenes[4].patterns[0].triggers[3][9]);
    CHECK_FALSE(r.cmd("pattern.paste", 1, 1)); // the clipboard holds a scene
    REQUIRE(r.cmd("pattern.copy", 0, 0));
    REQUIRE(r.cmd("pattern.paste", 1, 2));
    REQUIRE(r.cmd("pattern.swap", 1 * 16 + 2, 1 * 16 + 3));
    CHECK(r.p().scenes[1].patterns[3].cells[3][0].trig == model::Trig::Full);
    REQUIRE(r.cmd("steps.copy", 0, 3, (9 << 8) | 1));
    REQUIRE(r.cmd("steps.paste", 2 * 16, 7, 0));
    CHECK(r.p().scenes[2].patterns[0].cells[7][0].trig == model::Trig::Full);
    REQUIRE(r.cmd("steps.delete", 0, -1, (0 << 8) | 16));
    CHECK(r.p().scenes[0].patterns[0].cells[3][0].empty());
    REQUIRE(r.cmd("track.copy", 4, 3, 1));
    REQUIRE(r.cmd("track.paste", 5, 8, 1));
    CHECK(r.p().scenes[5].patterns[0].cells[8][9].trig == model::Trig::Full);
    REQUIRE(r.cmd("track.delete", 5, 8, 1));
    // TRACK SETTING's swap: track 4 of scene 5 (the pasted scene 1) with its column of pattern 1 goes to track 8, and
    // back with undo.
    REQUIRE(r.cmd("track.exchange", 4, 3, 7));
    CHECK(r.p().scenes[4].patterns[0].cells[7][9].trig == model::Trig::Full);
    CHECK(r.p().scenes[4].patterns[0].cells[3][9].empty());
    CHECK_FALSE(r.cmd("track.exchange", 4, 3, 3));
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().scenes[4].patterns[0].cells[3][9].trig == model::Trig::Full);
    CHECK(r.p().scenes[4].patterns[0].cells[7][9].empty());
    REQUIRE(r.cmd("scene.swap", 4, 6));
    REQUIRE(r.cmd("scene.delete", 6));
    CHECK_FALSE(r.cmd("scene.delete", 6)); // already the default

    v.setName(3, "CHORUS");
    CHECK(r.p().scenes[3].name == "CHORUS");
    const auto& after = r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(after.revision != revision);
    CHECK(after.scenes[3].name == "CHORUS");
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().scenes[3].name.empty());
}

TEST_CASE("Frame area: SCENE MANAGER refreshes only edited pattern summaries")
{
    Rig r;
    auto project = model::newProject();
    project->scenes[0].patterns[1].cells[5][80].trig = model::Trig::Param;
    r.bus.replaceProject(std::move(project));

    const auto& view = r.view<gui::screens::SceneManagerView>("sceneManager");
    const auto& scene = view.scenes[0];
    const auto untouched = scene.patterns[0].revision;
    auto edited = scene.patterns[1].revision;
    REQUIRE(scene.hasContent);
    CHECK_FALSE(scene.patterns[1].hasContent);
    CHECK(scene.tracksWithTriggers == 0);

    const edit::StepAt hidden {base::SceneIndex {0}, base::PatternIndex {1}, base::TrackIndex {5}, 80};
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(hidden, model::StepCell {})));
    r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK_FALSE(scene.hasContent);
    CHECK(scene.patterns[0].revision == untouched);
    CHECK(scene.patterns[1].revision != edited);
    edited = scene.patterns[1].revision;

    REQUIRE(r.cmd("edit.undo"));
    r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(scene.hasContent);
    CHECK_FALSE(scene.patterns[1].hasContent);
    CHECK(scene.patterns[1].revision != edited);
    CHECK(scene.patterns[0].revision == untouched);
    edited = scene.patterns[1].revision;

    const auto track = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackColour, track, 6)));
    r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(scene.trackColours[0] == 6);
    CHECK(scene.patterns[0].revision == untouched);
    CHECK(scene.patterns[1].revision == edited);

    const edit::StepAt active {base::SceneIndex {0}, base::PatternIndex {1}, base::TrackIndex {4}, 9};
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(active, model::StepCell {model::Trig::Half})));
    r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(scene.patterns[1].hasContent);
    CHECK(scene.patterns[1].triggers[4][9]);
    CHECK(scene.tracksWithTriggers == (1u << 4));
    CHECK(scene.patterns[0].revision == untouched);

    const auto oldDestination = view.scenes[1].patterns.back().revision;
    REQUIRE(r.cmd("scene.copy", 0));
    REQUIRE(r.cmd("scene.paste", 1));
    r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(view.scenes[1].patterns.back().revision != oldDestination);
    CHECK(view.scenes[1].patterns[1].triggers[4][9]);
}

TEST_CASE("Frame area: SCENE MANAGER shows only active full and half triggers across the grid")
{
    Rig r;
    auto project = model::newProject();
    constexpr std::array lengths {1, 31, 32, 33, 63, 64, 65, 95, 96, 97, 127, base::kStepsPerPattern};
    constexpr std::array trigs {model::Trig::Off, model::Trig::Half, model::Trig::Param, model::Trig::Full,
                                model::Trig::Half};
    constexpr int track = 3;
    std::array<base::StepMask, lengths.size()> expected {};
    for (std::size_t p = 0; p < lengths.size(); ++p)
    {
        auto& pattern = project->scenes[0].patterns[p];
        pattern.length = lengths[p];
        for (int step = 0; step < base::kStepsPerPattern; ++step)
        {
            const auto trig = trigs[static_cast<std::size_t>(step) % trigs.size()];
            pattern.cells[track][static_cast<std::size_t>(step)].trig = trig;
            expected[p][step] = step < pattern.length && (trig == model::Trig::Full || trig == model::Trig::Half);
        }
        pattern.cells[0][0].trig = model::Trig::Param;
    }
    r.bus.replaceProject(std::move(project));

    const auto& scene = r.view<gui::screens::SceneManagerView>("sceneManager").scenes[0];
    for (std::size_t p = 0; p < lengths.size(); ++p)
    {
        CAPTURE(lengths[p]);
        const auto& pattern = scene.patterns[p];
        CHECK(pattern.triggers[track] == expected[p]);
        CHECK(pattern.triggers[0].none());
        CHECK(pattern.hasContent == expected[p].any());
        CHECK(pattern.tracksWithTriggers == (expected[p].any() ? (1u << track) : 0u));
    }
    CHECK(scene.hasContent);
}

TEST_CASE("Frame area: MIXER, ANALOG FILTER and BPM/QUANTIZE")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].sendFx.type = model::EffectType::Reverb;
    r.bus.replaceProject(std::move(p));
    const auto& m = r.view<gui::screens::MixerView>("mixer");
    CHECK(m.sendFx != "NONE");
    CHECK(m.masterFx == "NONE");
    REQUIRE(r.cmd("mixer.busPage", 1));
    CHECK(r.view<gui::screens::MixerView>("mixer").busPage == 1);

    auto& values = r.router.values();
    REQUIRE(values.spec("afs.drive") != nullptr);
    CHECK(values.get("afs.active", 0) == 0.0f);
    values.set("afs.active", 0, 1.0f);
    CHECK(r.p().settings.afs.enabled);
    values.set("afs.insertTrack", 0, 3.0f); // TRACK 3
    CHECK(r.p().settings.afs.sendTrack == 2);
    values.set("afs.insertOrder", 0, 1.0f);
    CHECK(r.p().settings.afs.routeMode == model::AfsRouteMode::Post);
    CHECK(r.p().settings.afs.sendMode == 1); // the stock send mode says POST FX too (import / export read it)
    CHECK(values.get("afs.insertOrder", 0) == 1.0f);
    CHECK(values.get("afs.processor", 0) == 0.0f); // EXTERNAL: the analog filter only
    values.set("afs.drive", 0, 300.0f); // no model field: the session keeps it
    CHECK(values.get("afs.drive", 0) == 300.0f);
    REQUIRE(r.bus.undo());
    CHECK(r.p().settings.afs.routeMode != model::AfsRouteMode::Post);

    // A stock file may name a track beside a route that was never set: the filter is on MASTER.
    p = model::newProject();
    p->settings.afs.sendTrack = 0;
    r.bus.replaceProject(std::move(p));
    CHECK(values.get("afs.insertTrack", 0) == 0.0f);
    values.set("afs.active", 0, 1.0f);
    CHECK(r.p().settings.afs.enabled);
    CHECK(r.p().settings.afs.routeMode == model::AfsRouteMode::Master);
    CHECK(values.get("afs.insertTrack", 0) == 0.0f);

    const auto& b = r.view<gui::screens::BpmQuantizeView>("bpmQuantize");
    CHECK(b.recordQuantize == 3); // 1/16 = the default PAD QUANTIZE (STEP)
    REQUIRE(r.cmd("seq.recordQuantize", 0));
    CHECK(r.p().settings.padQuantize == model::QuantizeUnit::Off);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").recordQuantize == 0);
    REQUIRE(r.cmd("seq.recordQuantize", 4)); // 1/8T
    CHECK(r.p().settings.padQuantize == model::QuantizeUnit::EighthTriplet);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").recordQuantize == 4);
    REQUIRE(r.cmd("seq.recordQuantize", 1)); // 1/32
    CHECK(r.p().settings.padQuantize == model::QuantizeUnit::ThirtySecond);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").recordQuantize == 1);
    CHECK_FALSE(r.cmd("seq.recordQuantize", 9));
    REQUIRE(r.cmd("transport.metronome", 1));
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").metronome);
    CHECK_FALSE(r.cmd("transport.nudge", 1)); // no engine
    CHECK_FALSE(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").liveQuantize);
    REQUIRE(r.cmd("seq.liveQuantize", 1)); // LIVE QNT: project.liveQuantize, undoable
    CHECK(r.p().settings.liveQuantize);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").liveQuantize);
    REQUIRE(r.bus.undo());
    CHECK_FALSE(r.p().settings.liveQuantize);
    CHECK_FALSE(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").liveQuantize);
}

TEST_CASE("Frame area: ANALOG FILTER settings reach the engine's slot (scene images), DRIVE and MEASURE too")
{
    app::EngineHost host(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    app::AppContext context;
    context.bus = &bus;
    context.engine = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& values = router.values();
    auto& slot = host.engine().analogFilter();
    const auto blocks = [&host](int n) {
        for (int i = 0; i < n; ++i)
            host.engine().processBlock();
    };
    blocks(2);
    CHECK_FALSE(slot.active());

    values.set("afs.active", 0, 1.0f);
    blocks(8); // the image arrives at a block start, then the 128-sample dip
    CHECK(slot.active());
    CHECK(slot.route() == engine::afs::Route::Master);
    values.set("afs.insertTrack", 0, 5.0f); // TRACK 5
    values.set("afs.insertOrder", 0, 1.0f);
    blocks(8);
    CHECK(slot.route() == engine::afs::Route::TrackPostFx);
    CHECK(slot.track() == 4);
    REQUIRE(bus.undo()); // undo reaches the engine the same way
    blocks(8);
    CHECK(slot.route() == engine::afs::Route::TrackPreFx);

    // No loop on this device (2 outputs, no inputs): MEASURE fails, LOOP says so.
    CHECK(values.get("afs.loop", 0) == 0.0f);
    values.set("afs.ping", 0, 1.0f);
    blocks(2);
    CHECK(host.engine().analogFilter().measuredLatency() == -1);
    CHECK(values.get("afs.latency", 0) == 0.0f); // the feed is published by process(), not by processBlock()
}

TEST_CASE("EngineHost: on a computer, AFS SEND / AFS RETURN put the analog filter loop on the interface's pairs")
{
    constexpr int kOut = 8, kIn = 4, kFrames = 256;
    app::EngineHost host(kOut, kIn, 44100.0);
    host.engine().analogFilter().setConfig({.active = true, .track = -1}); // MASTER through the loop
    std::vector<std::vector<float>> outs(kOut, std::vector<float>(kFrames)), ins(kIn, std::vector<float>(kFrames));
    for (auto& c : ins[2]) // pair 2 = device inputs 3/4: the filter's return
        c = 0.25f;
    for (auto& c : ins[3])
        c = 0.25f;
    std::vector<float*> outPtr;
    std::vector<const float*> inPtr;
    for (auto& o : outs)
        outPtr.push_back(o.data());
    for (auto& i : ins)
        inPtr.push_back(i.data());
    hal::AudioIO io;
    io.outputs = outPtr;
    io.inputs = inPtr;
    io.frames = kFrames;
    const auto periods = [&](int n) {
        for (int k = 0; k < n; ++k)
            host.process(io);
    };
    periods(8);
    CHECK_FALSE(host.feed().afsLoop); // OFF / OFF: no loop, the master passes
    CHECK(outs[0].back() == 0.0f);

    host.setLoopPairs(4, 2); // AFS SEND 7/8 (instead of ASSIGN 7/8), AFS RETURN 3/4
    periods(8);
    CHECK(host.feed().afsLoop);
    CHECK(host.feed().afsLooping);
    CHECK(outs[0].back() == 0.25f); // MAIN = the return
    CHECK(outs[6].back() == 0.0f);  // the send: the (silent) master
    host.setLoopPairs(5, 2);         // a pair the device does not have: no loop
    periods(8);
    CHECK_FALSE(host.feed().afsLoop);
}


TEST_CASE("master key retunes following tracks and undoes the project-wide change together", "[app][master-key]")
{
    edit::CommandBus bus;
    auto& p = const_cast<model::Project&>(bus.project());
    auto& sample = p.scenes[0].tracks[0];
    auto& midi = p.scenes[1].tracks[1];
    auto& free = p.scenes[0].tracks[2];
    sample.padScale.type = 1; // Ionian
    midi.type = model::TrackType::Midi;
    midi.midiScale.type = 8; // major pentatonic
    midi.midiScale.rootNote = 72;
    free.padScale.keyShift = 5;

    app::ModelParamSource source(bus, nullptr);
    source.set("project.masterKey", 0, 15.0f); // 8A, A minor
    CHECK(p.settings.masterKey == 15);
    CHECK(sample.padScale.type == 6);
    CHECK(sample.padScale.keyShift == -3);
    CHECK(midi.midiScale.type == 9);
    CHECK(midi.midiScale.rootNote == 69);
    CHECK(free.padScale.keyShift == 5);
    REQUIRE(bus.undo());
    CHECK(p.settings.masterKey == 0);
    CHECK(sample.padScale.type == 1);
    CHECK(sample.padScale.keyShift == 0);
    CHECK(midi.midiScale.rootNote == 72);
    REQUIRE(bus.redo());

    source.set("track.masterKeyFollow", 2, 1.0f); // opt a chromatic track in while the key is active
    CHECK(free.padScale.keyShift == -3);
    CHECK(free.padScale.type == 0);
    source.set("track.masterKeyFollow", 2, 2.0f); // opt out
    source.set("project.masterKey", 0, 18.0f); // 9B, G major
    CHECK(sample.padScale.keyShift == -5);
    CHECK(sample.padScale.type == 1);
    CHECK(free.padScale.keyShift == -3);
}

TEST_CASE("Analog filter CV writer follows FX and panel changes between display frames", "[app][afs-control][serial]")
{
    struct Board final : hal::AnalogLoop
    {
        void setRouting(bool) override {}
        void setLimiter(bool) override {}
        bool setHighpassCv(std::uint16_t v) override
        {
            if (failures.load() > 0 && failures.fetch_sub(1) > 0)
                return false;
            cutoff.store(v);
            return true;
        }
        std::atomic<int> cutoff {-1}, failures {3}; // the first writes after the start fail
    } board;
    app::EngineHost host(2, 0, 44100.0);
    app::AnalogFilterCv writer;
    REQUIRE(writer.start({}, host.engine(), board));
    edit::CommandBus bus;
    app::AppContext context;
    context.bus = &bus;
    context.engine = &host;
    context.analogLoop = &board;
    context.analogCv = &writer;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto reaches = [&](int value) {
        const auto deadline = base::os::monotonicNs() + 1'000'000'000;
        while (board.cutoff.load() != value && base::os::monotonicNs() < deadline)
            base::os::sleepForNs(1'000'000);
        return board.cutoff.load() == value;
    };

    // A write that failed comes again within milliseconds, although nothing has changed since.
    const auto started = base::os::monotonicNs();
    REQUIRE(reaches(0));
    CHECK(base::os::monotonicNs() - started < 500'000'000);

    auto& e = host.engine();
    const int type = fx::typeIndexOf(e.fx().types(fx::SlotKind::Insert), "afsControl");
    REQUIRE(type >= 0);
    router.values().set("afs.hpCutoff", 0, 92.0f);
    REQUIRE(reaches(92));
    e.setFxType(0, 0, type);
    e.setFxKnob(0, 0, type, 0, 1.0f);
    e.processBlock();
    REQUIRE(reaches(1023));
    e.setFxKnob(0, 0, type, 2, 1.0f);
    engine::AudioIO period {};
    period.frames = engine::kBlockFrames;
    e.process(period); // publish the insert's ACTIVE state to the display
    router.frame(16.0);
    REQUIRE(router.values().get("afs.active", 0) == 1.0f);
    REQUIRE(router.command({"afs.toggleActive"}));
    CHECK(bus.project().settings.afs.enabled);
    REQUIRE(router.command({"afs.toggleActive"}));
    CHECK_FALSE(bus.project().settings.afs.enabled);
    router.values().set("afs.hpCutoff", 0, 118.0f);
    e.setFxKnob(0, 0, type, 0, 0.5f);
    e.processBlock();
    REQUIRE(reaches(512));
    e.setFxBypass(0, 0, true);
    e.processBlock();
    CHECK(reaches(118));
}

TEST_CASE("Analog filter mixer encoders keep editing the manual settings under an FX override", "[app][afs-control]")
{
    struct Board final : hal::AnalogLoop
    {
        void setRouting(bool) override {}
        void setLimiter(bool) override {}
        bool setHighpassCv(std::uint16_t value) override
        {
            cutoff = value;
            return true;
        }
        int cutoff = -1;
    } board;
    app::EngineHost host(12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs);
    Rig r;
    r.context.engine = &host;
    r.context.analogLoop = &board;
    auto& values = r.router.values();
    values.set("afs.hpCutoff", 0, 100);
    values.set("afs.drive", 0, 200);

    auto& engine = host.engine();
    const int type = fx::typeIndexOf(engine.fx().types(fx::SlotKind::Insert), "afsControl");
    REQUIRE(type >= 0);
    engine.setFxType(0, 0, type);
    engine.setFxKnob(0, 0, type, 0, 0.75f);
    engine.setFxKnob(0, 0, type, 1, 0.5f);
    engine::AudioIO period {};
    period.frames = engine::kBlockFrames;
    const auto snapshot = [&] // on the unit's channels the display gets a whole one every few periods
    {
        const auto before = host.feed().publishes;
        for (int k = 0; k < 16 && host.feed().publishes == before; ++k)
            engine.process(period);
    };
    snapshot();
    r.router.frame(1000);
    REQUIRE(board.cutoff == 767);

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values});
    REQUIRE(shell.open("mixer.afs"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    for (int i = 0; i < 3; ++i)
    {
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, -1}, 1001 + i);
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1001 + i);
    }
    snapshot();
    r.router.frame(1016);
    CHECK(board.cutoff == 767);
    CHECK(engine.fx().analogFilterControls().drive == 512);
    CHECK(values.get("afs.drive", 0) == 176);
    CHECK(values.get("afs.hpCutoff", 0) == 124);

    engine.setFxBypass(0, 0, true);
    snapshot();
    r.router.frame(1032);
    CHECK(board.cutoff == 124);
    CHECK(values.get("afs.drive", 0) == 176);
}

TEST_CASE("Frame area: SCENE MANAGER's FOLLOW ACTIONS (follow.set and the view)", "[follow]")
{
    Rig r;
    const auto set = [&r](int at, int rule, int field, int value) {
        return r.cmd("follow.set", at, rule, field << 8 | value);
    };
    REQUIRE(set(3 * 16 + 4, -1, 0, 7));  // scene 4 pattern 5: GOTO
    REQUIRE(set(3 * 16 + 4, -1, 3, 9));  // … pattern 10
    REQUIRE(set(3 * 16 + 4, 6, 0, 5));   // track 7: RANDOM
    REQUIRE(set(3 * 16 + 4, 6, 2, 40));  // … 40 %
    REQUIRE(set(3 * 16, -2, 0, 8));      // scene 4: STOP
    REQUIRE(set(3 * 16, -2, 4, 1));      // … COUNT in bars
    REQUIRE(set(3 * 16, -2, 1, 2));      // … every 2 bars
    CHECK_FALSE(set(3 * 16, -2, 5, 1));  // no such field
    CHECK_FALSE(set(3 * 16 + 4, -1, 4, 1)); // a pattern counts plays
    const auto& pat = r.p().scenes[3].patterns[4];
    CHECK(pat.follow.action == model::FollowAction::Goto);
    CHECK(pat.follow.target == 9);
    CHECK(pat.trackFollow[6].action == model::FollowAction::Random);
    CHECK(pat.trackFollow[6].chance == 40);
    CHECK(r.p().scenes[3].follow.action == model::FollowAction::Stop);
    CHECK(r.p().scenes[3].follow.bars);

    const auto& v = r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(v.scenes[3].follow.action == 8);
    CHECK(v.scenes[3].follow.count == 2);
    CHECK(v.scenes[3].follow.bars);
    CHECK(v.scenes[3].patterns[4].follow.action == 7);
    CHECK(v.scenes[3].patterns[4].follow.target == 9);
    CHECK(v.scenes[3].patterns[4].trackFollow[6].chance == 40);
    CHECK(v.scenes[0].patterns[0].follow.action == 0);
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().scenes[3].follow.count == 1);
}

TEST_CASE("Frame area: SCENE MANAGER's FOLLOW knobs (SHIFT on the PATTERN tab, the TRACK tab)", "[follow]")
{
    Rig r;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    auto& values = r.router.values();
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return r.router.command(c); },
                      .views = [&](std::string_view key) { return r.router.view(key); }});
    REQUIRE(shell.open("sceneManager"));
    gui::DrawList draw;
    const auto frame = [&](double t) {
        draw.clear();
        shell.frame(draw, t);
    };
    frame(1000);
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto& columns = shell.strip().model().columns;
    CHECK(columns[2].spec == nullptr); // the base page stays v1's
    CHECK(columns[3].spec == nullptr);

    // SHIFT held: the focused scene's rule.
    shell.dispatch({Press, Shift}, 1001);
    frame(1002);
    CHECK(shell.strip().model().tab == "FOLLOW");
    REQUIRE(columns[2].spec != nullptr);
    CHECK(columns[2].spec->label == "FOLLOW");
    CHECK(columns[2].valueText == "OFF");
    CHECK(columns[3].disabled); // OFF: COUNT has nothing to count
    const auto& scene = r.p().scenes[0];
    shell.dispatch({Turn, Knob3, 8}, 1003); // OFF → STOP
    CHECK(scene.follow.action == model::FollowAction::Stop);
    shell.dispatch({Turn, Knob4, 65}, 1004); // 1 PLAY → on past 64 PLAYS → 2 BARS
    CHECK(scene.follow.bars);
    CHECK(scene.follow.count == 2);
    frame(1005);
    CHECK(columns[3].valueText == "2 BARS");
    shell.dispatch({Turn, Knob4, -64}, 1006); // back to 2 PLAYS
    CHECK_FALSE(scene.follow.bars);
    CHECK(scene.follow.count == 2);
    CHECK(scene.patterns[0].follow.action == model::FollowAction::Off);

    // Pushed into the patterns: the focused pattern's rule.
    shell.dispatch({Release, Shift}, 1007);
    shell.dispatch({Press, SelectorPush}, 1008);
    shell.dispatch({Release, SelectorPush}, 1009);
    shell.dispatch({Press, Shift}, 1010);
    frame(1011);
    shell.dispatch({Turn, Knob3, 7}, 1012); // OFF → GOTO
    shell.dispatch({Turn, Knob6, 4}, 1013); // GOTO 01 → 05
    CHECK(scene.patterns[0].follow.action == model::FollowAction::Goto);
    CHECK(scene.patterns[0].follow.target == 4);
    frame(1014);
    CHECK(columns[5].valueText == "05");
    CHECK_FALSE(columns[5].disabled);
    CHECK(scene.follow.action == model::FollowAction::Stop); // the scene's rule is untouched

    // SHIFT + rotary → the TRACK tab: knobs 3–6 are the chosen track's rule in the playing pattern's number.
    shell.dispatch({Turn, Selector, 1}, 1015);
    shell.dispatch({Turn, Selector, 1}, 1016);
    shell.dispatch({Release, Shift}, 1017);
    frame(1018);
    REQUIRE(columns[2].spec != nullptr);
    CHECK(columns[2].spec->label == "TRACK FOLLOW");
    CHECK(columns[2].valueText == "--"); // no track chosen yet
    shell.dispatch({Turn, Knob3, 3}, 1019);
    CHECK(scene.patterns[0].trackFollow[6].action == model::FollowAction::Off);
    shell.dispatch({Press, Pad7}, 1020);
    shell.dispatch({Release, Pad7}, 1021);
    frame(1022);
    shell.dispatch({Turn, Knob3, 9}, 1023); // a track's FOLLOW ends at GOTO (no STOP)
    shell.dispatch({Turn, Knob3, -2}, 1024); // GOTO → RANDOM
    shell.dispatch({Turn, Knob5, -60}, 1025); // CHANCE 100 → 40 %
    const auto& track = scene.patterns[0].trackFollow[6];
    CHECK(track.action == model::FollowAction::Random);
    CHECK(track.chance == 40);
    frame(1026);
    CHECK(columns[2].valueText == "RANDOM");
    CHECK(columns[4].valueText == "40%");
    CHECK(columns[5].disabled); // GOTO only for GOTO
}

TEST_CASE("Frame area: SCENE MANAGER switches with one tap on a pattern, and a tap on a scene only shows its patterns")
{
    Rig r;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    std::vector<std::pair<int, int>> switches;
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &r.router.values(),
                      .commands = [&](const gui::UiCommand& c) {
                          if (c.id == "scene.queue")
                              switches.emplace_back(c.a, c.b);
                          return r.router.command(c);
                      },
                      .views = [&](std::string_view key) { return r.router.view(key); }});
    REQUIRE(shell.open("sceneManager"));
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    using Switches = std::vector<std::pair<int, int>>;
    double now = 1000;
    gui::DrawList draw;
    const auto tapKey = [&](int row, int n) { // row 0 scenes, 1 patterns
        const float x = 236 + 64 * static_cast<float>(n - 1) + 28, y = (row == 0 ? 184.0f : 320.0f) + 44;
        const auto tx = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        const auto ty = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        shell.dispatch({Touch, Screen, gui::touch::kDown, 0, 0, tx, ty}, ++now);
        shell.dispatch({Touch, Screen, gui::touch::kUp, 0, 0, tx, ty}, ++now);
        draw.clear();
        shell.frame(draw, now += 20);
    };
    const auto& at = r.p().settings;

    // The page opens on the tab that was used last, here by another test of this program.
    shell.dispatch({Touch, Screen, gui::touch::kDown, 0, 0, 70, 125}, ++now); // PATTERN
    shell.dispatch({Touch, Screen, gui::touch::kUp, 0, 0, 70, 125}, ++now);

    tapKey(1, 2);
    CHECK(switches == Switches {{0, 1}});
    CHECK(at.currentScene == 0);
    CHECK(at.currentPattern == 1);
    CHECK(shell.state().pattern == 2);

    tapKey(0, 3); // the scene is shown, nothing switches
    CHECK(switches.size() == 1);
    CHECK(at.currentScene == 0);
    CHECK(at.currentPattern == 1);
    tapKey(1, 5);
    CHECK(switches == Switches {{0, 1}, {2, 4}});
    CHECK(at.currentScene == 2);
    CHECK(at.currentPattern == 4);

    tapKey(0, 3); // a second tap on a scene goes to its patterns, as the push does
    tapKey(0, 3);
    CHECK(switches.size() == 2);

    // The selector still moves over the patterns freely and switches with the push.
    shell.dispatch({Turn, Selector, 2}, ++now);
    CHECK(switches.size() == 2);
    CHECK(at.currentPattern == 4);
    shell.dispatch({Press, SelectorPush}, ++now);
    CHECK(switches == Switches {{0, 1}, {2, 4}, {2, 6}});
    CHECK(at.currentPattern == 6);
}

TEST_CASE("Frame area: SCENE MANAGER SEQ edits the range selected from HOME")
{
    Rig r;
    auto project = model::newProject();
    auto& source = project->scenes[3].patterns[4];
    source.length = base::kStepsPerPattern;
    source.cells[7][112].trig = model::Trig::Full;
    source.cells[7][48].trig = model::Trig::Half;
    source.cells[8][112].trig = model::Trig::Half;
    source.setLock({112, 7, model::LockSlot::Volume, 30.0});
    project->scenes[3].patterns[5].length = base::kStepsPerPattern;
    r.bus.replaceProject(std::move(project));

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    int sceneViewReads = 0;
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &r.router.values(),
                      .commands = [&](const gui::UiCommand& c) { return r.router.command(c); },
                      .views = [&](std::string_view key) {
                          if (key == "sceneManager")
                              ++sceneViewReads;
                          return r.router.view(key);
                      }});
    REQUIRE(shell.open("home"));
    shell.state().scene = 3;
    shell.state().pattern = 4;
    shell.state().selectedTrack = 5;
    double now = 1000;
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now += 20);
    };
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto tap = [&](float x, float y) {
        const auto tx = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        const auto ty = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        shell.dispatch({Touch, Screen, gui::touch::kDown, 0, 0, tx, ty}, ++now);
        shell.dispatch({Touch, Screen, gui::touch::kUp, 0, 0, tx, ty}, ++now);
    };
    frame();
    const auto scene = gui::layout::menuScene;
    tap(scene.x + scene.w / 2, scene.y + scene.h / 2);
    REQUIRE(shell.current().id == "sceneManager");
    const int before = sceneViewReads;
    frame();
    CHECK(sceneViewReads - before <= 5); // one body snapshot, with separate strip and dirty checks
    tap(100, 320); // the displayed SEQ. tab
    frame();
    const auto& cols = shell.strip().model().columns;
    CHECK(shell.strip().model().tab == "SEQ.");
    REQUIRE(cols[0].spec != nullptr);
    CHECK(cols[0].value == 2); // scene 3 / pattern 4 / track 5 on entry
    CHECK(cols[1].value == 3);
    CHECK(cols[3].value == 4);

    shell.dispatch({Turn, Knob1, 1}, ++now); // scene 4
    shell.dispatch({Turn, Knob2, 1}, ++now); // pattern 5
    const auto triggerWidth = [&] {
        const auto commands = draw.commands();
        const auto hit = std::find_if(commands.begin(), commands.end(), [](const gui::DrawCmd& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.rect.x == 1130 && c.rect.y == 342 && c.rect.h == 10;
        });
        return hit == commands.end() ? 0.0f : hit->rect.w;
    };
    frame();
    CHECK(triggerWidth() == 2.5f); // the last trigger on track 8
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::PlaybackLoop, base::Scope::ofTrack(base::SceneIndex {3}, base::TrackIndex {7}), 1)));
    frame();
    CHECK(triggerWidth() == 116.0f); // only the track's loop setting changed
    const edit::StepAt trigger {base::SceneIndex {3}, base::PatternIndex {4}, base::TrackIndex {7}, 112};
    REQUIRE(r.bus.execute(std::make_unique<edit::SetStepCell>(trigger, model::StepCell {})));
    frame();
    CHECK(triggerWidth() == 0.0f);
    REQUIRE(r.cmd("edit.undo"));
    frame();
    CHECK(triggerWidth() == 116.0f);
    shell.dispatch({Turn, Knob4, 1}, ++now); // track 6
    shell.dispatch({Press, SelectorPush}, ++now);
    shell.dispatch({Turn, Selector, 2}, ++now); // track 8
    shell.dispatch({Press, SelectorPush}, ++now);
    shell.dispatch({Turn, Selector, 6}, ++now); // bar 7
    using Clip = gui::screens::SceneClipboard;
    shell.dispatch({Turn, Knob5, 1}, ++now); // two bars, one a click: bars 7 and 8
    shell.dispatch({Turn, Knob5, 1}, ++now); // three, ending at bar 8
    frame();
    CHECK(cols[4].value == 2);
    tap(300, 568); // COPY
    const auto odd = r.view<gui::screens::SceneManagerView>("sceneManager").clipboard;
    CHECK(odd.firstStep == 80);
    CHECK(odd.steps == 48);
    shell.dispatch({Turn, Knob5, 1}, ++now); // four bars ending at bar 8
    tap(300, 568);
    const auto clip = r.view<gui::screens::SceneManagerView>("sceneManager").clipboard;
    REQUIRE(clip.kind == Clip::Kind::Sequence);
    CHECK(clip.scene == 3);
    CHECK(clip.pattern == 4);
    CHECK(clip.track == 7);
    CHECK(clip.firstStep == 64);
    CHECK(clip.steps == 64);
    CHECK(shell.state().selectedTrack == 5);

    shell.dispatch({Turn, Knob2, 1}, ++now); // pattern 6
    tap(685, 376); // bar 4, track 10
    shell.dispatch({Turn, Knob3, 1}, ++now); // ALL
    frame();
    CHECK(cols[3].disabled);
    tap(520, 568);
    const auto& destination = r.p().scenes[3].patterns[5];
    CHECK(destination.cells[9][96].empty()); // single-track clipboard, all-track destination
    CHECK(destination.cells[7][96].empty());
    shell.dispatch({Turn, Knob3, -1}, ++now); // 1 TRACK
    tap(520, 568);
    CHECK(destination.cells[9][96].trig == model::Trig::Full);
    REQUIRE(destination.lock(96, 9, model::LockSlot::Volume) != nullptr);
    CHECK(destination.lock(96, 9, model::LockSlot::Volume)->value == 30.0);
    CHECK(destination.cells[8][96].empty());
    REQUIRE(r.cmd("edit.undo"));
    CHECK(destination.cells[9][96].empty());

    shell.dispatch({Turn, Knob2, -1}, ++now);
    tap(1080, 348); // bar 7, track 8
    tap(736, 568); // DELETE
    const auto& after = r.p().scenes[3].patterns[4];
    CHECK(after.cells[7][112].empty());
    CHECK(after.cells[7][48].trig == model::Trig::Half);
    CHECK(after.cells[8][112].trig == model::Trig::Half);
    CHECK(after.lock(112, 7, model::LockSlot::Volume) == nullptr);
    CHECK(shell.state().scene == 3);
    CHECK(shell.state().pattern == 4);

    for (int bars = 5; bars <= 8; ++bars) // up to all eight on a long pattern
    {
        shell.dispatch({Turn, Knob5, 1}, ++now);
        frame();
        CHECK(cols[4].value == static_cast<float>(bars - 1));
    }
    shell.dispatch({Turn, Knob5, 1}, ++now); // no further
    shell.dispatch({Turn, Knob3, 1}, ++now); // ALL tracks
    tap(300, 568);
    const auto all = r.view<gui::screens::SceneManagerView>("sceneManager").clipboard;
    CHECK(all.track == -1);
    CHECK(all.firstStep == 0);
    CHECK(all.steps == 128);
    shell.dispatch({Turn, Knob2, 2}, ++now); // pattern 7, one bar long: the grid shows four
    frame();
    CHECK(cols[4].value == 3);
    shell.dispatch({Turn, Knob5, -1}, ++now); // from the four shown
    frame();
    CHECK(cols[4].value == 2);

    r.bus.replaceProject(model::newProject());
    CHECK(r.view<gui::screens::SceneManagerView>("sceneManager").clipboard.kind == Clip::Kind::None);
    CHECK_FALSE(r.cmd("steps.paste", 0, 0, 0));
    tap(100, 200); // restore the session's PATTERN tab
}

TEST_CASE("Frame area: SCENE MANAGER redraws queued keys at blink edges and on cancellation")
{
    Rig r;
    gui::screens::SceneManagerView sceneView;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &r.router.values(),
                      .views = [&](std::string_view key) -> const void* {
                          return key == "sceneManager" ? &sceneView : nullptr;
                      }});
    REQUIRE(shell.open("sceneManager"));
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    shell.dispatch({Press, Shift}, 1000);
    shell.dispatch({Turn, Selector, -1}, 1001);
    shell.dispatch({Turn, Selector, -1}, 1002);
    shell.dispatch({Release, Shift}, 1003);

    gui::DrawList draw;
    const auto frame = [&](double time) {
        draw.clear();
        shell.frame(draw, time);
    };
    frame(2000);
    REQUIRE(shell.strip().model().tab == "SCENE 01");
    CHECK_FALSE(shell.dirty(2001));

    sceneView.pendingScene = 1;
    sceneView.pendingPattern = 2;
    CHECK(shell.dirty(2002));
    frame(2002);
    CHECK_FALSE(shell.dirty(2010));
    CHECK_FALSE(shell.dirty(2249));
    CHECK(shell.dirty(2250));
    frame(2250);
    CHECK_FALSE(shell.dirty(2260));
    CHECK(shell.dirty(2500));
    frame(2500);
    CHECK_FALSE(shell.dirty(2510));

    sceneView.pendingPattern = 3;
    CHECK(shell.dirty(2520));
    frame(2520);
    sceneView.pendingScene = sceneView.pendingPattern = -1;
    CHECK(shell.dirty(2530));
    frame(2530);
    CHECK_FALSE(shell.dirty(2750));
}

TEST_CASE("Frame area: SCENE MANAGER SEQ marks the step being played in the pattern it shows")
{
    Rig r;
    std::vector<gui::screens::SceneSlot> slots(base::kScenes);
    slots[0].patterns[1].length = base::kStepsPerPattern; // eight bars: the grid's steps are half as wide
    gui::screens::SceneManagerView sceneView;
    sceneView.scenes = slots;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &r.router.values(),
                      .views = [&](std::string_view key) -> const void* {
                          return key == "sceneManager" ? &sceneView : nullptr;
                      }});
    REQUIRE(shell.open("sceneManager"));
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    double now = 1000;
    const auto tab = [&](int move) {
        shell.dispatch({Press, Shift}, ++now);
        shell.dispatch({Turn, Selector, static_cast<std::int16_t>(move)}, ++now);
        shell.dispatch({Release, Shift}, ++now);
    };
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now += 1000);
    };
    // The marker's left edge, −1 without one. It covers all sixteen rows.
    const auto marker = [&] {
        const auto ink = gui::theme::palette(shell.state().skin).playhead;
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.w == 2 && c.rect.y == 212 && c.rect.h == 288)
                return c.rect.x;
        return -1.0f;
    };
    const auto play = [&](int pattern, int step) {
        sceneView.playScene = 0;
        sceneView.playPattern = pattern;
        sceneView.playStep = step;
    };
    tab(-2);
    tab(1); // SEQ., on scene 1 / pattern 1
    frame();
    REQUIRE(shell.strip().model().tab == "SEQ.");
    CHECK(marker() == -1); // no engine

    play(0, 0); // stopped: it rests on step 1
    CHECK(shell.dirty(now + 1));
    frame();
    CHECK(marker() == 287);
    CHECK_FALSE(shell.dirty(now + 1)); // the same step draws nothing
    play(0, 5);
    CHECK(shell.dirty(now + 1));
    frame();
    CHECK(marker() == 287 + 5 * 15);

    play(1, 6); // the engine is on pattern 2, the screen still shows pattern 1
    CHECK(shell.dirty(now + 1));
    frame();
    CHECK(marker() == -1);
    play(1, 7);
    CHECK_FALSE(shell.dirty(now + 1));
    shell.dispatch({Turn, Knob2, 1}, ++now); // show pattern 2
    frame();
    CHECK(marker() == 287 + 7 * 7.5f);
    play(1, base::kStepsPerPattern - 1);
    frame();
    CHECK(marker() == 287 + 127 * 7.5f);
    sceneView.playScene = 3; // the same pattern number of another scene
    frame();
    CHECK(marker() == -1);
    play(1, 20);
    slots[0].patterns[1].length = 16; // shortened under the playhead
    frame();
    CHECK(marker() == -1);

    play(0, 1);
    tab(-1); // PATTERN has no marker: a step redraws nothing
    frame();
    play(0, 2);
    CHECK_FALSE(shell.dirty(now + 1));
}

TEST_CASE("Frame area: SCENE MANAGER can copy and reset all tracks as one edit")
{
    Rig r;
    auto project = model::newProject();
    auto& source = project->scenes[0];
    source.tracks[0].name = "Kick";
    source.tracks[15].name = "Hat";
    source.patterns[2].cells[0][3].trig = model::Trig::Full;
    source.patterns[5].cells[15][8].trig = model::Trig::Half;
    project->scenes[1].name = "Destination";
    project->scenes[1].patterns[2].cells[0][8].trig = model::Trig::Half;
    r.bus.replaceProject(std::move(project));

    REQUIRE(r.cmd("track.copy", 0, -1, 1));
    CHECK_FALSE(r.cmd("track.paste", 1, 0, 1));
    REQUIRE(r.cmd("track.paste", 1, -1, 0));
    const auto& destination = r.p().scenes[1];
    CHECK(destination.name == "Destination");
    CHECK(destination.tracks[0].name == "Kick");
    CHECK(destination.tracks[15].name == "Hat");
    CHECK(destination.patterns[2].cells[0][3].empty());
    CHECK(destination.patterns[2].cells[0][8].trig == model::Trig::Half);
    REQUIRE(r.cmd("track.paste", 1, -1, 1));
    CHECK(destination.patterns[2].cells[0][3].trig == model::Trig::Full);
    CHECK(destination.patterns[5].cells[15][8].trig == model::Trig::Half);
    REQUIRE(r.cmd("track.delete", 1, -1, 1));
    CHECK(destination.tracks[0].name.empty());
    CHECK(destination.tracks[15].name.empty());
    CHECK(destination.patterns[2].cells[0][3].empty());
    CHECK(destination.patterns[5].cells[15][8].empty());
    REQUIRE(r.cmd("edit.undo"));
    CHECK(destination.tracks[0].name == "Kick");
    CHECK(destination.tracks[15].name == "Hat");
    CHECK(destination.patterns[2].cells[0][3].trig == model::Trig::Full);
    CHECK(destination.patterns[5].cells[15][8].trig == model::Trig::Half);
}
