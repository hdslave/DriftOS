// FX sleep and echoes (fx/FxProcessor.*): a slot whose effect still has a repeat or a tail to play does not fall asleep
// in the silence before it. The built-in delays declare their longest repeat as the quiet window; a PLUGIN slot waits
// for the hosted effect's reported tail (or the longest built-in delay when it reports none).
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/Knobs.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>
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

// One block of a 0.5 sine burst into the slot, then silence; the blocks whose output peak passes 0.01, and whether the
// slot ever fell asleep before `untilBlock`.
struct Run
{
    std::vector<int> loud;
    int firstAsleep = -1;
};

Run burst(fx::FxProcessor& slot, int blocks)
{
    Run run;
    const auto ctx = context();
    for (int b = 0; b < 8; ++b)
    {
        float l[N]{}, r[N]{};
        slot.process(l, r, ctx);
    }
    for (int b = 0; b < blocks; ++b)
    {
        float l[N]{}, r[N]{};
        if (b == 0)
            for (int i = 0; i < N; ++i)
                l[i] = r[i] = 0.5f * std::sin(0.3f * static_cast<float>(i));
        slot.process(l, r, ctx);
        float peak = 0.0f;
        for (int i = 0; i < N; ++i)
            peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
        if (peak > 0.01f && b > 0)
            run.loud.push_back(b);
        if (run.firstAsleep < 0 && slot.asleep())
            run.firstAsleep = b;
    }
    return run;
}

int blocksOf(double ms)
{
    return static_cast<int>(ms * kFs / 1000.0 / N);
}

bool loudNear(const Run& run, int block, int tolerance = 4)
{
    return std::any_of(run.loud.begin(), run.loud.end(), [&](int b) { return std::abs(b - block) <= tolerance; });
}

// A hosted effect that plays its input back once, `delay` frames later, and reports `tail`.
struct Echo final : fx::HostedEffect
{
    explicit Echo(int delayFrames, int tailFrames) : delay(delayFrames), tail(tailFrames), ring(delayFrames, 0.0f) {}
    int delay, tail, latency = 0;
    std::vector<float> ring;
    int at = 0;
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        for (int i = 0; i < N; ++i)
        {
            const float in = 0.5f * (l[i] + r[i]);
            l[i] = r[i] = ring[static_cast<std::size_t>(at)];
            ring[static_cast<std::size_t>(at)] = in;
            at = (at + 1) % delay;
        }
    }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return latency; }
    int tailFrames() const noexcept override { return tail; }
    void drop(const fx::ProcessContext&) noexcept override {}
};
} // namespace

TEST_CASE("fx sleep: a long built-in delay keeps its repeats after the input stops", "[fx][sleep]")
{
    struct Case
    {
        const char* id;
        fx::SlotKind kind;
        float timeV; // knob 0 (TAPE ECHO is in SYNC by default: 1 BAR, 2 s at 120 BPM)
    };
    const Case cases[] = {
        {"delayBus", fx::SlotKind::Send, (2000.0f - 10.0f) / 3990.0f}, // SEND DELAY, free time 2 s
        {"delay", fx::SlotKind::Insert, 1.0f},                         // DELAY insert at its 1000 ms maximum
        {"tapeecho", fx::SlotKind::Insert, 1.0f},
    };
    for (const auto& c : cases)
    {
        INFO(c.id);
        const auto* d = fx::EffectRegistry::builtin().find(c.id);
        REQUIRE(d);
        auto run = [&](bool sleep) {
            fx::FxProcessor slot;
            slot.build(c.kind, {&d, 1});
            REQUIRE(slot.prepare(kFs, N));
            slot.setSleepWhenSilent(sleep);
            slot.setParam(0, 0, c.timeV);
            slot.setParam(0, 1, 0.2f); // feedback: the repeats die away within the run
            slot.setParam(0, 5, 1.0f); // mix
            slot.requestType(0);
            auto r = burst(slot, blocksOf(30000.0));
            return std::pair{r, slot.asleep()};
        };
        const auto [awake, awakeAsleep] = run(false);
        REQUIRE(awake.loud.size() >= 2);
        const int first = awake.loud.front();
        REQUIRE(first > fx::FxProcessor::kSleepBlocks); // the gap before the first repeat is longer than 0.5 s
        const auto [slept, asleep] = run(true);
        CHECK(loudNear(slept, first, 0));
        const auto second = std::find_if(awake.loud.begin(), awake.loud.end(), [&](int b) { return b > first + 20; });
        REQUIRE(second != awake.loud.end());
        CHECK(loudNear(slept, *second, 0));
        CHECK((slept.firstAsleep < 0 || slept.firstAsleep > *second)); // no sleep while repeats are due
        CHECK(asleep);                                                 // and it still sleeps once they have died away
        CHECK_FALSE(awakeAsleep);
    }
}

TEST_CASE("fx sleep: a 450 ms delay still sleeps between bursts", "[fx][sleep]")
{
    const auto* d = fx::EffectRegistry::builtin().find("delayBus");
    REQUIRE(d);
    fx::FxProcessor slot;
    slot.build(fx::SlotKind::Send, {&d, 1});
    REQUIRE(slot.prepare(kFs, N));
    slot.setSleepWhenSilent(true);
    slot.setParam(0, 0, (450.0f - 10.0f) / 3990.0f);
    slot.setParam(0, 1, 0.0f);
    slot.setParam(0, 5, 1.0f);
    slot.requestType(0);
    const auto run = burst(slot, blocksOf(10000.0));
    CHECK(loudNear(run, blocksOf(450.0)));
    CHECK(slot.asleep());
}

TEST_CASE("fx sleep: a PLUGIN slot waits for the hosted effect's tail", "[fx][sleep][plugin]")
{
    const int delayFrames = static_cast<int>(1.5 * kFs);
    struct Case
    {
        int tail;
        bool echoes;
        bool sleeps;
        int latency = 0;
    };
    const Case cases[] = {
        {-1, true, true},                         // no tail reported: the 4 s fallback covers the 1.5 s repeat
        {delayFrames, true, true},                // reported tail
        {delayFrames / 2, true, true, delayFrames / 2}, // the echo is later than the tail alone
        {fx::EffectBase::kNeverQuiet, true, false}, // infinite tail: never asleep
        {0, false, true},                         // a plug-in that reports no tail is taken at its word
    };
    for (const auto& c : cases)
    {
        INFO("tail " << c.tail);
        fx::FxProcessor slot;
        const auto list = fx::listFor(fx::EffectRegistry::builtin(), fx::SlotKind::Insert);
        slot.build(fx::SlotKind::Insert, list);
        REQUIRE(slot.prepare(kFs, N));
        slot.setSleepWhenSilent(true);
        const int t = fx::typeIndexOf(list, "plugin");
        REQUIRE(t >= 0);
        slot.requestType(t);
        slot.setParam(t, fx::effects::Plugin::kMix, 1.0f);
        auto* plugin = static_cast<fx::effects::Plugin*>(slot.effect(t));
        REQUIRE(plugin != nullptr);
        Echo echo(delayFrames, c.tail);
        echo.latency = c.latency;
        plugin->setNode(&echo);
        const int at = delayFrames / N;
        const auto run = burst(slot, blocksOf(12000.0));
        CHECK(loudNear(run, at) == c.echoes);
        CHECK(slot.asleep() == c.sleeps);
        plugin->setNode(nullptr);
    }
}

TEST_CASE("fx sleep: EFFECTS REST BELOW lets an effect rest under a faint hiss, and OFF does not", "[fx][sleep]")
{
    const auto* d = fx::EffectRegistry::builtin().find("delay");
    REQUIRE(d);
    const auto ctx = context();
    // Alternating samples at `level`: blocks until the slot is asleep, −1 if it never is.
    const auto blocksToSleep = [&](fx::FxProcessor& slot, float level) {
        for (int b = 0; b < 4000; ++b)
        {
            float l[N], r[N];
            for (int i = 0; i < N; ++i)
                l[i] = r[i] = i % 2 == 0 ? level : -level;
            slot.process(l, r, ctx);
            if (slot.asleep())
                return b;
        }
        return -1;
    };
    const auto open = [&](fx::FxProcessor& slot, float rest) {
        slot.build(fx::SlotKind::Insert, {&d, 1});
        REQUIRE(slot.prepare(kFs, N));
        slot.setSleepWhenSilent(true);
        slot.setRestLevel(rest);
        slot.setParam(0, 1, 0.0f); // no feedback
        slot.requestType(0);
    };
    for (const auto& [rest, hiss, sleeps] :
         {std::tuple {0.0f, 1.0e-5f, false}, {0.0f, 0.5e-7f, true}, {1.0e-4f, 3.0e-5f, true}, {1.0e-4f, 3.0e-4f, false}})
    {
        CAPTURE(rest, hiss);
        fx::FxProcessor slot;
        open(slot, rest);
        CHECK((blocksToSleep(slot, hiss) >= 0) == sleeps);
    }

    // It wakes in the block of the first louder sample, wherever that is in the block, and OFF wakes it too.
    fx::FxProcessor slot;
    open(slot, 1.0e-4f);
    REQUIRE(blocksToSleep(slot, 3.0e-5f) >= 0);
    float l[N] {}, r[N] {};
    r[N - 1] = 0.5f;
    slot.process(l, r, ctx);
    CHECK_FALSE(slot.asleep());
    REQUIRE(blocksToSleep(slot, 3.0e-5f) >= 0);
    slot.setRestLevel(0.0f);
    std::fill_n(l, N, 3.0e-5f);
    std::fill_n(r, N, 3.0e-5f);
    slot.process(l, r, ctx);
    CHECK_FALSE(slot.asleep());
}

TEST_CASE("fx sleep: with a raised rest level a compressor's release ends before the slot rests", "[fx]")
{
    const auto* d = fx::EffectRegistry::builtin().find("compressor");
    REQUIRE(d);
    const auto ctx = context();
    // The peak of a quiet block after a loud second and `seconds` of hiss.
    const auto hit = [&](bool sleeps, double seconds, bool& slept) {
        fx::FxProcessor slot;
        slot.build(fx::SlotKind::Insert, {&d, 1});
        REQUIRE(slot.prepare(kFs, N));
        slot.setSleepWhenSilent(sleeps);
        slot.setRestLevel(1.0e-4f);                                            // -80 dB
        for (const auto& [k, v] : {std::pair{0, 0.2f}, {1, 1.0f}, {2, 0.0f}, {3, 0.5f}, {5, 1.0f}}) // release: 2 s
            slot.setParam(0, k, v);
        slot.requestType(0);
        const auto run = [&](int blocks, float level) {
            float peak = 0.0f;
            for (int b = 0; b < blocks; ++b)
            {
                float l[N], r[N];
                for (int i = 0; i < N; ++i)
                    l[i] = r[i] = level * std::sin(0.3f * static_cast<float>(i + b * N));
                slot.process(l, r, ctx);
                peak = *std::max_element(l, l + N);
            }
            return peak;
        };
        run(static_cast<int>(kFs / N), 0.9f);
        run(static_cast<int>(seconds * kFs / N), 5.0e-5f); // hiss: -86 dB
        slept = slot.asleep();
        return run(1, 0.01f);
    };
    bool slept = false, never = false;
    const float early = hit(true, 1.0, slept), earlyAwake = hit(false, 1.0, never);
    CHECK_FALSE(slept);
    CHECK(early == earlyAwake);
    CHECK(early < 0.7f * hit(false, 30.0, never)); // the release was still going
    const float late = hit(true, 30.0, slept);
    CHECK(slept);
    CHECK(late == Catch::Approx(hit(false, 30.0, never)).epsilon(0.02));
}

TEST_CASE("fx sleep: with a raised rest level DYNAMIC EQ rests under hiss", "[fx]")
{
    const auto* d = fx::EffectRegistry::builtin().find("dynamiceq");
    REQUIRE(d);
    const auto ctx = context();
    for (const float level : {0.0f, 1.0e-4f})
    {
        CAPTURE(level);
        fx::FxProcessor slot;
        slot.build(fx::SlotKind::Insert, {&d, 1});
        REQUIRE(slot.prepare(kFs, N));
        slot.setSleepWhenSilent(true);
        slot.setRestLevel(level);
        for (const auto& p : fx::kDynamicEqParamSet.params) // a bare slot has every control at 0: bands at 20 Hz
            slot.setParam(0, p.k, p.defInsert);
        slot.requestType(0);
        const auto run = [&](int blocks, float peak) {
            for (int b = 0; b < blocks; ++b)
            {
                float l[N], r[N];
                for (int i = 0; i < N; ++i)
                    l[i] = r[i] = peak * std::sin(0.3f * static_cast<float>(i + b * N));
                slot.process(l, r, ctx);
            }
        };
        run(20, 0.5f);
        CHECK_FALSE(slot.asleep());
        run(static_cast<int>(5.0 * kFs / N), 5.0e-5f); // hiss: -86 dB
        CHECK(slot.asleep() == (level > 0.0f));
        run(1, 0.5f);
        CHECK_FALSE(slot.asleep());
    }
}
