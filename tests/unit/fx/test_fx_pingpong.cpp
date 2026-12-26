// Ping Pong Delay (fx/effects/PingPong.*): the parameter laws, the repeats alternating sides (PING PONG: mono in, the
// first repeat left; CROSS: each input side comes back on the other), WIDTH 0 = mono repeats, FEEDBACK 100 % bounded,
// SYNC follows the tempo, and the registry / SELECT FX listing it as an extension.
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/effects/PingPong.h"
#include "unit/fx/FxTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace
{
using fx::PingPong;
constexpr int N = base::kBlockFrames;
constexpr double kFs = 48000.0;

float timeV(int ms) // the free grid [10, 1001)
{
    return static_cast<float>(ms - 10) / 990.0f;
}

std::unique_ptr<PingPong> make(int ms, float feedback, float width = 1.0f, int mode = 0)
{
    auto p = std::make_unique<PingPong>();
    p->prepare(kFs, N);
    p->setParam(0, timeV(ms));
    p->setParam(1, feedback);
    p->setParam(2, 1.0f); // HI CUT 20 kHz
    p->setParam(3, 0.0f); // LO CUT 20 Hz
    p->setParam(4, width);
    p->setOption(PingPong::kOptMode, mode);
    p->reset();
    return p;
}

struct Out
{
    std::vector<float> l, r;
};

// An impulse at frame 0 (left only, right only or both), `blocks` blocks of output.
Out impulse(PingPong& p, int blocks, float inL, float inR)
{
    Out o;
    const auto ctx = fxtest::context(kFs);
    for (int b = 0; b < blocks; ++b)
    {
        float l[N]{}, r[N]{};
        if (b == 0)
        {
            l[0] = inL;
            r[0] = inR;
        }
        p.process(l, r, ctx);
        o.l.insert(o.l.end(), l, l + N);
        o.r.insert(o.r.end(), r, r + N);
    }
    return o;
}

float energyNear(const std::vector<float>& x, int at, int radius = 8)
{
    float e = 0;
    for (int i = at - radius; i <= at + radius; ++i)
        if (i >= 0 && i < static_cast<int>(x.size()))
            e += x[static_cast<std::size_t>(i)] * x[static_cast<std::size_t>(i)];
    return e;
}
} // namespace

TEST_CASE("fx.pingpong: parameter laws", "[fx][pingpong]")
{
    CHECK(PingPong::timeMs(0.0f, false, 120) == 10.0f);
    CHECK(PingPong::timeMs(1.0f, false, 120) == 1000.0f);
    CHECK(PingPong::timeMs(timeV(375), false, 120) == 375.0f);
    CHECK(PingPong::timeMs(0.2f, true, 120) == Catch::Approx(125.0f)); // 1/4 beat at 120 BPM
    CHECK(PingPong::feedbackPct(0.45f) == 45);
    CHECK(PingPong::hiCutHz(0.0f) == Catch::Approx(1000.0f));
    CHECK(PingPong::hiCutHz(1.0f) == Catch::Approx(20000.0f));
    CHECK(PingPong::loCutHz(0.0f) == Catch::Approx(20.0f));
    CHECK(PingPong::loCutHz(1.0f) == Catch::Approx(1000.0f));
    CHECK(PingPong::saturate(0.0f) == 0.0f);
    CHECK(PingPong::saturate(0.1f) == Catch::Approx(0.1f).epsilon(0.01));
    CHECK(PingPong::saturate(10.0f) == Catch::Approx(1.0f));
    CHECK(PingPong::saturate(-10.0f) == Catch::Approx(-1.0f));
}

TEST_CASE("fx.pingpong: PING PONG — the first repeat left, then right, then left", "[fx][pingpong]")
{
    auto p = make(100, 0.5f);
    const int d = static_cast<int>(0.100 * kFs); // 4800 samples
    const auto o = impulse(*p, (4 * d) / N + 2, 1.0f, 1.0f);
    // nothing before the first repeat (the wet path is the delay only)
    for (int i = 0; i < d - 4; ++i)
        REQUIRE(o.l[static_cast<std::size_t>(i)] == 0.0f);
    CHECK(energyNear(o.l, d) > 100 * energyNear(o.r, d));         // 1st: left
    CHECK(energyNear(o.r, 2 * d) > 100 * energyNear(o.l, 2 * d)); // 2nd: right
    CHECK(energyNear(o.l, 3 * d) > 100 * energyNear(o.r, 3 * d)); // 3rd: left again
    CHECK(energyNear(o.r, 2 * d) < energyNear(o.l, d));           // each one quieter (FEEDBACK 50 %)
}

TEST_CASE("fx.pingpong: CROSS — the first repeat stays on its input side, then crosses", "[fx][pingpong]")
{
    auto p = make(100, 0.5f, 1.0f, 1);
    REQUIRE(p->cross());
    const int d = static_cast<int>(0.100 * kFs);
    const auto o = impulse(*p, (3 * d) / N + 2, 1.0f, 0.0f);
    CHECK(energyNear(o.l, d) > 100 * energyNear(o.r, d));         // the left line's own repeat, left
    CHECK(energyNear(o.r, 2 * d) > 100 * energyNear(o.l, 2 * d)); // then fed across: right
}

TEST_CASE("fx.pingpong: WIDTH 0 puts every repeat in the middle", "[fx][pingpong]")
{
    auto p = make(100, 0.5f, 0.0f);
    const int d = static_cast<int>(0.100 * kFs);
    const auto o = impulse(*p, (3 * d) / N + 2, 1.0f, 1.0f);
    for (std::size_t i = 0; i < o.l.size(); ++i)
        REQUIRE(o.l[i] == Catch::Approx(o.r[i]).margin(1e-6));
    CHECK(energyNear(o.l, d) > 0.0f);
}

TEST_CASE("fx.pingpong: FEEDBACK 100 % stays bounded", "[fx][pingpong]")
{
    auto p = make(30, 1.0f);
    const auto ctx = fxtest::context(kFs);
    float peak = 0;
    for (int b = 0; b < 3000; ++b) // 4 s of loud noise, then 4 s of the loop alone
    {
        float l[N], r[N];
        for (int i = 0; i < N; ++i)
        {
            const float n = b < 1500 ? std::sin(0.37f * static_cast<float>(b * N + i)) : 0.0f;
            l[i] = n;
            r[i] = 0.5f * n;
        }
        p->process(l, r, ctx);
        for (int i = 0; i < N; ++i)
        {
            REQUIRE(std::isfinite(l[i]));
            peak = std::fmax(peak, std::fmax(std::fabs(l[i]), std::fabs(r[i])));
        }
    }
    CHECK(peak < 2.5f);
}

TEST_CASE("fx.pingpong: SYNC follows the tempo", "[fx][pingpong]")
{
    auto p = make(100, 0.0f);
    p->setOption(PingPong::kOptSync, 1);
    p->setParam(0, 0.8f); // index 4: one beat
    auto ctx = fxtest::context(kFs, 120.0);
    float l[N]{}, r[N]{};
    p->process(l, r, ctx);
    CHECK(p->delayTarget() == Catch::Approx(0.5 * kFs)); // 500 ms
    ctx.bpm = 100.0;
    p->process(l, r, ctx);
    CHECK(p->delayTarget() == Catch::Approx(0.6 * kFs)); // 600 ms
}

TEST_CASE("fx.pingpong: an insert skipped while muted does not replay its old echo", "[fx][pingpong]")
{
    auto p = make(250, 0.5f);
    auto ctx = fxtest::context(kFs);
    const auto process = [&](std::uint64_t block, float input = 0.0f) {
        float l[N]{}, r[N]{};
        l[0] = r[0] = input;
        ctx.blockIndex = block;
        p->process(l, r, ctx);
        float peak = 0.0f;
        for (int i = 0; i < N; ++i)
            peak = std::max(peak, std::abs(l[i]));
        return peak;
    };

    CHECK(process(0, 1.0f) == 0.0f);
    CHECK(process(1) == 0.0f);
    constexpr std::uint64_t unmute = 450;
    CHECK(process(unmute, 0.25f) == 0.0f);
    constexpr auto delayBlocks = static_cast<int>(kFs / 4) / N;
    for (int n = 1; n < delayBlocks; ++n)
        CHECK(process(unmute + n) == 0.0f);
    const auto fresh = process(unmute + delayBlocks);
    const auto expected = impulse(*make(250, 0.5f), delayBlocks + 1, 0.25f, 0.25f);
    CHECK(fresh == *std::max_element(expected.l.begin(), expected.l.end()));
    CHECK(fresh > 0.1f);
}

TEST_CASE("fx.pingpong: registered for every slot kind, listed after the reference effects", "[fx][pingpong]")
{
    const auto& reg = fx::EffectRegistry::builtin();
    const auto* d = reg.find("pingpong");
    REQUIRE(d != nullptr);
    CHECK(d->name == "PING PONG DELAY");
    for (auto kind : {fx::SlotKind::Insert, fx::SlotKind::Send, fx::SlotKind::Master})
    {
        const auto list = fx::listFor(reg, kind);
        const auto ref = fx::referenceOrder(kind);
        const int at = fx::typeIndexOf(list, "pingpong");
        REQUIRE(at >= 0);
        for (auto id : ref) // every reference effect the slot lists comes before it (SELECT FX: the EXT part)
        {
            const int r = fx::typeIndexOf(list, id);
            CHECK((r < 0 || r < at));
        }
    }
}

TEST_CASE("fx.pingpong: one-second echoes survive slot sleep and RING", "[fx][pingpong]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("pingpong");
    REQUIRE(descriptor);
    fx::FxProcessor slot;
    slot.build(fx::SlotKind::Insert, {&descriptor, 1});
    REQUIRE(slot.prepare(kFs, N));
    slot.setSleepWhenSilent(true);
    slot.setParam(0, 0, 1.0f);
    slot.setParam(0, 1, 0.55f);
    slot.setParam(0, 2, 1.0f);
    slot.setParam(0, 3, 0.0f);
    slot.setParam(0, 4, 1.0f);
    slot.setParam(0, 5, 1.0f);
    slot.requestType(0);

    const auto ctx = fxtest::context(kFs);
    auto process = [&](float input = 0.0f) {
        float l[N]{}, r[N]{};
        l[0] = r[0] = input;
        slot.process(l, r, ctx);
        float left = 0.0f, right = 0.0f;
        for (int i = 0; i < N; ++i)
        {
            left = std::fmax(left, std::fabs(l[i]));
            right = std::fmax(right, std::fabs(r[i]));
        }
        return std::pair{left, right};
    };
    for (int block = 0; block < 8; ++block)
        process();

    process(1.0f);
    SECTION("active tail")
    {
        const int echo = static_cast<int>(kFs) / N;
        for (int block = 1; block < echo; ++block)
            process();
        CHECK_FALSE(slot.asleep());
        CHECK(process().first > 0.1f);
        for (int block = 0; block < 40000 && ! slot.asleep(); ++block)
            process();
        CHECK(slot.asleep());
    }
    SECTION("RING tail")
    {
        auto spare = slot.makeInstance(0);
        REQUIRE(spare);
        REQUIRE(slot.adoptSpare(0, spare.release()) == nullptr);
        REQUIRE(slot.ringOut());
        const int echo = static_cast<int>(kFs) / N;
        for (int block = 1; block < echo; ++block)
            process();
        CHECK(slot.ringing());
        CHECK(process().first > 0.1f);
        for (int block = echo + 1; block < 2 * echo; ++block)
            process();
        CHECK(process().second > 0.05f);
        for (int block = 0; block < 9000 && slot.ringing(); ++block)
            process();
        CHECK_FALSE(slot.ringing());
    }
}
