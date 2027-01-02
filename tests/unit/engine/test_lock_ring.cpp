// RING lock ends (engine/fx/FxSlotBank.h, fx/FxProcessor.h "RING"; after tristantinus's SP-16 APP): when an insert
// knob's RING lock ends, the running instance rings on as the tail with the locked values while a spare takes the live
// input at the knob values; no spare = the lock ends as STEP; a new throw fades an old tail out; a type change drops
// the spare and the tail; nothing of it allocates on the audio thread. A delay throw: MIX stored at 0 (no echo), the
// RING lock opens it to 1 for one step.
#include "FxBankTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/PatternData.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::FxStepLocks;
using engine::fxbank::insertSlot;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr int kTime = 0, kFeedback = 1, kMix = 5; // the insert delay's knobs (fx/effects/InsertDelay.h)

struct Rig
{
    FxSlotBank bank;
    int delay = -1, other = -1;
    static constexpr int track = 2, unit = 0;
    int s = insertSlot(track, unit);
    alignas(16) float l[N]{}, r[N]{};

    Rig()
    {
        banktest::build(bank);
        const auto types = bank.types(fx::SlotKind::Insert);
        for (std::size_t i = 0; i < types.size(); ++i)
            if (types[i] != nullptr && types[i]->id == "delay")
                delay = static_cast<int>(i);
            else if (types[i] != nullptr && types[i]->id == "filter")
                other = static_cast<int>(i);
        REQUIRE(delay >= 0);
        REQUIRE(other >= 0);
        bank.setType(s, delay);
        bank.setKnob(s, delay, kTime, 0.0f);     // 10 ms
        bank.setKnob(s, delay, kFeedback, 0.7f); // each echo 0.7 of the last
        bank.setKnob(s, delay, kMix, 0.0f);      // dry only: no echo on the live path
        silence(4);                              // activated
    }
    ~Rig()
    {
        while (auto* e = bank.takeReleased())
            delete e;
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    FxStepLocks lock(std::uint8_t ring, float mix = 1.0f, float feedback = -1.0f) const
    {
        FxStepLocks st;
        st.type[unit] = static_cast<std::int8_t>(delay);
        st.mask[unit] = static_cast<std::uint8_t>(1u << kMix);
        st.value[unit][kMix] = mix;
        if (feedback >= 0.0f)
        {
            st.mask[unit] = static_cast<std::uint8_t>(st.mask[unit] | 1u << kFeedback);
            st.value[unit][kFeedback] = feedback;
        }
        st.ring[unit] = static_cast<std::uint8_t>(ring & st.mask[unit]);
        return st;
    }
    FxStepLocks none() const
    {
        FxStepLocks st;
        st.type[unit] = static_cast<std::int8_t>(delay);
        return st;
    }
    // What the message thread does for spareWanted() (EngineBridge::serviceFx).
    bool provide()
    {
        const int want = bank.slot(s).spareWanted();
        if (want < 0)
            return false;
        auto e = bank.slot(s).makeInstance(want);
        auto* rejected = bank.adoptSpare(s, want, e.release());
        delete rejected;
        return rejected == nullptr;
    }
    // `blocks` blocks of the input (an impulse at the first sample of the first block when `impulse`); the peak out.
    float run(int blocks, bool impulse = false)
    {
        float peak = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            std::fill_n(l, N, 0.0f);
            std::fill_n(r, N, 0.0f);
            if (impulse && b == 0)
                l[0] = r[0] = 1.0f;
            bank.beginBlock(banktest::context(), false);
            bank.processInsert(track, l, r);
            for (int i = 0; i < N; ++i)
                peak = std::max({peak, std::abs(l[i]), std::abs(r[i])});
        }
        return peak;
    }
    void silence(int blocks) { run(blocks); }
    float param(int k) const { return bank.slot(s).shell(delay)->param(k); }

    // One throw: the RING lock plays (the spare is made when `spare`), an impulse goes in, the next step ends it.
    void throwOnce(bool spare)
    {
        bank.applyStepLocks(track, lock(1u << kMix));
        if (spare)
            REQUIRE(provide());
        run(3, true);
        bank.applyStepLocks(track, none());
    }
};
} // namespace

TEST_CASE("AUDIO OFF clears a live delay even if the input comes back one block later", "[fx][midi-chain]")
{
    Rig r;
    r.bank.setKnob(r.s, r.delay, kMix, 1.0f);
    r.silence(4);
    r.run(2, true); // the impulse has yet to reach the 10 ms delay tap
    auto ctx = banktest::context();
    ctx.midiTrackMask = 1u << r.track;
    r.bank.beginBlock(ctx, false);
    CHECK(r.bank.insertIdle(r.track));
    CHECK(r.run(30) == 0.0f);
    CHECK(r.run(30, true) > 0.05f);
}

TEST_CASE("AUDIO OFF ends the RING tail and keeps the delay ready for the next input", "[ring][midi-chain]")
{
    Rig r;
    r.throwOnce(true);
    auto& slot = r.bank.slot(r.s);
    REQUIRE(slot.ringing());
    const auto* live = slot.effect(r.delay);
    auto ctx = banktest::context();
    ctx.midiTrackMask = 1u << r.track;
    {
        base::rt::ScopedRealtimeThread rt;
        r.bank.beginBlock(ctx, false);
    }
    CHECK_FALSE(slot.ringing());
    CHECK(slot.hasSpare());
    CHECK(r.bank.insertIdle(r.track));
    CHECK(r.run(30) == 0.0f);
    CHECK(slot.effect(r.delay) == live);
    CHECK(r.param(kFeedback) == 0.7f);
    r.throwOnce(false);
    CHECK(r.run(30) > 0.05f);
}

TEST_CASE("lock ring: a delay throw rings on after its RING lock ends; the live path is at the knob value",
          "[locks][lockend][ring]")
{
    Rig r;
    CHECK(r.bank.slot(r.s).spareWanted() == -1);
    r.bank.applyStepLocks(r.track, r.lock(1u << kMix));
    CHECK(r.bank.slot(r.s).spareWanted() == r.delay); // the first RING lock asks for the spare
    REQUIRE(r.provide());
    CHECK(r.bank.slot(r.s).spareWanted() == -1);
    CHECK(r.bank.slot(r.s).hasSpare());
    r.run(3, true);
    const auto* thrown = r.bank.slot(r.s).effect(r.delay);

    r.bank.applyStepLocks(r.track, r.none()); // the lock ends
    REQUIRE(r.bank.slot(r.s).ringing());
    CHECK_FALSE(r.bank.slot(r.s).hasSpare());
    CHECK(r.param(kMix) == 0.0f);                          // the live path: the knob, at once (no glide)
    CHECK(r.bank.glideMask(r.s) == 0u);
    CHECK(r.bank.slot(r.s).tail().param(kMix) == 1.0f);   // the tail: the locked value
    CHECK(r.bank.slot(r.s).tail().effect() == thrown);    // the instance that took the throw
    CHECK(r.bank.slot(r.s).effect(r.delay) != thrown);     // the spare runs on
    CHECK(r.bank.slot(r.s).shell(r.delay)->effect() == r.bank.slot(r.s).effect(r.delay));
    CHECK(r.run(30) > 0.05f); // its echoes go on (0.7 per 10 ms)
    CHECK_FALSE(r.bank.insertIdle(r.track));

    // It rings until it has stayed under −90 dBFS for 0.25 s, then it is the spare again.
    int blocks = 0;
    while (r.bank.slot(r.s).ringing() && blocks < 2000)
    {
        r.silence(1);
        ++blocks;
    }
    CHECK_FALSE(r.bank.slot(r.s).ringing());
    CHECK(blocks > static_cast<int>(0.25 * 44100.0 / N));
    CHECK(r.bank.slot(r.s).hasSpare());
    CHECK(r.bank.slot(r.s).spareWanted() == -1);
    CHECK(r.run(8) == 0.0f); // MIX 0: nothing left

    // The next throw uses it: no new instance is needed.
    r.throwOnce(false);
    CHECK(r.bank.slot(r.s).ringing());
    CHECK(r.bank.slot(r.s).tail().effect() != r.bank.slot(r.s).effect(r.delay));
    CHECK(r.run(30) > 0.05f);
}

TEST_CASE("lock ring: without a spare a RING lock ends as STEP; STEP and LATCH have no tail", "[locks][lockend][ring]")
{
    SECTION("the first throw, before the spare is made")
    {
        Rig r;
        r.throwOnce(false);
        CHECK_FALSE(r.bank.slot(r.s).ringing());
        CHECK(r.bank.glideMask(r.s) == (1u << kMix)); // a STEP end: MIX glides back
        r.silence(FxSlotBank::kGlideBlocks);
        CHECK(r.param(kMix) == 0.0f);
        CHECK(r.run(30) == 0.0f); // the echoes are cut
        CHECK(r.bank.slot(r.s).spareWanted() == r.delay); // still wanted: the next throw has it
    }
    SECTION("a second RING lock ends while the first one's tail rings")
    {
        Rig r;
        // MIX and FEEDBACK RING-locked; the next step keeps FEEDBACK only, the one after ends it too.
        r.bank.applyStepLocks(r.track, r.lock(1u << kMix | 1u << kFeedback, 1.0f, 0.9f));
        REQUIRE(r.provide());
        r.run(2, true);
        FxStepLocks feedbackOnly = r.lock(1u << kFeedback, 1.0f, 0.9f);
        feedbackOnly.mask[r.unit] = 1u << kFeedback;
        feedbackOnly.ring[r.unit] = 1u << kFeedback;
        r.bank.applyStepLocks(r.track, feedbackOnly); // MIX ends: the tail takes the throw
        REQUIRE(r.bank.slot(r.s).ringing());
        const auto* tail = r.bank.slot(r.s).tail().effect();
        r.run(2);
        r.bank.applyStepLocks(r.track, r.none()); // FEEDBACK ends: no spare (the tail rings) → STEP
        CHECK(r.bank.slot(r.s).ringing());
        CHECK(r.bank.slot(r.s).tail().effect() == tail);
        CHECK(r.bank.glideMask(r.s) == (1u << kFeedback));
        CHECK(r.bank.effective(r.s, kFeedback) == 0.7f);
    }
    SECTION("STEP and LATCH locks end without a tail")
    {
        Rig r;
        r.bank.applyStepLocks(r.track, r.lock(0));
        CHECK(r.bank.slot(r.s).spareWanted() == -1);
        r.run(3, true);
        r.bank.applyStepLocks(r.track, r.none());
        CHECK_FALSE(r.bank.slot(r.s).ringing());
        CHECK(r.bank.glideMask(r.s) == (1u << kMix));
    }
}

TEST_CASE("lock ring: a new RING throw fades the old tail out, which frees the spare for it", "[locks][lockend][ring]")
{
    Rig r;
    r.bank.setKnob(r.s, r.delay, kFeedback, 1.0f); // a tail that would never fall silent
    r.throwOnce(true);
    REQUIRE(r.bank.slot(r.s).ringing());
    r.run(20);
    r.bank.applyStepLocks(r.track, r.lock(1u << kMix)); // the next pass's throw: the old tail fades (5 ms)
    CHECK(r.bank.slot(r.s).ringing());
    r.run(5); // 320 frames > 5 ms at 44.1 kHz
    CHECK_FALSE(r.bank.slot(r.s).ringing());
    CHECK(r.bank.slot(r.s).hasSpare());
    r.run(2, true);
    r.bank.applyStepLocks(r.track, r.none());
    CHECK(r.bank.slot(r.s).ringing()); // handed over again
}

TEST_CASE("lock ring: every released instance is handed back, whichever slots let go and however often it is asked",
          "[locks][lockend][ring]")
{
    Rig r;
    // The spares of tracks from..to, let go by a type change of their slots.
    const auto letGo = [&r](int from, int to) {
        std::vector<const fx::EffectBase*> spares;
        for (int t = from; t <= to; ++t)
        {
            const int slot = insertSlot(t, Rig::unit);
            r.bank.setType(slot, r.delay);
            for (int block = 0; block < 4; ++block)
            {
                r.bank.beginBlock(banktest::context(), false);
                r.bank.processInsert(t, r.l, r.r);
            }
            r.bank.applyStepLocks(t, r.lock(1u << kMix));
            REQUIRE(r.bank.slot(slot).spareWanted() == r.delay);
            auto e = r.bank.slot(slot).makeInstance(r.delay);
            spares.push_back(e.get());
            REQUIRE(r.bank.adoptSpare(slot, r.delay, e.release()) == nullptr);
        }
        CHECK(r.bank.takeReleased() == nullptr); // asked in every block, long before there is one
        for (int t = from; t <= to; ++t)
            r.bank.setType(insertSlot(t, Rig::unit), r.other);
        return spares;
    };
    const auto collect = [&r] {
        std::vector<const fx::EffectBase*> out;
        while (auto* e = r.bank.takeReleased())
        {
            out.push_back(e);
            delete e;
        }
        return out;
    };
    for (const auto& [from, to] : {std::pair {4, 6}, std::pair {15, 15}, std::pair {0, 1}})
    {
        const auto spares = letGo(from, to);
        const auto out = collect();
        CHECK(out.size() == spares.size());
        for (const auto* e : spares)
            CHECK(std::find(out.begin(), out.end(), e) != out.end());
        CHECK(r.bank.takeReleased() == nullptr);
    }
}

TEST_CASE("lock ring: a type change drops the spare and the tail", "[locks][lockend][ring]")
{
    SECTION("the spare")
    {
        Rig r;
        r.bank.applyStepLocks(r.track, r.lock(1u << kMix));
        REQUIRE(r.provide());
        REQUIRE(r.bank.slot(r.s).hasSpare());
        r.bank.setType(r.s, r.other);
        CHECK_FALSE(r.bank.slot(r.s).hasSpare());
        CHECK(r.bank.slot(r.s).spareWanted() == -1);
        auto* released = r.bank.takeReleased();
        CHECK(released != nullptr);
        delete released;
    }
    SECTION("the tail")
    {
        Rig r;
        r.throwOnce(true);
        REQUIRE(r.bank.slot(r.s).ringing());
        const auto* tail = r.bank.slot(r.s).tail().effect();
        r.bank.setType(r.s, r.other);
        r.run(5); // it fades out over 5 ms and leaves
        CHECK_FALSE(r.bank.slot(r.s).ringing());
        CHECK_FALSE(r.bank.slot(r.s).hasSpare()); // not kept for the new type
        bool out = false;
        while (auto* e = r.bank.takeReleased())
        {
            out = out || e == tail;
            delete e;
        }
        CHECK(out);
        // A step without locks on the new type hands nothing over.
        FxStepLocks st;
        st.type[r.unit] = static_cast<std::int8_t>(r.other);
        r.bank.applyStepLocks(r.track, st);
        CHECK_FALSE(r.bank.slot(r.s).ringing());
    }
    SECTION("a spare made for the old type is not taken")
    {
        Rig r;
        r.bank.applyStepLocks(r.track, r.lock(1u << kMix));
        auto* e = r.bank.slot(r.s).makeInstance(r.delay).release();
        r.bank.setType(r.s, r.other);
        auto* rejected = r.bank.adoptSpare(r.s, r.delay, e);
        CHECK(rejected == e);
        CHECK_FALSE(r.bank.slot(r.s).hasSpare());
        delete rejected;
    }
}

TEST_CASE("lock ring: BYPASS does not cut the tail", "[locks][lockend][ring]")
{
    Rig r;
    r.throwOnce(true);
    REQUIRE(r.bank.slot(r.s).ringing());
    r.bank.setBypass(r.s, true);
    r.run(4); // the bypass crossfade
    CHECK(r.run(20) > 0.05f);
}

TEST_CASE("lock ring: nothing of RING allocates on the audio thread", "[locks][lockend][ring][rt]")
{
    struct Restore
    {
        ~Restore() { base::rt::setAbortOnViolation(true); }
    } restore;
    base::rt::setAbortOnViolation(false); // counted, not fatal
    Rig r;
    std::unique_ptr<fx::EffectBase> spare = r.bank.slot(r.s).makeInstance(r.delay); // the message thread's part
    const auto before = base::rt::violationCount();
    bool asked = false, handed = false, rang = false, back = false, dropped = false;
    {
        base::rt::ScopedRealtimeThread rt;
        r.bank.applyStepLocks(r.track, r.lock(1u << kMix)); // asks for the spare
        asked = r.bank.slot(r.s).spareWanted() == r.delay;
        handed = r.bank.adoptSpare(r.s, r.delay, spare.get()) == nullptr;
        r.run(3, true);
        r.bank.applyStepLocks(r.track, r.none()); // hands over
        rang = r.bank.slot(r.s).ringing() && r.run(30) > 0.05f;
        r.bank.applyStepLocks(r.track, r.lock(1u << kMix)); // a new throw: the tail fades out, the spare is back
        r.run(5);
        back = r.bank.slot(r.s).hasSpare();
        r.run(2, true);
        r.bank.applyStepLocks(r.track, r.none());
        r.run(4);
        r.bank.setType(r.s, r.other); // drops the tail
        r.run(8);
        dropped = ! r.bank.slot(r.s).ringing();
    }
    if (handed)
        (void) spare.release(); // the bank owns it now (freed through takeReleased or its destructor)
    CHECK(asked);
    CHECK(handed);
    CHECK(rang);
    CHECK(back);
    CHECK(dropped);
    CHECK(base::rt::violationCount() == before);
}

TEST_CASE("lock ring: in the engine the bridge makes the spare the first throw asks for", "[locks][lockend][ring][engine]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto b = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto& bank = e->fx();
    const int track = 2, s = insertSlot(track, 0);
    int delay = -1;
    const auto types = bank.types(fx::SlotKind::Insert);
    for (std::size_t i = 0; i < types.size(); ++i)
        if (types[i] != nullptr && types[i]->id == "delay")
            delay = static_cast<int>(i);
    REQUIRE(delay >= 0);
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setType(s, delay);
        bank.setKnob(s, delay, kMix, 0.0f);
    }
    model::Pattern p;
    for (int step = 0; step < 16; ++step)
        p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    p.setLock({0, static_cast<std::uint8_t>(track), model::fxLockSlot(0, kMix), 1.0, model::LockChange::Ring});
    REQUIRE(b->installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(p),
                          &engine::seq::destroyPattern));

    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<const float*, 2> in {l.data(), r.data()};
    const auto block = [&] {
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
        b->collect(); // the message thread: services the spare
    };
    block();
    block();
    {
        base::rt::ScopedRealtimeThread rt;
        e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    }
    bool spare = false, rang = false;
    for (int k = 0; k < 400 && ! rang; ++k) // step 2 starts about 86 blocks in
    {
        block();
        spare = spare || bank.slot(s).hasSpare();
        rang = bank.slot(s).ringing();
    }
    CHECK(spare);
    CHECK(rang);
    CHECK(bank.slot(s).shell(delay)->param(kMix) == 0.0f);
    CHECK(bank.slot(s).tail().param(kMix) == 1.0f);
    b.reset();
    e.reset();
}
