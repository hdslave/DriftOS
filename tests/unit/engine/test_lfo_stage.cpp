// The LFO stage and the engine's track sink (LFO-007/009/010, FX-084; ported from v1 test_lfo_matrix): restarts per
// MODE / TRIGGER ON (v2: PAD / STEP / PAD & STEP), bypass, destination changes, scenes, step locks, the SYNC table
// option, and the sink's pitch / envelope / strip destinations on top of their stored or locked base.
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "model/LfoLaw.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::mod::LfoParams;
using engine::mod::LfoShape;
using engine::mod::ModKind;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::ModValue;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using params::ParamId;

namespace
{
NoteEvent event(NoteKind kind, NoteSource source, int frame = 10, const engine::notes::LockSet* locks = nullptr)
{
    NoteEvent e {};
    e.track = 0;
    e.velocity = 100;
    e.kind = kind;
    e.source = source;
    e.frame = static_cast<std::uint8_t>(frame);
    e.locks = locks;
    return e;
}
engine::BlockContext stopped()
{
    engine::BlockContext c {};
    c.bpm = 120.0;
    return c;
}
} // namespace

TEST_CASE("lfo.stage: fromModel takes the model's values; the destination is resolved by the caller", "[lfo]")
{
    model::Lfo l;
    l.speed = 200.0; // clamped to the knob
    l.depth = 90;
    l.phaseOffset = 300;
    l.shape = LfoShape::Square;
    l.triggerMode = model::LfoTriggerMode::OneShot;
    l.triggerOn = model::LfoTriggerOn::Both;
    l.sync = true;
    l.randomSeedCount = 7;
    l.bypass = true;
    const auto p = LfoParams::fromModel(l, ParamId::TrackPan);
    CHECK(p.speed == 127.0f);
    CHECK(p.depth == 90);
    CHECK(p.phase == 127);
    CHECK(p.shape == LfoShape::Square);
    CHECK(p.mode == model::LfoTriggerMode::OneShot);
    CHECK(p.triggerOn == model::LfoTriggerOn::Both);
    CHECK(p.sync);
    CHECK(p.randomStart == 7);
    CHECK(p.bypass);
    CHECK(p.destination == ParamId::TrackPan);
    const LfoParams d = LfoParams::fromModel(model::Lfo {}, engine::mod::kNoDest);
    CHECK(d == LfoParams {}); // the model's defaults are the stage's
}

TEST_CASE("lfo.stage: second routing shares the waveform and clears independently", "[lfo][lfo2]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix matrix;
    LfoParams p;
    p.destination = ParamId::TrackPan;
    p.destination2 = ParamId::Fx3P1;
    p.depth = 127;
    p.depth2 = -64;
    p.shape = LfoShape::SawDown;
    stage->setParams(0, 0, p);
    auto ctx = stopped();
    ctx.startedThisBlock = true;
    stage->process(ctx, 0, {}, matrix);
    const float wave = stage->lfo(0).value();
    REQUIRE(wave > 0);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Lfo) == wave);
    CHECK(matrix.contribution(0, ParamId::Fx3P1, ModSource::LfoSecond) == -wave);

    p.destination2 = p.destination;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, matrix);
    CHECK_FALSE(matrix.modulated(0, ParamId::Fx3P1));
    CHECK(matrix.value(0, ParamId::TrackPan).offset01 == 0.0f);

    p.depth2 = 0;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, matrix);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::LfoSecond) == 0.0f);
    CHECK(matrix.modulated(0, ParamId::TrackPan));

    p.depth = 0;
    p.depth2 = 63;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, matrix);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Lfo) == 0.0f);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::LfoSecond) == stage->lfo(0).value());
    stage->process(ctx, 1, {}, matrix);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
}

TEST_CASE("lfo.stage: an unrouted oscillator advances and can acquire and clear a route", "[lfo]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix matrix;
    LfoParams p;
    p.mode = model::LfoTriggerMode::Free;
    p.shape = LfoShape::Random;
    p.depth = 127;
    stage->setParams(0, 0, p);
    p.destination = ParamId::TrackPan;
    stage->setParams(0, 1, p);
    for (int i = 0; i < 1200; ++i)
        stage->process(stopped(), 0, {}, matrix);

    CHECK(stage->lfo(0).phase() == stage->lfo(1).phase());
    CHECK(stage->lfo(0).value() == stage->lfo(1).value());
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
    stage->setParams(0, 0, p);
    stage->process(stopped(), 0, {}, matrix);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Lfo) == stage->lfo(1).value());
    p.bypass = true;
    stage->setParams(0, 0, p);
    stage->process(stopped(), 0, {}, matrix);
    stage->process(stopped(), 0, {}, matrix);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
    CHECK(stage->lfo(0).phase() == stage->lfo(1).phase());
}

TEST_CASE("modulation routes: envelope retriggers and pad pressure springs back", "[mod-routes]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix matrix;
    LfoParams p;
    p.bypass = true; // the LFO bypass leaves the other sources active
    p.envelopeDestination = ParamId::Fx3P1;
    p.envelopeDepth = -64;
    p.envelopeDecay = 1;
    p.aftertouchDestination = ParamId::TrackPan;
    p.aftertouchDepth = 63;
    stage->setParams(0, 0, p);
    std::array<std::uint8_t, engine::kTracks> pressure {};
    pressure[0] = 127;
    const auto hit = event(NoteKind::On, NoteSource::Pad);
    const auto ctx = stopped();
    stage->process(ctx, 0, {&hit, 1}, matrix, nullptr, pressure);
    CHECK(matrix.contribution(0, ParamId::Fx3P1, ModSource::Envelope) == -1.0f);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Aftertouch) == 1.0f);
    stage->process(ctx, 0, {}, matrix, nullptr, pressure);
    const auto decayed = matrix.contribution(0, ParamId::Fx3P1, ModSource::Envelope);
    CHECK(decayed > -1.0f);
    CHECK(decayed < 0.0f);
    pressure[0] = 0;
    stage->process(ctx, 0, {&hit, 1}, matrix, nullptr, pressure);
    CHECK(matrix.contribution(0, ParamId::Fx3P1, ModSource::Envelope) == -1.0f);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
    stage->process(ctx, 1, {}, matrix, nullptr, pressure);
    CHECK_FALSE(matrix.modulated(0, ParamId::Fx3P1));
}

TEST_CASE("modulation routes: AMP follows the sounding amp envelope level", "[mod-routes]")
{
    auto rig = notetest::makeRig();
    auto buffer = notetest::dc(2048);
    notetest::TestBuffer source(std::move(buffer));
    rig->src(0).setSample(source.get());
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100);
    ModMatrix matrix;
    LfoParams p;
    p.envelopeDestination = ParamId::Fx3P1;
    p.envelopeDepth = 63;
    p.envelopeDecay = 0;
    stage->setParams(0, 0, p);
    const auto ctx = stopped();
    stage->process(ctx, 0, {}, matrix, &rig->sources);
    CHECK_FALSE(matrix.modulated(0, ParamId::Fx3P1));
    REQUIRE(rig->router.push(event(NoteKind::On, NoteSource::Pad, 0)));
    rig->block();
    const auto gain = rig->bank().currentGain(0);
    REQUIRE(gain > 0);
    stage->process(ctx, 0, {}, matrix, &rig->sources);
    CHECK(matrix.contribution(0, ParamId::Fx3P1, ModSource::Envelope) == Catch::Approx(std::min(gain, 1.0f)));
}

TEST_CASE("lfo.stage: restarts per MODE / TRIGGER ON, bypass, destination changes, scenes, step locks", "[lfo]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix m;
    m.prepare();
    const auto pitch = ParamId::PlaybackPitch, volume = ParamId::TrackVolume;
    LfoParams p;
    p.destination = pitch;
    p.shape = LfoShape::SawDown;
    p.depth = 127;
    p.speed = 0.0f; // 16 Hz, the fastest
    p.mode = model::LfoTriggerMode::Retrigger;
    p.triggerOn = model::LfoTriggerOn::Pad;
    stage->setParams(0, 0, p);
    const auto ctx = stopped();
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 10; ++b)
            stage->process(ctx, 0, {}, m);
    }
    REQUIRE(stage->appliedDestination(0) == pitch);
    CHECK(m.contribution(0, pitch, ModSource::Lfo) == stage->amount(0));
    const double before = stage->lfo(0).elapsed();
    CHECK(before > 0.15);

    // PAD: a sequencer step does not restart, a pad hit does.
    const NoteEvent step = event(NoteKind::On, NoteSource::Sequencer);
    const NoteEvent half = event(NoteKind::Half, NoteSource::Sequencer);
    const NoteEvent pad = event(NoteKind::On, NoteSource::Pad);
    const NoteEvent off = event(NoteKind::Off, NoteSource::Pad);
    stage->process(ctx, 0, {&step, 1}, m);
    CHECK(stage->lfo(0).elapsed() > before);
    stage->process(ctx, 0, {&off, 1}, m);
    CHECK(stage->lfo(0).elapsed() > before);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    CHECK(stage->lfo(0).rawValue() == 1.0f); // falling saw at phase offset 0
    // STEP: steps (Half included) restart, pads do not.
    p.triggerOn = model::LfoTriggerOn::Step;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() > 0.0);
    stage->process(ctx, 0, {&half, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    // PAD & STEP: both.
    p.triggerOn = model::LfoTriggerOn::Both;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&step, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    // FREE: triggers never restart.
    p.mode = model::LfoTriggerMode::Free;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() > 0.0);
    // Transport start restarts every mode.
    auto start = ctx;
    start.startedThisBlock = true;
    start.playing = true;
    stage->process(start, 0, {}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);

    // Bypass, depth 0 and NONE clear the LFO's contribution; a new destination moves it.
    p.bypass = true;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, pitch));
    p.bypass = false;
    p.destination = volume;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK(m.modulated(0, volume));
    CHECK_FALSE(m.modulated(0, pitch));
    p.destination = engine::mod::kNoDest;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, volume));
    CHECK(stage->appliedDestination(0) == engine::mod::kNoDest);
    // Another scene's values wait for that scene.
    LfoParams other = p;
    other.destination = volume;
    other.depth = 63;
    stage->setParams(3, 0, other);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, volume));
    stage->process(ctx, 3, {}, m);
    CHECK(m.modulated(0, volume));

    // Step locks: depth locked to 0 on one step clears the contribution; the next step reverts it.
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int depthSlot = static_cast<int>(model::LockSlot::LfoDepth);
    const engine::notes::LockSet locks {1ull << depthSlot, values.data(), change.data()};
    const NoteEvent locked = event(NoteKind::On, NoteSource::Sequencer, 0, &locks);
    const NoteEvent plain = event(NoteKind::On, NoteSource::Sequencer, 0);
    stage->process(ctx, 3, {&locked, 1}, m);
    CHECK(stage->lfo(0).depth() == 0.0f);
    CHECK_FALSE(m.modulated(0, volume));
    NoteEvent ratchet = plain;
    ratchet.source = NoteSource::Retrigger; // repeats neither apply nor revert locks
    NoteEvent seqOff = plain;
    seqOff.kind = NoteKind::Off; // nor do the sequencer's paired Offs
    stage->process(ctx, 3, {&ratchet, 1}, m);
    stage->process(ctx, 3, {&seqOff, 1}, m);
    CHECK(stage->lfo(0).depth() == 0.0f);
    stage->process(ctx, 3, {&plain, 1}, m);
    CHECK(stage->lfo(0).depth() == model::lfo::depth01(63)); // the scene's stored depth again
    CHECK(m.modulated(0, volume));
    // Hold keeps the lock for the following steps.
    values[static_cast<std::size_t>(depthSlot)] = 127.0f;
    change[static_cast<std::size_t>(depthSlot)] = 1;
    stage->process(ctx, 3, {&locked, 1}, m);
    stage->process(ctx, 3, {&plain, 1}, m);
    CHECK(stage->lfo(0).depth() == 1.0f);
}

TEST_CASE("lfo.stage: SYNC picks the step-count table by default, v1's musical table as an option", "[lfo]")
{
    engine::mod::LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix m;
    m.prepare();
    LfoParams p;
    p.sync = true;
    p.speed = model::lfo::syncDivisionKnob(12); // "1" step
    stage.setParams(0, 5, p);
    stage.process(stopped(), 0, {}, m);
    CHECK(stage.lfo(5).synced());
    CHECK(stage.lfo(5).syncQuarters() == 0.25);
    stage.setSyncTable(model::lfo::SyncTable::Musical);
    stage.process(stopped(), 0, {}, m);
    CHECK(stage.lfo(5).syncQuarters() ==
          model::lfo::syncQuarters(p.speed, model::lfo::SyncTable::Musical));
    p.sync = false;
    stage.setParams(0, 5, p);
    stage.process(stopped(), 0, {}, m);
    CHECK_FALSE(stage.lfo(5).synced());
}

TEST_CASE("mod.sink: the engine's track destinations (pitch, envelope, strip) with the clamp", "[mod][lfo]")
{
    auto rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    engine::mod::AmpEnvParams env;
    env.attack = 100;
    env.release = 120;
    rig->env(1, env);

    ModValue up;
    up.offset01 = 1.0f;
    {
        base::rt::ScopedRealtimeThread rt; // every destination is allocation-free
        CHECK(sink.modulate(1, ParamId::PlaybackPitch, up));
        CHECK(sink.modulate(1, ParamId::TrackVolume, up));
        sink.release(1, ParamId::TrackVolume);
        sink.release(1, ParamId::PlaybackPitch);
    }
    using engine::mod::AmpEnvField;
    auto& bank = rig->bank();
    CHECK(sink.modulate(1, ParamId::EnvAttack, up));
    CHECK(bank.params(1).attack == 100);                       // the stored value stays unmodulated
    CHECK(bank.modulated(1, AmpEnvField::Attack, 100) == 127); // clamp(100/127 + 1) · 127
    CHECK(bank.modulated(1, AmpEnvField::Attack, 20) == 127);  // a step's lock is modulated too (FX-084)
    ModValue down;
    down.offset01 = -0.25f;
    CHECK(sink.modulate(1, ParamId::EnvRelease, down));
    CHECK(bank.modulated(1, AmpEnvField::Release, 120) == 88); // 120 − 0.25 · 128
    CHECK(bank.modulated(1, AmpEnvField::Release, 64) == 32);  // on a locked RELEASE of 64
    sink.release(1, ParamId::EnvRelease);
    CHECK(bank.modulated(1, AmpEnvField::Release, 120) == 120);
    CHECK(bank.params(1).release == 120);
    ModValue user; // a touch strip USER item: absolute, whatever the stored or locked value
    user.hasOverride = true;
    user.override01 = 0.5f;
    CHECK(sink.modulate(1, ParamId::EnvAttack, user));
    CHECK(bank.modulated(1, AmpEnvField::Attack, 100) == 64);
    CHECK(bank.modulated(1, AmpEnvField::Attack, 3) == 64);
    sink.release(1, ParamId::EnvAttack);
    CHECK(bank.modulated(1, AmpEnvField::Attack, 3) == 3);
    CHECK(sink.modulate(1, ParamId::TrackPan, up));
    sink.release(1, ParamId::TrackPan);
    CHECK(sink.modulate(1, ParamId::SendAmount, up));
    sink.release(1, ParamId::SendAmount);
    CHECK_FALSE(sink.modulate(1, ParamId::LfoDepth, up)); // not a track destination
    CHECK_FALSE(sink.modulate(1, ParamId::Fx1P1, up));    // the matrix routes these to the FX bank
}

namespace
{
// Track 2 with a PARAM step locking VOLUME 40 and PITCH +12 st (its LockSet applied through the router).
struct LockedStep
{
    static constexpr int track = 2;
    std::unique_ptr<notetest::Rig> rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    std::vector<float> values = std::vector<float>(model::kLockSlotCount, 0.0f);
    engine::notes::LockSet locks {};
    LockedStep()
    {
        sink.attach(&rig->sources, &rig->mixer);
        const int vol = static_cast<int>(model::LockSlot::Volume), pitch = static_cast<int>(model::LockSlot::Pitch);
        values[static_cast<std::size_t>(vol)] = 40.0f;
        values[static_cast<std::size_t>(pitch)] = 12.0f;
        locks.mask = (std::uint64_t {1} << vol) | (std::uint64_t {1} << pitch);
        locks.values = values.data();
        auto e = notetest::Rig::event(track, NoteKind::LockOnly, 0);
        e.locks = &locks;
        REQUIRE(rig->router.push(e));
        rig->block();
    }
};
} // namespace

TEST_CASE("mod.sink: a strip value with a step lock, an LFO and a touch strip USER item", "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    REQUIRE(f.rig->mixer.applied(track).volume == 40);
    ModValue lfo; // +10/127 of the range
    lfo.offset01 = 10.0f / 127.0f;
    f.sink.modulate(track, ParamId::TrackVolume, lfo);
    CHECK(f.rig->mixer.applied(track).volume == 50); // around the lock, not the stored 100
    ModValue user = lfo; // + a USER item at the middle: absolute, then the LFO on top
    user.hasOverride = true;
    user.override01 = 0.5f;
    f.sink.modulate(track, ParamId::TrackVolume, user);
    CHECK(f.rig->mixer.applied(track).volume == 74); // round(63.5 + 10), whatever the lock or the stored value
    user.offset01 = 1.0f;
    f.sink.modulate(track, ParamId::TrackVolume, user);
    CHECK(f.rig->mixer.applied(track).volume == 127); // one clamp
    f.sink.release(track, ParamId::TrackVolume);
    CHECK(f.rig->mixer.applied(track).volume == 40); // back to the lock
}

TEST_CASE("mod.sink: pitch with a step lock — a USER item lands on its value, an Offset clamps against the lock",
          "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    auto& src = f.rig->sources.sample(track);
    REQUIRE(src.basePitchCents() == 1200.0f);
    using VS = engine::voice::ModSource;
    ModValue mid;
    mid.hasOverride = true;
    mid.override01 = 0.5f; // 0 st
    f.sink.modulate(track, ParamId::PlaybackPitch, mid);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == -1200.0f);
    ModValue up;
    up.offset01 = 1.0f;
    f.sink.modulate(track, ParamId::PlaybackPitch, up);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == 1200.0f); // +12 locked + 12 = the +24 st top
    f.sink.release(track, ParamId::PlaybackPitch);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == 0.0f);
}

TEST_CASE("mod.sink: an LFO on an envelope field a step locks modulates the lock", "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    using engine::mod::AmpEnvField;
    ModValue down;
    down.offset01 = -20.0f / 127.0f;
    f.sink.modulate(track, ParamId::EnvVelocity, down);
    CHECK(f.rig->bank().modulated(track, AmpEnvField::Velocity, 90) == 70);
    CHECK(f.rig->bank().modulated(track, AmpEnvField::Velocity, 127) == 107);
}

TEST_CASE("lfo: longer sync divisions preserve every original knob value", "[lfo]")
{
    namespace law = model::lfo;
    constexpr double legacy[] = {32.0, 16.0, 12.0, 8.0, 4.0, 3.0,
                                 2.0, 1.0, 0.75, 0.5, 0.25, 0.125};
    for (int i = 0; i <= 127; ++i)
        CHECK(law::syncQuarters(static_cast<float>(i)) == legacy[i * 12 / 128]);
    CHECK(law::syncQuarters(law::syncDivisionKnob(0)) == 128.0);
    CHECK(law::syncQuarters(law::syncDivisionKnob(1)) == 64.0);
    CHECK(law::speedHz(law::kSteps512) == law::speedHz(127)); // the SYNC-only lengths are the free knob's slow end
    const auto& speed = params::spec(params::ParamId::LfoSpeed);
    CHECK(speed.fromMidi(127) == 127);
    CHECK(speed.fromMidi(21) == 21);
    CHECK(speed.toMidi(21) == 21);
}

TEST_CASE("modulation envelope rises, holds and decays on its own clock, then retriggers or clears", "[envmod]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(engine::kBlockFrames * 1000.0); // 1 ms/block
    ModMatrix matrix;
    model::Lfo model;
    model.envelopeDepth = -64;
    model.envelopeAttack = model.envelopeHold = model.envelopeDecay = 1; // 10 ms each
    constexpr auto cutoff = ParamId::Fx1P1;
    auto p = LfoParams::fromModel(model, engine::mod::kNoDest, engine::mod::kNoDest, cutoff);
    stage->setParams(0, 0, p);
    const auto hit = event(NoteKind::On, NoteSource::Sequencer);
    const auto choke = event(NoteKind::Choke, NoteSource::Pad);
    auto tick = [&](const NoteEvent* e = nullptr) {
        base::rt::ScopedRealtimeThread rt;
        stage->process(stopped(), 0, {e, e == nullptr ? 0u : 1u}, matrix);
        return matrix.contribution(0, cutoff, ModSource::Envelope);
    };
    CHECK(tick(&hit) == 0.0f);
    for (int i = 1; i < 10; ++i)
        CHECK(tick() == Catch::Approx(-0.1 * i));
    for (int i = 10; i <= 20; ++i)
        CHECK(tick() == -1.0f);
    for (int i = 21; i < 30; ++i)
        tick();
    CHECK(tick() == Catch::Approx(-0.001));
    CHECK(tick(&hit) == 0.0f);
    CHECK(tick() < 0);
    CHECK(tick(&choke) == 0);
    CHECK(tick() == 0);
    p.envelopeDepth = 63;
    stage->setParams(0, 0, p);
    tick(&hit);
    CHECK(tick() > 0);
    p.envelopeDepth = 0;
    stage->setParams(0, 0, p);
    CHECK(tick() == 0);
    CHECK_FALSE(matrix.modulated(0, cutoff));
}

TEST_CASE("step LFO: offsets clamp, signed routes sum and bypass clears without touching mixer mute", "[lfo][step-lfo]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix matrix;
    LfoParams p;
    p.sync = true;
    p.speed = model::lfo::syncDivisionKnob(11); // two sixteenths
    p.shape = LfoShape::Square;
    p.destination = ParamId::SeqProbability;
    p.depth = 32;
    auto chance = [&](int base, double grid) {
        stage->setParams(0, 0, p);
        return stage->stepChance(0, 0, base, 0.0, grid, 1.0 / 22050, true);
    };
    CHECK(chance(30, 0) == 55);
    CHECK(chance(30, 0.25) == 5);
    CHECK(chance(90, 0) == 100);
    CHECK(chance(10, 0.25) == 0);
    p.destination2 = ParamId::SeqProbability;
    p.depth2 = -16;
    CHECK(chance(30, 0) == 30);
    p.destination2 = ParamId::TrackMute;
    p.depth2 = -32;
    CHECK(chance(100, 0.25) == 0);
    CHECK(chance(100, 0) == 100);
    p.shape = LfoShape::Triangle;
    p.depth = 0;
    CHECK(chance(100, 0.3125) == 100); // exactly at the half-depth threshold
    p.depth2 = -33;
    CHECK(chance(100, 0.3125) == 0);
    p.shape = LfoShape::Square;
    p.depth = 32;
    p.bypass = true;
    CHECK(chance(30, 0) == 30);
    CHECK(chance(30, 0.25) == 30);
    p.bypass = false;
    p.depth = 0;
    p.depth2 = 0;
    CHECK(chance(30, 0.25) == 30);

    p.depth = 127;
    p.depth2 = 63;
    p.destination = ParamId::TrackVolume;
    stage->setParams(0, 0, p);
    stage->process(stopped(), 0, {}, matrix);
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Lfo) == 1.0f);
    CHECK(matrix.contribution(0, ParamId::TrackMute, ModSource::LfoSecond) == 0.0f);
    p.destination = ParamId::SeqProbability;
    stage->setParams(0, 0, p);
    stage->process(stopped(), 0, {}, matrix);
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Lfo) == 0.0f);
    CHECK(matrix.contribution(0, ParamId::SeqProbability, ModSource::Lfo) == 0.0f);
}

TEST_CASE("step LFO: sampling past and future grid points leaves phase and Random intact", "[lfo][step-lfo]")
{
    engine::mod::Lfo wave;
    wave.prepare(44100.0);
    wave.setSyncQuarters(0.25);
    wave.setShape(LfoShape::Random);
    wave.setSeed(345);
    const float a = wave.advanceBlock(120, 0.0, true);
    const float future = wave.gridValue(0.0, 0.75, 0, false);
    CHECK(wave.rawValue() == a);
    CHECK(wave.phase() == 0.0);
    for (int i = 1; i < 4; ++i)
        wave.advanceBlock(120, i * 0.25, true);
    CHECK(wave.rawValue() == future);
    CHECK(wave.gridValue(0.75, 0.0, 0, false) == a);
    CHECK(wave.gridValue(0.75, 0.75, 0, true) == a);
    CHECK(wave.rawValue() == future);
    wave.setShape(LfoShape::Square);
    wave.setOneShot(true);
    CHECK(wave.gridValue(0.0, 0.5, 0, true) == -1.0f);
    wave.setOneShot(false);
    wave.setSyncQuarters(0.0);
    wave.setSpeedHz(2.0f);
    CHECK(wave.gridValue(0, 0, 0.25, true) == -1.0f);
    CHECK(wave.gridValue(0, 0, 0.5, true) == 1.0f);
}

TEST_CASE("step LFO: a new transport run or scene starts with its own depth", "[lfo][step-lfo]")
{
    engine::mod::LfoStage stage;
    stage.prepare(44100);
    ModMatrix matrix;
    LfoParams p;
    p.destination = ParamId::TrackMute;
    p.shape = LfoShape::Square;
    p.depth = 0;
    p.sync = true;
    stage.setParams(0, 0, p);
    stage.setParams(1, 0, p);
    auto ctx = stopped();
    ctx.playing = ctx.startedThisBlock = true;
    ctx.ppqEnd = 0.001;
    constexpr int slot = static_cast<int>(model::LockSlot::LfoDepth);
    std::array<float, model::kLockSlotCount> values {};
    values[slot] = 127.0f;
    const engine::notes::LockSet locks {1ull << slot, values.data(), nullptr};
    const auto hit = event(NoteKind::On, NoteSource::Sequencer, 0, &locks);
    stage.process(ctx, 0, {&hit, 1}, matrix);
    CHECK(stage.stepChance(0, 0, 100, 0, 0, 1.0 / 22050, false) == 0);
    const int scene = GENERATE(0, 1);
    ctx.startedThisBlock = scene == 0;
    CHECK(stage.stepChance(scene, 0, 100, 0, 0, 1.0 / 22050, ctx.startedThisBlock) == 100);
    stage.process(ctx, scene, {}, matrix);
    CHECK(stage.lfo(0).depth() == 0.0f);
    CHECK(stage.stepChance(scene, 0, 100, 0, 0, 1.0 / 22050, false) == 100);
}

TEST_CASE("lfo.stage: identical idle oscillators split at the exact pad and route changes", "[idle][lfo]")
{
    for (auto shape : {LfoShape::Sine, LfoShape::Random, LfoShape::SawDown})
    {
        auto shared = std::make_unique<engine::mod::LfoStage>();
        auto separate = std::make_unique<engine::mod::LfoStage>();
        ModMatrix a, b;
        shared->prepare(44100.0);
        separate->prepare(44100.0);
        LfoParams p;
        p.shape = shape;
        p.sync = shape == LfoShape::SawDown;
        p.speed = 114.0f;
        for (int t = 0; t < engine::kTracks; ++t)
        {
            shared->setParams(0, t, p);
            auto reference = p;
            if (t == 1)
                reference.destination = ParamId::TrackPan; // force individual advancement
            separate->setParams(0, t, reference);
        }
        auto ctx = stopped();
        ctx.frames = engine::kBlockFrames;
        auto pad = event(NoteKind::On, NoteSource::Pad, 17);
        pad.track = 7;
        for (int block = 0; block < 260; ++block)
        {
            ctx.startedThisBlock = block == 96;
            ctx.playing = block >= 96;
            ctx.ppqStart = ctx.ppqEnd;
            if (ctx.playing)
                ctx.ppqEnd += 2.0 * engine::kBlockFrames / 44100.0;
            if (block == 190)
            {
                p.destination = ParamId::PlaybackPitch;
                shared->setParams(0, 7, p);
                separate->setParams(0, 7, p);
            }
            const auto hits = std::span<const NoteEvent>(&pad, block == 162 ? 1u : 0u);
            shared->process(ctx, 0, hits, a);
            separate->process(ctx, 0, hits, b);
            for (int t : {0, 7, 15})
            {
                const auto& x = shared->lfo(t);
                const auto& y = separate->lfo(t);
                REQUIRE(x.phase() == y.phase());
                REQUIRE(x.value() == y.value());
                REQUIRE(x.rawValue() == y.rawValue());
            }
            REQUIRE(shared->amount(7) == separate->amount(7));
        }
    }
}

TEST_CASE("lfo.stage: steps that restart nothing leave idle oscillators and new routes as if advanced one by one",
          "[idle][lfo]")
{
    constexpr int speedSlot = static_cast<int>(model::LockSlot::LfoSpeed);
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(speedSlot)] = 20.0f;
    const engine::notes::LockSet locks {1ull << speedSlot, values.data(), nullptr};
    struct Case
    {
        model::LfoTriggerOn triggerOn;
        bool locked; // one step locks its track's speed, which parts that oscillator from the rest
    };
    for (const auto& c : {Case {model::LfoTriggerOn::Pad, false}, Case {model::LfoTriggerOn::Pad, true},
                          Case {model::LfoTriggerOn::Step, false}})
    {
        auto shared = std::make_unique<engine::mod::LfoStage>();
        auto separate = std::make_unique<engine::mod::LfoStage>();
        ModMatrix a, b;
        shared->prepare(44100.0);
        separate->prepare(44100.0);
        LfoParams p;
        p.speed = 90.0f;
        p.triggerOn = c.triggerOn;
        for (int t = 0; t < engine::kTracks; ++t)
        {
            shared->setParams(0, t, p);
            auto reference = p;
            if (t == 1)
                reference.destination = ParamId::TrackPan; // force individual advancement
            separate->setParams(0, t, reference);
        }
        auto ctx = stopped();
        ctx.frames = engine::kBlockFrames;
        std::array<NoteEvent, engine::kTracks> row;
        for (int block = 0; block < 200; ++block)
        {
            ctx.playing = true;
            ctx.startedThisBlock = block == 0;
            ctx.ppqStart = ctx.ppqEnd;
            ctx.ppqEnd += 2.0 * engine::kBlockFrames / 44100.0;
            int hits = 0;
            if (block % 7 == 3)
                for (int t = 0; t < engine::kTracks; t += 1 + block % 3)
                {
                    auto& e = row[static_cast<std::size_t>(hits++)];
                    e = event(t % 5 == 4 ? NoteKind::LockOnly : NoteKind::On, NoteSource::Sequencer, 3 * t);
                    e.track = static_cast<std::uint8_t>(t);
                    e.velocity = static_cast<std::uint8_t>(40 + t);
                    if (c.locked && block == 101 && t == 6)
                        e.locks = &locks;
                }
            if (block == 151) // the block after a row: its hits must not have left a level behind
                for (auto* stage : {shared.get(), separate.get()})
                {
                    auto routed = p;
                    routed.envelopeDestination = ParamId::Fx3P1;
                    routed.envelopeDepth = 63;
                    routed.envelopeDecay = 90;
                    stage->setParams(0, 3, routed);
                }
            const std::span<const NoteEvent> events {row.data(), static_cast<std::size_t>(hits)};
            shared->process(ctx, 0, events, a);
            separate->process(ctx, 0, events, b);
            CAPTURE(c.locked, block);
            for (int t = 0; t < engine::kTracks; ++t)
            {
                REQUIRE(shared->lfo(t).phase() == separate->lfo(t).phase());
                REQUIRE(shared->lfo(t).value() == separate->lfo(t).value());
                REQUIRE(shared->lfo(t).rawValue() == separate->lfo(t).rawValue());
            }
            const auto level = [](const ModMatrix& m) { return m.contribution(3, ParamId::Fx3P1, ModSource::Envelope); };
            REQUIRE(level(a) == level(b));
            if (block == 151)
                CHECK(level(a) == 0.0f);
            if (block == 164)
                CHECK(level(a) > 0.0f); // its next step does open it
        }
    }
}

TEST_CASE("LFO pad mappings follow scene edits and track swaps before processing", "[lfo][idle][aftertouch]")
{
    engine::mod::LfoStage stage;
    stage.prepare(44100);
    LfoParams p;
    REQUIRE(stage.aftertouchMappings(0) == 0);
    p.useAftertouchMappings = true;
    stage.setParams(0, 15, p);
    stage.setParams(1, 2, p);
    stage.exchangeTracks(1, 2, 6, false);
    CHECK(stage.aftertouchMappings(1) == (1u << 6));
    CHECK(stage.aftertouchMappings(0) == (1u << 15));
    stage.exchangeTracks(0, 15, 0, true);
    CHECK(stage.aftertouchMappings(0) == 1);
    stage.prepare(48000);
    CHECK(stage.aftertouchMappings(0) == 1);
    p.useAftertouchMappings = false;
    stage.setParams(0, 0, p);
    CHECK(stage.aftertouchMappings(0) == 0);
}
