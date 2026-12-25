// domain::EngineSync: the one model → engine forwarder. A project open installs every scene, pattern and project
// parameter; an edit through the CommandBus reaches the engine as a parameter message or a rebuilt image; undo takes
// the same path back.
#include "domain/EngineSync.h"
#include "domain/Arrangement.h"
#include "domain/ExternalMidi.h"
#include "domain/FrameOps.h"
#include "domain/MidiFxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/SliceEdits.h"
#include "edit/SetValue.h"
#include "domain/SampleEdits.h"
#include "domain/FxEdits.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "domain/MuteMemory.h"
#include "domain/SceneOps.h"
#include "domain/StepEdits.h"
#include "domain/PluginState.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ChainPlan.h"
#include "base/Limits.h"
#include "engine/sources/InstrumentSource.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
// Runs the engine with a sine of level `input` on LINE IN, one cycle a block, and returns the last block of MAIN L.
std::vector<float> runBlocks(Engine& e, int blocks, float input = 0.0f)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    for (std::size_t i = 0; i < l.size(); ++i)
        l[i] = r[i] = input * std::sin(6.2831853f * static_cast<float>(i) / static_cast<float>(l.size()));
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
    return bufs[0];
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

// A PLUGIN track's instrument that records the notes reaching it, each at its frame of the engine's run (as the call
// that takes them starts at BlockContext::offset: UNFREEZE's handover splits a block in two).
class Played final : public engine::sources::InstrumentSource
{
public:
    struct Note
    {
        std::uint64_t at;
        engine::notes::NoteEvent e;
    };
    explicit Played(const Engine& e) : e_(e) // push() runs on the audio thread: no allocation
    {
        notes.reserve(2048);
        pending_.reserve(256);
    }
    void push(const engine::notes::NoteEvent& e) noexcept override { pending_.push_back(e); }
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext& ctx, float*, float*) noexcept override
    {
        for (const auto& e : pending_)
            notes.push_back({e_.blocks() * engine::kBlockFrames + static_cast<std::uint64_t>(ctx.offset) + e.frame, e});
        pending_.clear();
        return false;
    }
    bool sounding() const noexcept override { return false; }
    std::vector<int> keys() const
    {
        std::vector<int> k;
        for (const auto& n : notes)
            if (n.e.kind == engine::notes::NoteKind::On)
                k.push_back(n.e.semitones);
        std::sort(k.begin(), k.end());
        return k;
    }
    // A key: its MIDI key, velocity and the frame of its Off (none: the largest).
    struct Key
    {
        int key, velocity;
        std::uint64_t off;
        auto operator<=>(const Key&) const = default;
    };
    // The keys started on frame `at`, or those started before it and sounding past it, sorted.
    std::vector<Key> startedAt(std::uint64_t at) const
    {
        return keysWhere([&](const Note& on, std::uint64_t) { return on.at == at; });
    }
    std::vector<Key> soundingAt(std::uint64_t at) const
    {
        return keysWhere([&](const Note& on, std::uint64_t off) { return on.at < at && off > at; });
    }
    // Every note started has its Off, later than its start.
    bool allEnded() const
    {
        return std::all_of(notes.begin(), notes.end(),
                           [&](const Note& on)
                           {
                               return on.e.kind != engine::notes::NoteKind::On ||
                                      std::any_of(notes.begin(), notes.end(),
                                                  [&](const Note& off)
                                                  {
                                                      return off.e.kind == engine::notes::NoteKind::Off &&
                                                             off.e.noteId == on.e.noteId && off.at > on.at;
                                                  });
                           });
    }
    std::vector<Note> notes;

private:
    template <class Pick> std::vector<Key> keysWhere(Pick pick) const
    {
        std::vector<Key> keys;
        for (const auto& on : notes)
        {
            if (on.e.kind != engine::notes::NoteKind::On)
                continue;
            auto off = std::numeric_limits<std::uint64_t>::max();
            for (const auto& o : notes)
                if (o.e.kind == engine::notes::NoteKind::Off && o.e.noteId == on.e.noteId && o.at >= on.at)
                {
                    off = o.at;
                    break;
                }
            if (pick(on, off))
                keys.push_back({60 + on.e.semitones, on.e.velocity, off});
        }
        std::sort(keys.begin(), keys.end());
        return keys;
    }
    const Engine& e_;
    std::vector<engine::notes::NoteEvent> pending_;
};

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    domain::EngineSync sync {bridge, engine->fx()};
    edit::CommandBus bus;
    std::vector<std::pair<int, int>> sampleCalls;
    Rig()
    {
        sync.setSampleHook([this](const model::Project&, int s, int t) { sampleCalls.emplace_back(s, t); });
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }
};
} // namespace

TEST_CASE("domain.sync: a project open installs every scene, pattern and project parameter", "[domain]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[3].tracks[5].volume = 42;
    p->scenes[3].patterns[2].cells[1][0].trig = model::Trig::Full;
    p->settings.currentScene = 3;
    p->arrangement.sections.push_back({6, 0, 1, {}, {}});
    REQUIRE(params::set(*p, ParamId::ProjectTempo, base::Scope::project(), 133.0));
    r.bus.replaceProject(std::move(p)); // the hook hears Structure::Project
    for (int k = 0; k < 16 && r.bridge.applied() < r.sync.stats().params + r.sync.stats().scenes; ++k)
        r.settle();
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.sync.stats().scenes == static_cast<std::uint64_t>(base::kScenes));
    CHECK(r.sync.stats().patterns == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
    CHECK(r.sampleCalls.size() == static_cast<std::size_t>(base::kScenes * base::kTracks));
    REQUIRE(r.sampleCalls.size() >= static_cast<std::size_t>(base::kTracks + 1));
    CHECK(r.sampleCalls.front() == std::pair<int, int> {3, 0});
    CHECK(r.sampleCalls[base::kTracks] == std::pair<int, int> {6, 0});
    r.settle(8);
    CHECK(r.engine->mixer().strip(3, 5).volume == 42);
    CHECK(r.engine->transport().bpm() == Catch::Approx(133.0));
    CHECK(r.engine->sequencer().installed(3, 2) != nullptr);
}

TEST_CASE("domain.sync: a track switched from SAMPLE to PLUGIN plays its steps with a gate, and their LENGTH ends them",
          "[domain]")
{
    Rig r;
    auto p = model::newProject();
    auto& sc = p->scenes[0];
    sc.patterns[0].length = 16;
    // Track 2 starts as the default SAMPLE track (no gate). Its step carries a recorded short hold.
    sc.patterns[0].cells[2][0].trig = model::Trig::Full;
    sc.patterns[0].cells[2][0].velocity = 100;
    sc.patterns[0].setLock({.step = 0, .track = 2, .slot = model::LockSlot::MidiLength, .value = 0.25});
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    REQUIRE(r.engine->router().settings(0, 2).type == model::TrackType::Sample);
    CHECK(r.engine->sequencer().gateSteps(0, 2) == 0.0f);
    // SELECT PLUGIN on the track: one TRACK TYPE parameter edit, as the NOTE card's TYPE row sends it.
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackType, trackScope(0, 2),
                                                           static_cast<double>(model::TrackType::Plugin),
                                                           edit::Coalesce::No)));
    r.settle(8);
    REQUIRE(r.engine->router().settings(0, 2).type == model::TrackType::Plugin);
    CHECK(r.engine->sequencer().gateSteps(0, 2) == Catch::Approx(1.0)); // the track's LENGTH, as a scene image sets it
    Played played(*r.engine);
    r.engine->setInstrument(0, 2, &played);
    r.engine->transport().setTempo(120.0);
    r.engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    r.settle(static_cast<int>(std::ceil(0.5 * base::kEngineRate / engine::kBlockFrames))); // past the step's gate
    REQUIRE_FALSE(played.notes.empty());
    CHECK(played.allEnded());
    REQUIRE(played.notes.size() == 2);
    CHECK(played.notes[0].e.kind == engine::notes::NoteKind::On);
    CHECK(played.notes[0].e.noteId != engine::notes::kNoNote); // the gate gave the trigger its Off
    CHECK(played.notes[1].e.kind == engine::notes::NoteKind::Off);
    CHECK(played.notes[1].at - played.notes[0].at == 1378); // the step's LENGTH: 0.25 steps at 120 BPM
    // SAMPLE again: the gate goes, as the scene image would have it; a MIDI track from SAMPLE gets one too.
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackType, trackScope(0, 2),
                                                           static_cast<double>(model::TrackType::Sample),
                                                           edit::Coalesce::No)));
    r.settle(4);
    CHECK(r.engine->sequencer().gateSteps(0, 2) == 0.0f);
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackType, trackScope(0, 2),
                                                           static_cast<double>(model::TrackType::Midi),
                                                           edit::Coalesce::No)));
    r.settle(4);
    CHECK(r.engine->sequencer().gateSteps(0, 2) == Catch::Approx(1.0));
}

TEST_CASE("domain.sync: a step switched off while its plug-in note sounds still ends at its LENGTH", "[domain]")
{
    Rig r;
    auto p = model::newProject();
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    pat.cells[2][0].trig = model::Trig::Full;
    pat.cells[2][0].velocity = 100;
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    // The track was a SAMPLE track, whose notes have no Off, when the scene was installed.
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackType, trackScope(0, 2),
                                                           static_cast<double>(model::TrackType::Plugin),
                                                           edit::Coalesce::No)));
    r.settle(8);
    Played played(*r.engine);
    r.engine->setInstrument(0, 2, &played);
    r.engine->transport().setTempo(120.0);
    r.engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    r.settle(8);
    REQUIRE(played.notes.size() == 1);
    CHECK_FALSE(played.allEnded());
    CHECK_FALSE(domain::toggleStep(r.bus, {0, 0, 2}, 0, model::Trig::Full)); // it was lit: cleared
    REQUIRE(r.bus.project().scenes[0].patterns[0].cells[2][0].trig == model::Trig::Off);
    r.settle(static_cast<int>(std::ceil(0.25 * base::kEngineRate / engine::kBlockFrames)));
    CHECK(played.allEnded()); // no STOP yet: the note does not wait for one
    REQUIRE(played.notes.size() == 2);
    CHECK(played.notes[1].at - played.notes[0].at == 5512); // the track's LENGTH: 1 step at 120 BPM
    r.settle(static_cast<int>(std::ceil(2.0 * base::kEngineRate / engine::kBlockFrames)));
    CHECK(played.notes.size() == 2); // the next pass has no step
    r.engine->setInstrument(0, 2, nullptr);
}

TEST_CASE("domain.sync: a project open drops the switch still queued for the last project", "[domain][scene-bpm]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[3].bpm = 60.0;
    r.bus.replaceProject(std::move(p));
    r.settle(32);
    REQUIRE(r.bridge.transport(engine::TransportCmd::Play));
    r.settle();
    engine::bridge::SwitchMsg m;
    m.op = engine::bridge::SwitchOp::Request;
    m.scene = 3;
    m.pattern = 2;
    REQUIRE(r.bridge.post(m));
    r.settle(1);
    REQUIRE(r.engine->switcher().state().pendingScene == 3);

    // OPEN: the stop, which lets a queued switch land at once, and the new project reach the engine in one block.
    p = std::make_unique<model::Project>(r.bus.project());
    p->settings.tempo = 137.5;
    REQUIRE(r.bridge.transport(engine::TransportCmd::HardStop));
    r.bus.replaceProject(std::move(p));
    r.settle(32);
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.engine->switcher().state().pendingScene == -1);
    CHECK(r.engine->switcher().state().scene == 0);
    CHECK(r.engine->switcher().state().pattern == 0);
    CHECK(r.engine->transport().bpm() == Catch::Approx(137.5));
}

TEST_CASE("domain.sync: a dry print installs only the selected scene", "[domain][pluginfreeze]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[3].tracks[5].volume = 42;
    auto& scene = p->scenes[3];
    auto& pat = scene.patterns[2];
    scene.tracks[5].mute = true;
    scene.tracks[1].solo = true;
    scene.follow.action = model::FollowAction::Next;
    pat.follow.action = model::FollowAction::Next;
    pat.length = 128;
    pat.trackMutes[5] = true;
    pat.trackSolos[1] = true;
    pat.cells[1][0].trig = model::Trig::Full;
    p->settings.playArrangement = true;
    p->arrangement.sections.push_back({6, 0, 1, {}, {}});
    r.sync.startMaxPatternSteps(64);
    r.sync.installPrintScene(*p, 3, 2, 5, 137.5);
    const auto& stats = r.sync.stats();
    CHECK(stats.failed == 0);
    CHECK(stats.scenes == 1);
    CHECK(stats.patterns == 1);
    CHECK(stats.motions == 1);
    CHECK(stats.arrangements == 0);
    CHECK(r.sampleCalls.empty());
    r.settle();
    CHECK(r.engine->mixer().strip(3, 5).volume == 42);
    CHECK(r.engine->transport().bpm() == Catch::Approx(137.5));
    CHECK_FALSE(r.engine->mixer().strip(3, 5).mute);
    CHECK(r.engine->mixer().strip(3, 5).solo);
    const auto* data = r.engine->sequencer().installed(3, 2);
    REQUIRE(data);
    CHECK(data->length == 64);
    CHECK_FALSE(data->follow.on());
    CHECK(data->trackMutes == 0);
    CHECK(data->trackSolos == ((1u << 1) | (1u << 5)));
    CHECK(data->trackSolos == r.engine->switcher().patternSolo(3, 2));
    CHECK(data->stepTracks[0] == (1u << 1));
    CHECK(r.engine->sequencer().installed(3, 1) == nullptr);
    CHECK(r.engine->sequencer().installed(6, 2) == nullptr);
    CHECK(pat.length == 128);
    CHECK(pat.trackMutes[5]);
    CHECK_FALSE(pat.trackSolos[5]);
    CHECK(pat.follow.on());
    CHECK(scene.tracks[5].mute);
    CHECK(p->settings.playArrangement);

    // The switch to the pattern does not take the scene's own tempo: the print has the one it was given.
    scene.bpm = 60.0;
    r.sync.installPrintScene(*p, 3, 2, 5, 137.5);
    engine::bridge::SwitchMsg m;
    m.op = engine::bridge::SwitchOp::Request;
    m.scene = 3;
    m.pattern = 2;
    REQUIRE(r.bridge.post(m));
    r.settle();
    CHECK(r.engine->switcher().state().scene == 3);
    CHECK(r.engine->switcher().state().pattern == 2);
    CHECK(r.engine->transport().bpm() == Catch::Approx(137.5));
}

TEST_CASE("domain.sync: an arrangement plan tells how the rows moved, also for a plan that was dropped", "[domain]")
{
    Rig r;
    auto p = model::newProject();
    p->arrangement.sections = {{0, 0, 1, {}, {}}, {0, 1, 1, {}, {}}, {0, 2, 1, {}, {}}};
    r.bus.replaceProject(std::move(p));
    r.settle(32);
    const auto edits = [&] {
        const auto* plan = r.engine->arranger().plan();
        REQUIRE(plan != nullptr);
        return plan->edits;
    };
    REQUIRE(edits().empty());
    using domain::arrangement::deleteRow;
    using domain::arrangement::moveRow;
    REQUIRE(r.bus.execute(moveRow(r.bus.project(), 0, 2)));
    r.settle();
    CHECK(edits() == std::vector<model::RowEdit> {{0, 2}});

    engine::bridge::SwitchMsg cancel;
    cancel.op = engine::bridge::SwitchOp::Cancel;
    while (r.bridge.post(cancel)) {} // the engine's queue is full
    REQUIRE(r.bus.execute(moveRow(r.bus.project(), 1, 0)));
    CHECK(r.sync.stats().failed == 1);
    r.settle(64);
    CHECK(edits() == std::vector<model::RowEdit> {{0, 2}});
    REQUIRE(r.bus.execute(deleteRow(r.bus.project(), 1)));
    r.settle();
    const auto both = edits();
    REQUIRE(both.size() == 2);
    CHECK(both[0] == model::RowEdit {1, 0});
    CHECK(both[1].from == 1);
    CHECK(both[1].to == -1);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(edits() == std::vector<model::RowEdit> {{-1, 1, both[1].deletion}});

    while (r.bridge.post(cancel)) {}
    REQUIRE(r.bus.execute(deleteRow(r.bus.project(), 0)));
    r.settle(64);
    r.bus.replaceProject(model::newProject()); // another document: its rows did not move
    r.settle(32);
    CHECK(edits().empty());
}

TEST_CASE("domain.sync: replacing a project recalls its active AS-1 even with scene programs held", "[as1-scene]")
{
    const bool perPattern = GENERATE(false, true);
    const bool delayedPort = GENERATE(false, true);
    Rig r;
    auto& hub = r.engine->midi().hub();
    r.engine->midi().setAs1SceneProgram(engine::midi_rt::As1SceneProgram::Hold);
    for (const auto program : {5, 11})
    {
        hub.setOutputMask(delayedPort ? 0u : 1u);
        auto project = model::newProject();
        // Switch across scenes and patterns during reopen, with a different patch at the previous selection.
        project->settings.currentScene = program;
        project->settings.currentPattern = 15;
        project->midi.output.programPerPattern = perPattern;
        project->midi.output.channels[0] = 7;
        for (auto& scene : project->scenes)
            scene.tracks[0].type = model::TrackType::As1;
        auto& scene = project->scenes[static_cast<std::size_t>(program)];
        auto& track = scene.tracks[0];
        track.type = model::TrackType::As1;
        track.midi.program = program;
        scene.patterns[15].midiPrograms[0].program = program + 21;
        r.bus.replaceProject(std::move(project));
        r.settle(32);
        if (delayedPort)
        {
            hub.setOutputMask(1);
            r.settle();
        }
        std::vector<int> programs;
        engine::midi_rt::MidiOutEvent event;
        while (hub.popOut(0, event))
            if ((event.bytes[0] & 0xf0) == 0xc0)
            {
                CHECK(event.bytes[0] == 0xc6);
                programs.push_back(event.bytes[1]);
            }
        CHECK(r.engine->buffers().timing.scene == program);
        CHECK(r.engine->buffers().timing.pattern == 15);
        REQUIRE(programs == std::vector<int>{perPattern ? program + 21 : program});
    }
}

TEST_CASE("domain.sync: a project open or a new project ends the pattern chain", "[domain][chain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle();
    auto chain = std::make_unique<engine::seq::ChainPlan>();
    chain->length = 2;
    chain->patterns[1] = 1;
    REQUIRE(r.bridge.install(engine::bridge::InstallKind::Chain, 0, 0, std::move(chain)));
    r.settle();
    REQUIRE(r.engine->chain().active());
    r.bus.replaceProject(model::newProject());
    r.settle();
    CHECK_FALSE(r.engine->chain().active());
}

TEST_CASE("domain.sync: an edit and its undo reach the engine as parameter messages", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, trackScope(0, 7), 64.0));
    CHECK(r.sync.stats().params == before.params + 1);
    CHECK(r.sync.stats().scenes == before.scenes); // a parameter is a message, not an image
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 64);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 100);
}

TEST_CASE("domain.sync: a track that leaves Generic MIDI never plays as the AS-1 on the way", "[domain][external-midi]")
{
    // The type goes to the engine one message before the preset: what the engine holds while the track is Generic MIDI
    // is what it plays by in between.
    namespace em = domain::externalMidi;
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[1].type = model::TrackType::Midi; // from a file
    p->scenes[0].tracks[2].type = model::TrackType::Midi;
    p->scenes[0].tracks[2].midi.synthPreset = model::kAs1SynthPreset; // a key it does not play
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    const auto& project = r.bus.project();
    const auto as1 = [&](int track) { return r.engine->midi().track(0, track).as1Profile; };
    int dropped = 0;
    REQUIRE(r.bus.execute(em::changeType(project, 0, 0, model::TrackType::Midi, dropped))); // SAMPLE before
    r.settle();
    for (const int track : {0, 1, 2})
    {
        INFO("track " << track + 1);
        CHECK(project.scenes[0].tracks[static_cast<std::size_t>(track)].type == model::TrackType::Midi);
        CHECK_FALSE(as1(track));
        REQUIRE(r.bus.execute(em::setAudioIn(project, 0, track, model::input::kSynthInputStereo)));
        r.settle();
        CHECK(r.engine->router().settings(0, track).type == model::TrackType::As1);
        CHECK_FALSE(as1(track));
        REQUIRE(r.bus.undo());
        r.settle();
        CHECK_FALSE(as1(track));
        // The AS-1's own preset does bring its profile, and undo takes it back.
        auto next = project.scenes[0].tracks[static_cast<std::size_t>(track)].midi;
        next.synthPreset = model::kAs1SynthPreset;
        REQUIRE(r.bus.execute(em::setPreset(project, 0, track, std::move(next))));
        r.settle();
        CHECK(as1(track));
        REQUIRE(r.bus.undo());
        r.settle();
        CHECK_FALSE(as1(track));
    }
}

TEST_CASE("domain.sync: track and pattern controls leave unrelated live strips untouched", "[domain][local-controls]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[3].type = model::TrackType::Midi;
    p->scenes[0].tracks[4].type = model::TrackType::Plugin;
    p->scenes[0].tracks[4].plugin.id = "test.synth";
    p->scenes[0].afs.emplace();
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    const auto& project = r.bus.project();
    const auto before = r.sync.stats();
    r.sampleCalls.clear();
    // A live value belongs to the engine. Any reactivation of this scene would restore the model's level.
    auto live = r.engine->mixer().strip(0, 12);
    live.volume = 39;
    r.engine->mixer().setStrip(0, 12, live, 0);

    namespace mfx = domain::midifx;
    namespace fxp = params::midifx;
    REQUIRE(r.bus.execute(mfx::setType(project, 0, 3, 1, static_cast<int>(fxp::Type::Echo))));
    for (int n : {9, 7, 12})
    {
        REQUIRE(r.bus.execute(mfx::setValue(project, 0, 3, 1, fxp::echo::Repeats, n)));
        r.settle();
        CHECK(r.engine->midiFx().trackSettings(0, 3)[1].values[fxp::echo::Repeats] == n);
        CHECK(r.engine->midiFx().trackSettings(0, 12)[1].type == 0);
    }
    auto scale = project.scenes[0].tracks[3].midiScale;
    scale.drumNotes[0] = 77;
    REQUIRE(r.bus.execute(edit::makeSetValue("DRUM MAP", domain::midiScaleValue(0, 3), scale)));
    auto midi = project.scenes[0].tracks[3].midi;
    midi.notes[0] = 49;
    REQUIRE(r.bus.execute(edit::makeSetValue("SYNTH", domain::midiControlsValue(0, 3), midi)));
    auto order = base::kDefaultInsertOrder;
    std::swap(order[0], order[1]);
    REQUIRE(r.bus.execute(edit::makeSetValue("ORDER", domain::insertOrderValue(0, 3), order)));
    REQUIRE(domain::plugins::setTrackPlugin(r.bus, 0, 4, "test.second", "Second"));
    REQUIRE(domain::plugins::recordPluginState(r.bus, 0, 4, "new-state"));
    auto filter = domain::frame::afsOf(project, 0);
    filter.enabled = ! filter.enabled;
    REQUIRE(r.bus.execute(domain::frame::setAfs(project, 0, filter)));
    r.settle();
    CHECK(r.engine->router().settings(0, 3).drumNotes[0] == 77);
    CHECK(r.sync.stats().controls == before.controls + 10);
    CHECK(r.sampleCalls.empty());

    REQUIRE(domain::slice::setCount(r.bus, 0, 2, 8, 44100));
    REQUIRE(r.sampleCalls.size() == 1);
    CHECK(r.sampleCalls.front() == std::make_pair(0, 2));
    auto next = project.scenes[0].patterns[0];
    const auto length = next.length;
    next.length = 12;
    next.trackMutes[1] = true;
    next.trackSolos[3] = true;
    next.xfadeB.fill(false); // fresh patterns put tracks 9–16 in group B
    next.xfadeB[5] = true;
    next.midiFxOff[4] = true;
    REQUIRE(r.bus.execute(edit::makeSetValue("PATTERN", domain::patternValue(0, 0), std::move(next))));
    r.settle();
    CHECK(r.engine->switcher().patternLength(0, 0) == 12);
    CHECK(r.engine->switcher().patternMute(0, 0) == 2);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 8);
    const auto* data = r.engine->sequencer().installed(0, 0);
    REQUIRE(data);
    CHECK(data->xfadeB == 32);
    CHECK(data->midiFxOff == 16);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->switcher().patternLength(0, 0) == length);
    CHECK(r.engine->switcher().patternMute(0, 0) == 0);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 0);
    CHECK(r.engine->sequencer().installed(0, 0)->xfadeB == 0xff00);
    CHECK(r.engine->mixer().strip(0, 12).volume == 39);
    CHECK(r.sync.stats().scenes == before.scenes);
    CHECK(r.sync.stats().patterns == before.patterns + 2);
    CHECK(r.sync.stats().failed == 0);
}

TEST_CASE("domain.sync: a SEND or MASTER device's move is one message, not the scene again", "[domain][bus-order]")
{
    using base::FxSlot;
    Rig r;
    for (auto [slot, type] : {std::pair{FxSlot::Send, model::EffectType::Reverb}, std::pair{FxSlot::Send2, model::EffectType::SendDelay},
                              std::pair{FxSlot::Master, model::EffectType::Compressor}, std::pair{FxSlot::Master2, model::EffectType::Limiter}})
        for (const int scene : {0, 5})
            REQUIRE(domain::selectFxType(r.bus, static_cast<int>(slot), scene, 0, type));
    r.settle(16);
    const auto before = r.sync.stats();
    // A live value belongs to the engine. Any reactivation of this scene would restore the model's level.
    auto live = r.engine->mixer().strip(0, 12);
    live.volume = 39;
    r.engine->mixer().setStrip(0, 12, live, 0);
    REQUIRE(domain::moveFxDevice(r.bus, 0, 0, FxSlot::Send, 1));
    REQUIRE(domain::moveFxDevice(r.bus, 0, 0, FxSlot::Master2, -1));
    REQUIRE(domain::moveFxDevice(r.bus, 5, 0, FxSlot::Master, 1)); // a scene that does not play
    r.settle();
    CHECK(r.sync.stats().controls == before.controls + 3);
    CHECK(r.sync.stats().scenes == before.scenes);
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.engine->mixer().strip(0, 12).volume == 39);
    CHECK(r.engine->fxScene(0).sendOrder == base::SendOrder{1, 0, 2, 3});
    CHECK(r.engine->fxScene(0).masterOrder == base::MasterOrder{1, 0, 2, 3, 4, 5});
    CHECK(r.engine->fxScene(5).sendOrder == base::kDefaultSendOrder);
    CHECK(r.engine->fxScene(5).masterOrder == base::MasterOrder{1, 0, 2, 3, 4, 5});
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->fxScene(5).masterOrder == base::kDefaultMasterOrder);
    CHECK(r.sync.stats().scenes == before.scenes);
}

TEST_CASE("domain.sync: a SEND or MASTER device moved while the engine plays is heard in its new place",
          "[domain][bus-order]")
{
    using base::FxSlot;
    const bool send = GENERATE(true, false);
    CAPTURE(send);
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    scene.tracks[0].type = model::TrackType::Thru;
    scene.tracks[0].send.amount = send ? 127 : 0;
    auto& first = send ? scene.sendFx : scene.masterFx;
    auto& second = send ? scene.sendFxExtra[0] : scene.masterFxExtra[0];
    first.type = model::EffectType::ChannelEq; // a boost, then a clipper: the other way round sounds different
    first.params = {0.0, 0.5, 0.5, 0.5, 0.5, 1.0};
    second.type = model::EffectType::Distortion;
    second.params = {0.8, 0.5, 0.5, 0.5, 0.0, 1.0};
    p->scenes[1] = scene;
    auto other = std::make_unique<model::Project>(*p);
    other->scenes[0].sendOrder = {1, 0, 2, 3};
    other->scenes[0].masterOrder = {1, 0, 2, 3, 4, 5};
    Rig moved, opened; // opened with the order the other one is moved to
    moved.bus.replaceProject(std::move(p));
    opened.bus.replaceProject(std::move(other));
    const auto apart = [&] {
        const auto a = runBlocks(*moved.engine, 400, 0.2f), b = runBlocks(*opened.engine, 400, 0.2f);
        float most = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            most = std::max(most, std::fabs(a[i] - b[i]));
        return most;
    };
    CHECK(apart() > 0.05f);
    const auto device = send ? FxSlot::Send : FxSlot::Master;
    REQUIRE(domain::moveFxDevice(moved.bus, 1, 0, device, 1)); // scene 2 does not play
    CHECK(apart() > 0.05f);
    REQUIRE(domain::moveFxDevice(moved.bus, 0, 0, device, 1));
    CHECK(apart() < 1e-4f);
}

TEST_CASE("domain.sync: a sample assignment sends the track's region, LOOP and TIME STRETCH (a live take lands looped "
          "and stretched), and so does putting the old sample back", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    domain::SampleLoad l;
    l.ref = {"sha256:take", "$Lib/Recordings/take.wav", "take", {}};
    l.frames = 44100;
    l.loop = true;
    l.stretch = model::StretchMode::MasterTempo;
    const auto before = r.sync.stats().params;
    r.sampleCalls.clear();
    REQUIRE(domain::assignSample(r.bus, 0, 3, l));
    REQUIRE(r.sampleCalls.size() == 1);
    CHECK(r.sampleCalls.back() == std::make_pair(0, 3));
    CHECK(r.sync.stats().params == before + 6); // START, LOOP START, LENGTH, LOOP, SOURCE BPM, TIME STRETCH
    const auto& p = r.bus.project().scenes[0].tracks[3].playback;
    CHECK(p.loop);
    CHECK(p.stretch == model::StretchMode::MasterTempo);
    REQUIRE(r.bus.undo());
    CHECK(r.sync.stats().params == before + 12);
    REQUIRE(r.sampleCalls.size() == 2);
    CHECK(r.sampleCalls.back() == std::make_pair(0, 3));
    CHECK_FALSE(r.bus.project().scenes[0].tracks[3].playback.loop);
    CHECK(r.bus.project().scenes[0].tracks[3].playback.stretch == model::StretchMode::Off);
}

TEST_CASE("domain.sync: restoring an unresolved sample also updates other users on undo", "[domain][local-controls]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[2].tracks[12].playback.sample = "missing";
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    domain::SampleLoad sample;
    sample.ref = {"missing", "$Lib/Recovered.wav", "Recovered", {}};
    sample.frames = 44100;
    const auto other = std::make_pair(2, 12);
    r.sampleCalls.clear();
    REQUIRE(domain::assignSample(r.bus, 0, 3, sample));
    CHECK(std::count(r.sampleCalls.begin(), r.sampleCalls.end(), other) == 1);
    r.settle();
    r.sampleCalls.clear();
    REQUIRE(r.bus.undo());
    CHECK(std::count(r.sampleCalls.begin(), r.sampleCalls.end(), other) == 1);
}

TEST_CASE("domain.sync: a step edit rebuilds only its pattern", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    const auto* old = r.engine->sequencer().installed(1, 4);
    edit::StepAt at {base::SceneIndex {1}, base::PatternIndex {4}, base::TrackIndex {2}, 3};
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    r.bus.execute(std::make_unique<edit::SetStepCell>(at, cell));
    CHECK(r.sync.stats().patterns == before.patterns + 1);
    CHECK(r.sync.stats().scenes == before.scenes);
    r.settle();
    CHECK(r.engine->sequencer().installed(1, 4) != old);
    CHECK(r.engine->sequencer().installed(1, 4) != nullptr);
}

TEST_CASE("domain.sync: BAR MODE 4 BARS installs every pattern again with its first 64 steps", "[domain][bar-mode]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[1].patterns[4].length = base::kStepsPerPattern; // made in 8 BARS
    p->scenes[1].patterns[5].length = 48;
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    REQUIRE(r.engine->sequencer().installed(1, 4) != nullptr);
    CHECK(r.engine->sequencer().installed(1, 4)->length == base::kStepsPerPattern);
    const auto before = r.sync.stats();
    CHECK(r.sync.setMaxPatternSteps(r.bus.project(), 64));
    CHECK_FALSE(r.sync.setMaxPatternSteps(r.bus.project(), 64)); // already so: nothing installed
    CHECK(r.sync.maxPatternSteps() == 64);
    CHECK(r.sync.stats().patterns == before.patterns + base::kScenes * base::kPatterns);
    CHECK(r.sync.stats().scenes == before.scenes + base::kScenes);
    for (int k = 0; k < 16 && r.bridge.applied() < r.sync.stats().params + r.sync.stats().scenes; ++k)
        r.settle();
    r.settle(16);
    REQUIRE(r.engine->sequencer().installed(1, 4) != nullptr);
    CHECK(r.engine->sequencer().installed(1, 4)->length == 64);
    CHECK(r.engine->sequencer().installed(1, 5)->length == 48); // shorter patterns are as they were
    CHECK(r.bus.project().scenes[1].patterns[4].length == base::kStepsPerPattern); // the model keeps eight bars

    // An edit in 4 BARS is installed capped too.
    edit::StepAt at {base::SceneIndex {1}, base::PatternIndex {4}, base::TrackIndex {2}, 100};
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    r.bus.execute(std::make_unique<edit::SetStepCell>(at, cell));
    r.settle();
    CHECK(r.engine->sequencer().installed(1, 4)->length == 64);

    CHECK(r.sync.setMaxPatternSteps(r.bus.project(), base::kStepsPerPattern));
    r.settle(16);
    CHECK(r.engine->sequencer().installed(1, 4)->length == base::kStepsPerPattern);
}

TEST_CASE("domain.sync: live FX knob edits touch one slot and preserve latches on every track", "[domain][fx-live-edit]")
{
    Rig r;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[1].insertFx[0].type = model::EffectType::InsertDelay;
    scene.tracks[2].insertFx[5].type = model::EffectType::InsertDelay;
    scene.sendFx.type = model::EffectType::SendDelay;
    scene.masterFx.type = model::EffectType::Compressor;
    r.bus.replaceProject(std::move(project));
    r.settle(32);
    REQUIRE(r.bridge.transport(engine::TransportCmd::Play));
    r.settle(2);
    REQUIRE(r.engine->transport().playing());
    auto& fx = r.engine->fx();
    const int first = engine::fxbank::insertSlot(1, 0), second = engine::fxbank::insertSlot(2, 5);
    const int delay = fx.slot(first).pending();
    REQUIRE(delay >= 0);
    REQUIRE(fx.slot(second).pending() == delay);
    for (const int track : {1, 2})
    {
        const int unit = track == 1 ? 0 : 5;
        engine::fxbank::FxStepLocks locks;
        locks.type[unit] = static_cast<std::int8_t>(delay);
        locks.mask[unit] = locks.hold[unit] = 1;
        locks.value[unit][0] = 0.81f;
        fx.applyStepLocks(track, locks);
    }
    const auto stats = r.sync.stats();
    const int fx6 = static_cast<int>(base::FxSlot::Fx6), send = static_cast<int>(base::FxSlot::Send),
              master = static_cast<int>(base::FxSlot::Master);
    REQUIRE(domain::setFxKnob(r.bus, fx6, 0, 2, 0, 0.24)); // the locked knob's stored value changes
    REQUIRE(domain::setFxKnob(r.bus, fx6, 0, 2, 1, 0.35));
    REQUIRE(domain::setFxKnob(r.bus, send, 0, 0, 1, 0.45));
    REQUIRE(domain::setFxKnob(r.bus, master, 0, 0, 1, 0.65));
    r.settle();
    CHECK(r.sync.stats().scenes == stats.scenes);
    CHECK(r.sync.stats().fxSlots == stats.fxSlots + 4);
    CHECK(r.sync.stats().failed == stats.failed);
    CHECK(fx.latchMask(first) == 1);
    CHECK(fx.latchMask(second) == 1);
    CHECK(fx.effective(first, 0) == Catch::Approx(0.81f));
    CHECK(fx.effective(second, 0) == Catch::Approx(0.81f));
    CHECK(fx.stored(second, delay, 0) == Catch::Approx(0.24f));
    CHECK(fx.effective(second, 1) == Catch::Approx(0.35f));
    CHECK(fx.effective(engine::fxbank::kSendSlot, 1) == Catch::Approx(0.45f));
    CHECK(fx.effective(engine::fxbank::kMasterSlot, 1) == Catch::Approx(0.65f));
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(fx.latchMask(first) == 1);
    CHECK(fx.latchMask(second) == 1);
    CHECK(fx.effective(engine::fxbank::kMasterSlot, 1) == Catch::Approx(0.0f));
    REQUIRE(r.bus.redo());
    r.settle();
    CHECK(fx.effective(engine::fxbank::kMasterSlot, 1) == Catch::Approx(0.65f));
    CHECK(r.sync.stats().scenes == stats.scenes);
    CHECK(r.engine->transport().playing());
}

TEST_CASE("domain.sync: RANDOMIZE SLICES preserves the active FX latch through undo and redo", "[slice-reroll]")
{
    Rig r;
    auto project = model::newProject();
    project->scenes[0].tracks[1].insertFx[0].type = model::EffectType::InsertDelay;
    auto& pattern = project->scenes[0].patterns[0];
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.cells[0][1].trig = model::Trig::Full;
    pattern.setLock({0, 0, model::LockSlot::Slice, 0.0});
    pattern.setLock({1, 0, model::LockSlot::Slice, 1.0});
    r.bus.replaceProject(std::move(project));
    r.settle(32);

    auto& fx = r.engine->fx();
    const int slot = engine::fxbank::insertSlot(1, 0);
    const int type = fx.slot(slot).pending();
    REQUIRE(type >= 0);
    engine::fxbank::FxStepLocks locks;
    locks.type[0] = static_cast<std::int8_t>(type);
    locks.mask[0] = locks.hold[0] = 1;
    locks.value[0][0] = 0.8f;
    fx.applyStepLocks(1, locks);
    REQUIRE(fx.latchMask(slot) == 1);

    const auto before = r.sync.stats();
    const auto check = [&](std::uint64_t installs, double first, double second) {
        r.settle();
        CHECK(r.sync.stats().scenes == before.scenes);
        CHECK(r.sync.stats().patterns == before.patterns + installs);
        CHECK(fx.latchMask(slot) == 1);
        CHECK(fx.effective(slot, 0) == Catch::Approx(0.8f));
        const auto& p = r.bus.project().scenes[0].patterns[0];
        REQUIRE(p.lock(0, 0, model::LockSlot::Slice) != nullptr);
        REQUIRE(p.lock(1, 0, model::LockSlot::Slice) != nullptr);
        CHECK(p.lock(0, 0, model::LockSlot::Slice)->value == first);
        CHECK(p.lock(1, 0, model::LockSlot::Slice)->value == second);
    };

    REQUIRE(domain::randomizeSlices(r.bus, {0, 0, 0}, domain::barSteps(0, 0b11), 2) == 2);
    CHECK(r.bus.history().undoDepth() == 1);
    check(1, 1.0, 0.0);
    REQUIRE(r.bus.undo());
    check(2, 0.0, 1.0);
    REQUIRE(r.bus.redo());
    check(3, 1.0, 0.0);
}

TEST_CASE("domain.sync: a PATTERN memory mute or solo reaches the engine as the pattern's masks, not a scene install",
          "[domain][mutes]")
{
    namespace mutes = domain::mutes;
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    r.bus.execute(mutes::set(r.bus.project(), mutes::Memory::Pattern, mutes::Flag::Mute, 0, 0, 5, true));
    r.bus.execute(mutes::set(r.bus.project(), mutes::Memory::Pattern, mutes::Flag::Solo, 0, 0, 2, true));
    CHECK(r.sync.stats().scenes == before.scenes); // the playing scene's FX locks and voices go on
    CHECK(r.sync.stats().failed == 0);
    r.settle();
    CHECK(r.engine->switcher().patternMute(0, 0) == 1u << 5);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 1u << 2);
    CHECK(r.engine->mixer().audibleMask() == 1u << 2); // the playing pattern: track 2 soloed
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->switcher().patternMute(0, 0) == 0);
    CHECK(r.engine->switcher().patternSolo(0, 0) == 0);
    CHECK(r.engine->mixer().audibleMask() == 0xFFFF);
    CHECK(r.sync.stats().scenes == before.scenes);
}

TEST_CASE("domain.sync: a frozen track's PITCH, TRIG and ENV BYPASS stay as its scene image plays the print",
          "[domain][pluginfreeze]")
{
    // The image plays a frozen track as a one-shot of its print, without the sample's playback values or envelope.
    // The model keeps the track's own for when it thaws; an edit of them reaches the engine only for a live track.
    constexpr int kFrozen = 4, kLive = 5;
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[kFrozen];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "test.synth";
    model::FrozenLoop loop;
    loop.length[0] = 1000;
    loop.tempo = 120.0;
    track.plugin.frozen = loop;
    track.seq.gen.enabled = true;
    track.seq.condition = 1;
    CHECK(engine::scene::trackImageOf(track).condition == 0);
    CHECK(engine::scene::frozenImageSets(ParamId::SeqCondition));
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    REQUIRE(r.engine->playback(0, kFrozen).printed);
    CHECK_FALSE(r.engine->sequencer().generative(0, kFrozen).enabled);
    REQUIRE(r.engine->envelope(0, kFrozen).bypass);
    for (const int t : {kFrozen, kLive})
    {
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenOn, trackScope(0, t), 0.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenOn, trackScope(0, t), 1.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::PlaybackPitch, trackScope(0, t), 7.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackTriggerMode, trackScope(0, t), 1.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::EnvBypass, trackScope(0, t), 1.0));
        r.bus.execute(std::make_unique<edit::SetParam>(ParamId::EnvBypass, trackScope(0, t), 0.0));
    }
    r.settle();
    CHECK(r.bus.project().scenes[0].tracks[kFrozen].playback.pitchCents == 700); // the model has them
    CHECK_FALSE(r.engine->sequencer().generative(0, kFrozen).enabled);
    CHECK(r.engine->sequencer().generative(0, kLive).enabled);
    CHECK(r.engine->playback(0, kFrozen).pitchCents == 0.0f);
    CHECK(r.engine->router().settings(0, kFrozen).triggerMode == engine::notes::TriggerMode::OneShot);
    CHECK(r.engine->envelope(0, kFrozen).bypass);
    CHECK(r.engine->playback(0, kLive).pitchCents == Catch::Approx(700.0f));
    CHECK(r.engine->router().settings(0, kLive).triggerMode == engine::notes::TriggerMode::Gate);
    CHECK_FALSE(r.engine->envelope(0, kLive).bypass);
    // Thawed, the track plays with the model's own values again (the host could bring its instrument back).
    r.bus.setInstrumentCheck([](const edit::InstrumentTracks&) { return true; });
    REQUIRE(r.bus.execute(domain::plugins::setFrozenLoop(0, kFrozen, std::nullopt)));
    r.settle();
    CHECK(r.engine->sequencer().generative(0, kFrozen).enabled);
    CHECK(engine::scene::trackImageOf(r.bus.project().scenes[0].tracks[kFrozen]).condition == 1);
    CHECK(r.engine->playback(0, kFrozen).pitchCents == Catch::Approx(700.0f));
    CHECK(r.engine->router().settings(0, kFrozen).triggerMode == engine::notes::TriggerMode::Gate);
    CHECK_FALSE(r.engine->envelope(0, kFrozen).bypass);
}

TEST_CASE("domain.sync: the notes held at UNFREEZE go on in the plug-in with their steps' keys and velocity, as a "
          "live track's, until their Offs",
          "[domain][pluginfreeze]")
{
    constexpr int kFrozen = 4, kLive = 5, kOther = 6;
    enum class Case
    {
        Locks,
        Half,
        Exchanged,
        MidiFx,
        Newest,
        NoTopStep
    };
    std::optional<Case> c;
    SECTION("its NOTE, NOTE2 and PITCH locks") { c = Case::Locks; }
    SECTION("a HALF trig") { c = Case::Half; }
    SECTION("a track exchanged while frozen") { c = Case::Exchanged; }
    SECTION("through MIDI FX, a pattern's dry steps (MIDI FX OFF, which FREEZE needs)") { c = Case::MidiFx; }
    SECTION("more chords than the track sounds: the newest, as its plug-in keeps") { c = Case::Newest; }
    SECTION("no step on the pattern's top, where they go on (the print played up to it)") { c = Case::NoTopStep; }
    REQUIRE(c.has_value()); // a section name that matches nothing runs none
    // The print's audio (the rig loads none: without it UNFREEZE goes live at once, as the other cases do). Declared
    // before the rig: the engine releases its reference as it goes.
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> print(
        dsp::allocateSampleBuffer(4096, 1, base::kEngineRate));
    REQUIRE(print);
    Rig r;
    auto p = model::newProject();
    auto& sc = p->scenes[0];
    sc.patterns[0].length = 16;
    const int chords = *c == Case::Newest ? 12 : 1;
    const int first = *c == Case::NoTopStep ? 1 : 0; // the chords' first step
    for (const int t : {kFrozen, kLive})
    {
        auto& track = sc.tracks[static_cast<std::size_t>(t)];
        track.type = model::TrackType::Plugin;
        track.plugin.id = "test.synth";
        track.midi.length = *c == Case::Newest || *c == Case::NoTopStep ? 16 : 8; // steps: two seconds, or one
        for (int step = first; step < first + chords; ++step)
        {
            auto& cell = sc.patterns[0].cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
            cell.trig = *c == Case::Half ? model::Trig::Half : model::Trig::Full;
            cell.velocity = 77;
            const auto lock = [&](model::LockSlot slot, double v)
            {
                sc.patterns[0].setLock({.step = static_cast<std::uint8_t>(step),
                                        .track = static_cast<std::uint8_t>(t),
                                        .slot = slot,
                                        .value = v});
            };
            lock(model::LockSlot::MidiNote, *c == Case::Newest ? 40 + step : 67);
            lock(model::LockSlot::Note2, 4);
            if (*c == Case::Newest)
            {
                lock(model::LockSlot::Note3, 7);
                lock(model::LockSlot::Note4, 11);
            }
            else
                lock(model::LockSlot::Pitch, 2);
        }
        if (*c == Case::MidiFx)
        {
            auto& slot = track.midiFx[0];
            slot.type = static_cast<int>(params::midifx::Type::Pitch);
            const auto d = params::midifx::defaults(params::midifx::Type::Pitch);
            std::copy(d.begin(), d.end(), slot.values.begin());
            sc.patterns[0].midiFxOff[static_cast<std::size_t>(t)] = true;
        }
    }
    model::FrozenLoop loop;
    loop.length[0] = 1000;
    loop.tempo = 120.0;
    sc.tracks[kFrozen].plugin.frozen = loop;
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    if (*c == Case::NoTopStep)
    {
        dsp::retain(print.get()); // (the reference setSample adopts)
        r.engine->setSample(0, kFrozen, print.get());
    }
    Played frozen(*r.engine), live(*r.engine);
    r.engine->setInstrument(0, kFrozen, &frozen);
    r.engine->setInstrument(0, kLive, &live);
    r.engine->transport().setTempo(120.0);
    r.engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    const auto seconds = [&](double s)
    { r.settle(static_cast<int>(std::ceil(s * base::kEngineRate / engine::kBlockFrames))); };
    seconds(*c == Case::Newest ? 1.6 : 0.25); // into the notes, between steps
    int at = kFrozen;
    if (*c == Case::Exchanged)
    {
        REQUIRE(r.bus.execute(domain::scenes::exchangeTracks(r.bus.project(), 0, kFrozen, kOther)));
        r.settle(2);
        at = kOther;
    }
    REQUIRE(r.engine->playback(0, at).printed);
    REQUIRE(frozen.notes.empty()); // frozen: the plug-in hears nothing
    r.bus.setInstrumentCheck([](const edit::InstrumentTracks&) { return true; });
    REQUIRE(r.bus.execute(domain::plugins::setFrozenLoop(0, at, std::nullopt)));
    seconds(2.5); // past the notes' Offs
    REQUIRE_FALSE(r.engine->playback(0, at).printed);
    REQUIRE_FALSE(frozen.notes.empty());
    const auto thaw = frozen.notes.front().at;
    const auto chased = frozen.startedAt(thaw);
    const auto held = live.soundingAt(thaw);
    REQUIRE(held.size() == (*c == Case::Newest ? 32u : 2u)); // eight four-key chords: a PLUGIN track's room
    CHECK(chased == held); // the same keys and velocities, each ended on the same frame
    CHECK(std::all_of(held.begin(), held.end(), [](const auto& k) { return k.velocity == 77; }));
    CHECK(std::none_of(held.begin(), held.end(),
                       [](const auto& k) { return k.off == std::numeric_limits<std::uint64_t>::max(); }));
    if (*c == Case::Locks)
        CHECK(held.front().key != 60); // the locks give the step its keys
    if (*c == Case::NoTopStep)
    {
        // On the top's frame (PLAY at a block's start: step n on ⌊n × 5512.5⌋ from there), as the engine hands over
        // with no step of the track's own to do it.
        const auto frameOf = [](int step) { return static_cast<std::uint64_t>(std::floor(step * 5512.5)); };
        CHECK(thaw == live.notes.front().at - frameOf(first) + frameOf(16));
    }
    for (const auto& on : frozen.notes) // none starts and ends at once
        for (const auto& off : frozen.notes)
            CHECK_FALSE((on.e.kind == engine::notes::NoteKind::On && off.e.kind == engine::notes::NoteKind::Off &&
                         on.e.noteId == off.e.noteId && on.at == off.at));
}

TEST_CASE("domain.sync: a live track pasted over a frozen one while playing plays on the frozen track's notes only "
          "with the same plug-in, as a live track pasted with it keeps its notes",
          "[domain][pluginfreeze]")
{
    constexpr int kFrozen = 4, kLive = 5, kSource = 7;
    bool same = false;
    SECTION("another plug-in starts on none") { same = false; }
    SECTION("the same plug-in and state play on") { same = true; }
    Rig r;
    auto p = model::newProject();
    auto& sc = p->scenes[0];
    sc.patterns[0].length = 16;
    for (const int t : {kFrozen, kLive, kSource})
    {
        auto& track = sc.tracks[static_cast<std::size_t>(t)];
        track.type = model::TrackType::Plugin;
        track.plugin.id = t == kSource && ! same ? "test.other" : "test.synth";
        track.midi.length = 8; // steps: one second at 120 BPM
        if (t == kSource)
            continue; // no steps: whatever plays on the frozen track after the paste is its held notes
        auto& cell = sc.patterns[0].cells[static_cast<std::size_t>(t)][0];
        cell.trig = model::Trig::Full;
        cell.velocity = 77;
        sc.patterns[0].setLock({.step = 0, .track = static_cast<std::uint8_t>(t), .slot = model::LockSlot::Note2,
                                .value = 4});
    }
    model::FrozenLoop loop;
    loop.length[0] = 1000;
    loop.tempo = 120.0;
    sc.tracks[kFrozen].plugin.frozen = loop;
    r.bus.replaceProject(std::move(p));
    r.settle(16);
    domain::scenes::Clipboard clip;
    REQUIRE(clip.copyTrack(r.bus.project(), 0, kSource, true));
    Played frozen(*r.engine), live(*r.engine);
    r.engine->setInstrument(0, kFrozen, &frozen);
    r.engine->setInstrument(0, kLive, &live);
    r.engine->transport().setTempo(120.0);
    r.engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    const auto seconds = [&](double s)
    { r.settle(static_cast<int>(std::ceil(s * base::kEngineRate / engine::kBlockFrames))); };
    seconds(0.25); // into the step's notes
    REQUIRE(r.engine->playback(0, kFrozen).printed);
    REQUIRE(frozen.notes.empty());
    const auto pastedAt = r.engine->blocks() * engine::kBlockFrames;
    r.bus.setInstrumentCheck([](const edit::InstrumentTracks&) { return true; });
    REQUIRE(r.bus.execute(clip.pasteTrack(r.bus.project(), 0, kFrozen, true)));
    seconds(1.5); // past the notes' Offs, before the pattern comes round
    REQUIRE_FALSE(r.bus.project().scenes[0].tracks[kFrozen].isFrozen());
    REQUIRE_FALSE(r.engine->playback(0, kFrozen).printed);
    const auto held = live.soundingAt(pastedAt);
    REQUIRE(held.size() == 2u); // there were notes to play on
    if (! same)
    {
        CHECK(std::none_of(frozen.notes.begin(), frozen.notes.end(),
                           [](const auto& n) { return n.e.kind == engine::notes::NoteKind::On; }));
        return;
    }
    REQUIRE_FALSE(frozen.notes.empty());
    CHECK(frozen.startedAt(frozen.notes.front().at) == held); // each ended where the live track's is
}

TEST_CASE("domain.sync: linked generators follow the assigned sample, GEN, role override and undo",
          "[domain][generative][kit]")
{
    using namespace model::kit;
    Rig r;
    auto project = model::newProject();
    project->samples.push_back({"h1", "$Lib/CH_01.wav", "CH_01", {}});
    auto& tracks = project->scenes[0].tracks;
    tracks[0].playback.sample = "h1";
    tracks[0].seq.gen.enabled = tracks[1].seq.gen.enabled = true;
    tracks[0].seq.gen.kitRole = tracks[1].seq.gen.kitRole = Auto;
    r.bus.replaceProject(std::move(project));
    r.settle(16);
    r.engine->transport().command(engine::TransportCmd{engine::TransportCmd::Play, 0.0}); // works the kit out
    r.settle();
    const auto& hat = r.engine->sequencer().generative(0, 0);
    const auto& other = r.engine->sequencer().generative(0, 1);
    CHECK(hat.role == Closed);
    CHECK(std::popcount(hat.kit.now.hits) == 8);
    domain::SampleLoad sample;
    sample.ref = {"h2", "$Lib/OH_02.wav", "OH_02", {}};
    sample.frames = 44100;
    REQUIRE(domain::assignSample(r.bus, 0, 1, sample));
    r.settle();
    CHECK(other.role == Open);
    CHECK(std::popcount(hat.kit.now.hits) == 6);
    CHECK((hat.kit.now.hits & other.kit.now.hits) == 0);
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenOn, trackScope(0, 1), 0.0)));
    r.settle();
    CHECK(std::popcount(hat.kit.now.hits) == 8);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(std::popcount(hat.kit.now.hits) == 6);
    REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenKit, trackScope(0, 1), Snare)));
    r.settle();
    CHECK(other.role == Snare);
    CHECK(other.kit.now.hits == model::gencell::at({4, 12}));
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(other.role == Open);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(other.role == Off);
    CHECK(std::popcount(hat.kit.now.hits) == 8);
    CHECK(r.sync.stats().failed == 0);
}

TEST_CASE("domain.sync: programmed drums supply a role without enabling or linking their generators",
          "[domain][generative][kit]")
{
    Rig r;
    auto project = model::newProject();
    project->samples.push_back({"s1", "$Lib/SD01.wav", "SD01", {}});
    project->scenes[0].tracks[1].playback.sample = "s1";
    r.bus.replaceProject(std::move(project));
    r.settle(16);
    const auto& lane = r.engine->sequencer().generative(0, 1);
    REQUIRE(lane.sampleRole == model::kit::Snare);
    domain::SampleLoad sample;
    sample.ref = {"h1", "$Lib/808_CH.wav", "808_CH", {}};
    sample.frames = 44100;
    REQUIRE(domain::assignSample(r.bus, 0, 1, sample));
    r.settle();
    CHECK(lane.sampleRole == model::kit::Closed);
    CHECK(lane.role == model::kit::Off);
    CHECK(lane.kit.now.hits == 0);
    CHECK_FALSE(lane.enabled);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(lane.sampleRole == model::kit::Snare);
    CHECK(r.sync.stats().failed == 0);
}
