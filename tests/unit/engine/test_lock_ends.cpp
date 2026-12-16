// Lock end modes in the engine (model/LockEnds.h, after tristantinus's SP-16 APP): a STEP lock of an insert knob ends at
// the track's next step without it and glides back on a continuous knob; a LATCH lock (change Hold) stays through
// unlocked steps until the next lock of the knob or a release; the engine releases LATCH locks (insert knobs and the
// mixer's) when the transport stops or starts and when another pattern plays.
#include "FxBankTestUtil.h"
#include "MixerTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/FxLocks.h"
#include "engine/seq/PatternData.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::FxStepLocks;
using engine::fxbank::insertSlot;

namespace
{
struct Knob
{
    int type = -1, k = -1;
};

// The first insert type with a knob whose lock end glides (or, `glides` false, one that jumps).
Knob knobOf(const FxSlotBank& bank, bool glides)
{
    const auto types = bank.types(fx::SlotKind::Insert);
    for (std::size_t i = 0; i < types.size(); ++i)
        if (const auto* set = types[i] != nullptr ? fx::effectParams(types[i]->id, fx::kSlotInsert) : nullptr)
            for (const auto& def : set->params)
                if (def.k >= 0 && def.k < base::kKnobs && (! fx::hasSync(def.family) && def.free.span() > 8) == glides)
                    return {static_cast<int>(i), def.k};
    return {};
}

FxStepLocks lockOf(int unit, int type, int k, float v, bool latch = false)
{
    FxStepLocks l;
    l.type[unit] = static_cast<std::int8_t>(type);
    l.mask[unit] = static_cast<std::uint8_t>(1u << k);
    l.value[unit][k] = v;
    l.hold[unit] = latch ? l.mask[unit] : 0;
    return l;
}

FxStepLocks noLocks(int unit, int type)
{
    FxStepLocks l;
    l.type[unit] = static_cast<std::int8_t>(type);
    return l;
}

void block(FxSlotBank& bank) { bank.beginBlock(banktest::context(), false); }
} // namespace

TEST_CASE("lock ends: a lock's change becomes the hold bit (Hold, Glide) or the ring bit (Ring)", "[locks][lockend]")
{
    std::vector<float> values(model::kLockSlotCount, 0.5f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int a = static_cast<int>(model::LockSlot::Fx1P2), b = static_cast<int>(model::LockSlot::Fx2P1);
    const int c = static_cast<int>(model::LockSlot::Fx3P4), d = static_cast<int>(model::LockSlot::Fx1P5);
    change[static_cast<std::size_t>(a)] = static_cast<std::uint8_t>(model::LockChange::Hold);
    change[static_cast<std::size_t>(b)] = static_cast<std::uint8_t>(model::LockChange::Glide);
    change[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(model::LockChange::Ring);
    const engine::notes::LockSet set {(1ull << a) | (1ull << b) | (1ull << c) | (1ull << d), values.data(),
                                      change.data()};
    const auto l = engine::seq::fxStepLocks(&set, 1, 1, 1);
    CHECK(l.mask[0] == (1u << 1 | 1u << 4));
    CHECK(l.hold[0] == (1u << 1));
    CHECK(l.hold[1] == 1u);
    CHECK(l.mask[2] == (1u << 3));
    CHECK(l.hold[2] == 0u);
    CHECK(l.ring[2] == (1u << 3));
    CHECK(l.ring[0] == 0u);
    const engine::notes::LockSet revert {set.mask, values.data(), nullptr};
    CHECK(engine::seq::fxStepLocks(&revert, 1, 1, 1).hold[0] == 0u);

    // The pattern image keeps RING on an insert knob; elsewhere it plays as STEP (Revert).
    model::Pattern p;
    p.cells[0][0].trig = model::Trig::Full;
    p.setLock({0, 0, model::LockSlot::Fx1P1, 0.5, model::LockChange::Ring});
    p.setLock({0, 0, model::LockSlot::Fx1P2, 0.5, model::LockChange::Hold});
    p.setLock({0, 0, model::LockSlot::Volume, 50, model::LockChange::Ring});
    const auto* pd = engine::seq::buildPattern(p);
    const auto* lk = pd->lockOf(pd->cells[0][0]);
    REQUIRE(lk != nullptr);
    CHECK(lk->change[static_cast<int>(model::LockSlot::Fx1P1)] == 3);
    CHECK(lk->change[static_cast<int>(model::LockSlot::Fx1P2)] == 1);
    CHECK(lk->change[static_cast<int>(model::LockSlot::Volume)] == 0);
    engine::seq::destroyPattern(pd);
}

TEST_CASE("lock ends: a STEP lock glides back on a continuous knob, jumps on a stepped one; a new lock jumps",
          "[locks][lockend]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto smooth = knobOf(bank, true);
    REQUIRE(smooth.type >= 0);
    const int track = 4, unit = 1, s = insertSlot(track, unit);
    bank.setType(s, smooth.type);
    bank.setKnob(s, smooth.type, smooth.k, 0.25f);
    const auto param = [&] { return bank.slot(s).shell(smooth.type)->param(smooth.k); };

    bank.applyStepLocks(track, lockOf(unit, smooth.type, smooth.k, 0.75f));
    CHECK(param() == 0.75f);
    bank.applyStepLocks(track, noLocks(unit, smooth.type)); // the next step: the lock ends
    CHECK(bank.effective(s, smooth.k) == 0.25f);            // where it is going
    CHECK(param() == 0.75f);                                // where it is
    CHECK(bank.glideMask(s) == (1u << smooth.k));
    float last = param();
    for (int b = 1; b < FxSlotBank::kGlideBlocks; ++b)
    {
        block(bank);
        INFO("block " << b);
        CHECK(param() < last);
        CHECK(param() > 0.25f);
        CHECK(param() == Catch::Approx(0.25f + 0.5f * static_cast<float>(FxSlotBank::kGlideBlocks - b) /
                                                   static_cast<float>(FxSlotBank::kGlideBlocks)));
        last = param();
    }
    block(bank);
    CHECK(param() == 0.25f);
    CHECK(bank.glideMask(s) == 0u);

    // A new lock during a glide jumps to its value.
    bank.applyStepLocks(track, lockOf(unit, smooth.type, smooth.k, 1.0f));
    bank.applyStepLocks(track, noLocks(unit, smooth.type));
    block(bank);
    REQUIRE(bank.glideMask(s) != 0u);
    bank.applyStepLocks(track, lockOf(unit, smooth.type, smooth.k, 0.5f));
    CHECK(param() == 0.5f);
    CHECK(bank.glideMask(s) == 0u);

    // A stepped knob (SYNC form or a few steps) jumps back.
    const auto stepped = knobOf(bank, false);
    REQUIRE(stepped.type >= 0);
    const int s2 = insertSlot(track, 0);
    bank.setType(s2, stepped.type);
    bank.setKnob(s2, stepped.type, stepped.k, 0.0f);
    bank.applyStepLocks(track, lockOf(0, stepped.type, stepped.k, 1.0f));
    CHECK(bank.slot(s2).shell(stepped.type)->param(stepped.k) == 1.0f);
    bank.applyStepLocks(track, noLocks(0, stepped.type));
    CHECK(bank.slot(s2).shell(stepped.type)->param(stepped.k) == 0.0f);
    CHECK(bank.glideMask(s2) == 0u);
}

TEST_CASE("lock ends: a LATCH lock stays through unlocked steps until the next lock of its knob or a release",
          "[locks][lockend]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto knob = knobOf(bank, true);
    REQUIRE(knob.type >= 0);
    const int track = 7, unit = 0, s = insertSlot(track, unit), bit = 1 << knob.k;
    bank.setType(s, knob.type);
    bank.setKnob(s, knob.type, knob.k, 0.2f);
    const auto param = [&] { return bank.slot(s).shell(knob.type)->param(knob.k); };

    bank.applyStepLocks(track, lockOf(unit, knob.type, knob.k, 0.9f, true));
    CHECK(bank.latchMask(s) == bit);
    for (int step = 0; step < 3; ++step) // unlocked steps: it holds
    {
        bank.applyStepLocks(track, noLocks(unit, knob.type));
        block(bank);
        CHECK(bank.effective(s, knob.k) == 0.9f);
        CHECK(param() == 0.9f);
    }
    CHECK(bank.lockMask(s) == bit);
    bank.setKnob(s, knob.type, knob.k, 0.4f); // an edit during the latch changes only the stored value (FX-081)
    CHECK(param() == 0.9f);
    CHECK(bank.stored(s, knob.type, knob.k) == 0.4f);

    // The next lock of the knob takes over (STEP), and ends at the step after it.
    bank.applyStepLocks(track, lockOf(unit, knob.type, knob.k, 0.6f));
    CHECK(bank.latchMask(s) == 0u);
    CHECK(param() == 0.6f);
    bank.applyStepLocks(track, noLocks(unit, knob.type));
    CHECK(bank.effective(s, knob.k) == 0.4f);

    // A release ends it, gliding back.
    bank.applyStepLocks(track, lockOf(unit, knob.type, knob.k, 0.9f, true));
    bank.applyStepLocks(track, noLocks(unit, knob.type));
    for (int b = 0; b < FxSlotBank::kGlideBlocks; ++b)
        block(bank);
    REQUIRE(param() == 0.9f);
    bank.releaseLatches();
    CHECK(bank.latchMask(s) == 0u);
    CHECK(bank.lockMask(s) == 0u);
    CHECK(bank.effective(s, knob.k) == 0.4f);
    CHECK(bank.glideMask(s) == bit);
    for (int b = 0; b < FxSlotBank::kGlideBlocks; ++b)
        block(bank);
    CHECK(param() == 0.4f);

    // Another type in the slot drops it.
    bank.applyStepLocks(track, lockOf(unit, knob.type, knob.k, 0.9f, true));
    REQUIRE(bank.latchMask(s) == bit);
    bank.setType(s, -1);
    bank.setType(s, knob.type);
    CHECK(bank.latchMask(s) == 0u);
}

TEST_CASE("lock ends: the mixer's held locks end with releaseHolds", "[locks][lockend][mixer]")
{
    mixertest::Rig rig;
    float values[35] {};
    std::uint8_t change[35] {};
    mixertest::FakeLockSet locks;
    locks.values = values;
    locks.change = change;
    locks.mask = 1u << engine::mix::kLockVolume;
    values[engine::mix::kLockVolume] = 0.0f;
    change[engine::mix::kLockVolume] = 1; // Hold
    rig.m().applyLocks(0, &locks, 0);
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0); // an unlocked step: it holds
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[63] == 0.0f);
    rig.m().releaseHolds(0);
    for (int i = 0; i < 8; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[63] > 0.0f); // the strip's own volume again
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[63] > 0.0f);
}

TEST_CASE("lock ends: a switch's release (releaseHoldsAt) comes after the mixer locks routed before its frame",
          "[locks][lockend][mixer]")
{
    mixertest::Rig rig;
    float values[35] {};
    std::uint8_t change[35] {};
    mixertest::FakeLockSet locks;
    locks.values = values;
    locks.change = change;
    locks.mask = 1u << engine::mix::kLockVolume;
    values[engine::mix::kLockVolume] = 0.0f;
    change[engine::mix::kLockVolume] = 1; // Hold
    rig.m().releaseHoldsAt(32);
    rig.m().applyLocks(0, &locks, 10); // the old pattern's last step, before the switch: it ends there too
    rig.m().flushRelease();
    for (int i = 0; i < 8; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[63] > 0.0f);

    rig.m().releaseHoldsAt(32);
    rig.m().applyLocks(0, &locks, 40); // the new pattern's step, after the switch: it holds
    rig.m().flushRelease();
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[63] == 0.0f);
}

namespace
{
struct EngineRig
{
    std::unique_ptr<engine::Engine> e = [] {
        auto x = std::make_unique<engine::Engine>();
        x->prepare(engine::EngineConfig {});
        return x;
    }();
    std::unique_ptr<engine::bridge::EngineBridge> b = std::make_unique<engine::bridge::EngineBridge>(*e);
    ~EngineRig()
    {
        b.reset();
        e.reset();
    }
    EngineRig() = default;
    EngineRig(const EngineRig&) = delete;
    EngineRig& operator= (const EngineRig&) = delete;

    void pattern(int index, const model::Pattern& p)
    {
        REQUIRE(b->installRaw(engine::bridge::InstallKind::Pattern, 0, index, engine::seq::buildPattern(p),
                              &engine::seq::destroyPattern));
    }
    void run(int blocks)
    {
        std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            b->collect();
        }
    }
    void transport(engine::TransportCmd::Kind k)
    {
        base::rt::ScopedRealtimeThread rt;
        e->transport().command(engine::TransportCmd {k, 0.0});
    }
};
} // namespace

TEST_CASE("lock ends: the engine ends LATCH locks at a stop, a start and another pattern", "[locks][lockend][engine]")
{
    EngineRig r;
    auto& bank = r.e->fx();
    const auto knob = knobOf(bank, true);
    REQUIRE(knob.type >= 0);
    const int track = 2, other = 9, s = insertSlot(track, 0), bit = 1 << knob.k;
    {
        base::rt::ScopedRealtimeThread rt;
        for (const int t : {track, other})
        {
            bank.setType(insertSlot(t, 0), knob.type);
            bank.setKnob(insertSlot(t, 0), knob.type, knob.k, 0.2f);
        }
    }
    model::Pattern p;
    for (int step = 0; step < 16; ++step)
        p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    p.setLock({0, static_cast<std::uint8_t>(track), model::fxLockSlot(0, knob.k), 0.9, model::LockChange::Hold});
    r.pattern(0, p);
    r.pattern(1, model::Pattern {});
    r.run(2);

    // A latch made while stopped ends when the transport starts.
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyStepLocks(other, lockOf(0, knob.type, knob.k, 0.7f, true));
    }
    REQUIRE(bank.latchMask(insertSlot(other, 0)) == bit);
    r.transport(engine::TransportCmd::Play);
    r.run(1);
    CHECK(bank.latchMask(insertSlot(other, 0)) == 0u);

    // Step 1 latches the knob; steps 2 and 3 have no lock: it holds.
    r.run(300);
    CHECK(bank.latchMask(s) == bit);
    CHECK(bank.effective(s, knob.k) == 0.9f);
    r.transport(engine::TransportCmd::Stop);
    r.run(1);
    CHECK(bank.latchMask(s) == 0u);
    CHECK(bank.effective(s, knob.k) == 0.2f);

    // Again, and then another pattern: it ends at the switch.
    r.transport(engine::TransportCmd::Play);
    r.run(300);
    REQUIRE(bank.latchMask(s) == bit);
    {
        base::rt::ScopedRealtimeThread rt;
        r.e->switcher().request(0, 1);
    }
    for (int i = 0; i < 4000 && r.e->switcher().state().pattern != 1; ++i)
        r.run(1);
    REQUIRE(r.e->switcher().state().pattern == 1);
    CHECK(bank.latchMask(s) == 0u);
    CHECK(bank.effective(s, knob.k) == 0.2f);
}

TEST_CASE("lock ends: a LATCH lock of the old pattern's last step, in the switch's own block, ends at the switch",
          "[locks][lockend][engine]")
{
    // 14 steps at 120 BPM / 44.1 kHz: the pass ends at frame 77175, 55 frames into its block. Step 14, swung 70 % and
    // OFF SET +14 (1/48 step), sounds at 13.9917 steps (frame 77128), in that block before the switch.
    for (const bool switches : {false, true})
    {
        CAPTURE(switches); // false: the positive control, the step latches
        EngineRig r;
        auto& bank = r.e->fx();
        const auto knob = knobOf(bank, true);
        REQUIRE(knob.type >= 0);
        const int track = 2, s = insertSlot(track, 0), bit = 1 << knob.k;
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setType(s, knob.type);
            bank.setKnob(s, knob.type, knob.k, 0.2f);
        }
        model::Pattern p;
        p.length = 14;
        auto& cell = p.cells[static_cast<std::size_t>(track)][13];
        cell.trig = model::Trig::Full;
        cell.offset = 14; // 14/48 step
        p.setLock({13, static_cast<std::uint8_t>(track), model::fxLockSlot(0, knob.k), 0.9, model::LockChange::Hold});
        p.setLock({13, static_cast<std::uint8_t>(track), model::LockSlot::Volume, 0.5, model::LockChange::Hold});
        r.pattern(0, p);
        r.pattern(1, model::Pattern {});
        r.run(2);
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().setPatternLength(0, 0, 14); // the scene image's length (not installed here)
            r.e->sequencer().setSwing(210);
        }
        r.transport(engine::TransportCmd::Play);
        r.run(1150); // step 12
        REQUIRE(bank.latchMask(s) == 0u);
        REQUIRE(r.e->mixer().heldLocks(track) == 0u);
        if (switches)
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().request(0, 1);
        }
        r.run(70); // past the pass end (block 1206)
        const auto held = r.e->mixer().heldLocks(track); // the VOLUME lock, in the mixer
        if (! switches)
        {
            CHECK(bank.latchMask(s) == bit);
            CHECK(bank.effective(s, knob.k) == 0.9f);
            CHECK(held == 1u);
            continue;
        }
        REQUIRE(r.e->switcher().state().pattern == 1);
        CHECK(bank.latchMask(s) == 0u);
        CHECK(bank.effective(s, knob.k) == 0.2f);
        CHECK(held == 0u);
    }
}

TEST_CASE("lock ends: a switch in the block that CONTINUE starts ends the old pattern's LATCH at the switch",
          "[locks][lockend][engine]")
{
    // The same 14-step pattern: paused at the start of the block that holds step 14 (frame 8) and the pass end
    // (frame 55); a switch asked for while paused and CONTINUE land in that block, the switch at the pass end.
    for (const bool switches : {false, true})
    {
        CAPTURE(switches); // false: the positive control, the step latches
        EngineRig r;
        auto& bank = r.e->fx();
        const auto knob = knobOf(bank, true);
        REQUIRE(knob.type >= 0);
        const int track = 2, s = insertSlot(track, 0), bit = 1 << knob.k;
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setType(s, knob.type);
            bank.setKnob(s, knob.type, knob.k, 0.2f);
        }
        model::Pattern p;
        p.length = 14;
        auto& cell = p.cells[static_cast<std::size_t>(track)][13];
        cell.trig = model::Trig::Full;
        cell.offset = 14; // 14/48 step
        p.setLock({13, static_cast<std::uint8_t>(track), model::fxLockSlot(0, knob.k), 0.9, model::LockChange::Hold});
        p.setLock({13, static_cast<std::uint8_t>(track), model::LockSlot::Volume, 0.5, model::LockChange::Hold});
        r.pattern(0, p);
        r.pattern(1, model::Pattern {});
        r.run(2);
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().setPatternLength(0, 0, 14);
            r.e->sequencer().setSwing(210);
        }
        r.transport(engine::TransportCmd::Play);
        r.run(1);
        const double target = 1205.0 * engine::kBlockFrames * r.e->transport().transport().ppqPerFrame();
        for (int i = 0; i < 2000 && r.e->transport().ppq() + 1e-9 < target; ++i)
            r.run(1);
        r.transport(engine::TransportCmd::Pause);
        r.run(1);
        REQUIRE(std::fabs(r.e->transport().ppq() - target) < 1e-9);
        REQUIRE(bank.latchMask(s) == 0u);
        REQUIRE(r.e->mixer().heldLocks(track) == 0u);
        if (switches)
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().request(0, 1);
        }
        r.transport(engine::TransportCmd::Continue);
        r.run(1);
        r.run(4);
        const auto held = r.e->mixer().heldLocks(track);
        if (! switches)
        {
            CHECK(bank.latchMask(s) == bit);
            CHECK(bank.effective(s, knob.k) == 0.9f);
            CHECK(held == 1u);
            continue;
        }
        REQUIRE(r.e->switcher().state().pattern == 1);
        CHECK(bank.latchMask(s) == 0u);
        CHECK(bank.effective(s, knob.k) == 0.2f);
        CHECK(held == 0u);
    }
}

TEST_CASE("lock ends: the old pattern's ratchet repeats after a switch do not latch the mixer again",
          "[locks][lockend][engine]")
{
    // Step 14 of 14 (13.9917 steps, as above) with RETRIGGER CNT 4 at 1/4 step: its repeats at 14.24, 14.49 and 14.74
    // steps fall after the pass end, in the new pattern when it switches there.
    for (const bool switches : {false, true})
    {
        CAPTURE(switches); // false: the positive control, the repeats keep the LATCH
        EngineRig r;
        const int track = 2;
        model::Pattern p;
        p.length = 14;
        auto& cell = p.cells[static_cast<std::size_t>(track)][13];
        cell.trig = model::Trig::Full;
        cell.offset = 14; // 14/48 step
        p.setLock({13, static_cast<std::uint8_t>(track), model::LockSlot::Volume, 0.5, model::LockChange::Hold});
        r.pattern(0, p);
        model::Pattern next; // its own ratcheted LATCH at step 3, after the old repeats: its repeats keep it
        next.cells[static_cast<std::size_t>(track)][2].trig = model::Trig::Full;
        next.setLock({2, static_cast<std::uint8_t>(track), model::LockSlot::Volume, 0.3, model::LockChange::Hold});
        r.pattern(1, next);
        r.run(2);
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().setPatternLength(0, 0, 14);
            r.e->sequencer().setSwing(210);
            r.e->perf().setRetrig(0, track, 4, engine::seq::kDefaultRetrigSpeed);
        }
        r.transport(engine::TransportCmd::Play);
        r.run(1150);
        REQUIRE(r.e->mixer().heldLocks(track) == 0u);
        if (switches)
        {
            base::rt::ScopedRealtimeThread rt;
            r.e->switcher().request(0, 1);
        }
        r.run(70);
        CHECK(r.e->perf().retrig.pending(track));
        r.run(80); // past the last repeat
        CHECK_FALSE(r.e->perf().retrig.pending(track));
        if (! switches)
        {
            CHECK(r.e->mixer().heldLocks(track) == 1u);
            CHECK(r.e->mixer().lockedSlots(track) == 1u);
            continue;
        }
        REQUIRE(r.e->switcher().state().pattern == 1);
        CHECK(r.e->mixer().heldLocks(track) == 0u);
        CHECK(r.e->mixer().lockedSlots(track) == 0u); // VOLUME is the strip's again, as without the ratchet
        r.run(150); // the new pattern's step 3 (2 steps after the switch) and its repeats
        CHECK(r.e->mixer().heldLocks(track) == 1u);
    }
}
