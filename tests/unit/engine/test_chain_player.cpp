// Pattern chains (SCN-030/031; ported from v1 test_edit_chain): the player against the switcher's boundary contract
// (switches land exactly on pattern ends for every PATTERN QUANTIZE unit, OFF included, no extra repeat, tempos and
// lengths fuzzed), and what ends it. The builder is the domain's; the engine-level render waits for the skeleton.
#include "SceneTestUtil.h"
#include "engine/seq/ChainPlayer.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <utility>
#include <vector>

namespace es = engine::seq;

namespace
{
es::ChainPlan plan(int scene, std::initializer_list<int> patterns)
{
    es::ChainPlan p {};
    p.scene = static_cast<std::uint8_t>(scene);
    for (const int x : patterns)
        p.patterns[p.length++] = static_cast<std::uint8_t>(x);
    return p;
}

// The player + switcher on a drift-free clock; records the pattern of every pass and where each pass started.
struct ChainRig
{
    es::ScenePatternSwitcher sw;
    es::ChainPlayer player;
    scenetest::Clock clock;
    engine::BlockBuffers::Timing timing {};
    scenetest::FakeTransport transport;
    scenetest::FakeMixer mixer;
    scenetest::FakeEvents events;
    const es::ChainPlan* installed = nullptr;
    struct Pass
    {
        int pattern;
        double startPpq;
    };
    std::vector<Pass> passes;
    std::vector<std::int64_t> switchFrames;

    void step()
    {
        const auto b = clock.block;
        timing.preCount = clock.preCount;
        const engine::BlockContext ctx = clock.next();
        player.process(ctx, timing, sw, installed);
        const auto r = sw.process(ctx, timing, transport, mixer, events);
        if (r.switched)
            switchFrames.push_back(b * engine::kBlockFrames + r.frame);
        if (ctx.playing && (passes.empty() || passes.back().startPpq != timing.patternStartPpq ||
                            passes.back().pattern != timing.pattern))
            passes.push_back({timing.pattern, timing.patternStartPpq});
    }
    void runUntilPpq(double ppq)
    {
        while (clock.ppqAt(clock.block) < ppq)
            step();
    }
};
} // namespace

TEST_CASE("seq.chain: 1→2→2→4 advances exactly at each pattern end for every PATTERN QUANTIZE unit", "[chain]")
{
    for (const auto unit : {es::SwitchUnit::Pattern, es::SwitchUnit::Step, es::SwitchUnit::Bar, es::SwitchUnit::Beat,
                            es::SwitchUnit::Off})
    {
        INFO("unit " << static_cast<int>(unit));
        ChainRig r;
        r.sw.setUnit(unit);
        r.sw.setPatternLength(0, 1, 12); // 3 quarters
        r.sw.setPatternLength(0, 3, 24); // 1.5 bars: BAR must not cut it at its first bar
        const auto p = plan(0, {0, 1, 1, 3});
        r.installed = &p;
        r.clock.play();
        r.runUntilPpq(4 + 3 + 3 + 6 + 4 + 0.5);
        REQUIRE(r.passes.size() >= 6);
        const int want[] = {0, 1, 1, 3, 0, 1};
        const double starts[] = {0, 4, 7, 10, 16, 20};
        for (int i = 0; i < 6; ++i)
        {
            CHECK(r.passes[static_cast<std::size_t>(i)].pattern == want[i]);
            CHECK(std::fabs(r.passes[static_cast<std::size_t>(i)].startPpq - starts[i]) < 1e-9);
        }
        // Switch frames: PPQ × 22 050 frames per quarter (120 BPM, 44.1 kHz); the 2→2 repeat is a wrap, no switch.
        CHECK(r.switchFrames == std::vector<std::int64_t> {4 * 22050, 10 * 22050, 16 * 22050, 20 * 22050});
        CHECK(r.player.active());
    }
}

TEST_CASE("seq.chain: fuzz: the chain never repeats or skips an entry and switches only on pass ends", "[chain]")
{
    scenetest::Clock seedClock;
    std::uint32_t s = 0x9e3779b9u;
    auto rnd = [&s](int n) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<int>(s % static_cast<std::uint32_t>(n));
    };
    for (int run = 0; run < 60; ++run)
    {
        ChainRig r;
        r.clock.sampleRate = run % 2 ? 48000.0 : 44100.0;
        r.clock.bpm = 40.0 + rnd(261); // 40…300 BPM
        r.sw.setUnit(static_cast<es::SwitchUnit>(rnd(5))); // Off … Pattern
        es::ChainPlan p {};
        p.length = static_cast<std::uint8_t>(2 + rnd(6));
        for (int i = 0; i < p.length; ++i)
            p.patterns[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(rnd(4));
        for (int q = 0; q < 4; ++q)
            r.sw.setPatternLength(0, q, 1 + rnd(engine::seq::kMaxSteps));
        // Start on the chain's first entry (the switch is immediate while stopped).
        r.sw.request(0, p.patterns[0]);
        r.step();
        r.installed = &p;
        r.clock.play();
        double total = 0;
        for (int i = 0; i < 3 * p.length; ++i)
            total += r.sw.patternLength(0, p.patterns[static_cast<std::size_t>(i % p.length)]) * 0.25;
        r.runUntilPpq(total + 0.01);
        INFO("run " << run << " bpm " << r.clock.bpm << " unit " << static_cast<int>(r.sw.unit()));
        REQUIRE(r.passes.size() >= static_cast<std::size_t>(3 * p.length));
        double expect = 0;
        for (int i = 0; i < 3 * p.length; ++i)
        {
            const int pat = p.patterns[static_cast<std::size_t>(i % p.length)];
            CHECK(r.passes[static_cast<std::size_t>(i)].pattern == pat);
            CHECK(std::fabs(r.passes[static_cast<std::size_t>(i)].startPpq - expect) < 1e-6);
            expect += r.sw.patternLength(0, pat) * 0.25;
        }
    }
    (void) seedClock;
}

TEST_CASE("seq.chain: a manual switch, another scene, a cleared plan or song mode end / stop the chain", "[chain]")
{
    SECTION("a user request pending at the pattern end wins and ends the chain")
    {
        ChainRig r;
        const auto p = plan(0, {0, 1});
        r.installed = &p;
        r.clock.play();
        r.runUntilPpq(5); // pattern 1 (index 1) plays
        r.sw.request(0, 7);
        r.runUntilPpq(20);
        CHECK_FALSE(r.player.active());
        CHECK(r.sw.state().pattern == 7);
        CHECK(r.switchFrames.size() == 2);
    }
    SECTION("a plan of another scene does nothing; an empty plan clears")
    {
        ChainRig r;
        const auto other = plan(3, {0, 1});
        r.installed = &other;
        r.clock.play();
        r.runUntilPpq(9);
        CHECK(r.switchFrames.empty());
        const auto mine = plan(0, {0, 2});
        r.installed = &mine;
        r.runUntilPpq(13);
        CHECK(r.sw.state().pattern == 2);
        const es::ChainPlan none {};
        r.installed = &none;
        r.runUntilPpq(30);
        CHECK(r.sw.state().pattern == 2);
        CHECK_FALSE(r.player.active());
    }
    SECTION("suspended (song mode) or switching blocked: no requests; the current pattern not in the chain enters at 1")
    {
        ChainRig r;
        const auto p = plan(0, {5, 6});
        r.installed = &p;
        r.player.setSuspended(true);
        r.clock.play();
        r.runUntilPpq(9);
        CHECK(r.switchFrames.empty());
        r.player.setSuspended(false);
        r.sw.setSwitchable(false);
        r.runUntilPpq(13);
        CHECK(r.switchFrames.empty());
        r.sw.setSwitchable(true);
        r.runUntilPpq(17);
        CHECK(r.sw.state().pattern == 5); // entered at the chain's first entry, on the pass end
        CHECK(r.switchFrames == std::vector<std::int64_t> {16 * 22050});
    }
    SECTION("stopped: no pattern end")
    {
        ChainRig r;
        const auto p = plan(0, {0, 1});
        r.installed = &p;
        for (int i = 0; i < 5000; ++i)
            r.step();
        CHECK(r.switchFrames.empty());
    }
}

namespace
{
std::vector<int> passPatterns(const ChainRig& r)
{
    std::vector<int> out;
    for (const auto& p : r.passes)
        out.push_back(p.pattern);
    return out;
}
} // namespace

TEST_CASE("seq.chain: a switch queued into the chain with its plan is the chain's way in, whatever PATTERN QUANTIZE",
          "[chain]")
{
    SECTION("stopped: it lands at once; PLAY continues from it without repeating it")
    {
        ChainRig r;
        const auto p = plan(0, {2, 3, 4});
        r.sw.request(0, 2);
        r.installed = &p;
        r.step();
        REQUIRE(r.sw.state().pattern == 2);
        r.clock.play();
        r.runUntilPpq(16.5);
        CHECK(passPatterns(r) == std::vector<int> {2, 3, 4, 2, 3});
        CHECK(r.player.active());
    }
    SECTION("playing, PATTERN: from outside the chain it lands on the pass end and the chain goes on from it")
    {
        ChainRig r;
        const auto p = plan(0, {2, 3, 4});
        r.clock.play();
        r.runUntilPpq(1);
        r.sw.request(0, 2);
        r.installed = &p;
        r.runUntilPpq(20.5);
        CHECK(passPatterns(r) == std::vector<int> {0, 2, 3, 4, 2, 3});
        CHECK(r.player.active());
    }
    SECTION("playing, BAR, inside the chain: it lands on the bar and the chain goes on from it at its pass end")
    {
        ChainRig r;
        r.sw.setUnit(es::SwitchUnit::Bar);
        r.sw.setPatternLength(0, 2, 32); // 2 bars
        r.sw.request(0, 2);
        r.step();
        r.clock.play();
        r.runUntilPpq(1);
        const auto p = plan(0, {1, 2, 3});
        r.sw.request(0, 1);
        r.installed = &p;
        r.runUntilPpq(24.5);
        CHECK(passPatterns(r) == std::vector<int> {2, 1, 2, 3, 1, 2});
        REQUIRE(r.passes.size() >= 5);
        CHECK(r.passes[1].startPpq == 4.0);
        CHECK(r.passes[2].startPpq == 8.0);
        CHECK(r.passes[3].startPpq == 16.0);
        CHECK(r.player.active());
    }
    SECTION("another request replacing it before it lands ends the chain")
    {
        ChainRig r;
        const auto p = plan(0, {2, 3});
        r.clock.play();
        r.runUntilPpq(1);
        r.sw.request(0, 2);
        r.installed = &p;
        r.runUntilPpq(2);
        r.sw.request(0, 9);
        r.runUntilPpq(12.5);
        CHECK(passPatterns(r) == std::vector<int> {0, 9, 9, 9});
        CHECK_FALSE(r.player.active());
    }
    SECTION("stopped: another request before the chain saw its way in land ends it")
    {
        ChainRig r;
        const auto p = plan(0, {2, 3});
        r.sw.request(0, 2);
        r.installed = &p;
        r.step(); // the way in lands at the end of this block
        r.sw.request(0, 9);
        r.step();
        r.step();
        CHECK_FALSE(r.player.active());
        r.clock.play();
        r.runUntilPpq(8.5);
        CHECK(passPatterns(r) == std::vector<int> {9, 9, 9});
    }
}

TEST_CASE("seq.chain: a switch the chain did not ask for, or another scene, ends it at once, stopped or playing",
          "[chain]")
{
    ChainRig r;
    const auto p = plan(0, {2, 3, 4});
    r.sw.request(0, 2);
    r.installed = &p;
    r.step(); // the request lands
    r.step(); // the chain sees it: entry 1
    REQUIRE(r.player.active());
    REQUIRE(r.player.index() == 0);
    SECTION("stopped: a request from elsewhere; the chain's first pattern again does not bring it back")
    {
        r.sw.request(0, 9);
        r.step();
        CHECK_FALSE(r.player.active());
        r.sw.request(0, 2);
        r.step();
        r.clock.play();
        r.runUntilPpq(12.5);
        CHECK(passPatterns(r) == std::vector<int> {2, 2, 2, 2});
        CHECK_FALSE(r.player.active());
    }
    SECTION("stopped: another scene")
    {
        r.sw.request(1, 0);
        r.step();
        CHECK_FALSE(r.player.active());
    }
    SECTION("playing, PATTERN: a request from elsewhere ends it while it waits for the pattern end")
    {
        r.clock.play();
        r.runUntilPpq(5);
        r.sw.request(0, 7);
        r.step();
        CHECK_FALSE(r.player.active());
        r.runUntilPpq(16.5);
        CHECK(passPatterns(r) == std::vector<int> {2, 3, 7, 7, 7});
    }
    SECTION("a switch that landed in a block the chain did not see")
    {
        r.sw.request(0, 9);
        const engine::BlockContext ctx = r.clock.next(); // the switcher runs alone: the request lands unseen
        r.sw.process(ctx, r.timing, r.transport, r.mixer, r.events);
        REQUIRE(r.sw.state().pattern == 9);
        r.step();
        CHECK_FALSE(r.player.active());
    }
    SECTION("another scene that landed unseen on the chain's own pattern number")
    {
        r.sw.request(1, 2);
        const engine::BlockContext ctx = r.clock.next();
        r.sw.process(ctx, r.timing, r.transport, r.mixer, r.events);
        REQUIRE(r.sw.state().scene == 1);
        REQUIRE(r.sw.state().pattern == 2);
        r.step();
        CHECK_FALSE(r.player.active());
    }
}

TEST_CASE("seq.chain: a way in on a later entry holds at the pattern end and goes on from that entry", "[chain]")
{
    ChainRig r; // PATTERN quantize
    const auto p = plan(0, {1, 2, 3});
    r.clock.play();
    r.runUntilPpq(1);
    r.sw.request(0, 2);
    r.installed = &p;
    r.runUntilPpq(20.5);
    CHECK(passPatterns(r) == std::vector<int> {0, 2, 3, 1, 2, 3});
    CHECK(r.player.active());
}

TEST_CASE("seq.chain: SHIFT's pattern plays next with the chain kept: inside it goes on from there, outside it plays "
          "once and the chain resumes",
          "[chain]")
{
    ChainRig r;
    const auto p = plan(0, {1, 2, 3});
    r.sw.request(0, 1);
    r.installed = &p;
    r.step();
    r.step();
    REQUIRE(r.player.index() == 0);
    SECTION("playing, BAR quantize: inside, on the pattern end, not the bar")
    {
        r.sw.setUnit(es::SwitchUnit::Bar);
        r.sw.setPatternLength(0, 1, 32); // 2 bars
        r.clock.play();
        r.runUntilPpq(1);
        r.player.setNext(0, 3);
        CHECK(r.player.next() == 3);
        r.runUntilPpq(20.5);
        CHECK(passPatterns(r) == std::vector<int> {1, 3, 1, 2});
        REQUIRE(r.passes.size() >= 2);
        CHECK(r.passes[1].startPpq == 8.0);
        CHECK(r.player.next() == -1);
        CHECK(r.player.active());
    }
    SECTION("playing: outside, once, then the entry after the one that was playing")
    {
        r.clock.play();
        r.runUntilPpq(5); // pattern 2 plays (entry 1)
        r.player.setNext(0, 9);
        r.runUntilPpq(24.5);
        CHECK(passPatterns(r) == std::vector<int> {1, 2, 9, 3, 1, 2, 3});
        CHECK(r.player.active());
    }
    SECTION("playing: outside while the last entry plays, then the first")
    {
        r.clock.play();
        r.runUntilPpq(9); // pattern 3 plays (entry 2)
        r.player.setNext(0, 9);
        r.player.setNext(0, 10); // the last press wins
        r.runUntilPpq(20.5);
        CHECK(passPatterns(r) == std::vector<int> {1, 2, 3, 10, 1, 2});
    }
    SECTION("stopped: at once, as a selection; PLAY starts from it")
    {
        r.player.setNext(0, 9);
        r.step();
        r.step();
        CHECK(r.sw.state().pattern == 9);
        CHECK(r.player.active());
        r.clock.play();
        r.runUntilPpq(12.5);
        CHECK(passPatterns(r) == std::vector<int> {9, 2, 3, 1});
    }
    SECTION("stopped: a switch from elsewhere while the pattern from outside is selected ends the chain")
    {
        r.player.setNext(0, 9);
        r.step();
        r.step();
        REQUIRE(r.sw.state().pattern == 9);
        r.sw.request(0, 7);
        r.sw.process(r.clock.next(), r.timing, r.transport, r.mixer, r.events); // lands unseen
        REQUIRE(r.sw.state().pattern == 7);
        r.step();
        CHECK_FALSE(r.player.active());
    }
    SECTION("stopped, switching blocked (SAMPLING / EDIT): it waits, the chain kept")
    {
        r.sw.setSwitchable(false);
        r.player.setNext(0, 3);
        for (int k = 0; k < 20; ++k)
            r.step();
        CHECK(r.sw.state().pattern == 1);
        CHECK(r.player.active());
        CHECK(r.player.next() == 3);
        r.sw.setSwitchable(true);
        r.step();
        r.step();
        CHECK(r.sw.state().pattern == 3);
        CHECK(r.player.next() == -1);
        CHECK(r.player.active());
    }
    SECTION("a switch that lands unseen while the pattern from outside plays ends the chain")
    {
        r.clock.play();
        r.runUntilPpq(1);
        r.player.setNext(0, 9);
        r.runUntilPpq(5); // 9 plays
        REQUIRE(r.sw.state().pattern == 9);
        r.sw.request(0, 7);
        for (int k = 0; k < 4000 && r.sw.state().pattern != 7; ++k) // the switcher runs alone: it lands unseen
            r.sw.process(r.clock.next(), r.timing, r.transport, r.mixer, r.events);
        REQUIRE(r.sw.state().pattern == 7);
        r.step();
        CHECK_FALSE(r.player.active());
    }
    SECTION("another scene's, or with no chain: ignored")
    {
        r.player.setNext(1, 5);
        CHECK(r.player.next() == -1);
        const es::ChainPlan none {};
        r.installed = &none;
        r.step();
        r.player.setNext(0, 5);
        CHECK(r.player.next() == -1);
    }
}
