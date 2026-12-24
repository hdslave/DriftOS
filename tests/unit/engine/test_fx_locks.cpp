// The sequencer's FX p-locks (SEQ-025/026, FX-078…080; v1 SequencerStage::applyFxLocks): the step's Fx1P* / Fx2P*
// locks reach the track's insert slots after the router, unlocked knobs snap back to the stored value at every step,
// PARAM steps apply locks too, and neither the sequencer's paired Offs nor ratchet repeats touch the FX.
#include "FxBankTestUtil.h"
#include "SeqRig.h"

#include "engine/seq/FxLocks.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <random>

namespace seq = engine::seq;
using engine::fxbank::insertSlot;

namespace
{
int gainTestType(const engine::fxbank::FxSlotBank& bank)
{
    return fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
}

void lock(model::Pattern& p, int step, int track, model::LockSlot slot, double v)
{
    p.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, v,
                               model::LockChange::Revert});
}

// Runs the rig to `ppq`, applying the FX locks after every block's router pass.
int runTo(seqtest::Rig& rig, engine::fxbank::FxSlotBank& bank, double ppq)
{
    int applied = 0;
    while (rig.clock.ppqAt(rig.clock.block) < ppq)
    {
        rig.step();
        applied += seq::applyFxLocks(rig.router, bank);
    }
    return applied;
}
} // namespace

TEST_CASE("fx.locks: a step's LockSet becomes FxStepLocks (FX1 = Fx1P1…P6, FX2 = Fx2P1…P6)", "[seq][fx][locks]")
{
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    const int a = static_cast<int>(model::LockSlot::Fx1P3), b = static_cast<int>(model::LockSlot::Fx2P1);
    const int pitch = static_cast<int>(model::LockSlot::Pitch);
    values[static_cast<std::size_t>(a)] = 0.3f;
    values[static_cast<std::size_t>(b)] = 0.9f;
    values[static_cast<std::size_t>(pitch)] = 5.0f;
    const engine::notes::LockSet set {(1ull << a) | (1ull << b) | (1ull << pitch), values.data(), nullptr};
    const auto l = seq::fxStepLocks(&set, 3, -1);
    CHECK(l.type[0] == 3);
    CHECK(l.type[1] == -1);
    CHECK(l.mask[0] == (1u << 2));
    CHECK(l.mask[1] == 1u);
    CHECK(l.value[0][2] == 0.3f);
    CHECK(l.value[1][0] == 0.9f);
    const auto none = seq::fxStepLocks(nullptr, 1, 2);
    CHECK(none.mask[0] == 0);
    CHECK(none.mask[1] == 0);
    CHECK(none.type[1] == 2);
}

TEST_CASE("fx.locks: locked steps set the knob, unlocked steps snap it back, PARAM steps lock, Offs and repeats do not",
          "[seq][fx][locks]")
{
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);
    const int track = 2, s = insertSlot(track, 1);
    REQUIRE(banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), track));
    REQUIRE(banktest::post(bank, "fx2.gainTest.gain", 0.25f, track));
    REQUIRE(bank.effective(s, 0) == 0.25f);
    const int third = insertSlot(track, 2);
    bank.setType(third, gt);
    bank.setKnob(third, gt, 0, 0.1f);

    seqtest::Rig rig;
    seq::PerfStage perf;
    perf.setSequencer(&rig.seq);
    rig.perf = &perf;
    rig.seq.setGateSteps(0, track, 1.0f); // a gated track: every note's Off is a Sequencer event
    auto p = seqtest::pattern(16, track, {0, 4});
    lock(p, 0, track, model::LockSlot::Fx2P1, 0.75);
    lock(p, 0, track, model::LockSlot::Fx3P1, 0.5);
    lock(p, 0, track, model::LockSlot::RetriggerCount, 3.0); // repeats at 1/4 step after step 0
    p.cells[track][8].trig = model::Trig::Param;
    lock(p, 8, track, model::LockSlot::Fx2P1, 0.6);
    rig.setPattern(0, 0, p);
    rig.clock.play();

    CHECK(runTo(rig, bank, 0.2) == 1); // step 0 (its repeats and Offs do not count)
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(bank.effective(third, 0) == 0.5f);
    CHECK(bank.lockMask(s) == 1u);
    CHECK(runTo(rig, bank, 0.9) == 0); // the repeats and every Off: the lock holds
    CHECK(rig.of(engine::notes::NoteKind::Off, track).size() >= 3u);
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(runTo(rig, bank, 1.1) == 1); // step 4 without a lock: back to the stored value
    CHECK(bank.effective(s, 0) == 0.25f);
    CHECK(bank.lockMask(s) == 0u);
    CHECK(bank.effective(third, 0) == 0.1f);
    CHECK(runTo(rig, bank, 2.1) == 1); // step 8: a PARAM step's lock
    CHECK(bank.effective(s, 0) == 0.6f);
    // The other insert (FX1, Off) and other tracks stay untouched.
    CHECK(bank.lockMask(insertSlot(track, 0)) == 0u);
    CHECK(bank.lockMask(insertSlot(3, 1)) == 0u);
}

TEST_CASE("fx.locks: skipping a track without effects changes nothing a step's locks do", "[seq][fx][locks]")
{
    // Two banks take the same changes and steps. One applies every step, the other only where the bank says a step can
    // do something. Slots fill, empty with a lock still on them, and change tracks.
    using namespace engine::fxbank;
    FxSlotBank all, some;
    banktest::build(all);
    banktest::build(some);
    const auto types = all.types(fx::SlotKind::Insert);
    const std::array<int, 3> pick {-1, fx::typeIndexOf(types, "gainTest"), fx::typeIndexOf(types, "filter")};
    REQUIRE(pick[1] >= 0);
    REQUIRE(pick[2] >= 0);
    std::mt19937 random(12);
    const auto below = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(random); };
    constexpr int kUsed = 4; // tracks
    int skipped = 0, applied = 0, wrong = 0;
    for (int block = 0; block < 6000; ++block)
    {
        const int track = below(kUsed), unit = below(kInsertUnits);
        const auto both = [&](auto change) {
            change(all);
            change(some);
        };
        if (below(6) == 0)
        {
            const int type = pick[static_cast<std::size_t>(std::max(0, below(6) - 3))]; // mostly emptied
            both([&](auto& bank) { bank.setType(insertSlot(track, unit), type); });
        }
        if (below(40) == 0)
        {
            const int other = below(kUsed);
            if (other != track)
                both([&](auto& bank) { bank.exchangeInserts(track, other); });
        }
        if (below(50) == 0)
            both([](auto& bank) { bank.releaseLatches(); });
        for (int step = below(3); step > 0; --step)
        {
            const int t = below(kUsed);
            FxStepLocks locks;
            for (int u = 0; u < kInsertUnits; ++u)
            {
                const auto i = static_cast<std::size_t>(u);
                locks.type[i] = static_cast<std::int8_t>(all.slot(insertSlot(t, u)).pending());
                wrong += some.pendingType(insertSlot(t, u)) != locks.type[i];
                locks.mask[u] = static_cast<std::uint8_t>(below(2) != 0 ? below(64) : 0);
                locks.hold[u] = static_cast<std::uint8_t>(locks.mask[u] & below(64));
                for (int k = 0; k < base::kKnobs; ++k)
                    locks.value[u][k] = static_cast<float>(below(100)) / 100.0f;
            }
            all.applyStepLocks(t, locks);
            if (some.takesStepLocks(t))
            {
                some.applyStepLocks(t, locks);
                ++applied;
            }
            else
                ++skipped;
        }
        both([](auto& bank) { bank.beginBlock(banktest::context(), false); });
        for (int t = 0; t < kUsed; ++t)
        {
            alignas(16) float a[2][base::kBlockFrames], b[2][base::kBlockFrames];
            for (int i = 0; i < base::kBlockFrames; ++i)
                a[0][i] = a[1][i] = b[0][i] = b[1][i] = static_cast<float>(below(2000) - 1000) / 1000.0f;
            all.processInsert(t, a[0], a[1]);
            some.processInsert(t, b[0], b[1]);
            wrong += ! std::equal(a[0], a[0] + base::kBlockFrames, b[0]) || ! std::equal(a[1], a[1] + base::kBlockFrames, b[1]);
            for (int u = 0; u < kInsertUnits; ++u)
            {
                const int s = insertSlot(t, u);
                wrong += all.lockMask(s) != some.lockMask(s) || all.latchMask(s) != some.latchMask(s) ||
                         all.glideMask(s) != some.glideMask(s);
                // What the skip rests on: a slot that is emptied keeps no lock.
                if (all.slot(s).pending() < 0)
                    wrong += (all.lockMask(s) | all.latchMask(s) | all.glideMask(s)) != 0;
            }
        }
        while (auto* e = all.takeReleased())
            delete e;
        while (auto* e = some.takeReleased())
            delete e;
        if (wrong != 0)
            FAIL("block " << block);
    }
    CHECK(skipped > 100);
    CHECK(applied > 1000);
}
