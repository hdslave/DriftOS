// The SceneImage (engine/scene/SceneImage, plan §4.4): built from a model::Project off the audio thread and installed
// into the engine's per-scene tables; the current scene's single-scene stages (sample playback, envelope, FX) follow
// at once, another scene's at the switch.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <string_view>
#include <vector>

using engine::Engine;

namespace
{
std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    return e;
}

void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<float*, Engine::kOutputs> out {};
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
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
}

model::Project makeProject()
{
    model::Project p {};
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& sc = p.scenes[static_cast<std::size_t>(s)];
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& tr = sc.tracks[static_cast<std::size_t>(t)];
            tr.volume = 10 + s + t;
            tr.pan = t - 8;
            tr.chokeGroup = (t & 3);
            tr.seq.retriggerCount = 1 + (t & 7);
            tr.seq.offset = t - 4;
            tr.seq.transpose = s;
            tr.seq.condition = t;
            tr.seq.probability = 100 - 5 * t;
            tr.ampEnv.attack = 0.5;
            tr.ampEnv.volume = 90 + s;
            tr.playback.pitchCents = 100 * s + t;
            tr.thruBypass = (t & 1) != 0;
            tr.lfo.depth = 20 + t;
        }
        sc.patterns[3].length = 32;
        sc.patterns[3].trackMutes[5] = true;
        sc.patterns[3].trackSolos[2] = true;
    }
    p.scenes[2].bpm = 133.0;
    return p;
}
} // namespace

TEST_CASE("engine.scene_image: only an AS-1 track on the AS-1 preset plays one note at a time", "[scene][external-midi]")
{
    // A track that leaves Generic MIDI is As1 one message before its new preset arrives: until then it plays chords.
    const auto mono = [](model::TrackType type, std::string_view preset) {
        model::Track track;
        track.type = type;
        track.midi.synthPreset = preset;
        return engine::scene::trackImageOf(track).midi.as1Profile;
    };
    CHECK_FALSE(mono(model::TrackType::Midi, ""));
    CHECK_FALSE(mono(model::TrackType::Midi, model::kAs1SynthPreset));
    CHECK_FALSE(mono(model::TrackType::As1, model::kGenericSynthPreset));
    CHECK(mono(model::TrackType::As1, ""));
    CHECK(mono(model::TrackType::As1, model::kAs1SynthPreset));
    CHECK(mono(model::TrackType::Sample, model::kAs1SynthPreset)); // the type alone brings it back
}

TEST_CASE("matrix: track oscillator and followed pressure combine once, via works, scene changes clear", "[matrix]")
{
    auto e = makeEngine();
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[0];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "org.test.one";
    auto& l = track.lfo;
    l.shape = model::LfoShape::Square;
    model::ModLink target;
    target.pluginId = track.plugin.id;
    target.paramId = 27;
    target.depth = 25;
    l.links.push_back(target);
    target.source = 1;
    target.depth = -50;
    target.via = 100;
    l.links.push_back(target);
    target.paramId = 32;
    target.depth = 50;
    target.via = -1;
    l.links.push_back(target);
    target.enabled = false;
    target.paramId = 29;
    l.links.push_back(target);
    const auto image = engine::scene::buildSceneImage(*p, 0, e->fx());
    REQUIRE(image->tracks[0].routes.count == 2);
    e->installScene(*image);
    engine::BlockContext ctx {};
    ctx.bpm = 120;
    engine::mod::ModMatrix matrix;
    std::array<float, base::kTracks> pressure {};
    auto& stage = e->lfos();
    stage.process(ctx, 0, {}, matrix, nullptr, std::span<const float>(pressure));
    REQUIRE(stage.pluginOffsets(0).size() == 2);
    CHECK(stage.pluginOffsets(0)[0].amount == 0.0f);
    CHECK(stage.pluginOffsets(0)[1].amount != 0.0f);
    pressure[0] = 1;
    stage.process(ctx, 0, {}, matrix, nullptr, std::span<const float>(pressure));
    CHECK(stage.pluginOffsets(0)[0].amount + stage.pluginOffsets(0)[1].amount == Catch::Approx(0.25));
    l.bypass = true;
    e->installScene(*engine::scene::buildSceneImage(*p, 0, e->fx()));
    stage.process(ctx, 0, {}, matrix, nullptr, std::span<const float>(pressure));
    CHECK(stage.pluginOffsets(0)[0].amount == Catch::Approx(0.25));
    CHECK(stage.pluginOffsets(0)[1].amount == 0);
    stage.process(ctx, 1, {}, matrix, nullptr, std::span<const float>(pressure));
    CHECK(stage.pluginMask() == 0);
    CHECK(stage.pluginOffsets(0).empty());
}

TEST_CASE("scene.image: built from the model", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    const auto im = engine::scene::buildSceneImage(p, 2, e->fx());
    REQUIRE(im->scene == 2);
    CHECK(im->bpm == 133.0f);
    CHECK(im->tracks[4].strip.volume == 16);
    CHECK(im->tracks[4].strip.pan == -4);
    CHECK(im->tracks[4].chokeGroup == 0);
    CHECK(im->tracks[5].chokeGroup == 1);
    CHECK(im->tracks[5].retrig.count == 6);
    CHECK(im->tracks[0].offset48 == -4);
    CHECK(im->tracks[0].transpose == 2);
    CHECK(im->tracks[0].probability == 100);
    CHECK(im->tracks[6].condition == 6);
    CHECK(im->tracks[6].probability == 70);
    CHECK(im->tracks[7].env.attack == 64);
    CHECK(im->tracks[7].env.velocity == 92);
    CHECK(im->tracks[7].playback.pitchCents == 207.0f);
    CHECK(im->tracks[7].thruBypass);
    CHECK(im->tracks[7].lfo.depth == 27);
    CHECK(im->patternLength[3] == 32);
    CHECK(im->patternMute[3] == (1u << 5));
    CHECK(im->patternSolo[3] == (1u << 2));
    CHECK(engine::scene::buildSceneImage(p, 0, e->fx())->bpm == 0.0f);
}

TEST_CASE("scene.image: scale pads retain negative pitch windows after install", "[engine][scene]")
{
    auto e = makeEngine();
    auto p = model::newProject();
    auto& tracks = p->scenes[0].tracks;
    tracks[0].padScale.windowOffset = -1;
    tracks[1].type = model::TrackType::Midi;
    tracks[1].midiScale.position = -2;
    const auto image = engine::scene::buildSceneImage(*p, 0, e->fx());
    e->installScene(*image);
    CHECK(engine::notes::scalePadSemitones(e->router().settings(0, 0), 0) == -16);
    CHECK(engine::notes::scalePadSemitones(e->router().settings(0, 1), 0) == -32);
}

TEST_CASE("scene.image: a PLUGIN track's plug-in key follows what PluginHost mounts it from, frozen or not",
          "[engine][scene][pluginfreeze]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "test.synth";
    t.plugin.preset = "plugin:warm";
    const auto key = [](const model::Track& track) { return engine::scene::trackImageOf(track).pluginKey; };
    const auto base = key(t);
    CHECK(base != 0);
    auto other = t;
    other.plugin.id = "test.other";
    CHECK(key(other) != base);
    other = t;
    other.plugin.preset = "plugin:cold"; // no state: the preset is the sound
    CHECK(key(other) != base);
    other = t;
    other.plugin.state = "a1";
    CHECK(key(other) != base);
    const auto stored = key(other);
    auto edited = other; // another stored state of the same plug-in: PluginHost mounts it again
    edited.plugin.state = "b2";
    CHECK(key(edited) != stored);
    other.plugin.preset = "plugin:cold"; // with a state, the preset is only a reference: the same instance
    CHECK(key(other) == stored);
    other.plugin.bypass = true;
    other.plugin.frozen = model::FrozenLoop {};
    CHECK(key(other) == stored);
    auto split = t; // each string ends where it ends
    split.plugin.id = "test.synth" "a";
    split.plugin.state = "1";
    auto joined = t;
    joined.plugin.id = "test.synth";
    joined.plugin.state = "a1";
    CHECK(key(split) != key(joined));
    other.type = model::TrackType::Sample;
    CHECK(key(other) == 0);
}

TEST_CASE("scene.image: the stock envelope timing follows project origin", "[engine][scene][ampenv]")
{
    auto e = makeEngine();
    auto p = model::newProject();
    CHECK_FALSE(engine::scene::buildSceneImage(*p, 0, e->fx())->tracks[0].env.stockTiming);
    p->origin.format = "sp16-prj";
    p->origin.sourceVersion = 3;
    auto im = engine::scene::buildSceneImage(*p, 0, e->fx());
    e->installScene(*im);
    CHECK(e->envelope(0, 0).stockTiming);
    CHECK(e->sources().envelopes().params(0).stockTiming);
    p->scenes[0].stockEnvelopeTiming = false;
    CHECK_FALSE(engine::scene::buildSceneImage(*p, 0, e->fx())->tracks[0].env.stockTiming);
    CHECK(engine::scene::buildSceneImage(*p, 1, e->fx())->tracks[0].env.stockTiming);
}

TEST_CASE("scene.image: stock MIDI release timing follows the imported project", "[engine][scene][stock-midi-gate]")
{
    auto engine = makeEngine();
    auto project = model::newProject();
    CHECK_FALSE(engine::scene::buildSceneImage(*project, 0, engine->fx())->stockMidiGateTiming);
    project->origin.format = "sp16-prj";
    project->origin.sourceVersion = 3;
    CHECK(engine::scene::buildSceneImage(*project, 0, engine->fx())->stockMidiGateTiming);
    project->origin.nativeEnvelopeTiming = true; // the sidecar identifies a native project
    CHECK_FALSE(engine::scene::buildSceneImage(*project, 0, engine->fx())->stockMidiGateTiming);
}

TEST_CASE("scene.image: a PLUGIN track's TRACK SETTING VELOCITY reaches its MIDI stage", "[engine][scene][velocity]")
{
    auto e = makeEngine();
    auto p = model::newProject();
    auto& tracks = p->scenes[0].tracks;
    tracks[3].type = model::TrackType::Plugin;
    tracks[3].ampEnv.velocitySensitive = false;
    tracks[4].type = model::TrackType::Plugin;
    const auto im = engine::scene::buildSceneImage(*p, 0, e->fx());
    CHECK_FALSE(im->tracks[3].midi.velocitySensitive);
    CHECK(im->tracks[4].midi.velocitySensitive);
    e->installScene(*im);
    CHECK_FALSE(e->midi().track(0, 3).velocitySensitive);
    CHECK(e->midi().track(0, 4).velocitySensitive);
}

TEST_CASE("scene.image: install fills the per-scene tables", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    const auto im = engine::scene::buildSceneImage(p, 2, e->fx());
    const auto before0 = e->sources().envelopes().params(7);
    {
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    }
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& tr = im->tracks[static_cast<std::size_t>(t)];
        CHECK(e->mixer().strip(2, t) == tr.strip);
        CHECK(e->router().settings(2, t).chokeGroup == tr.chokeGroup);
        CHECK(e->router().settings(2, t).transpose == tr.transpose);
        CHECK(e->lfos().params(2, t) == tr.lfo);
        CHECK(e->perf().trackRetrig(2, t).count == tr.retrig.count);
        CHECK(e->sequencer().trackProbability(2, t) == tr.probability);
        CHECK(e->playback(2, t).pitchCents == tr.playback.pitchCents);
        CHECK(e->envelope(2, t) == tr.env);
    }
    CHECK(e->switcher().patternLength(2, 3) == 32);
    CHECK(e->switcher().patternMute(2, 3) == (1u << 5));
    CHECK(e->switcher().patternSolo(2, 3) == (1u << 2));
    CHECK(e->switcher().sceneBpm(2) == 133.0f);
    // Scene 2 is not current: the single-scene stages keep scene 1's values.
    CHECK(e->sources().envelopes().params(7) == before0);
    // Scene 1 untouched.
    CHECK(e->switcher().patternLength(0, 3) != 32);
}

TEST_CASE("scene.image: the current scene follows at once, another at the switch", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto im = engine::scene::buildSceneImage(p, s, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    }
    REQUIRE(e->currentScene() == 0);
    CHECK(e->sources().envelopes().params(7) == e->envelope(0, 7));
    CHECK(e->sources().envelopes().params(7).velocity == 90);
    CHECK(e->outputs().thruBypassMask() == 0xAAAA);

    e->switcher().request(3, 0);
    runBlocks(*e, 4);
    REQUIRE(e->currentScene() == 3);
    CHECK(e->sources().envelopes().params(7) == e->envelope(3, 7));
    CHECK(e->sources().envelopes().params(7).velocity == 93);
    CHECK(e->outputs().scene() == 3);

    // A live edit of the current scene reaches the stage; one of another scene waits for its switch.
    auto env = e->envelope(3, 4);
    env.velocity = 11;
    e->setEnvelope(3, 4, env);
    CHECK(e->sources().envelopes().params(4).velocity == 11);
    env.velocity = 12;
    e->setEnvelope(1, 4, env);
    CHECK(e->sources().envelopes().params(4).velocity == 11);
    e->switcher().request(1, 0);
    runBlocks(*e, 4);
    REQUIRE(e->currentScene() == 1);
    CHECK(e->sources().envelopes().params(4).velocity == 12);
}

TEST_CASE("step LFO: only winning steps reach the router on both grids, including GENERATE", "[engine][step-lfo]")
{
    const bool own = GENERATE(false, true);
    auto e = makeEngine();
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    auto& pat = scene.patterns[0];
    pat.length = 16;
    for (int t = 0; t < 4; ++t)
    {
        auto& track = scene.tracks[t];
        auto& lfo = track.lfo;
        lfo.destination = "track.mute";
        lfo.shape = model::LfoShape::Square;
        lfo.triggerMode = model::LfoTriggerMode::Free;
        lfo.sync = true;
        lfo.speed = static_cast<double>(model::lfo::syncDivisionKnob(11)); // + on steps 1, 3, ... / - on 2, 4, ...
        lfo.depth = 127;
        if (own)
            pat.loops.length[t] = 8;
        if (t != 2)
            for (int s = 0; s < 4; ++s)
                pat.cells[t][s].trig = model::Trig::Full;
    }
    // The early second hit belongs to the negative half. A muted third step cannot arm ratchets.
    pat.cells[0][1].offset = -12;
    pat.cells[0][2].retrig = 4;
    pat.setLock({2, 0, model::LockSlot::Volume, 0.0});
    pat.setLock({2, 0, model::LockSlot::Velocity, 0.0});
    // Positive half adds 100 points even to an explicit 0%. A failed condition still vetoes the step.
    scene.tracks[1].lfo.destination = "seq.probability";
    pat.setLock({0, 1, model::LockSlot::Probability, 0.0});
    pat.setLock({2, 1, model::LockSlot::Condition, 2.0}); // skip first
    scene.tracks[2].seq.gen.enabled = true;
    scene.tracks[2].seq.gen.hits = 8;
    scene.tracks[2].seq.gen.length = 8;
    // A long MIDI note still releases during a skipped step. Invert the second destination.
    auto& midi = scene.tracks[3];
    midi.type = model::TrackType::Midi;
    midi.midi.length = 1.25;
    midi.lfo.destination.clear();
    midi.lfo.destination2 = "track.mute";
    midi.lfo.depth2 = -64;
    const auto image = engine::scene::buildSceneImage(*p, 0, e->fx());
    REQUIRE(image->tracks[3].lfo.destination2 == params::ParamId::TrackMute);
    e->installScene(*image);
    const auto* data = engine::seq::buildPattern(pat);
    e->sequencer().install(0, 0, data);
    e->transport().setTempo(120.0);
    e->transport().command({engine::TransportCmd::Play, 0.0});
    std::array<std::vector<int>, 4> hits;
    std::vector<int> offs;
    int fades = 0;
    for (int frame = 0; frame < 21000; frame += engine::kBlockFrames)
    {
        {
            base::rt::ScopedRealtimeThread audio;
            e->processBlock();
        }
        fades += static_cast<int>(e->sequencer().zeroLockFades().size());
        for (const auto& ev : e->router().blockEvents())
        {
            if (ev.kind == engine::notes::NoteKind::On && ev.track < hits.size())
                hits[ev.track].push_back(frame + ev.frame);
            if (ev.kind == engine::notes::NoteKind::Off && ev.track == 3)
                offs.push_back(frame + ev.frame);
        }
    }
    e->sequencer().install(0, 0, nullptr);
    engine::seq::destroyPattern(data);
    CHECK(hits[0] == std::vector<int>{4134, 16537});
    CHECK(hits[1] == std::vector<int>{0});
    CHECK(hits[2] == std::vector<int>{5512, 16537});
    CHECK(hits[3] == std::vector<int>{0, 11025});
    CHECK(offs.size() == 2);
    CHECK(e->sequencer().pendingOffs() == 0);
    CHECK(fades == 0);
    CHECK_FALSE(e->mixer().strip(0, 0).mute);
}

TEST_CASE("step LFO: mid-block MIDI Start keeps zero crossings open", "[engine][step-lfo]")
{
    auto e = makeEngine();
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    auto& pat = scene.patterns[0];
    for (int t = 0; t < 2; ++t)
    {
        auto& lfo = scene.tracks[t].lfo;
        lfo.destination = "track.mute";
        lfo.triggerMode = model::LfoTriggerMode::Free;
        lfo.shape = model::LfoShape::Triangle;
        lfo.sync = t == 0;
        // At 120 BPM these land on zero every sixteenth (two steps per cycle, or 16 Hz).
        lfo.speed = lfo.sync ? static_cast<double>(model::lfo::syncDivisionKnob(11)) : 0.0;
        lfo.depth = 127;
        for (int s = 0; s < 4; ++s)
            pat.cells[t][s].trig = model::Trig::Full;
    }
    const auto image = engine::scene::buildSceneImage(*p, 0, e->fx());
    e->installScene(*image);
    const auto* data = engine::seq::buildPattern(pat);
    e->sequencer().install(0, 0, data);
    e->transport().transport().startAt(0.0, 31.5, 120.0);
    std::array<int, 2> hits {};
    for (int frame = 0; frame < 18000; frame += engine::kBlockFrames)
    {
        base::rt::ScopedRealtimeThread audio;
        e->processBlock();
        for (const auto& ev : e->router().blockEvents())
            if (ev.kind == engine::notes::NoteKind::On && ev.track < hits.size())
                ++hits[ev.track];
    }
    e->sequencer().install(0, 0, nullptr);
    engine::seq::destroyPattern(data);
    CHECK(hits[0] == 4);
    CHECK(hits[1] == 4);
}
