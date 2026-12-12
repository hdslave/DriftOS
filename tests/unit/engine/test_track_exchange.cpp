// A track exchange in the engine (TRACK SETTING's swap; engine/bridge/TrackExchange.h, Engine::exchangeTracks): the
// bridge applies the exchange of what the engine keeps per track and the scene's new image, patterns and motion sets
// in one block. On the current scene both tracks play on where they now are: a looping voice continues on the other
// lane, a held pad releases the voice it started, an insert's processor moves with its track; another scene's tables
// change without touching the live lanes; exchanging twice is no exchange. The drain runs inside the real-time
// contract (no allocation on the audio thread).
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <utility>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;

namespace
{
constexpr std::int64_t kFrames = 44100;
constexpr float kStep = static_cast<float>(engine::kBlockFrames) / static_cast<float>(kFrames); // one block of position

class SilentInstrument final : public engine::sources::InstrumentSource
{
public:
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
};

void destroyInstrument(const void* p) noexcept { delete static_cast<const SilentInstrument*>(p); }

dsp::SampleBuffer* dc(float level)
{
    auto* b = dsp::allocateSampleBuffer(kFrames, 1, base::kEngineRate);
    REQUIRE(b != nullptr);
    float* c = dsp::writableChannel(b, 0);
    for (std::int64_t i = 0; i < kFrames; ++i)
        c[i] = level;
    return b;
}

struct Rig
{
    std::unique_ptr<Engine> e = [] {
        auto x = std::make_unique<Engine>();
        x->prepare(engine::EngineConfig {});
        return x;
    }();
    std::unique_ptr<EngineBridge> b = std::make_unique<EngineBridge>(*e);
    std::unique_ptr<model::Project> p = model::newProject();
    dsp::SampleBuffer* bufA = dc(0.25f);
    dsp::SampleBuffer* bufB = dc(0.5f);

    Rig()
    {
        for (auto& sc : p->scenes)
            for (int t = 0; t < 2; ++t)
            {
                auto& tr = sc.tracks[static_cast<std::size_t>(t)];
                tr.playback.loop = true;
                tr.playback.length = kFrames;
            }
    }
    ~Rig()
    {
        b.reset();
        e.reset(); // releases what the engine's tables hold
        dsp::freeSampleBuffer(bufA);
        dsp::freeSampleBuffer(bufB);
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    void installScene(int s) { REQUIRE(b->install(InstallKind::Scene, s, 0, engine::scene::buildSceneImage(*p, s, e->fx()))); }
    void samples(int s)
    {
        REQUIRE(b->installSample(s, 0, bufA));
        REQUIRE(b->installSample(s, 1, bufB));
    }
    void pad(int track, int velocity)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(track);
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        REQUIRE(b->postNote(n));
    }
    // What domain::EngineSync posts for an exchange: the model's tracks exchanged, then the scene as it is now.
    void exchange(int s, int a, int bt)
    {
        auto& sc = p->scenes[static_cast<std::size_t>(s)];
        std::swap(sc.tracks[static_cast<std::size_t>(a)], sc.tracks[static_cast<std::size_t>(bt)]);
        auto x = std::make_unique<engine::bridge::TrackExchange>();
        x->scene = static_cast<std::uint8_t>(s);
        x->a = static_cast<std::uint8_t>(a);
        x->b = static_cast<std::uint8_t>(bt);
        x->image = *engine::scene::buildSceneImage(*p, s, e->fx());
        for (int q = 0; q < base::kPatterns; ++q)
        {
            x->patterns[static_cast<std::size_t>(q)] = engine::seq::buildPattern(sc.patterns[static_cast<std::size_t>(q)]);
            x->motion[static_cast<std::size_t>(q)] = engine::mod::buildMotion(sc, q);
        }
        REQUIRE(b->installTrackExchange(std::move(x)));
    }
    void run(int blocks)
    {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            b->collect();
        }
    }
    engine::voice::TrackVoice& voice(int t) { return e->sources().sample(t).voice(); }
};
} // namespace

TEST_CASE("track exchange: looping voices go on unbroken on the other lane", "[engine][track-exchange]")
{
    Rig r;
    r.installScene(0);
    r.samples(0);
    r.run(1);
    r.pad(0, 100);
    r.run(5);
    r.pad(1, 100);
    r.run(3);
    const float posA = r.voice(0).playPosition(), posB = r.voice(1).playPosition();
    REQUIRE(posA > posB);
    REQUIRE(posB > 0.0f);

    r.exchange(0, 0, 1);
    r.run(1);
    CHECK(r.e->sample(0, 1) == r.bufA);
    CHECK(r.e->sample(0, 0) == r.bufB);
    CHECK(r.voice(1).sample() == r.bufA);
    CHECK(r.voice(0).sample() == r.bufB);
    CHECK(r.voice(1).mainActive());
    CHECK(r.voice(0).mainActive());
    CHECK(r.voice(1).playPosition() == Catch::Approx(posA + kStep).margin(1e-6));
    CHECK(r.voice(0).playPosition() == Catch::Approx(posB + kStep).margin(1e-6));
}

TEST_CASE("track exchange: a held GATE pad releases the voice it started", "[engine][track-exchange]")
{
    Rig r;
    for (int t = 0; t < 2; ++t)
        r.p->scenes[0].tracks[static_cast<std::size_t>(t)].triggerMode = model::TriggerMode::Gate;
    r.installScene(0);
    r.samples(0);
    r.run(1);
    r.pad(0, 100);
    r.run(4);
    REQUIRE(r.e->sources().sounding(0));
    REQUIRE_FALSE(r.e->sources().sounding(1));

    r.exchange(0, 0, 1);
    r.run(2);
    CHECK(r.e->sources().sounding(1)); // the held note moved with its track
    CHECK(r.voice(1).sample() == r.bufA);
    CHECK_FALSE(r.e->sources().sounding(0));

    r.pad(0, 0); // the pad that started it lets go
    r.run(40);
    CHECK_FALSE(r.e->sources().sounding(1));
    CHECK_FALSE(r.e->sources().sounding(0));
}

TEST_CASE("track exchange: an insert's processor moves with its track", "[engine][track-exchange]")
{
    Rig r;
    r.p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    r.installScene(0);
    r.samples(0);
    r.run(1);
    r.pad(0, 100);
    r.run(6);
    using engine::fxbank::insertSlot;
    auto* proc = &r.e->fx().slot(insertSlot(0, 0));
    const int type = proc->current();
    REQUIRE(type >= 0);
    REQUIRE(proc->pending() == type);

    r.exchange(0, 0, 1);
    r.run(1);
    CHECK(&r.e->fx().slot(insertSlot(1, 0)) == proc); // the same processor, its delay line and type
    CHECK(proc->current() == type);
    CHECK(proc->pending() == type); // no type change, no stop fade
    CHECK_FALSE(proc->idle());
    CHECK(r.e->fx().slot(insertSlot(0, 0)).current() == -1);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(insertSlot(1, 0))].type == type);
}

TEST_CASE("track exchange: another scene's tables change, the live lanes do not", "[engine][track-exchange]")
{
    Rig r;
    r.installScene(0);
    r.installScene(3);
    r.samples(0);
    REQUIRE(r.b->installSample(3, 0, r.bufA, false, 120.0f));
    REQUIRE(r.b->installSample(3, 1, r.bufB, false, 90.0f));
    auto* inst = new SilentInstrument();
    REQUIRE(r.b->installRaw(InstallKind::Instrument, 3, 0, inst, &destroyInstrument));
    r.run(1);
    r.pad(0, 100);
    r.run(4);
    const float pos = r.voice(0).playPosition();
    REQUIRE(pos > 0.0f);

    r.exchange(3, 0, 1);
    r.run(1);
    CHECK(r.e->sample(3, 0) == r.bufB);
    CHECK(r.e->sample(3, 1) == r.bufA);
    CHECK(r.e->instrument(3, 1) == inst);
    CHECK(r.e->instrument(3, 0) == nullptr);
    CHECK(r.e->stretchBank().sampleTempo(3, 0) == 90.0f);
    CHECK(r.e->stretchBank().sampleTempo(3, 1) == 120.0f);
    // scene 1 plays on as it was
    CHECK(r.e->sample(0, 0) == r.bufA);
    CHECK(r.voice(0).sample() == r.bufA);
    CHECK(r.voice(0).playPosition() == Catch::Approx(pos + kStep).margin(1e-6));
    CHECK_FALSE(r.e->sources().sounding(1));
}

TEST_CASE("track exchange: a lane being recorded in a scene that is not playing moves with its track there",
          "[engine][track-exchange][motion]")
{
    Rig r;
    r.installScene(0);
    r.installScene(3);
    r.run(1);
    using engine::bridge::ControlId;
    const auto dest = params::ParamId::TrackVolume;
    REQUIRE(r.b->control(ControlId::MotionLive, static_cast<float>(dest), true, 0, 3)); // a move recorded in scene 4
    REQUIRE(r.b->control(ControlId::MotionLive, static_cast<float>(dest), true, 0, 0)); // ... and in scene 1, playing
    r.run(1);
    REQUIRE(r.e->motion().live(0, dest, 3));
    REQUIRE(r.e->motion().live(0, dest, 0));

    r.exchange(3, 0, 1);
    r.run(1);
    CHECK(r.e->motion().live(1, dest, 3)); // its lane rests on the track it moved with
    CHECK_FALSE(r.e->motion().live(0, dest, 3));
    CHECK(r.e->motion().live(0, dest, 0)); // scene 1's stays
    CHECK_FALSE(r.e->motion().live(1, dest, 0));
}

TEST_CASE("track exchange: exchanging twice is no exchange", "[engine][track-exchange]")
{
    Rig r;
    r.p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    r.installScene(0);
    r.samples(0);
    r.run(1);
    r.pad(0, 100);
    r.run(3);
    r.pad(1, 100);
    r.run(2);
    const float posA = r.voice(0).playPosition(), posB = r.voice(1).playPosition();
    auto* proc = &r.e->fx().slot(engine::fxbank::insertSlot(0, 0));

    r.exchange(0, 0, 1);
    r.exchange(0, 0, 1); // undo: the same exchange again, applied in the same block
    r.run(1);
    r.exchange(0, 0, 1);
    r.run(1);
    r.exchange(0, 0, 1);
    r.run(1);
    CHECK(r.e->sample(0, 0) == r.bufA);
    CHECK(r.e->sample(0, 1) == r.bufB);
    CHECK(r.voice(0).sample() == r.bufA);
    CHECK(r.voice(1).sample() == r.bufB);
    CHECK(r.voice(0).playPosition() == Catch::Approx(posA + 3 * kStep).margin(1e-6));
    CHECK(r.voice(1).playPosition() == Catch::Approx(posB + 3 * kStep).margin(1e-6));
    CHECK(&r.e->fx().slot(engine::fxbank::insertSlot(0, 0)) == proc);
    CHECK(proc->pending() == proc->current());
}

TEST_CASE("track exchange: a TOGGLE latch follows its track", "[engine][track-exchange]")
{
    Rig r;
    for (int t = 0; t < 2; ++t)
        r.p->scenes[0].tracks[static_cast<std::size_t>(t)].triggerMode = model::TriggerMode::Toggle;
    r.installScene(0);
    r.samples(0);
    r.run(1);
    r.pad(0, 100);
    r.run(1);
    r.pad(0, 0); // a TOGGLE lift does nothing: the note stays latched
    r.run(3);
    REQUIRE(r.e->sources().sounding(0));

    r.exchange(0, 0, 1); // the image of the current scene is installed again: the latch must not end
    r.run(4);
    CHECK(r.e->sources().sounding(1));
    CHECK(r.voice(1).sample() == r.bufA);

    r.pad(1, 100); // its pad now: the second press releases the latch
    r.run(1);
    r.pad(1, 0);
    r.run(40);
    CHECK_FALSE(r.e->sources().sounding(1));
}

TEST_CASE("track exchange: the analog filter's INSERT TRACK moves without a dip", "[engine][track-exchange]")
{
    Rig r;
    r.p->settings.afs.enabled = true;
    r.p->settings.afs.routeMode = model::AfsRouteMode::Pre;
    r.p->settings.afs.sendTrack = 0;
    r.installScene(0);
    r.run(8); // the slot settles on track 1
    REQUIRE(r.e->analogFilter().track() == 0);
    REQUIRE_FALSE(r.e->analogFilter().dipping());

    r.p->settings.afs.sendTrack = 1; // the model names the moved track (domain's exchange)
    r.exchange(0, 0, 1);
    r.run(1);
    CHECK(r.e->analogFilter().track() == 1);
    CHECK_FALSE(r.e->analogFilter().dipping());
}
