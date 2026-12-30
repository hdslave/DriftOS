// The effect contract, run for every registered effect × supported slot ×
// 44.1/48/96 kHz: no allocation after prepare (APP_RT_CHECKS aborts), kClearState + reset is bit-equal to a fresh
// instance, no NaN/Inf from ±1 noise at parameters 0, 1 and seeded random, declared latency = measured impulse delay,
// deterministic, parameter ids resolve (insert ParamSpecs lockable, bus ones not), bytes per instance reported.
// A new effect is picked up from the registry with no edit here.
#include "unit/fx/FxTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "fx/FxShell.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Effects.h"
#include "fx/effects/GainTest.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <string_view>
#include <vector>

using namespace ::fx;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr std::string_view kAllFlags[] = {kTestEffectFlag, "fx.tremolo"};

std::vector<float> run(EffectBase& e, const std::vector<float>& inL, const std::vector<float>& inR, double fs)
{
    const int blocks = static_cast<int>(inL.size()) / N;
    std::vector<float> out(inL.size() * 2);
    ProcessContext ctx{fs, 120.0, true, 0u, {}, 0};
    ctx.triggerOffset.fill(-1);
    alignas(16) float l[N], r[N];
    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
    {
        std::memcpy(l, inL.data() + b * N, sizeof l);
        std::memcpy(r, inR.data() + b * N, sizeof r);
        e.process(l, r, ctx);
        std::memcpy(out.data() + 2 * b * N, l, sizeof l);
        std::memcpy(out.data() + (2 * b + 1) * N, r, sizeof r);
    }
    return out;
}

std::vector<float> noise(int n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(static_cast<std::size_t>(n));
    for (auto& x : v)
        x = d(rng);
    return v;
}

bool finite(const std::vector<float>& v)
{
    for (float x : v)
        if (! std::isfinite(x))
            return false;
    return true;
}

void setAll(EffectBase& e, const EffectDescriptor& d, float v)
{
    for (int k = 0; k < base::kEffectKnobs; ++k)
        if (k < base::kKnobs || ! d.params[static_cast<std::size_t>(k)].empty())
            e.setParam(k, v);
}
} // namespace

TEST_CASE("fx.contract: every registered effect in every slot kind and sample rate", "[fx][contract]")
{
    const auto& reg = EffectRegistry::builtin();
    REQUIRE(reg.find("none") != nullptr);
    REQUIRE(reg.find("gainTest") != nullptr);
    const auto ids = fxtest::builtinIds();
    for (const auto& d : reg.all())
    {
        INFO("effect " << d.id);
        CHECK(validateDescriptor(d, ids).empty());
        for (auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
        {
            if (! allows(d.slots, kind))
                continue;
            for (auto prefix : slotPrefixes(kind))
                for (std::size_t k = 0; k < d.params.size(); ++k)
                    if (const auto p = d.params[k]; ! p.empty())
                    {
                        const auto* s = fxtest::rows().find(slotParamId(prefix, p));
                        REQUIRE(s != nullptr);
                        CHECK(s->lockable == (kind == SlotKind::Insert && k < base::kKnobs));
                    }
            for (double fs : {44100.0, 48000.0, 96000.0})
            {
                INFO("fs " << fs);
                const std::size_t heap0 = fxtest::heapInUse();
                auto fresh = d.create();
                auto e = d.create();
                fresh->prepare(fs, N);
                e->prepare(fs, N);
                const std::size_t bytes = (fxtest::heapInUse() - heap0) / 2;
                std::printf("fx.contract: %s %s %.0f Hz: %zu bytes per instance\n", std::string(d.id).c_str(),
                            kind == SlotKind::Insert ? "insert" : (kind == SlotKind::Send ? "send" : "master"), fs,
                            bytes);
                const int blocks = 32;
                const auto inL = noise(blocks * N, 1), inR = noise(blocks * N, 2);
                // no NaN/Inf at 0, 1 and random parameters (each run under the RT check)
                for (float v : {0.0f, 1.0f})
                {
                    setAll(*e, d, v);
                    CHECK(finite(run(*e, inL, inR, fs)));
                }
                std::mt19937 rng(7);
                std::uniform_real_distribution<float> u(0.0f, 1.0f);
                for (int k = 0; k < 6; ++k)
                    e->setParam(k, u(rng));
                CHECK(finite(run(*e, inL, inR, fs)));
                // kClearState + reset = a fresh instance (same parameters)
                setAll(*e, d, 0.5f);
                setAll(*fresh, d, 0.5f);
                e->setOption(kClearState, 1);
                setAll(*e, d, 0.5f);
                e->reset();
                fresh->reset();
                const auto a = run(*e, inL, inR, fs), b = run(*fresh, inL, inR, fs);
                CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0); // deterministic too
                // declared latency = measured: first output sample of an impulse at its declared position
                auto lat = d.create();
                lat->prepare(fs, N);
                setAll(*lat, d, 0.5f);
                lat->reset();
                std::vector<float> imp(static_cast<std::size_t>(8 * N), 0.0f);
                imp[0] = 1.0f;
                const auto y = run(*lat, imp, imp, fs);
                int first = -1;
                for (int i = 0; i < 8 * N && first < 0; ++i)
                {
                    const int blk = i / N, off = i % N;
                    if (y[static_cast<std::size_t>(2 * blk * N + off)] != 0.0f)
                        first = i;
                }
                // The delays and the reverb (their mix laws, FX-624/828): the wet signal is an echo by design, so the
                // impulse appears at the effect's delay (beyond these 8 blocks at 0.5), never before the latency.
                // VINTAGE PITCH likewise: its wet path is a ≥ 15 ms read delay, and its converters hiss, so the wet
                // output is never digital silence (the first non-zero sample is noise, not the impulse). TAPE ECHO
                // too: its wet path is the tape's read delay (its loop filters' denormal guard is not silence either).
                // PLATE REVERB: its wet signal is the tank's output taps, each behind a delay line.
                const auto law = static_cast<MixLaw>(d.shell.mixLaw);
                if (law == MixLaw::DelayPiecewise || law == MixLaw::ReverbPiecewise || d.id == "vpitch" ||
                    d.id == "tapeecho" || d.id == "platereverb")
                    CHECK((first < 0 || first >= lat->latencySamples()));
                else
                    CHECK(first == lat->latencySamples());
            }
        }
    }
}

TEST_CASE("fx.contract: every slot effect survives a live parameter sweep without allocation or nonfinite audio", "[fx][automation]")
{
    for (const auto& d : EffectRegistry::builtin().all())
    {
        if (d.id == "plugin") // third-party DSP has its own host contract
            continue;
        for (const auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
        {
            if (! allows(d.slots, kind))
                continue;
            INFO(d.id << " / " << static_cast<int>(kind));
            const EffectDescriptor* types[] = {&d};
            FxProcessor p;
            p.build(kind, types);
            REQUIRE(p.prepare(48000.0, N));
            for (int k = 0; k < base::kEffectKnobs; ++k)
                if (! d.params[static_cast<std::size_t>(k)].empty())
                    p.setParam(0, k, 0.5f);
            p.requestType(0);
            ProcessContext ctx{48000.0, 123.0, true, 1u, {}, 0};
            ctx.triggerOffset.fill(-1);
            ctx.triggerOffset[0] = 0;
            alignas(16) float l[N], r[N];
            bool ok = true;
            {
                base::rt::ScopedRealtimeThread rt;
                for (int b = 0; b < 384; ++b)
                {
                    // A long, deterministic stream exercises the same instance throughout; no reset at edits.
                    for (int k = 0; k < base::kEffectKnobs; ++k)
                        if (! d.params[static_cast<std::size_t>(k)].empty() && (b + k) % 3 == 0)
                            p.setParam(0, k, static_cast<float>((b * 17 + k * 23) & 127) / 127.0f);
                    for (int i = 0; i < N; ++i)
                    {
                        const float t = static_cast<float>(b * N + i);
                        l[i] = 0.12f * std::sin(t * 0.031f) + 0.09f * std::sin(t * 0.189f);
                        r[i] = 0.11f * std::sin(t * 0.037f) + 0.08f * std::sin(t * 0.151f);
                    }
                    p.process(l, r, ctx);
                    for (int i = 0; i < N; ++i)
                        ok = ok && std::isfinite(l[i]) && std::isfinite(r[i]);
                }
            }
            CHECK(ok);
        }
    }
}

TEST_CASE("fx.contract: the registry lists, flags and validation (FX-040, UID-207/831)", "[fx][contract]")
{
    EffectRegistry r;
    auto desc = [](std::string_view id, std::uint8_t slots, std::string_view flag = {})
    {
        return EffectDescriptor{.id = id,
                                .name = "X",
                                .slots = slots,
                                .params = {},
                                .options = {},
                                .visual = {},
                                .shell = {},
                                .create = &fx::make<effects::GainTest>,
                                .featureFlag = flag};
    };
    // registration order deliberately scrambled
    CHECK(r.add(desc("phaser", kAllSlotKinds)));
    CHECK(r.add(desc("zeta", kAllSlotKinds)));
    CHECK(r.add(desc("reverb", 2 | 4)));
    CHECK(r.add(desc("ducker", 1)));
    CHECK(r.add(desc("chorus", kAllSlotKinds)));
    CHECK(r.add(desc("alpha", 1, "fx.tremolo")));
    CHECK(r.add(desc("delayBus", 2 | 4)));
    CHECK_FALSE(r.add(desc("chorus", 1))); // duplicate
    auto names = [](const std::vector<const EffectDescriptor*>& v)
    {
        std::string s;
        for (const auto* d : v)
            s += std::string(d->id) + " ";
        return s;
    };
    CHECK(names(listFor(r, SlotKind::Insert)) == "chorus phaser ducker zeta ");
    CHECK(names(listFor(r, SlotKind::Insert, kAllFlags)) == "chorus phaser ducker alpha zeta ");
    CHECK(names(listFor(r, SlotKind::Send)) == "delayBus reverb chorus phaser zeta ");
    CHECK(names(listFor(r, SlotKind::Master)) == "delayBus reverb chorus phaser zeta ");
    const auto errs = validate(r, {});
    CHECK(errs.size() >= 1); // the duplicate, and "no parameter and no option" for each
    CHECK(errs.front().find("duplicate") != std::string::npos);
    CHECK(slotParamId("fx2", "fx.tremolo.rate") == "fx2.tremolo.rate");
    CHECK(slotParamId("send", "tremolo.rate").empty());
    // the built-in registry validates against the built-in ParamSpecs
    CHECK(validate(EffectRegistry::builtin(), fxtest::builtinIds()).empty());
    // SELECT FX never lists the test effects (no flag given); the real effects are listed once registered
    for (const auto* d : listFor(EffectRegistry::builtin(), SlotKind::Insert))
        CHECK(d->featureFlag != kTestEffectFlag);
}

TEST_CASE("fx.registry: SELECT FX's STOCK group is both reference arrays, the same in every slot", "[fx][contract]")
{
    // The insert array up to DUCKER (DriftOS's own insert effects follow it) and REVERB from the bus array, in the
    // insert array's order with REVERB after DELAY.
    const auto ids = [](std::span<const std::string_view> s)
    { return std::vector<std::string_view>(s.begin(), s.end()); };
    CHECK(ids(stockStyleIds()) == std::vector<std::string_view>{"chorus", "flanger", "eq2", "filter", "delay", "reverb",
                                                                "lofi", "distortion", "compressor", "phaser",
                                                                "ducker"});
    const auto inserts = referenceOrder(SlotKind::Insert);
    REQUIRE(inserts.size() > 10);
    CHECK(inserts[9] == "ducker");
    for (std::size_t i = 0; i < 10; ++i)
    {
        INFO(inserts[i]);
        CHECK(isStockStyle(inserts[i]));
    }
    for (const auto id : referenceOrder(SlotKind::Send))
    {
        INFO(id);
        CHECK(isStockStyle(id));
    }
    for (std::size_t place = 0; place < stockStyleIds().size(); ++place)
        CHECK(stockStyleRank(stockStyleIds()[place]) == static_cast<int>(place));
    CHECK(stockStyleRank("delayBus") == stockStyleRank("delay")); // the bus DELAY takes the insert DELAY's place
    CHECK(stockStyleRank("reverb") == stockStyleRank("delay") + 1);
    // Every stock effect is registered, and each slot kind lists all of them. (SEND and MASTER list both DELAYs here;
    // SELECT FX shows the bus's own, test_track_area.)
    for (const auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
    {
        std::vector<int> places;
        for (const auto* d : listFor(EffectRegistry::builtin(), kind))
            if (isStockStyle(d->id))
                places.push_back(stockStyleRank(d->id));
        std::ranges::sort(places);
        places.erase(std::unique(places.begin(), places.end()), places.end());
        CHECK(places == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    }
    for (const auto id : {"platereverb", "tapeecho", "vpitch", "pingpong", "afsControl", "plugin", "none", ""})
    {
        INFO(id);
        CHECK_FALSE(isStockStyle(id));
        CHECK(stockStyleRank(id) == -1);
    }
}

TEST_CASE("fx.contract: slot tempo and trigger filtering are local to the active effect", "[fx][contract]")
{
    struct Probe final : EffectBase
    {
        ProcessContext seen{};
        void prepare(double, int) override {}
        void reset() noexcept override {}
        void setParam(int, float) noexcept override {}
        void process(float*, float*, const ProcessContext& c) noexcept override { seen = c; }
    };
    for (const auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
        for (const bool busTriggers : {false, true})
        {
            auto descriptor = effects::kGainTestEffect;
            descriptor.create = &fx::make<Probe>;
            descriptor.busTriggers = busTriggers;
            const EffectDescriptor* list[] = {&descriptor};
            FxProcessor slot;
            slot.build(kind, list);
            REQUIRE(slot.prepare(44100.0, N));
            slot.requestType(0);
            const bool keep = kind == SlotKind::Insert || busTriggers;
            auto ctx = fxtest::context(44100.0);
            ctx.triggerMask = 4;
            ctx.triggerOffset[2] = 7;
            for (const double bpm : {120.0, 123.456, 0.0, 1000.0})
            {
                CAPTURE(kind, busTriggers, bpm);
                ctx.bpm = bpm;
                ++ctx.blockIndex;
                float l[N]{0.5f}, r[N]{};
                slot.process(l, r, ctx);
                const auto& seen = static_cast<Probe*>(slot.effect(0))->seen;
                CHECK(seen.bpm == static_cast<double>(std::clamp(static_cast<float>(bpm), 1.0f, 999.0f)));
                CHECK(seen.blockIndex == ctx.blockIndex);
                CHECK(seen.triggerMask == (keep ? 4u : 0u));
                CHECK(seen.triggerOffset[2] == (keep ? 7 : -1));
                CHECK(ctx.bpm == bpm);
                CHECK(ctx.triggerMask == 4u);
                CHECK(ctx.triggerOffset[2] == 7);
            }
        }
}

TEST_CASE("fx.contract: RING sums both channels at unity then fades sample by sample", "[fx][ring]")
{
    struct Tone final : EffectBase
    {
        float level = 0.0f;
        void prepare(double, int) override {}
        void reset() noexcept override {}
        void setParam(int, float) noexcept override {}
        void process(float* l, float* r, const ProcessContext&) noexcept override
        {
            std::fill_n(l, N, level);
            std::fill_n(r, N, -level * 0.5f);
        }
    };
    auto descriptor = effects::kGainTestEffect;
    descriptor.create = &fx::make<Tone>;
    descriptor.quietWindowMs = 300;
    const EffectDescriptor* list[] = {&descriptor};
    FxProcessor slot;
    slot.build(SlotKind::Insert, list);
    constexpr double rate = 48000.0;
    REQUIRE(slot.prepare(rate, N));
    slot.requestType(0);
    const auto ctx = fxtest::context(rate);
    float l[N]{}, r[N]{};
    for (int b = 0; b < 8; ++b)
        slot.process(l, r, ctx);
    static_cast<Tone*>(slot.effect(0))->level = 0.5f;
    REQUIRE(slot.adoptSpare(0, slot.makeInstance(0).release()) == nullptr);
    REQUIRE(slot.ringOut());
    static_cast<Tone*>(slot.effect(0))->level = 0.125f;

    float gain = 1.0f;
    constexpr float step = 1.0f / 240.0f; // 5 ms at 48 kHz
    for (int b = 0; b < 14; ++b)
    {
        if (b == 8)
            slot.killTail();
        slot.process(l, r, ctx);
        for (int i = 0; i < N; ++i)
        {
            if (b >= 8)
                gain = std::max(0.0f, gain - step);
            REQUIRE(l[i] == 0.125f + 0.5f * gain);
            REQUIRE(r[i] == -0.0625f - 0.25f * gain);
        }
        CHECK(slot.ringing() == (gain > 0.0f));
    }
    CHECK(slot.hasSpare());

    // A new throw stays alive through the effect's longer quiet window.
    auto* tail = static_cast<Tone*>(slot.effect(0));
    REQUIRE(slot.ringOut());
    for (int b = 0; b < 8; ++b)
        slot.process(l, r, ctx);
    tail->level = 0.0f;
    for (int b = 1; b <= 225; ++b) // 300 ms at 48 kHz
    {
        slot.process(l, r, ctx);
        REQUIRE(slot.ringing() == (b < 225));
    }
    CHECK(slot.hasSpare());
}
