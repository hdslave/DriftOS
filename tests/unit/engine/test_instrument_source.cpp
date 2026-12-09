// PLUGIN track instruments in the engine (engine/sources/InstrumentSource.h, plan §5.2 / §10.2): installed per
// (scene, track) through the bridge, taking the track's notes only while the track is PLUGIN, rendering into the
// track, the release tail after a type change, the fade of the outgoing scene's instrument at a scene switch, and the
// retirement of a replaced instrument (≥ 2 blocks, freed by collect, never on the audio thread).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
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
