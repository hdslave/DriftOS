// FX sleep and BYPASS (fx/FxProcessor.*): a bypassed Insert still runs its effect (stock InsertProcessorFull, so that
// un-bypassing it sounds as if it had never stopped), but once both its input and the effect's own output are quiet it
// may sleep like an active slot. The bypass hides the effect's output, so that output is measured before the crossfade:
// a bypassed delay with repeats still inside never sleeps through them.
#include "fx/EffectRegistry.h"
#include "fx/FxProcessor.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kFs = 44100.0;

fx::ProcessContext context()
{
    fx::ProcessContext c{kFs, 120.0, false, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

void fill(float* l, float* r, float amp)
{
    for (int i = 0; i < N; ++i)
        l[i] = r[i] = amp * std::sin(0.3f * static_cast<float>(i));
}

int blocksOf(double ms)
{
    return static_cast<int>(ms * kFs / 1000.0 / N);
}

struct Slot
{
    fx::FxProcessor p;
    Slot(const char* id, bool sleep, fx::SlotKind kind = fx::SlotKind::Insert)
    {
        const auto* d = fx::EffectRegistry::builtin().find(id);
        REQUIRE(d);
        p.build(kind, {&d, 1});
        REQUIRE(p.prepare(kFs, N));
        p.setSleepWhenSilent(sleep);
    }
    // One block: `amp` of the sine in (0 = silence); the output appended to `out`.
    void block(float amp, std::vector<float>* out = nullptr)
    {
        float l[N]{}, r[N]{};
        if (amp != 0.0f)
            fill(l, r, amp);
        p.process(l, r, context());
        if (out)
            out->insert(out->end(), l, l + N);
    }
};
} // namespace

TEST_CASE("fx sleep: a bypassed insert sleeps once its input is quiet", "[fx][sleep][bypass]")
{
    for (const char* id : {"chorus", "phaser", "flanger", "compressor"})
    {
        INFO(id);
        Slot s(id, true);
        s.p.requestType(0);
        for (int b = 0; b < 16; ++b)
            s.block(0.5f);
        s.p.setBypass(true);
        for (int b = 0; b < blocksOf(200.0); ++b) // signal through the bypass: the effect keeps running
            s.block(0.5f);
        CHECK_FALSE(s.p.asleep());
        for (int b = 0; b < fx::FxProcessor::kSleepBlocks + blocksOf(1000.0); ++b)
            s.block(0.0f);
        CHECK(s.p.asleep());
        s.block(0.5f); // the first louder input wakes it
        CHECK_FALSE(s.p.asleep());
        for (int b = 0; b < fx::FxProcessor::kSleepBlocks + blocksOf(1000.0); ++b)
            s.block(0.0f);
        REQUIRE(s.p.asleep());
        s.p.setBypass(false); // and so does un-bypassing it
        CHECK_FALSE(s.p.asleep());
    }
}

TEST_CASE("fx sleep: a bypassed delay does not sleep through the repeats inside it", "[fx][sleep][bypass]")
{
    // One burst into DELAY, bypassed right after it; un-bypassed while repeats are still circulating. With sleep on
    // the output must be exactly the output with sleep off: the bypassed slot may not freeze the repeats.
    const auto kind = GENERATE(fx::SlotKind::Insert, fx::SlotKind::Send);
    const bool send = kind == fx::SlotKind::Send;
    auto run = [&](bool sleep, int unbypassAt, int& firstAsleep) {
        Slot s(send ? "delayBus" : "delay", sleep, kind);
        s.p.setParam(0, 0, 0.4f);  // time
        s.p.setParam(0, 1, 0.5f);  // feedback: each repeat at half the level of the one before
        s.p.setParam(0, 5, 1.0f);  // mix
        s.p.requestType(0);
        for (int b = 0; b < 8; ++b)
            s.block(0.0f);
        std::vector<float> out;
        firstAsleep = -1;
        const int total = unbypassAt + blocksOf(3000.0);
        for (int b = 0; b < total; ++b)
        {
            if (b == 2)
                s.p.setBypass(true);
            if (b == unbypassAt)
                s.p.setBypass(false);
            s.block(b == 0 ? 0.5f : 0.0f, &out);
            if (firstAsleep < 0 && s.p.asleep())
                firstAsleep = b;
        }
        return out;
    };
    int never = 0;
    const int unbypassAt = blocksOf(send ? 5000.0 : 2500.0); // past each delay's quiet window
    const auto awake = run(false, unbypassAt, never);
    // repeats are still due after the un-bypass, or this test checks nothing
    float after = 0.0f;
    for (std::size_t i = static_cast<std::size_t>(unbypassAt) * N + 4 * N; i < awake.size(); ++i)
        after = std::max(after, std::fabs(awake[i]));
    REQUIRE(after > 0.001f);
    int firstAsleep = 0;
    const auto slept = run(true, unbypassAt, firstAsleep);
    REQUIRE(slept.size() == awake.size());
    float diff = 0.0f;
    for (std::size_t i = 0; i < awake.size(); ++i)
        diff = std::max(diff, std::fabs(awake[i] - slept[i]));
    CHECK(diff == 0.0f);
    CHECK(firstAsleep < 0);
}

TEST_CASE("fx sleep: a bypassed delay sleeps once its repeats have died away", "[fx][sleep][bypass]")
{
    // The same delay, left bypassed until the repeats are far below −120 dBFS: it sleeps, and un-bypassing it then and
    // playing a second burst sounds the same as with sleep off (to within the frozen −120 dBFS residue).
    auto run = [](bool sleep, bool& sleptWhileBypassed) {
        Slot s("delay", sleep);
        s.p.setParam(0, 0, 0.4f);
        s.p.setParam(0, 1, 0.3f);
        s.p.setParam(0, 5, 1.0f);
        s.p.requestType(0);
        for (int b = 0; b < 8; ++b)
            s.block(0.0f);
        s.block(0.5f);
        s.p.setBypass(true);
        sleptWhileBypassed = false;
        for (int b = 0; b < blocksOf(20000.0); ++b)
        {
            s.block(0.0f);
            sleptWhileBypassed = sleptWhileBypassed || s.p.asleep();
        }
        s.p.setBypass(false);
        std::vector<float> out;
        for (int b = 0; b < blocksOf(3000.0); ++b)
            s.block(b == 20 ? 0.5f : 0.0f, &out);
        return out;
    };
    bool unused = false, slept = false;
    const auto awake = run(false, unused);
    const auto asleep = run(true, slept);
    CHECK_FALSE(unused);
    CHECK(slept);
    REQUIRE(awake.size() == asleep.size());
    float diff = 0.0f, peak = 0.0f;
    for (std::size_t i = 0; i < awake.size(); ++i)
    {
        diff = std::max(diff, std::fabs(awake[i] - asleep[i]));
        peak = std::max(peak, std::fabs(awake[i]));
    }
    CHECK(peak > 0.1f);
    CHECK(diff < 1.0e-5f);
}
