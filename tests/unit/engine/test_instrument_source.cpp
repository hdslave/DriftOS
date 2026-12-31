// PLUGIN track instruments in the engine (engine/sources/InstrumentSource.h, plan §5.2 / §10.2): installed per
// (scene, track) through the bridge, taking the track's notes only while the track is PLUGIN, rendering into the
// track, the release tail after a type change, the fade of the outgoing scene's instrument at a scene switch, and the
// retirement of a replaced instrument (≥ 2 blocks, freed by collect, never on the audio thread).
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;

namespace
{
// A test instrument: a constant level while a note is held, then `tailBlocks` blocks of half that level.
class MockInstrument final : public engine::sources::InstrumentSource
{
public:
    explicit MockInstrument(float level, int* destroyed = nullptr) : level_(level), destroyed_(destroyed) {}
    ~MockInstrument() override
    {
        if (destroyed_ != nullptr)
            ++*destroyed_;
    }
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        if (e.kind == engine::notes::NoteKind::On)
        {
            ++ons;
            held = true;
            lastKey = e.key;
            noteId = e.noteId;
        }
        else if (e.kind == engine::notes::NoteKind::Off && e.noteId == noteId)
        {
            ++offs;
            release();
        }
    }
    void allNotesOff(int) noexcept override
    {
        ++allOffs;
        if (held)
            release();
    }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        ++renders;
        lastBpm = ctx.bpm;
        if (! held && tail_ == 0)
            return false;
        const float v = held ? level_ : 0.5f * level_;
        for (int i = 0; i < engine::kBlockFrames; ++i)
            l[i] = r[i] = v;
        if (! held)
            --tail_;
        return true;
    }
    bool sounding() const noexcept override { return held || tail_ > 0; }
    void drop(const engine::BlockContext&) noexcept override
    {
        ++drops;
        held = false;
        tail_ = 0;
    }

    int drops = 0;
    int ons = 0, offs = 0, allOffs = 0, renders = 0, lastKey = -1, tailBlocks = 4;
    std::int32_t noteId = 0;
    bool held = false;
    double lastBpm = 0.0;

private:
    void release() noexcept
    {
        held = false;
        tail_ = tailBlocks;
    }
    float level_;
    int tail_ = 0;
    int* destroyed_;
};

void destroyMock(const void* p) noexcept { delete static_cast<const MockInstrument*>(p); }

struct Rig
{
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<EngineBridge>(*e);
    }
    // One block; the peak of MAIN L.
    float block()
    {
        std::array<float*, Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    void plugin(int track)
    {
        e->router().setTrackParam(0, track, engine::notes::TrackField::Type,
                                  static_cast<float>(model::TrackType::Plugin));
    }
    void note(int track, int velocity, int key = 60)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = static_cast<std::uint8_t>(key);
        REQUIRE(bridge->postNote(n));
    }
};
} // namespace

TEST_CASE("instrument: a dry print needs no sample stretchers, including TWO BAND", "[engine][pluginfreeze]")
{
    auto e = std::make_unique<Engine>();
    e->prepareInstrumentPrint();
    auto& bank = e->stretchBank();
    CHECK(bank.generation() == 0);
    CHECK(bank.scratchFrames() == 0);
    CHECK(bank.lane(0) == nullptr);
    CHECK(bank.lane(0, true) == nullptr);

    EngineBridge bridge(*e);
    auto* inst = new MockInstrument(0.25f);
    REQUIRE(bridge.installRaw(InstallKind::Instrument, 0, 3, inst, &destroyMock));
    e->router().setTrackParam(0, 3, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    engine::notes::LiveNote note;
    note.track = 3;
    note.key = 60;
    note.velocity = 100;
    REQUIRE(bridge.postNote(note));
    {
        base::rt::ScopedRealtimeThread rt;
        e->processInstrumentBlock();
    }
    CHECK(inst->ons == 1);
    CHECK(inst->renders == 1);
    CHECK(bank.generation() == 0);
}

TEST_CASE("instrument: a PLUGIN track's instrument takes its notes and renders into the track", "[engine][plugin]")
{
    Rig rig;
    CHECK(rig.e->stretchBank().lane(0, true) != nullptr);
    int destroyed = 0;
    auto* inst = new MockInstrument(0.25f, &destroyed);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 3, inst, &destroyMock));
    rig.block();
    CHECK(rig.e->instrument(0, 3) == inst);
    CHECK(rig.e->sources().instrument(3) == inst);

    // Not a PLUGIN track yet: the notes go elsewhere and the instrument is not rendered.
    rig.note(3, 100);
    CHECK(rig.block() == 0.0f);
    CHECK(inst->ons == 0);
    CHECK(inst->renders == 0);
    rig.note(3, 0);
    rig.block();

    rig.plugin(3);
    rig.note(3, 100, 64);
    rig.block();
    CHECK(inst->ons == 1);
    CHECK(inst->lastKey == 64);
    CHECK(inst->lastBpm > 0.0);
    CHECK(rig.block() > 0.01f);
    CHECK((rig.e->buffers().activeTracks & (1u << 3)) != 0);

    // A type change: all notes off, the release tail still renders, then the track is silent.
    rig.e->router().setTrackParam(0, 3, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Sample));
    rig.block();
    CHECK(inst->allOffs >= 1);
    CHECK_FALSE(inst->held);
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK_FALSE(rig.e->sources().sounding(3));
    CHECK(rig.block() == 0.0f);
    const int renders = inst->renders;
    rig.block();
    CHECK(inst->renders == renders); // idle and not PLUGIN: no render call at all

    rig.bridge.reset(); // engine stopped: the bridge frees what it holds
    CHECK(destroyed == 1);
    CHECK(rig.e->instrument(0, 3) == nullptr);
}

TEST_CASE("instrument: a replaced instrument is retired, freed by collect ≥ 2 blocks later", "[engine][plugin]")
{
    Rig rig;
    int destroyed = 0;
    rig.plugin(0);
    auto* a = new MockInstrument(0.25f, &destroyed);
    auto* b = new MockInstrument(0.5f, &destroyed);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, a, &destroyMock));
    rig.note(0, 100);
    rig.block();
    CHECK(a->held);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, b, &destroyMock));
    rig.block();
    CHECK(rig.e->sources().instrument(0) == b);
    CHECK(rig.e->sources().fadingInstruments(0) == 0); // retired at once: it may not render again
    CHECK(rig.bridge->collect() == 0);                // the grace period
    rig.block();
    rig.block();
    CHECK(rig.bridge->collect() == 1);
    CHECK(destroyed == 1);

    // Invalid targets are retired, not installed.
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 200, new MockInstrument(1.0f, &destroyed), &destroyMock));
    for (int k = 0; k < 3; ++k)
        rig.block();
    rig.bridge->collect();
    CHECK(destroyed == 2);
}

TEST_CASE("instrument: at a scene switch the outgoing scene's instrument fades instead of choking",
          "[engine][plugin][scene]")
{
    Rig rig;
    rig.plugin(0);
    rig.e->router().setTrackParam(1, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    auto* a = new MockInstrument(0.25f);
    auto* b = new MockInstrument(0.5f);
    a->tailBlocks = 6;
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, a, &destroyMock));
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 1, 0, b, &destroyMock));
    rig.note(0, 100);
    rig.block();
    CHECK(rig.e->sources().instrument(0) == a);
    CHECK(a->held);

    REQUIRE(rig.bridge->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    for (int k = 0; k < 4 && rig.e->currentScene() != 1; ++k)
        rig.block();
    REQUIRE(rig.e->currentScene() == 1);
    CHECK(rig.e->sources().instrument(0) == b);
    CHECK(a->allOffs == 1);
    CHECK_FALSE(a->held);
    CHECK(rig.e->sources().fadingInstruments(0) == 1);
    CHECK(rig.block() > 0.0f); // the tail of `a` still sounds
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK(rig.e->sources().fadingInstruments(0) == 0);
    CHECK(rig.block() == 0.0f);

    // Back to scene 1 with a note on `b`, then replace scene 1's `a` slot: removed from the fades too.
    rig.note(0, 100);
    rig.block();
    CHECK(b->held);
    CHECK(a->ons == 1);
}

TEST_CASE("instrument: a fade pushed out by newer ones is told it is dropped", "[engine][plugin][scene]")
{
    Rig rig;
    rig.plugin(0);
    std::array<MockInstrument*, 4> inst{};
    for (int s = 0; s < 4; ++s)
    {
        rig.e->router().setTrackParam(s, 0, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
        inst[static_cast<std::size_t>(s)] = new MockInstrument(0.25f);
        inst[static_cast<std::size_t>(s)]->tailBlocks = 1000; // still ringing at every switch below
        REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, s, 0, inst[static_cast<std::size_t>(s)], &destroyMock));
    }
    for (int s = 0; s < 4; ++s)
    {
        if (s > 0)
        {
            REQUIRE(rig.bridge->post(
                engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(s), 0}));
            for (int k = 0; k < 4 && rig.e->currentScene() != s; ++k)
                rig.block();
            REQUIRE(rig.e->currentScene() == s);
        }
        rig.note(0, 100);
        rig.block();
        REQUIRE(inst[static_cast<std::size_t>(s)]->held);
    }
    // Scenes 1 and 2 still fade; scene 0's instrument, pushed out by the third switch, was told and renders no more.
    CHECK(rig.e->sources().fadingInstruments(0) == 2);
    CHECK(inst[0]->drops == 1);
    CHECK(inst[1]->drops == 0);
    CHECK(inst[2]->drops == 0);
    CHECK(inst[3]->drops == 0);
    const int renders = inst[0]->renders;
    for (int k = 0; k < 4; ++k)
        rig.block();
    CHECK(inst[0]->renders == renders);
}

namespace
{
// A PLUGIN track's plug-in that keeps the keys it is sounding, in the order they started, and every key started.
class Keys final : public engine::sources::InstrumentSource
{
public:
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        using engine::notes::NoteKind;
        if (e.kind == NoteKind::On)
        {
            started.push_back(e.semitones);
            sounding_.push_back({e.noteId, e.semitones});
        }
        else if (e.kind == NoteKind::Off)
        {
            const auto it =
                std::find_if(sounding_.begin(), sounding_.end(), [&](const auto& n) { return n.first == e.noteId; });
            if (it != sounding_.end())
                sounding_.erase(it);
        }
        else if (e.kind == NoteKind::AllOff)
            sounding_.clear();
    }
    void allNotesOff(int) noexcept override { sounding_.clear(); }
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return ! sounding_.empty(); }
    std::vector<int> held() const
    {
        std::vector<int> k;
        for (const auto& n : sounding_)
            k.push_back(n.second);
        return k;
    }
    std::vector<int> started;

private:
    std::vector<std::pair<std::int32_t, int>> sounding_;
};
} // namespace

TEST_CASE("instrument: UNFREEZE plays on what the live track would still be sounding, in the order it started",
          "[engine][plugin][pluginfreeze]")
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using engine::notes::NoteSource;
    using engine::notes::TrackType;
    constexpr int kFrozen = 3, kLive = 4;
    constexpr auto kBoth = static_cast<std::uint16_t>(1u << kFrozen | 1u << kLive);
    enum class Case
    {
        Held,
        Newest,
        Dry,
        Chain,
        Diverted,
        Panic,
        Kept,
        Loading,
        Pasted,
        PastedLoading
    };
    std::optional<Case> c;
    SECTION("a step held across the freeze") { c = Case::Held; }
    SECTION("more steps than the track sounds: the newest, as its plug-in ends the oldest") { c = Case::Newest; }
    SECTION("through MIDI FX: a pattern's dry steps, not the chain's") { c = Case::Dry; }
    SECTION("not a note the chain played") { c = Case::Chain; }
    SECTION("not a step ended as a chain took the track's notes over") { c = Case::Diverted; }
    SECTION("not a step a panic ended") { c = Case::Panic; }
    SECTION("onto the plug-in with the state the freeze kept of it") { c = Case::Kept; }
    SECTION("with the steps that start while its plug-in loads") { c = Case::Loading; }
    SECTION("not onto another plug-in, pasted over the frozen track") { c = Case::Pasted; }
    SECTION("not onto another plug-in that loads after the paste") { c = Case::PastedLoading; }
    REQUIRE(c.has_value()); // a section name that matches nothing runs none
    // The plug-ins' keys (scene::TrackImage::pluginKey): the track's own, with the state FREEZE kept as it unmounted
    // it (PluginHost::keepTrackState), and another.
    constexpr std::uint64_t kSynth = 1, kKeptState = 2, kOther = 3;
    std::uint64_t thawKey = kSynth;
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, engine::kBlockFrames);
    Keys frozen, live;
    for (const int t : {kFrozen, kLive})
    {
        bank.setType(t, TrackType::Plugin);
        bank.setInstrument(t, t == kFrozen ? &frozen : &live, false);
        bank.freezeState(0, t, false, true, kSynth);
    }
    std::int32_t id = 100;
    const auto note = [&](int track, int semitones, bool dry)
    {
        NoteEvent e {};
        e.kind = NoteKind::On;
        e.track = static_cast<std::uint8_t>(track);
        e.noteId = id;
        e.semitones = static_cast<std::int8_t>(semitones);
        e.velocity = 90;
        e.source = NoteSource::Sequencer;
        e.dry = dry;
        return e;
    };
    // A step on both tracks, as the router sends it: each plays it its own way (frozen: held for UNFREEZE).
    const auto step = [&](int semitones, bool dry)
    {
        for (const int t : {kFrozen, kLive})
            bank.push(note(t, semitones, dry));
        ++id;
    };
    // FREEZE: the scene image plays the track as a SAMPLE track (no chain routes it: Engine::stepMidiFxBegin).
    const auto freeze = [&]
    {
        bank.setType(kFrozen, TrackType::Sample);
        bank.freezeState(0, kFrozen, true, false, kSynth);
    };
    std::uint16_t thawDivert = 0;
    switch (*c)
    {
        case Case::Held:
            step(0, false);
            freeze();
            break;
        case Case::Newest:
            freeze();
            for (int k = 0; k < 40; ++k)
                step(k - 20, false);
            break;
        case Case::Dry:
            bank.setNoteDivert(1u << kLive);
            freeze();
            step(5, true);
            step(7, false); // the live track's chain takes it
            thawDivert = kBoth;
            break;
        case Case::Chain:
            bank.setNoteDivert(kBoth);
            bank.pushGenerated(note(kFrozen, 3, false));
            freeze();
            bank.setNoteDivert(1u << kLive); // thawed with its chain bypassed
            break;
        case Case::Diverted:
            step(0, false);
            bank.setNoteDivert(kBoth);
            bank.setNoteDivert(0);
            freeze();
            break;
        case Case::Panic:
        {
            step(0, false);
            freeze();
            bank.forgetHeld(kFrozen); // (MidiStage: a panic on the frozen track's channel)
            NoteEvent off {};
            off.kind = NoteKind::AllOff;
            off.track = static_cast<std::uint8_t>(kLive);
            off.source = NoteSource::Midi;
            bank.push(off);
            break;
        }
        case Case::Kept:
            step(0, false);
            freeze();
            bank.freezeState(0, kFrozen, true, false, kKeptState); // the scene installed again with it
            thawKey = kKeptState;
            break;
        case Case::Loading:
            step(0, false);
            freeze();
            break;
        case Case::Pasted:
        case Case::PastedLoading:
            step(0, false);
            freeze();
            thawKey = kOther;
            break;
    }
    frozen.started.clear();
    // UNFREEZE, in the engine's order: the scene image, the MIDI FX routing, the chase.
    bank.setType(kFrozen, TrackType::Plugin);
    bank.freezeState(0, kFrozen, false, true, thawKey);
    if (*c == Case::Loading || *c == Case::PastedLoading)
    {
        // The track's plug-in loads in the background (PluginHost): a block's chase waits for it, and a step starts.
        bank.setInstrument(kFrozen, nullptr, false);
        bank.chaseThaws(true);
        step(2, false);
        bank.setInstrument(kFrozen, &frozen, false);
    }
    bank.setNoteDivert(thawDivert);
    bank.chaseThaws(true);
    if (*c == Case::Pasted || *c == Case::PastedLoading)
    {
        CHECK_FALSE(live.held().empty()); // there were notes to play on
        CHECK(frozen.started.empty());
        if (*c == Case::Pasted)
            CHECK(bank.heldNotes(kFrozen) == 0); // and none is kept for a later UNFREEZE
        return;
    }
    if (*c == Case::Chain)
    {
        CHECK(frozen.started.empty());
        return;
    }
    CHECK(frozen.started == live.held());
    switch (*c)
    {
        case Case::Held:
        case Case::Kept: CHECK(live.held() == std::vector<int> {0}); break;
        case Case::Loading: CHECK(live.held() == std::vector<int> {0, 2}); break;
        case Case::Newest:
            REQUIRE(live.held().size() == static_cast<std::size_t>(engine::sources::SourceBank::kPluginNotesPerTrack));
            CHECK(live.held().front() == -12);
            CHECK(live.held().back() == 19);
            break;
        case Case::Dry: CHECK(live.held() == std::vector<int> {5}); break;
        default: CHECK(live.held().empty()); break;
    }
}

namespace
{
// The keys 60, 64 and 67 for every trigger, with a length of their own for the first and the last.
struct ShortNotes final : engine::notes::PluginPlaySource
{
    engine::notes::PluginPlay pluginPlay(const engine::notes::NoteEvent& on) const noexcept override
    {
        engine::notes::PluginPlay play;
        play.velocity = on.velocity;
        play.keys = {60 + on.semitones, 64 + on.semitones, 67 + on.semitones, -1, -1, -1, -1, -1};
        play.own.any = true;
        play.own.lengths = {100, 0, 700};
        play.own.velocities = {20, 0, 0};
        return play;
    }
};
// Everything a plug-in is sent, in the order it is sent.
class Sent final : public engine::sources::InstrumentSource
{
public:
    void push(const engine::notes::NoteEvent& e) noexcept override { events.push_back(e); }
    void allNotesOff(int) noexcept override { ++allOffs; }
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    std::vector<engine::notes::NoteEvent> events;
    int allOffs = 0;
};
} // namespace

TEST_CASE("instrument: a chord note with a length of its own ends before its trigger, once",
          "[engine][plugin][chord-notes]")
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using engine::notes::TrackType;
    constexpr int kTrack = 3, kOther = 9;
    ShortNotes chord;
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, engine::kBlockFrames);
    bank.setPluginPlay(&chord);
    engine::BlockContext ctx;
    bank.setContext(&ctx);
    Sent plugin, other;
    bank.setType(kTrack, TrackType::Plugin);
    bank.setInstrument(kTrack, &plugin, false);
    const auto note = [&](NoteKind kind, std::int32_t id, int frame, int semitones = 0, std::int32_t gate = 1000) {
        NoteEvent e {};
        e.kind = kind;
        e.track = kTrack;
        e.noteId = id;
        e.velocity = kind == NoteKind::On ? 90 : 0;
        e.semitones = static_cast<std::int8_t>(semitones);
        e.frame = static_cast<std::uint8_t>(frame);
        e.source = engine::notes::NoteSource::Sequencer;
        e.gateFrames = kind == NoteKind::On ? gate : 0;
        return e;
    };
    // The next block's start: its short notes end first, as Engine::stepProducers runs them.
    const auto block = [&] {
        ++ctx.blockIndex;
        plugin.events.clear();
        bank.endOwnNotes();
    };
    const auto keys = [](const std::vector<NoteEvent>& events, NoteKind kind) {
        std::vector<int> k;
        for (const auto& e : events)
            if (e.kind == kind)
                k.push_back(60 + e.semitones);
        return k;
    };
    ctx.blockIndex = 50; // (a clock that has run)
    bank.push(note(NoteKind::On, 1, 10));
    REQUIRE(plugin.events.size() == 3);
    CHECK(plugin.events[0].velocity == 20);
    CHECK(plugin.events[1].velocity == 90);
    const auto first = plugin.events[0].noteId, last = plugin.events[2].noteId;
    CHECK(bank.pluginNotesHeld() == 3);
    block(); // frames 64–127 after the chord's block
    SECTION("on its frame, the trigger's Off ends the rest")
    {
        REQUIRE(plugin.events.size() == 1);
        CHECK(plugin.events[0].kind == NoteKind::Off);
        CHECK(plugin.events[0].noteId == first);
        CHECK(plugin.events[0].source == engine::notes::NoteSource::Sequencer); // the step's note, so its Off too
        CHECK(plugin.events[0].semitones == 0);
        CHECK(plugin.events[0].frame == 10 + 100 - 64);
        CHECK(plugin.events[0].track == kTrack);
        for (int b = 2; b <= 10; ++b)
        {
            block();
            CHECK(plugin.events.empty());
        }
        block();
        REQUIRE(plugin.events.size() == 1);
        CHECK(plugin.events[0].noteId == last);
        CHECK(plugin.events[0].semitones == 7);
        CHECK(plugin.events[0].frame == 10 + 700 - 11 * 64);
        bank.push(note(NoteKind::Off, 1, 0));
        CHECK(keys(plugin.events, NoteKind::Off) == std::vector<int> {67, 64}); // 67 by itself, then the trigger's Off
        CHECK(bank.pluginNotesHeld() == 0);
    }
    SECTION("a key played again on that frame starts after its Off")
    {
        bank.push(note(NoteKind::On, 2, 46));
        REQUIRE(plugin.events.size() == 4);
        CHECK(plugin.events[0].kind == NoteKind::Off);
        CHECK(plugin.events[0].frame == 46);
        CHECK(plugin.events[1].kind == NoteKind::On);
        CHECK(plugin.events[1].frame == 46);
        CHECK(plugin.events[1].semitones == 0);
    }
    SECTION("a trigger that ends sooner (a repeat) takes every note with it")
    {
        block();
        bank.push(note(NoteKind::On, 2, 0, 12, 50));
        bank.push(note(NoteKind::Off, 2, 50));
        CHECK_THAT(keys(plugin.events, NoteKind::Off), Catch::Matchers::UnorderedEquals(std::vector<int> {72, 76, 79}));
        block();
        block();
        CHECK(plugin.events.empty());
        CHECK(bank.pluginNotesHeld() == 2);
    }
    SECTION("nothing of it comes after a choke, ALL OFF, another plug-in, a track type or a MIDI FX chain")
    {
        const int how = GENERATE(0, 1, 2, 3, 4);
        CAPTURE(how);
        if (how == 0)
            bank.push(note(NoteKind::Choke, engine::notes::kNoNote, 0));
        else if (how == 1)
            bank.push(note(NoteKind::AllOff, engine::notes::kNoNote, 0));
        else if (how == 2)
            bank.setInstrument(kTrack, &other, false);
        else if (how == 3)
            bank.setType(kTrack, TrackType::Sample);
        else
            bank.setNoteDivert(1u << kTrack);
        if (how == 4)
        {
            CHECK_THAT(keys(plugin.events, NoteKind::Off), Catch::Matchers::UnorderedEquals(std::vector<int> {60, 64, 67}));
            for (const auto& e : plugin.events)
                CHECK(e.source == engine::notes::NoteSource::Sequencer);
        }
        CHECK(bank.pluginNotesHeld() == 0);
        for (int b = 0; b < 12; ++b)
        {
            block();
            CHECK(plugin.events.empty());
        }
        CHECK(other.events.empty());
    }
    SECTION("the track exchanged: on its plug-in, on the other lane")
    {
        bank.setType(kOther, TrackType::Plugin);
        bank.setInstrument(kOther, &other, false);
        bank.exchangeTracks(kTrack, kOther);
        for (int b = 2; b <= 11; ++b)
            block();
        REQUIRE(plugin.events.size() == 1);
        CHECK(plugin.events[0].noteId == last);
        CHECK(plugin.events[0].track == kOther);
        CHECK(other.events.empty());
    }
    SECTION("a full track ends its oldest trigger, own lengths or not")
    {
        for (int k = 0; k < 11; ++k)
        {
            auto pad = note(NoteKind::On, 10 + k, 0, k - 40);
            pad.source = engine::notes::NoteSource::Pad;
            bank.push(pad);
        }
        CHECK(bank.pluginNotesHeld() <= engine::sources::SourceBank::kPluginNotesPerTrack);
        std::vector<std::int32_t> open;
        const auto count = [&] {
            for (const auto& e : plugin.events)
                if (e.kind == NoteKind::On)
                    open.push_back(e.noteId);
                else if (e.noteId != first && e.noteId != last) // (started before)
                {
                    const auto it = std::find(open.begin(), open.end(), e.noteId);
                    if (it != open.end())
                    {
                        open.erase(it);
                        CHECK(e.source == engine::notes::NoteSource::Pad);
                    }
                    else
                    {
                        CHECK(e.semitones == 4); // the first chord's middle note
                        CHECK(e.source == engine::notes::NoteSource::Sequencer); // it ended for a pad's
                    }
                }
        };
        count();
        for (int b = 0; b < 12; ++b)
        {
            block();
            count();
        }
        CHECK(open.size() == static_cast<std::size_t>(bank.pluginNotesHeld())); // the middle notes
        for (int k = 0; k < 11; ++k)
            bank.push(note(NoteKind::Off, 10 + k, 0));
        CHECK(bank.pluginNotesHeld() == 0);
    }
}

TEST_CASE("instrument: UNFREEZE leaves out a chord's notes whose own length is over and ends the others on time",
          "[engine][plugin][pluginfreeze][chord-notes]")
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using engine::notes::TrackType;
    constexpr int kTrack = 3;
    ShortNotes chord;
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, engine::kBlockFrames);
    bank.setPluginPlay(&chord);
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.blockIndex = 20;
    bank.setContext(&ctx);
    Sent plugin;
    bank.setInstrument(kTrack, &plugin, false);
    bank.freezeState(0, kTrack, true, false, 1);
    NoteEvent on {};
    on.track = kTrack;
    on.noteId = 7;
    on.velocity = 90;
    on.frame = 10;
    on.source = engine::notes::NoteSource::Sequencer;
    on.gateFrames = 1000;
    bank.push(on);
    on.noteId = 8; // a second chord two blocks later, all of it still to be heard
    on.semitones = 12;
    ctx.blockIndex = 22;
    bank.push(on);
    CHECK(plugin.events.empty());
    ctx.blockIndex = 23; // 182 frames into the first chord, 54 into the second
    bank.setType(kTrack, TrackType::Plugin);
    bank.freezeState(0, kTrack, false, true, 1);
    bank.chaseThaws(true);
    std::vector<int> keys;
    for (const auto& e : plugin.events)
        keys.push_back(60 + e.semitones);
    CHECK(keys == std::vector<int> {64, 67, 72, 76, 79}); // not the first chord's lowest
    std::vector<int> ended;
    std::vector<std::int64_t> at; // frames from the first chord
    for (int b = 0; b < 16; ++b)
    {
        plugin.events.clear();
        bank.endOwnNotes();
        for (const auto& e : plugin.events)
        {
            ended.push_back(60 + e.semitones);
            at.push_back(static_cast<std::int64_t>(ctx.blockIndex - 20) * 64 + e.frame - 10);
        }
        ++ctx.blockIndex;
    }
    CHECK(ended == std::vector<int> {72, 67, 79});
    CHECK(at == std::vector<std::int64_t> {228, 700, 828});
    CHECK(bank.pluginNotesHeld() == 2);
}

TEST_CASE("instrument: a note still held at STOP does not come back with a later UNFREEZE",
          "[engine][plugin][pluginfreeze][idle]")
{
    using engine::notes::NoteKind;
    using engine::notes::TrackType;
    constexpr int kTrack = 3;
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, engine::kBlockFrames);
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.blockIndex = 20;
    bank.setContext(&ctx);
    Sent plugin;
    bank.setInstrument(kTrack, &plugin, false);
    const auto freeze = [&](bool frozen) {
        bank.setType(kTrack, frozen ? TrackType::Sample : TrackType::Plugin);
        bank.freezeState(0, kTrack, frozen, ! frozen, 1);
        bank.chaseThaws(true);
    };
    freeze(false);
    for (int b = 0; b < 3; ++b)
        bank.chaseThaws(true); // blocks in which no track holds anything
    engine::notes::NoteEvent on {};
    on.track = kTrack;
    on.noteId = 7;
    on.velocity = 90;
    on.source = engine::notes::NoteSource::Sequencer;
    bank.push(on);
    const auto starts = [&]
    {
        return std::count_if(plugin.events.begin(), plugin.events.end(),
                             [](const auto& e) { return e.kind == NoteKind::On; });
    };
    REQUIRE(starts() == 1);
    bank.chaseThaws(true);
    bank.chaseThaws(false); // STOP, and no Off came
    freeze(true);
    freeze(false);
    CHECK(starts() == 1);
}

TEST_CASE("instrument: a chord note's own length counts from its trigger through a second UNFREEZE",
          "[engine][plugin][pluginfreeze][chord-notes]")
{
    using engine::notes::TrackType;
    constexpr int kTrack = 3;
    ShortNotes chord; // 60 for 100 frames, 64 as long as the trigger, 67 for 700 frames
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, engine::kBlockFrames);
    bank.setPluginPlay(&chord);
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.blockIndex = 20;
    bank.setContext(&ctx);
    Sent plugin;
    bank.setInstrument(kTrack, &plugin, false);
    const auto freeze = [&](bool frozen) {
        bank.setType(kTrack, frozen ? TrackType::Sample : TrackType::Plugin);
        bank.freezeState(0, kTrack, frozen, ! frozen, 1);
        bank.chaseThaws(true);
    };
    freeze(true);
    engine::notes::NoteEvent on {};
    on.track = kTrack;
    on.noteId = 7;
    on.velocity = 90;
    on.frame = 10;
    on.source = engine::notes::NoteSource::Sequencer;
    on.gateFrames = 1000;
    bank.push(on);
    std::vector<std::pair<int, std::int64_t>> started, ended; // the key, its frame from the trigger
    for (; ctx.blockIndex < 36; ++ctx.blockIndex)
    {
        if (ctx.blockIndex == 23 || ctx.blockIndex == 28)
            freeze(false);
        else if (ctx.blockIndex == 26)
            freeze(true);
        bank.endOwnNotes();
        for (const auto& e : plugin.events)
            if (e.kind == engine::notes::NoteKind::On || e.kind == engine::notes::NoteKind::Off)
                (e.kind == engine::notes::NoteKind::On ? started : ended)
                    .push_back({60 + e.semitones, static_cast<std::int64_t>(ctx.blockIndex - 20) * 64 + e.frame - 10});
        plugin.events.clear();
    }
    CHECK(started == std::vector<std::pair<int, std::int64_t>> {{64, 182}, {67, 182}, {64, 502}, {67, 502}});
    REQUIRE_FALSE(ended.empty());
    CHECK(ended.back().first == 67);
    CHECK(ended.back().second == 700);
}

namespace
{
// A plug-in that tells its calls apart (UNFREEZE's handover): each render's context and the notes it got before it,
// and 1.0 out while a note it got is held.
class Calls final : public engine::sources::InstrumentSource
{
public:
    struct Call
    {
        int frames = 0, offset = 0;
        bool playing = false, started = false;
        double ppq = 0.0;
        std::vector<engine::notes::NoteEvent> notes;
        base::TrackInputs tracks;
    };
    void push(const engine::notes::NoteEvent& e) noexcept override { pending_.push_back(e); }
    void allNotesOff(int) noexcept override { held_ = 0; }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        return renderWithInput(ctx, {}, l, r);
    }
    bool renderWithInput(const engine::BlockContext& ctx, engine::sources::LineInput input, float* l,
                         float* r) noexcept override
    {
        using engine::notes::NoteKind;
        calls.push_back(
            {ctx.frames, ctx.offset, ctx.playing, ctx.startedThisBlock, ctx.ppqStart, pending_, input.tracks});
        for (const auto& e : pending_)
            held_ += e.kind == NoteKind::On ? 1 : (e.kind == NoteKind::Off ? -1 : 0);
        pending_.clear();
        if (held_ <= 0)
            return false;
        std::fill_n(l, ctx.frames, 1.0f);
        std::fill_n(r, ctx.frames, 1.0f);
        return true;
    }
    bool sounding() const noexcept override { return held_ > 0; }
    std::vector<Call> calls;

private:
    std::vector<engine::notes::NoteEvent> pending_;
    int held_ = 0;
};
} // namespace

TEST_CASE("instrument: UNFREEZE while playing, the print plays to the pattern's top and the plug-in starts there",
          "[engine][plugin][pluginfreeze]")
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using engine::notes::NoteSource;
    using engine::notes::TrackType;
    constexpr int kTrack = 5, kOtherTrack = 2;
    constexpr double kRate = 48000.0;
    constexpr double kBlockPpq = engine::kBlockFrames * 120.0 / (60.0 * kRate);
    constexpr std::uint64_t kSynth = 1, kOther = 2;
    enum class Case
    {
        Top,
        Stop,
        Locate,
        Frozen,
        Another,
        NotThaw,
        Gate,
        Chain,
        Saved,
        Exchanged,
        Pad,
        Mounting,
        Switch,
        Continue,
        ChokeOnTop,
        TopGate,
        Tempo,
        TempoEnded,
        TempoAtTop,
        TempoAtLocate
    };
    std::optional<Case> c;
    SECTION("at the top: the print to its frame, the plug-in from it, its transport starting there") { c = Case::Top; }
    SECTION("STOP: the print fades, the plug-in is the track's at once") { c = Case::Stop; }
    SECTION("a locate: the plug-in from the block's start") { c = Case::Locate; }
    SECTION("frozen again: the print fades, the plug-in goes") { c = Case::Frozen; }
    SECTION("onto another plug-in (pasted): no carry") { c = Case::Another; }
    SECTION("a type change alone (no scene image with it): no carry") { c = Case::NotThaw; }
    SECTION("the track's steps (STOP STEPS) and a choke gate the print as a frozen track's") { c = Case::Gate; }
    SECTION("through MIDI FX: a chain's note kept from the plug-in is not ended on it") { c = Case::Chain; }
    SECTION("a SAVE or a preset (the plug-in's key changes) keeps it; another instance ends it") { c = Case::Saved; }
    SECTION("exchanged with another track: the carry goes with it") { c = Case::Exchanged; }
    SECTION("a pad's one-shot of the print playing (no print loop): carried all the same") { c = Case::Pad; }
    SECTION("another plug-in's key before it is there (a paste as it loads): no carry") { c = Case::Mounting; }
    SECTION("a RESTART switch before the plug-in is there: the print ends") { c = Case::Switch; }
    SECTION("a CONTINUE switch: the print ends, the plug-in on the next pass's start") { c = Case::Continue; }
    SECTION("a choke on the top's frame: the held notes do not start there") { c = Case::ChokeOnTop; }
    SECTION("the top's own step is the plug-in's: a choked print stays silent as it fades") { c = Case::TopGate; }
    SECTION("a tempo change before the top: the print goes on stretched from where it is") { c = Case::Tempo; }
    SECTION("a tempo change after the print has ended: nothing starts before the top") { c = Case::TempoEnded; }
    SECTION("a tempo change in the top's block: the print plays to the top, nothing starts") { c = Case::TempoAtTop; }
    SECTION("a tempo change in a locate's block: nothing of the print starts") { c = Case::TempoAtLocate; }
    REQUIRE(c.has_value()); // a section name that matches nothing runs none
    // The print: 0.25 for 1044 frames; the track's own sample (both declared before the bank: freed after it).
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> print(dsp::allocateSampleBuffer(4096, 1, kRate));
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> own(dsp::allocateSampleBuffer(512, 1, kRate));
    REQUIRE(print);
    REQUIRE(own);
    std::fill_n(dsp::writableChannel(print.get(), 0), 4096, 0.25f);
    auto banked = std::make_unique<engine::sources::SourceBank>();
    auto& bank = *banked;
    bank.prepare(kRate, engine::kBlockFrames);
    engine::BlockContext ctx;
    ctx.sampleRate = kRate;
    ctx.playing = true;
    ctx.ppqEnd = kBlockPpq;
    bank.setContext(&ctx);
    const auto feed = std::make_unique<base::TrackFeed>();
    bank.setTrackFeed(feed.get());
    int track = kTrack; // (Exchanged moves it)
    const auto sample = [&]() -> engine::sources::SampleInstrument& { return bank.sample(track); };
    sample().setSample(print.get());
    engine::voice::PlaybackParams printed;
    printed.printed = true;
    sample().setPlayback(printed);
    bank.freezeState(0, kTrack, true, false, kSynth); // (the scene image: a frozen PLUGIN track)
    constexpr int kLength = 1044;
    sample().startPrint(0, kLength, 0, 0, false, 120.0f, 120.0, false);
    std::array<float, engine::kBlockFrames> l {}, r {};
    std::int32_t id = 100;
    // A note of the track's: the id given (a Choke's 0: all of it), else an On's a new one, the others the last.
    const auto note = [&](int frame, NoteKind kind, NoteSource source = NoteSource::Sequencer, std::int32_t of = -1)
    {
        NoteEvent e {};
        e.kind = kind;
        e.track = static_cast<std::uint8_t>(track);
        e.frame = static_cast<std::uint8_t>(frame);
        e.noteId = of >= 0 ? of : (kind == NoteKind::On ? ++id : id);
        e.velocity = kind == NoteKind::On ? 90 : 0;
        e.source = source;
        return e;
    };
    const auto step = [&](int frame, NoteKind kind = NoteKind::On, NoteSource source = NoteSource::Sequencer,
                          std::int32_t of = -1) { bank.push(note(frame, kind, source, of)); };
    // One block, as the engine runs it: the tempo, the chase, the top (frame −1: none; a pass's, else a switch
    // landing, midPass: CONTINUE's), the notes, `before` the render, the render.
    int block = 0;
    const auto run = [&](int top = -1, const std::function<void()>& notes = {}, bool wrap = true, bool midPass = false,
                         const std::function<void()>& before = {})
    {
        if (ctx.playing)
            sample().chaseCarryTempo(ctx.bpm);
        bank.chaseThaws(ctx.playing);
        bank.handOver(top, (block * engine::kBlockFrames + top) * kBlockPpq / engine::kBlockFrames, wrap, midPass, ctx);
        if (notes)
            notes();
        bank.finishHandovers();
        if (before)
            before();
        l.fill(0.0f); // (render leaves a silent block's buffers as they are)
        r.fill(0.0f);
        sample().voice().setTempo(ctx.bpm, sample().playbackTempo(120.0f)); // (as the engine does each block)
        bank.render(track, nullptr, 0, l.data(), r.data());
        ++block;
        ctx.blockIndex = static_cast<std::uint64_t>(block);
        ctx.ppqStart = block * kBlockPpq;
        ctx.ppqEnd = ctx.ppqStart + kBlockPpq;
        ctx.startedThisBlock = ctx.stoppedThisBlock = ctx.locatedThisBlock = false;
    };
    for (int b = 0; b < 4; ++b)
        run();
    REQUIRE(l[10] == Catch::Approx(0.25f));
    if (*c == Case::Pad)
        run(-1, [&] { bank.push(note(0, NoteKind::On, NoteSource::Pad)); }); // (it leaves the print)
    // UNFREEZE, in the engine's order: the scene image's track type, its playback and sample, the freeze state; then
    // the plug-in, once loaded.
    Calls calls;
    engine::voice::PlaybackParams live;
    live.pitchCents = 300.0f;
    bank.setType(kTrack, TrackType::Plugin);
    if (*c != Case::NotThaw)
    {
        sample().setPlayback(live);
        sample().setSample(own.get());
        bank.freezeState(0, kTrack, false, true, *c == Case::Another ? kOther : kSynth);
    }
    if (*c == Case::Another || *c == Case::NotThaw)
    {
        run();
        CHECK_FALSE(bank.carrying(track));
        CHECK_FALSE(sample().carrying());
        run();
        run();
        CHECK(l[10] == 0.0f); // the print stopped at once (2 ms)
        return;
    }
    REQUIRE(bank.carrying(track));
    CHECK(sample().storedPitchCents() == 0.0f); // the print's playback still
    CHECK(own->refs.load() == 1u);              // the track's own sample waits with it
    // The print plays on; a step goes to it (held for the plug-in, not played by it).
    run(-1, [&] { step(5); });
    if (*c != Case::Pad)
        CHECK(l[10] == Catch::Approx(0.25f));
    CHECK(bank.heldNotes(track) == 1);
    switch (*c)
    {
        case Case::Stop:
        {
            bank.setInstrument(track, &calls, false);
            ctx.playing = false;
            ctx.stoppedThisBlock = true;
            ctx.ppqEnd = ctx.ppqStart;
            run();
            CHECK_FALSE(bank.carrying(track));
            CHECK(bank.heldNotes(track) == 0);
            REQUIRE(calls.calls.size() == 1);
            CHECK_FALSE(calls.calls[0].playing);
            CHECK(calls.calls[0].frames == engine::kBlockFrames);
            CHECK(calls.calls[0].notes.empty());        // nothing chased onto a stopped transport
            CHECK(sample().storedPitchCents() == 0.0f); // its own playback waits for the print's fade
            run();
            run();
            CHECK(l[10] == 0.0f);
            CHECK(sample().storedPitchCents() == 300.0f);
            return;
        }
        case Case::Locate:
        {
            bank.setInstrument(track, &calls, false);
            ctx.locatedThisBlock = true;
            run();
            CHECK_FALSE(bank.carrying(track));
            REQUIRE(calls.calls.size() == 1);
            CHECK(calls.calls[0].playing);
            CHECK(calls.calls[0].started);
            CHECK(calls.calls[0].frames == engine::kBlockFrames);
            CHECK(calls.calls[0].offset == 0);
            REQUIRE(calls.calls[0].notes.size() == 1); // the held step, from the block's start
            CHECK(calls.calls[0].notes[0].frame == 0);
            return;
        }
        case Case::Frozen:
        {
            bank.setInstrument(track, &calls, false);
            bank.setType(track, TrackType::Sample);
            bank.freezeState(0, track, true, false, kSynth);
            CHECK_FALSE(bank.carrying(track));
            CHECK_FALSE(sample().carrying());
            CHECK(sample().storedPitchCents() == 0.0f); // what waited, once the print is silent
            run();
            run();
            run();
            CHECK(sample().storedPitchCents() == 300.0f); // (the scene image brings the new print's after it)
            return;
        }
        case Case::Gate:
        {
            // A choke fades it out over the choke fade (2 ms) and keeps it silent; a step opens it at once.
            run(-1, [&] { bank.push(note(0, NoteKind::Choke, NoteSource::Pad, engine::notes::kNoNote)); });
            run();
            run();
            CHECK(l[10] == 0.0f);
            CHECK(bank.carrying(track));
            run(-1, [&] { step(0); });
            CHECK(l[10] == Catch::Approx(0.25f));
            // A step a STOP STEPS mute holds back (the router sends its locks alone) mutes it as the track's own does.
            run(-1,
                [&]
                {
                    auto muted = note(0, NoteKind::LockOnly);
                    muted.stepSuppressed = true;
                    bank.push(muted);
                });
            run();
            run();
            CHECK(l[10] == 0.0f);
            CHECK(bank.carrying(track));
            // In the top's block a step before the top still opens it: the print plays from it to the top.
            bank.setInstrument(track, &calls, false);
            run(60, [&] { step(5); });
            CHECK_FALSE(bank.carrying(track));
            CHECK(l[4] == 0.0f);
            CHECK(l[30] == Catch::Approx(0.25f));
            return;
        }
        case Case::Chain:
        {
            bank.setNoteDivert(static_cast<std::uint16_t>(1u << track));
            bank.setInstrument(track, &calls, false);
            run(-1, [&] { bank.pushGenerated(note(3, NoteKind::On, NoteSource::Sequencer, 500)); });
            run(40, [&] { bank.pushGenerated(note(45, NoteKind::On, NoteSource::Sequencer, 501)); });
            run(-1,
                [&]
                {
                    bank.pushGenerated(note(2, NoteKind::Off, NoteSource::Pad, 500)); // its length's end
                    bank.pushGenerated(note(3, NoteKind::Off, NoteSource::Pad, 501));
                });
            std::vector<std::pair<int, std::int32_t>> got; // kind, id
            for (const auto& call : calls.calls)
                for (const auto& e : call.notes)
                    got.emplace_back(static_cast<int>(e.kind), e.noteId);
            const std::vector<std::pair<int, std::int32_t>> expected {{static_cast<int>(NoteKind::On), 501},
                                                                      {static_cast<int>(NoteKind::Off), 501}};
            CHECK(got == expected);
            return;
        }
        case Case::Saved:
        {
            bank.setInstrument(track, &calls, false);            // loaded: the one UNFREEZE brought back
            bank.freezeState(0, track, false, true, kSynth + 7); // the plug-in's state, recorded in its key
            CHECK(bank.carrying(track));
            CHECK(bank.heldNotes(track) == 1);
            Calls other;
            bank.setInstrument(track, &other, false); // another instance (a paste of another plug-in)
            CHECK_FALSE(bank.carrying(track));
            CHECK_FALSE(sample().carrying());
            CHECK(bank.heldNotes(track) == 0);
            run();
            run();
            run();
            CHECK(l[10] == 0.0f);
            REQUIRE_FALSE(other.calls.empty());
            CHECK(other.calls.back().playing);
            for (const auto& call : other.calls)
                CHECK(call.notes.empty()); // none of the notes held for the other one
            return;
        }
        case Case::Exchanged:
        {
            bank.setInstrument(track, &calls, false);
            bank.exchangeTracks(kTrack, kOtherTrack);
            track = kOtherTrack;
            CHECK_FALSE(bank.carrying(kTrack));
            REQUIRE(bank.carrying(track));
            CHECK(sample().carrying());
            CHECK(own->refs.load() == 1u);
            CHECK(bank.heldNotes(track) == 1);
            run(40, [&] { step(45); });
            CHECK_FALSE(bank.carrying(track));
            REQUIRE(calls.calls.size() == 2);
            CHECK(calls.calls[1].offset == 40);
            CHECK(calls.calls[1].notes.size() == 2); // the held step, the top's
            CHECK(l[39] == Catch::Approx(0.25f));
            return;
        }
        case Case::Pad:
        {
            bank.setInstrument(track, &calls, false);
            run(40);
            CHECK_FALSE(bank.carrying(track));
            REQUIRE(calls.calls.size() == 2);
            CHECK(calls.calls[1].offset == 40);
            CHECK(calls.calls[1].started);
            return;
        }
        case Case::Mounting:
        {
            bank.freezeState(0, track, false, true, kOther); // another plug-in pasted before this one was there
            CHECK_FALSE(bank.carrying(track));
            CHECK(bank.heldNotes(track) == 0);
            bank.setInstrument(track, &calls, false); // the other one's instance
            run(40);
            run();
            run();
            CHECK(l[10] == 0.0f); // the print ended
            REQUIRE_FALSE(calls.calls.empty());
            for (const auto& call : calls.calls)
            {
                CHECK(call.playing);
                CHECK(call.notes.empty()); // none of the notes held for the first
            }
            return;
        }
        case Case::Switch:
        case Case::Continue:
        {
            // CONTINUE: with the plug-in there; RESTART: before it is.
            if (*c == Case::Continue)
                bank.setInstrument(track, &calls, false);
            run(30, {}, false, *c == Case::Continue);
            CHECK(bank.carrying(track));
            CHECK_FALSE(sample().carrying());
            CHECK(l[29] == Catch::Approx(0.25f));
            CHECK(l[63] < 0.25f); // its fade
            run();
            run();
            CHECK(l[10] == 0.0f);
            run(20); // a pass's top: no print starts again (it was the old pattern's)
            CHECK(l[19] == 0.0f);
            if (*c == Case::Switch)
                CHECK(l[30] == 0.0f);
            CHECK(bank.carrying(track) == (*c == Case::Switch)); // the plug-in takes over there once it is there
            if (*c == Case::Switch)
            {
                bank.setInstrument(track, &calls, false);
                run(20);
                CHECK_FALSE(bank.carrying(track));
            }
            REQUIRE(calls.calls.size() >= 2);
            const auto& from = calls.calls.back();
            CHECK(from.offset == 20);
            CHECK(from.started);
            REQUIRE(from.notes.size() == 1); // the held step, on the pass's top
            CHECK(from.notes[0].frame == 0);
            for (std::size_t i = 0; i + 2 < calls.calls.size(); ++i)
                CHECK_FALSE(calls.calls[i].playing); // stopped up to it (CONTINUE's landing included)
            return;
        }
        case Case::ChokeOnTop:
        {
            bank.setInstrument(track, &calls, false);
            run(40,
                [&]
                {
                    step(10);
                    bank.push(note(40, NoteKind::Choke, NoteSource::Pad, engine::notes::kNoNote));
                });
            CHECK_FALSE(bank.carrying(track));
            REQUIRE(calls.calls.size() == 2);
            const auto& from = calls.calls[1];
            CHECK(std::none_of(from.notes.begin(), from.notes.end(),
                               [](const NoteEvent& e) { return e.kind == NoteKind::On; }));
            CHECK(std::any_of(from.notes.begin(), from.notes.end(),
                              [](const NoteEvent& e) { return e.kind == NoteKind::Choke; }));
            return;
        }
        case Case::Tempo:
        {
            // (No stretcher here: MASTER TEMPO plays as RESAMPLE, so the head moves 90/120 a frame either way.)
            const auto at = sample().voice().position();
            REQUIRE(at > 0);
            ctx.bpm = 90.0;
            REQUIRE(sample().needsPrintStretch(ctx.bpm));
            run();
            CHECK_FALSE(sample().needsPrintStretch(ctx.bpm)); // started again stretched
            CHECK(bank.carrying(track));
            CHECK(std::llabs(sample().voice().position() - (at + 48)) <= 1); // from its place
            CHECK(l[63] == Catch::Approx(0.25f));
            ctx.bpm = 120.0;
            return;
        }
        case Case::TempoEnded:
        {
            for (int b = 0; b < 14; ++b) // past its 1044 frames: a raw read ends there
                run();
            CHECK(l[63] == 0.0f);
            ctx.bpm = 90.0;
            run();
            CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
            CHECK(bank.carrying(track));
            ctx.bpm = 120.0;
            return;
        }
        case Case::TempoAtTop:
        case Case::TempoAtLocate:
        {
            bank.setInstrument(track, &calls, false);
            ctx.bpm = 90.0;
            ctx.locatedThisBlock = *c == Case::TempoAtLocate;
            run(*c == Case::TempoAtTop ? 30 : -1, {}, true, false,
                [&] { CHECK(sample().masterTempoStarts() == 0); }); // the print ends: no start after it
            CHECK_FALSE(bank.carrying(track));
            if (*c == Case::TempoAtTop)
                CHECK(l[10] == Catch::Approx(0.25f)); // what played goes on to the top
            ctx.bpm = 120.0;
            return;
        }
        case Case::TopGate:
        {
            run(-1, [&] { bank.push(note(0, NoteKind::Choke, NoteSource::Pad, engine::notes::kNoNote)); });
            run();
            run();
            CHECK(l[10] == 0.0f);
            bank.setInstrument(track, &calls, false);
            run(30, [&] { step(30); });
            CHECK_FALSE(bank.carrying(track));
            CHECK(std::all_of(l.begin(), l.begin() + 30, [](float v) { return v == 0.0f; }));
            CHECK(std::all_of(l.begin() + 30, l.end(), [](float v) { return v == 1.0f; })); // the plug-in's note alone
            return;
        }
        default: break;
    }
    // A top before the plug-in is there: the print goes round again from it (it would end at its length).
    while (block < 16)
        run();
    run(20);
    CHECK(bank.carrying(track));
    for (int b = 0; b < 10; ++b)
        run();
    CHECK(l[10] == Catch::Approx(0.25f));
    // The plug-in comes; it plays as if stopped until the top: live notes yes, steps no.
    bank.setInstrument(track, &calls, false);
    run(-1, [&] { step(3, NoteKind::On, NoteSource::Pad); });
    REQUIRE(calls.calls.size() == 1);
    CHECK_FALSE(calls.calls[0].playing);
    CHECK(calls.calls[0].tracks.feed == feed.get()); // it asks for the tracks it listens to, unheard so far
    CHECK(calls.calls[0].tracks.own == track + 1);
    CHECK_FALSE(calls.calls[0].tracks.heard);
    REQUIRE(calls.calls[0].notes.size() == 1);
    CHECK(calls.calls[0].notes[0].source == NoteSource::Pad);
    run(-1, [&] { step(4, NoteKind::Off, NoteSource::Pad); });
    calls.calls.clear();
    // The top at frame 40: a step at 10 (the print's, held across it) whose Off is on the top, after a step there (the
    // plug-in's), and a step at 45.
    std::int32_t endsOnTop = 0, onTop = 0;
    run(40,
        [&]
        {
            step(10);
            endsOnTop = id;
            step(40);
            onTop = id;
            step(40, NoteKind::Off, NoteSource::Sequencer, endsOnTop);
            step(45);
        });
    CHECK_FALSE(bank.carrying(track));
    REQUIRE(calls.calls.size() == 2);
    const auto& before = calls.calls[0];
    const auto& from = calls.calls[1];
    CHECK(before.tracks.feed == feed.get()); // the tracks it listens to are heard from the top on, as it is
    CHECK_FALSE(before.tracks.heard);
    CHECK(from.tracks.feed == feed.get());
    CHECK(from.tracks.own == track + 1);
    CHECK(from.tracks.heard);
    CHECK(before.frames == 40);
    CHECK(before.offset == 0);
    CHECK_FALSE(before.playing);
    CHECK(before.notes.empty());
    CHECK(from.frames == engine::kBlockFrames - 40);
    CHECK(from.offset == 40);
    CHECK(from.playing);
    CHECK(from.started);
    CHECK(from.ppq == Catch::Approx((block - 1) * kBlockPpq + 40 * kBlockPpq / engine::kBlockFrames));
    // The held step from before UNFREEZE first, at the top's frame; the top's own; the one at 45. The step ending on
    // the top is not started there.
    REQUIRE(from.notes.size() == 3);
    CHECK(from.notes[0].noteId == 101);
    CHECK(from.notes[0].frame == 0);
    CHECK(from.notes[1].noteId == onTop);
    CHECK(from.notes[1].frame == 0);
    CHECK(from.notes[2].noteId == id);
    CHECK(from.notes[2].frame == 5);
    CHECK(l[39] == Catch::Approx(0.25f)); // the print to the top
    CHECK(l[63] > 1.0f);                  // the plug-in from it, over the print's 2 ms fade
    CHECK(l[63] < 1.25f);
    CHECK(sample().storedPitchCents() == 0.0f); // its own playback waits for the print to end
    for (int b = 0; b < 3; ++b)
        run();
    CHECK(l[10] == 1.0f);
    CHECK(sample().storedPitchCents() == 300.0f);
    CHECK(calls.calls.back().frames == engine::kBlockFrames);
    CHECK(calls.calls.back().playing);
    CHECK_FALSE(calls.calls.back().started);
    CHECK(calls.calls.back().tracks.heard);
    // Each buffer's references go with the bank.
    CHECK(own->refs.load() >= 1u);
    banked.reset();
    CHECK(own->refs.load() == 0u);
    CHECK(print->refs.load() == 0u);
}

TEST_CASE("NOTE preview delivers eight separately owned keys to a plug-in and ends them on release", "[chord-mode]")
{
    struct Probe final : engine::sources::InstrumentSource
    {
        std::array<int, base::kMidiNotesPerStep> keys{}, ids{}, frames{};
        int ons = 0, offs = 0, block = 0;
        void push(const engine::notes::NoteEvent& e) noexcept override
        {
            if (e.kind == engine::notes::NoteKind::On && ons < static_cast<int>(keys.size()))
            {
                ids[ons] = e.noteId;
                keys[ons] = e.semitones + 60;
                frames[ons++] = block * engine::kBlockFrames + e.frame;
            }
            if (e.kind == engine::notes::NoteKind::Off)
                for (int i = 0; i < ons; ++i)
                    if (ids[i] == e.noteId && ids[i])
                    {
                        ++offs;
                        ids[i] = 0;
                    }
        }
        void allNotesOff(int) noexcept override {}
        bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
        bool sounding() const noexcept override { return ons > offs; }
    };
    for (const int ticks : {0, 1, -1, 40, -40})
    {
        CAPTURE(ticks);
        Rig rig;
        rig.plugin(3);
        auto probe = std::make_unique<Probe>();
        auto* events = probe.get();
        REQUIRE(rig.bridge->install(InstallKind::Instrument, 0, 3, std::move(probe)));
        rig.block();
        engine::notes::Preview p;
        p.track = 3;
        p.pitches = {48,52,55,59,62,65,67,71};
        p.count = base::kMidiNotesPerStep;
        p.strum = static_cast<std::int8_t>(ticks);
        REQUIRE(rig.bridge->post(p));
        const int last = static_cast<int>(std::lround(rig.e->sampleRate() * std::abs(ticks) * 0.005));
        for (int b = 0; b <= last / engine::kBlockFrames; ++b)
        {
            events->block = b;
            rig.block();
        }
        REQUIRE(events->ons == base::kMidiNotesPerStep);
        CHECK(events->frames.front() == 0);
        CHECK(events->frames.back() == last);
        for (std::size_t i = 0; i < p.pitches.size(); ++i)
        {
            CHECK(events->keys[i] == p.pitches[ticks < 0 ? p.pitches.size() - 1 - i : i]);
            CHECK(std::count(events->ids.begin(), events->ids.end(), events->ids[i]) == 1);
        }
        REQUIRE(rig.bridge->post(engine::notes::Preview{}));
        rig.block();
        CHECK(events->offs == base::kMidiNotesPerStep);
    }
}

TEST_CASE("Choke, early release and scene change cancel pending strum attacks", "[chord-mode]")
{
    using namespace engine::notes;
    for (int action : {0, 1, 2})
    {
        Rig rig;
        rig.plugin(0);
        auto* inst = new MockInstrument(0.1f);
        REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, inst, &destroyMock));
        rig.block();
        Preview p;
        p.pitches = {60,64,67};
        p.count = 3;
        p.strum = 40;
        REQUIRE(rig.bridge->post(p));
        rig.block();
        REQUIRE(inst->ons == 1);
        if (action == 0)
            REQUIRE(rig.bridge->post(Preview{}));
        else if (action == 1)
            REQUIRE(rig.e->router().push(NoteEvent{.kind = NoteKind::Choke}));
        else
            rig.e->router().setScene(1);
        for (int i = 0; i < 160; ++i)
            rig.block();
        CHECK(inst->ons == 1);
    }
}

TEST_CASE("Overlapping five millisecond sweeps leave room for all original releases", "[chord-mode]")
{
    using namespace engine::notes;
    struct Sweeps final : AttackSource
    {
        Attack attack(const NoteEvent&, int, model::TrackType, double) const noexcept override
        {
            return {{48, 52, 55, 59, 62, 65, 67, 71}, 1, 90, 0};
        }
    } sweeps;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    router->setAttacks(&sweeps, 44100.0);
    router->setTrackParam(0, 0, TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    constexpr int count = Strum::kGroups;
    for (int i = 1; i <= count; ++i)
        REQUIRE(router->push(NoteEvent{.velocity = 90, .frame = 1, .noteId = i}));
    router->process();
    // The second block has three attacks per group at frames 0, 32 and 63.
    for (int i = 1; i <= count; ++i)
        REQUIRE(router->push(NoteEvent{.kind = NoteKind::Off, .noteId = count + i}));
    router->process();
    const auto events = router->performanceEvents();
    REQUIRE(events.size() == 4 * count);
    for (int i = 0; i < count; ++i)
    {
        CHECK(events[i].kind == NoteKind::Off);
        CHECK(events[i + count].frame == 0);
        CHECK(events[i + 2 * count].frame == 32);
        CHECK(events[i + 3 * count].frame == 63);
    }
}
