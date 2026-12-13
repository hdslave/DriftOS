// The touch strip's PITCH on PLUGIN tracks (Engine::stepStripBends): the strip bends each PLUGIN target track's
// instrument with Bend events in semitones on the fixed ±2 range — BIPOLAR: −2 at the bottom, 0 in the middle, +2 at
// the top; UP: 0 at the bottom, +2 at the top — whatever PITCH RANGE the samples use. Sent on change only; release
// bends back to 0; a track exchange keeps each lane's bend with its instrument.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;

namespace
{
class BendInstrument final : public engine::sources::InstrumentSource
{
public:
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        if (e.kind == engine::notes::NoteKind::Bend)
        {
            ++bends;
            last = e.value;
        }
    }
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }

    int bends = 0;
    float last = 0.0f;
};

void destroyBend(const void* p) noexcept { delete static_cast<const BendInstrument*>(p); }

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
    void block()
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
        bridge->collect();
    }
    BendInstrument* plugin(int track, int scene = 0)
    {
        e->router().setTrackParam(scene, track, engine::notes::TrackField::Type,
                                  static_cast<float>(model::TrackType::Plugin));
        auto* inst = new BendInstrument(); // the bridge owns it from installRaw on
        REQUIRE(bridge->installRaw(InstallKind::Instrument, scene, track, inst, &destroyBend));
        return inst;
    }
    void scene(int s)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->switcher().request(s, 0);
        }
        for (int i = 0; i < 64 && e->switcher().state().scene != s; ++i)
            block();
        REQUIRE(e->switcher().state().scene == s);
        block();
    }
    void strip(int position, bool contact)
    {
        REQUIRE(bridge->control(engine::bridge::ControlId::RibbonStrip, static_cast<float>(position), contact));
    }
    void applyToAll()
    {
        REQUIRE(bridge->control(engine::bridge::ControlId::RibbonApplyTo, 2)); // every track, no pad held
    }
};
} // namespace

TEST_CASE("strip bends: PITCH bends a PLUGIN track −2 … +2 and springs back to 0", "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* inst = rig.plugin(2);
    rig.applyToAll();
    rig.strip(127, true);
    rig.block();
    REQUIRE(inst->bends == 1);
    CHECK(inst->last == 2.0f); // the top, exactly +2 semitones
    rig.block();
    CHECK(inst->bends == 1); // unchanged: nothing re-sent
    rig.strip(0, true);
    rig.block();
    REQUIRE(inst->bends == 2);
    CHECK(inst->last == -2.0f);
    rig.strip(64, true);
    rig.block();
    REQUIRE(inst->bends == 3);
    CHECK(inst->last == 0.0f); // the middle: no bend
    rig.strip(100, false);    // release: spring back
    rig.block();
    REQUIRE(inst->bends == 3); // was already straight: nothing sent
    rig.strip(127, true);
    rig.block();
    REQUIRE(inst->bends == 4);
    rig.strip(127, false);
    rig.block();
    REQUIRE(inst->bends == 5);
    CHECK(inst->last == 0.0f);
    rig.block();
    CHECK(inst->bends == 5);
}

TEST_CASE("strip bends: UP bends 0 at the bottom to +2 at the top; other modes bend nothing", "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* inst = rig.plugin(2);
    rig.applyToAll();
    REQUIRE(rig.bridge->control(engine::bridge::ControlId::RibbonPitchMode, 1));
    rig.strip(0, true);
    rig.block();
    REQUIRE(inst->bends == 1);
    CHECK(inst->last == 0.0f);
    rig.strip(127, true);
    rig.block();
    REQUIRE(inst->bends == 2);
    CHECK(inst->last == 2.0f);
    REQUIRE(rig.bridge->control(engine::bridge::ControlId::RibbonMode, 1)); // REPEAT: no bend
    rig.strip(127, true);
    rig.block();
    REQUIRE(inst->bends == 3);
    CHECK(inst->last == 0.0f);
}

TEST_CASE("strip bends: a sample track's instrument lane is left alone", "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* silent = rig.plugin(1);
    // Track 3 stays SAMPLE with an instrument that must never hear a bend (it renders nothing either way).
    auto* sample = new BendInstrument();
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 3, sample, &destroyBend));
    rig.applyToAll();
    rig.strip(127, true);
    rig.block();
    CHECK(silent->bends == 1);
    CHECK(sample->bends == 0);
    rig.strip(127, false);
    rig.block();
    CHECK(silent->last == 0.0f);
    CHECK(sample->bends == 0);
}

TEST_CASE("strip bends: a track exchange keeps each lane's bend with its instrument", "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* a = rig.plugin(0);
    BendInstrument* b = rig.plugin(1);
    REQUIRE(rig.bridge->control(engine::bridge::ControlId::RibbonApplyTo, 1)); // SELECTED: track 0
    REQUIRE(rig.bridge->control(engine::bridge::ControlId::SelectedTrack, 0, false, 0));
    rig.strip(127, true);
    rig.block();
    REQUIRE(a->bends == 1);
    REQUIRE(b->bends == 0);
    rig.e->exchangeTracks(0, 0, 1); // lane 0 now holds b, lane 1 holds a with its bend
    rig.strip(127, false);          // release: the zero follows a to lane 1
    rig.block();
    CHECK(a->bends == 2);
    CHECK(a->last == 0.0f);
    CHECK(b->bends == 0);
}

TEST_CASE("strip bends: a replaced instrument is bent again at an unchanged strip value", "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* first = rig.plugin(2);
    rig.applyToAll();
    rig.strip(127, true);
    rig.block();
    REQUIRE(first->bends == 1);
    auto* second = new BendInstrument(); // the bridge owns it from installRaw on (first is retired below)
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 2, second, &destroyBend));
    rig.block(); // the same strip value, a new instrument: bent again, then quiet
    CHECK(second->bends == 1);
    CHECK(second->last == 2.0f);
    rig.block();
    CHECK(second->bends == 1);
}

TEST_CASE("strip bends: a scene switch while bent straightens the left instrument when its scene returns",
          "[engine][ribbon]")
{
    Rig rig;
    BendInstrument* a = rig.plugin(2, 0);
    BendInstrument* b = rig.plugin(2, 1);
    rig.applyToAll();
    rig.strip(127, true);
    rig.block();
    REQUIRE(a->bends == 1);
    REQUIRE(a->last == 2.0f);
    const bool heldBack = GENERATE(false, true);
    CAPTURE(heldBack);
    rig.scene(1); // still held: scene 1's instrument is bent, scene 0's keeps its +2 while it waits
    CHECK(b->last == 2.0f);
    CHECK(a->bends == 1);
    if (! heldBack)
    {
        rig.strip(127, false); // released in scene 1: only b hears it
        rig.block();
        CHECK(b->last == 0.0f);
        rig.scene(0); // back: a is bent back to 0 although nothing touches the strip
        CHECK(a->bends == 2);
        CHECK(a->last == 0.0f);
        rig.block();
        CHECK(a->bends == 2); // and then left alone
    }
    else
    {
        rig.scene(0); // back while still held: a ends at the strip's +2 again
        CHECK(a->last == 2.0f);
        CHECK(b->last == 2.0f); // b waits bent; its own return straightens it
        rig.strip(127, false);
        rig.block();
        CHECK(a->last == 0.0f);
        rig.scene(1);
        CHECK(b->last == 0.0f);
    }
}
