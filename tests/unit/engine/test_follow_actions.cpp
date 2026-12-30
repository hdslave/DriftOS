// FOLLOW ACTIONS (engine/seq/FollowCore.h, FollowPlayer.h): the rules' arithmetic, and the player on the switcher +
// chain + sequencer rig — switches land on the pass end, STOP lets nothing of the next pass sound, CHANCE repeats with
// the seed, chains count as one, song mode and the user's requests go first, scene rules, track rules that play
// another pattern's steps (back to its own in song mode), and counts that start again with every pattern change.
#include "SeqRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/FollowCore.h"
#include "engine/seq/FollowPlayer.h"
#include "model/FollowRule.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <utility>
#include <vector>

using namespace seqtest;
namespace es = engine::seq;
namespace fc = engine::seq::follow;
using model::FollowAction;
using model::FollowRule;

namespace
{
FollowRule rule(FollowAction a, int count = 1, int chance = 100, int target = 0, bool bars = false)
{
    FollowRule r;
    r.action = a;
    r.count = static_cast<std::uint8_t>(count);
    r.chance = static_cast<std::uint8_t>(chance);
    r.target = static_cast<std::uint8_t>(target);
    r.bars = bars;
    return r;
}

// The sequencer rig with the follow player and the chain before the switcher, as Engine::stepTransport runs them.
struct FollowRig : Rig
{
    es::ChainPlayer chain;
    es::FollowPlayer follow;
    const es::ChainPlan* plan = nullptr;
    bool songMode = false;
    std::vector<std::int64_t> stopBlocks;   // blocks whose follow STOP fired
    struct Pass
    {
        int scene, pattern;
        double start;
    };
    std::vector<Pass> passes;

    void stepFollow()
    {
        lastBlockStart = clock.block * engine::kBlockFrames;
        timing.preCount = clock.preCount;
        const auto ctx = clock.next();
        if (follow.process(ctx, timing, sw, chain, songMode, seq))
            stopBlocks.push_back(clock.block - 1);
        chain.process(ctx, timing, sw, plan);
        sw.process(ctx, timing, transport, mixer, switchEvents);
        seq.collect(ctx, timing, router);
        for (const auto& e : router.pendingEvents())
            hits.push_back({lastBlockStart + e.frame, e});
        router.process();
        if (ctx.playing && (passes.empty() || passes.back().start != timing.patternStartPpq ||
                            passes.back().pattern != timing.pattern || passes.back().scene != timing.scene))
            passes.push_back({timing.scene, timing.pattern, timing.patternStartPpq});
        if (! stopBlocks.empty() && stopBlocks.back() == clock.block - 1)
            clock.stop(); // the engine's Stop(1) lands at the next block start
    }
    void runTo(double ppq)
    {
        while (clock.ppqAt(clock.block) < ppq && (clock.playing || stopBlocks.empty()))
            stepFollow();
    }
    std::vector<int> patterns() const
    {
        std::vector<int> out;
        for (const auto& p : passes)
            out.push_back(p.pattern);
        return out;
    }
    // Patterns 0..n−1 of scene 0 with a FULL trigger on track 0 step 0, 16 steps; `rules` for the first ones.
    void patternsWithSteps(int n, std::initializer_list<FollowRule> rules = {}, int scene = 0)
    {
        auto it = rules.begin();
        for (int k = 0; k < n; ++k)
        {
            auto p = pattern(16, 0, {0});
            if (it != rules.end())
                p.follow = *it++;
            setPattern(scene, k, p);
        }
    }
};
} // namespace

TEST_CASE("follow: the rules' arithmetic", "[follow]")
{
    fc::Rng rng;
    // COUNT: every COUNT-th play.
    const auto every2 = rule(FollowAction::Next, 2);
    CHECK_FALSE(fc::firesOnPlay(every2, 1, rng));
    CHECK(fc::firesOnPlay(every2, 2, rng));
    CHECK_FALSE(fc::firesOnPlay(every2, 3, rng));
    CHECK(fc::firesOnPlay(every2, 4, rng));
    CHECK_FALSE(fc::firesOnPlay(rule(FollowAction::Off), 1, rng));
    // Bars: a pass over [3, 5) bars crosses 4 (COUNT 2 → due at 2, 4, …); [0, 1) does not.
    CHECK(fc::firesOnBars(rule(FollowAction::Next, 2, 100, 0, true), 3.0, 2.0, rng));
    CHECK_FALSE(fc::firesOnBars(rule(FollowAction::Next, 2, 100, 0, true), 0.0, 1.0, rng));
    CHECK(fc::firesOnBars(rule(FollowAction::Next, 2, 100, 0, true), 1.0, 1.0, rng));

    const std::uint16_t used = (1u << 1) | (1u << 4) | (1u << 9);
    CHECK(fc::pick(rule(FollowAction::Next), fc::single(4), used, rng) == 9);
    CHECK(fc::pick(rule(FollowAction::Next), fc::single(9), used, rng) == 1); // wraps
    CHECK(fc::pick(rule(FollowAction::Prev), fc::single(1), used, rng) == 9);
    CHECK(fc::pick(rule(FollowAction::First), fc::single(9), used, rng) == 1);
    CHECK(fc::pick(rule(FollowAction::First), fc::single(9), 0, rng) == 0); // nothing with steps: slot 1
    CHECK(fc::pick(rule(FollowAction::Last), fc::single(1), used, rng) == 9);
    CHECK(fc::pick(rule(FollowAction::Goto, 1, 100, 12), fc::single(1), used, rng) == 12);
    CHECK(fc::pick(rule(FollowAction::Stop), fc::single(1), used, rng) == -1);
    CHECK(fc::pick(rule(FollowAction::Next), fc::single(4), 1u << 4, rng) == 4); // only itself: the same slot again
    for (int i = 0; i < 50; ++i)
    {
        const int o = fc::pick(rule(FollowAction::Other), fc::single(4), used, rng);
        CHECK((o == 1 || o == 9));
    }
    // A chain {1, 4} counts as one: NEXT after its last entry skips its own slots, OTHER is outside it.
    const fc::From chain {1, 4, static_cast<std::uint16_t>((1u << 1) | (1u << 4))};
    CHECK(fc::pick(rule(FollowAction::Next), chain, used, rng) == 9);
    CHECK(fc::pick(rule(FollowAction::Prev), chain, used, rng) == 9);
    CHECK(fc::pick(rule(FollowAction::Other), chain, used, rng) == 9);

    // The packed form (the SP-16 APP's property and the command's): a round trip, clamps, another app's banks.
    const auto r = rule(FollowAction::Goto, 7, 35, 12, true);
    CHECK(model::unpackFollow(model::packFollow(r)) == r);
    CHECK(model::unpackFollow(model::packFollow(rule(FollowAction::Goto, 1, 100, 40))).action == FollowAction::Off);
    CHECK(model::unpackFollow(0).count == 1);
    CHECK(model::unpackFollow(0).chance == 100);
    CHECK(model::unpackFollow(99).action == FollowAction::Off); // an unknown action
}

TEST_CASE("follow: a pattern's NEXT after COUNT 2 lands exactly on the pass end", "[follow]")
{
    FollowRig r;
    r.patternsWithSteps(3, {rule(FollowAction::Next, 2)});
    r.clock.play();
    r.runTo(16.5);
    REQUIRE(r.passes.size() >= 5);
    CHECK(r.patterns() == std::vector<int> {0, 0, 1, 1, 1});
    CHECK(r.passes[2].start == Catch::Approx(8.0)); // pattern 2 starts on pattern 1's second pass end
    // Every pass's step 1 sounded once, on its pass start.
    const auto on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() >= 5);
    for (std::size_t i = 0; i < 5; ++i)
        CHECK(on[i].frame == frameOf(4.0 * static_cast<double>(i)));
    CHECK(r.follow.actions() == 1);
}

TEST_CASE("follow: defaults change nothing", "[follow]")
{
    FollowRig r;
    r.patternsWithSteps(3);
    r.clock.play();
    r.runTo(16.5);
    CHECK(r.patterns() == std::vector<int> {0, 0, 0, 0, 0});
    CHECK(r.follow.actions() == 0);
}

TEST_CASE("follow: NEXT skips steps kept past the end of a shortened four-bar pattern", "[follow]")
{
    FollowRig r;
    auto playing = pattern(64, 0, {0});
    playing.follow = rule(FollowAction::Next);
    r.setPattern(0, 0, playing);
    r.setPattern(0, 1, pattern(64, 0, {64})); // bar 5's stored step is outside the pattern's LENGTH
    r.setPattern(0, 2, pattern(128, 0, {64})); // same address, playable in an eight-bar pattern
    r.clock.play();
    r.runTo(16.05);
    REQUIRE(r.passes.size() == 2);
    CHECK(r.passes[1].start == Catch::Approx(16.0));
    CHECK(r.passes[1].pattern == 2);
}

TEST_CASE("follow: STOP stops at the pass end; nothing of the next pass sounds", "[follow]")
{
    FollowRig r;
    auto p = pattern(16, 0, {0, 8}); // lint-ok: steps
    p.follow = rule(FollowAction::Stop, 2);
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runTo(20.0);
    REQUIRE(r.stopBlocks.size() == 1);
    const auto end = frameOf(8.0); // the second pass ends here
    CHECK(r.stopBlocks[0] == end / engine::kBlockFrames);
    const auto on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() == 4); // steps 1 and 9 of both passes
    CHECK(on.back().frame == frameOf(6.0));
    for (const auto& h : on)
        CHECK(h.frame < end);
}

TEST_CASE("follow: CHANCE repeats exactly with the same seed (a render's own engine)", "[follow]")
{
    const auto run = [](std::uint32_t seed, bool reseed) {
        FollowRig r;
        r.patternsWithSteps(8, {rule(FollowAction::Random, 1, 60), rule(FollowAction::Random, 1, 60),
                                rule(FollowAction::Random, 1, 60), rule(FollowAction::Random, 1, 60),
                                rule(FollowAction::Random, 1, 60), rule(FollowAction::Random, 1, 60),
                                rule(FollowAction::Random, 1, 60), rule(FollowAction::Random, 1, 60)});
        if (reseed)
            r.follow.seed(seed);
        r.clock.play();
        r.runTo(4.0 * 40); // lint-ok: 40 passes
        return r.patterns();
    };
    const auto a = run(0, false), b = run(0, false); // two fresh players: the fixed seed
    CHECK(a == b);
    CHECK(a.size() >= 40);
    const auto c = run(12345, true), d = run(12345, true); // lint-ok: a seed
    CHECK(c == d);
    CHECK(c != a);
    // Not every pass switches (CHANCE 60 %), and more than one pattern is reached.
    int same = 0;
    for (std::size_t i = 1; i < a.size(); ++i)
        same += a[i] == a[i - 1] ? 1 : 0;
    CHECK(same > 0);
    CHECK(same < static_cast<int>(a.size()) - 1);
}

TEST_CASE("follow: a chain counts as one and the action ends it", "[follow][chain]")
{
    FollowRig r;
    // Chain 1 → 2 (patterns 0, 1); pattern 0's rule (the chain's first) NEXT every chain cycle; pattern 1's own rule
    // GOTO 4 must not apply inside the chain.
    r.patternsWithSteps(4, {rule(FollowAction::Next, 1), rule(FollowAction::Goto, 1, 100, 3)});
    es::ChainPlan plan {};
    plan.scene = 0;
    plan.length = 2;
    plan.patterns[0] = 0;
    plan.patterns[1] = 1;
    r.plan = &plan;
    r.clock.play();
    r.runTo(20.5);
    // 0, 1 (one cycle) → NEXT after the chain's last entry, outside it: 2; the chain ended there, and pattern 2 has
    // no rule.
    CHECK(r.patterns() == std::vector<int> {0, 1, 2, 2, 2, 2});
    CHECK_FALSE(r.chain.active());
}

TEST_CASE("follow: a new chain counts its cycles from 1, at the last one's address too", "[follow][chain]")
{
    FollowRig r;
    r.patternsWithSteps(4, {rule(FollowAction::Next, 2)}); // after two cycles of the chain
    es::ChainPlan plan {};
    const es::ChainPlan none {};
    plan.length = 2;
    plan.patterns[1] = 1;
    r.plan = &plan;
    r.clock.play();
    r.runTo(9.0); // one cycle done
    r.plan = &none;
    r.stepFollow();
    plan.length = 3; // the allocator gave the new plan the freed one's address
    plan.patterns[2] = 2;
    r.plan = &plan;
    r.runTo(32.5);
    CHECK(r.patterns() == std::vector<int> {0, 1, 0, 1, 2, 0, 1, 2, 3});
}

TEST_CASE("follow: song mode and a waiting user request go first", "[follow]")
{
    SECTION("song mode")
    {
        FollowRig r;
        r.patternsWithSteps(3, {rule(FollowAction::Next, 1)});
        r.songMode = true;
        r.clock.play();
        r.runTo(12.5);
        CHECK(r.patterns() == std::vector<int> {0, 0, 0, 0});
        CHECK(r.follow.plays() == 0);
    }
    SECTION("a user request")
    {
        FollowRig r;
        r.patternsWithSteps(3, {rule(FollowAction::Next, 1)});
        r.clock.play();
        r.runTo(1.0);
        r.sw.request(0, 2); // queued to the pass end (PATTERN QUANTIZE PATTERN)
        r.runTo(8.5);
        CHECK(r.patterns() == std::vector<int> {0, 2, 2});
    }
}

TEST_CASE("follow: a waiting SHIFT+pattern goes before a scene follow",
          "[follow][chain]")
{
    FollowRig r;
    r.patternsWithSteps(3);
    r.patternsWithSteps(1, {}, 1);
    r.follow.setSceneRule(0, rule(FollowAction::Goto, 1, 100, 1));
    es::ChainPlan plan {};
    plan.scene = 0;
    plan.length = 3;
    plan.patterns[0] = 0;
    plan.patterns[1] = 1;
    plan.patterns[2] = 2;
    r.plan = &plan;
    r.clock.play();
    r.runTo(1.0);
    REQUIRE(r.chain.active());
    r.chain.setNext(0, 2); // not the chain's natural next entry 1
    REQUIRE(r.chain.next() == 2);
    r.runTo(4.5);
    REQUIRE(r.passes.size() >= 2);
    CHECK(r.passes[1].scene == 0);
    CHECK(r.passes[1].pattern == 2);
    CHECK(r.chain.active());
    CHECK(r.chain.next() == -1);
    CHECK(r.follow.actions() == 0);
}

TEST_CASE("follow: a scene's rule in plays and in bars; it wins over the pattern's", "[follow]")
{
    SECTION("plays: GOTO scene 2 on the same pattern number")
    {
        FollowRig r;
        r.patternsWithSteps(3, {rule(FollowAction::Next, 1)});
        r.patternsWithSteps(3, {}, 1);
        r.follow.setSceneRule(0, rule(FollowAction::Goto, 2, 100, 1));
        r.clock.play();
        r.runTo(12.5);
        // Pass 1 ends: the pattern rule (NEXT) → 1; pass 2 ends: the scene's second play → scene 2, pattern 2.
        REQUIRE(r.passes.size() >= 3);
        CHECK(r.passes[1].scene == 0);
        CHECK(r.passes[1].pattern == 1);
        CHECK(r.passes[2].scene == 1);
        CHECK(r.passes[2].pattern == 1);
        CHECK(r.passes[2].start == Catch::Approx(8.0));
    }
    SECTION("bars: a 2-bar pattern with COUNT 1 BAR goes at its first pass end")
    {
        FollowRig r;
        auto p = pattern(32, 0, {0}); // lint-ok: steps
        r.setPattern(0, 0, p);
        r.patternsWithSteps(1, {}, 1);
        r.follow.setSceneRule(0, rule(FollowAction::Next, 1, 100, 0, true));
        r.clock.play();
        r.runTo(9.0);
        REQUIRE(r.passes.size() >= 2);
        CHECK(r.passes[1].scene == 1);
        CHECK(r.passes[1].start == Catch::Approx(8.0));
    }
}

TEST_CASE("follow: a track's rule plays another pattern's steps until the pattern changes", "[follow][tracks]")
{
    FollowRig r;
    auto a = pattern(16, 0, {0});
    a.trackFollow[0] = rule(FollowAction::Next, 1);
    auto b = pattern(16, 0, {4}); // lint-ok: steps
    auto c = pattern(16, 0, {8}); // lint-ok: steps
    r.setPattern(0, 0, a);
    r.setPattern(0, 1, b);
    r.setPattern(0, 2, c);
    r.clock.play();
    r.runTo(12.0);
    // Pass 1: its own step 1; from pass 2 on, pattern 2's step 5 (its rule OFF: it stays); the pattern is still 1.
    CHECK(r.patterns() == std::vector<int> {0, 0, 0});
    CHECK(r.follow.trackSource(0) == 1);
    CHECK(r.seq.trackSource(0) == 1);
    auto on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() == 3);
    CHECK(on[0].frame == frameOf(0.0));
    CHECK(on[1].frame == frameOf(5.0));
    CHECK(on[2].frame == frameOf(9.0));
    // Another pattern: every track back on its own steps.
    r.sw.request(0, 2); // lands on the pass end at 16
    r.runTo(18.5);
    CHECK(r.seq.trackSource(0) == -1);
    CHECK(r.follow.trackSource(0) == -1);
    on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() == 5);
    CHECK(on[3].frame == frameOf(13.0)); // still pattern 2's step 5 in pattern 1's last pass
    CHECK(on[4].frame == frameOf(18.0)); // pattern 3's own step 9
}

TEST_CASE("follow: song mode puts every track back on its own steps", "[follow][tracks]")
{
    FollowRig r;
    auto a = pattern(16, 0, {0});
    a.trackFollow[0] = rule(FollowAction::Next, 1);
    auto b = pattern(16, 0, {4}); // lint-ok: steps
    r.setPattern(0, 0, a);
    r.setPattern(0, 1, b);
    r.clock.play();
    r.runTo(10.0);
    REQUIRE(r.seq.trackSource(0) == 1); // pattern 2's steps since the pass end at 4
    r.songMode = true;
    r.runTo(15.0);
    CHECK(r.seq.trackSource(0) == -1);
    const auto on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() == 4);
    CHECK(on[2].frame == frameOf(9.0));
    CHECK(on[3].frame == frameOf(12.0)); // its own step 1, not pattern 2's step 5 at 13
}

TEST_CASE("follow: a START while running (MIDI clock) puts every track back on its own steps", "[follow][tracks]")
{
    FollowRig r;
    auto a = pattern(16, 0, {0});
    a.trackFollow[0] = rule(FollowAction::Next, 1);
    auto b = pattern(16, 0, {4}); // lint-ok: steps
    r.setPattern(0, 0, a);
    r.setPattern(0, 1, b);
    r.clock.play();
    r.runTo(10.0);
    REQUIRE(r.seq.trackSource(0) == 1); // pattern 2's steps since the pass end at 4
    const auto before = r.of(NoteKind::On, 0).size();
    const std::int64_t restart = r.clock.block * engine::kBlockFrames;
    r.clock.play(); // from the top again, with no stop in between
    r.runTo(0.5);
    CHECK(r.seq.trackSource(0) == -1);
    const auto on = r.of(NoteKind::On, 0);
    REQUIRE(on.size() == before + 1);
    CHECK(on.back().frame == restart); // its own step 1, not pattern 2's step 5 a quarter later
}

TEST_CASE("follow: a pattern that plays shorter than a pass still starts the counts again", "[follow]")
{
    FollowRig r;
    r.patternsWithSteps(3, {rule(FollowAction::Next, 2)});
    r.sw.setUnit(es::SwitchUnit::Beat);
    r.clock.play();
    r.runTo(4.5);
    REQUIRE(r.follow.plays() == 1); // pattern 1's first pass ended at 4
    r.sw.request(0, 1); // pattern 2 from 5 …
    r.runTo(5.5);
    r.sw.request(0, 0); // … and pattern 1 again from 6: it counts from 1
    r.runTo(14.5);
    // 6 → 10 is its first pass, 10 → 14 its second: NEXT at 14, not at 10.
    CHECK(r.patterns() == std::vector<int> {0, 0, 1, 0, 0, 1});
    CHECK(r.passes.back().start == Catch::Approx(14.0));
}

TEST_CASE("follow: the engine runs it in its transport step (NEXT, then STOP)", "[follow][engine]")
{
    std::vector<const es::PatternData*> built;
    {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        for (int k = 0; k < 2; ++k)
        {
            auto p = pattern(16, 0, {0});
            p.follow = rule(k == 0 ? FollowAction::Next : FollowAction::Stop);
            built.push_back(es::buildPattern(p));
            e->sequencer().install(0, k, built.back());
            e->switcher().setPatternLength(0, k, 16);
        }
        e->transport().setTempo(120.0);
        e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        const double blockPpq = engine::kBlockFrames * 2.0 / 44100.0; // 120 BPM
        double switchedAt = -1.0, lastPlaying = -1.0;
        for (int b = 0; b < 4000 && (b < 4 || e->context().playing); ++b) // 8 quarters ≈ 2,760 blocks
        {
            {
                base::rt::ScopedRealtimeThread rt; // nothing on the follow path allocates or locks
                e->processBlock();
            }
            if (e->context().playing)
                lastPlaying = e->context().ppqStart;
            if (switchedAt < 0.0 && e->switcher().state().pattern == 1)
                switchedAt = e->context().ppqStart;
        }
        CHECK(switchedAt > 4.0 - 2 * blockPpq);  // pattern 1 from pattern 0's pass end (NEXT) …
        CHECK(switchedAt < 4.0 + blockPpq);
        CHECK(e->followPlayer().actions() == 2); // … then pattern 1's STOP
        CHECK_FALSE(e->context().playing);
        CHECK(lastPlaying <= 8.0);               // the last block that played holds pattern 1's pass end
        CHECK(lastPlaying > 8.0 - blockPpq);
    }
    for (const auto* d : built)
        es::destroyPattern(d);
}
