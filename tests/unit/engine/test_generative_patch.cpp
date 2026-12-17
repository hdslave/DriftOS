// GENERATE: WOGGLE's patch. Each destination (HITS, ROTATE, SLIDE) on its own, the INPUT that feeds them (the woggled
// or the stepped value), and SLIDE moving every hit from its own step, by whole steps (GRID) or 1/960 step (FREE).
#include "engine/seq/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>

using engine::seq::decide;
using engine::seq::GenClock;
using engine::seq::GenSpec;
using engine::seq::kGenSlideUnits;
using engine::seq::kGenToHits;
using engine::seq::kGenToRotate;
using engine::seq::kGenToSlide;
using engine::seq::landAt;
using engine::seq::woggleAt;

namespace
{
constexpr std::uint64_t kSeed = 0x5EED, kStarts = 2;

GenSpec moving(std::uint8_t dest, int woggle = 100)
{
    GenSpec g;
    g.enabled = true;
    g.hits = 5;
    g.length = 16;
    g.woggle = static_cast<std::uint8_t>(woggle);
    g.rate = 1; // a new value every two steps
    g.smooth = 50;
    g.disturb = 40;
    g.dest = dest;
    return g;
}

GenClock at(long long step)
{
    return GenClock {step * GenClock::kTicks};
}

int phaseOf(long long step, int span)
{
    return static_cast<int>(((step % span) + span) % span);
}

// Where the still cell's hits start, over steps [from, to).
std::set<long long> homes(const GenSpec& spec, long long from, long long to)
{
    std::set<long long> out;
    for (auto k = from; k < to; ++k)
        if (engine::seq::genHit(spec.hits, 16, spec.rotate, spec.part, phaseOf(k, 16)))
            out.insert(k);
    return out;
}
} // namespace

TEST_CASE("generative patch: WOGGLE moves only the destinations patched", "[seq][generative][woggle]")
{
    int hitMoves = 0, rotMoves = 0, slides = 0;
    for (long long clock = 0; clock < 256; ++clock)
    {
        const auto all = woggleAt(moving(kGenToHits | kGenToRotate | kGenToSlide), 16, clock, kSeed, kStarts);
        const auto hits = woggleAt(moving(kGenToHits), 16, clock, kSeed, kStarts);
        const auto rotate = woggleAt(moving(kGenToRotate), 16, clock, kSeed, kStarts);
        const auto slide = woggleAt(moving(kGenToSlide), 16, clock, kSeed, kStarts);
        const auto none = woggleAt(moving(0), 16, clock, kSeed, kStarts);
        CHECK(hits.hitDelta == all.hitDelta);
        CHECK(hits.rotDelta == 0);
        CHECK(hits.slide == 0);
        CHECK(rotate.rotDelta == all.rotDelta);
        CHECK(rotate.hitDelta == 0);
        CHECK(slide.slide == all.slide);
        CHECK(slide.hitDelta == 0);
        CHECK(slide.rotDelta == 0);
        CHECK(none.hitDelta == 0);
        CHECK(none.rotDelta == 0);
        CHECK(none.slide == 0);
        // The source, the velocity and the bursts do not depend on the patch.
        CHECK(none.woggled == all.woggled);
        CHECK(none.velocity == all.velocity);
        CHECK(none.burstRatchet == all.burstRatchet);
        hitMoves += all.hitDelta != 0 ? 1 : 0;
        rotMoves += all.rotDelta != 0 ? 1 : 0;
        slides += all.slide != 0 ? 1 : 0;
    }
    CHECK(hitMoves > 0);
    CHECK(rotMoves > 0);
    CHECK(slides > 0);

    // With nothing patched the cell stands still, and its hits still swing in velocity.
    const auto none = moving(0);
    auto still = none;
    still.woggle = 0;
    bool swings = false;
    for (int k = 0; k < 64; ++k)
    {
        const auto d = decide(none, false, k % 16, 16, at(k), kSeed, kStarts);
        CHECK(d.play == decide(still, false, k % 16, 16, at(k), kSeed, kStarts).play);
        swings |= d.play && d.velocity != 100;
    }
    CHECK(swings);
}

TEST_CASE("generative patch: the default patch is HITS and ROTATE from the woggled value", "[seq][generative][woggle]")
{
    const GenSpec g;
    CHECK(g.dest == (kGenToHits | kGenToRotate));
    CHECK(g.input == static_cast<std::uint8_t>(model::GenInput::Woggled));
    CHECK(g.slide == static_cast<std::uint8_t>(model::GenSlide::Grid));

    const model::GenerativeSettings saved;
    const auto spec = engine::seq::specFrom(saved);
    CHECK(spec.dest == (kGenToHits | kGenToRotate));
    CHECK(spec.input == 0);
    CHECK(spec.slide == 0);

    model::GenerativeSettings patched;
    patched.toHits = false;
    patched.toSlide = true;
    patched.input = model::GenInput::Stepped;
    patched.slide = model::GenSlide::Free;
    const auto other = engine::seq::specFrom(patched);
    CHECK(other.dest == (kGenToRotate | kGenToSlide));
    CHECK(other.input == 1);
    CHECK(other.slide == 1);
}

TEST_CASE("generative patch: INPUT STEPPED feeds the held sample, WOGGLED the slewed one", "[seq][generative][woggle]")
{
    auto woggled = moving(kGenToHits | kGenToRotate | kGenToSlide);
    woggled.rate = 3; // a bar, so SMOOTH has room to glide
    woggled.smooth = 100;
    woggled.disturb = 0;
    auto stepped = woggled;
    stepped.input = static_cast<std::uint8_t>(model::GenInput::Stepped);
    const auto velocityOf = [](int value) { return std::clamp(40 + (value + 1000) / 2 * 87 / 1000, 1, 127); };
    int differ = 0;
    for (long long clock = 0; clock < 128; ++clock)
    {
        const auto w = woggleAt(woggled, 16, clock, kSeed, kStarts);
        const auto s = woggleAt(stepped, 16, clock, kSeed, kStarts);
        CHECK(w.stepped == s.stepped);
        CHECK(w.woggled == s.woggled); // the traces are the same; only what feeds the destinations changes
        CHECK(w.velocity == velocityOf(w.woggled));
        CHECK(s.velocity == velocityOf(s.stepped));
        // A stepped input holds for the whole clock period.
        if (! s.clockEdge)
        {
            const auto before = woggleAt(stepped, 16, clock - 1, kSeed, kStarts);
            CHECK(s.hitDelta == before.hitDelta);
            CHECK(s.rotDelta == before.rotDelta);
            CHECK(s.slide == before.slide);
        }
        differ += w.hitDelta != s.hitDelta || w.slide != s.slide ? 1 : 0;
    }
    CHECK(differ > 0);
}

TEST_CASE("generative patch: SLIDE GRID moves each hit by whole steps from its own step", "[seq][generative][slide]")
{
    for (int input = 0; input < 2; ++input)
        for (int rate : {0, 1, 2})
        {
            CAPTURE(input, rate);
            auto g = moving(kGenToSlide);
            g.input = static_cast<std::uint8_t>(input);
            g.rate = static_cast<std::uint8_t>(rate);
            constexpr long long kFrom = 0, kTo = 160;
            // Every hit of the still cell lands slide steps away, and keeps the chaos (velocity) of where it started.
            std::map<long long, int> expected; // landing step → velocity of the first hit to land there
            int moved = 0;
            for (const auto home : homes(g, kFrom - 8, kTo + 8))
            {
                const auto c = woggleAt(g, 16, home, kSeed, kStarts);
                CHECK(c.slide % kGenSlideUnits == 0);
                CHECK(std::abs(c.slide) <= engine::seq::slideReach(16) * kGenSlideUnits);
                const long long land = home + c.slide / kGenSlideUnits;
                moved += land != home ? 1 : 0;
                expected.emplace(land, c.velocity);
            }
            CHECK(moved > 0);
            for (auto k = kFrom; k < kTo; ++k)
            {
                CAPTURE(k);
                const auto l = landAt(g, g.part, phaseOf(k, 16), 16, at(k), kSeed, kStarts);
                const auto it = expected.find(k);
                REQUIRE(l.hit == (it != expected.end()));
                CHECK(l.offset == 0);
                if (l.hit)
                    CHECK(l.chaos.velocity == it->second);
                const auto d = decide(g, false, phaseOf(k, 16), 16, at(k), kSeed, kStarts);
                CHECK(d.play == l.hit);
                CHECK(d.offset == 0);
            }
        }
}

TEST_CASE("generative patch: SLIDE FREE lands between steps, on the nearest one", "[seq][generative][slide]")
{
    auto g = moving(kGenToSlide);
    g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
    constexpr long long kFrom = 0, kTo = 160;
    std::map<long long, int> nearest; // owning step → the landing nearest to it, in kGenSlideUnits from the step
    int offGrid = 0;
    for (const auto home : homes(g, kFrom - 8, kTo + 8))
    {
        const auto c = woggleAt(g, 16, home, kSeed, kStarts);
        CHECK(std::abs(c.slide) <= engine::seq::slideReach(16) * kGenSlideUnits);
        const long long land = home * kGenSlideUnits + c.slide;
        const long long owner = (land + kGenSlideUnits / 2 - (land + kGenSlideUnits / 2 < 0 ? kGenSlideUnits - 1 : 0)) /
                                kGenSlideUnits;
        const int offset = static_cast<int>(land - owner * kGenSlideUnits);
        REQUIRE(offset >= -kGenSlideUnits / 2);
        REQUIRE(offset < kGenSlideUnits / 2);
        offGrid += offset != 0 ? 1 : 0;
        const auto it = nearest.find(owner);
        if (it == nearest.end() || std::abs(offset) < std::abs(it->second))
            nearest[owner] = offset;
    }
    CHECK(offGrid > 0);
    for (auto k = kFrom; k < kTo; ++k)
    {
        CAPTURE(k);
        const auto l = landAt(g, g.part, phaseOf(k, 16), 16, at(k), kSeed, kStarts);
        const auto it = nearest.find(k);
        REQUIRE(l.hit == (it != nearest.end()));
        if (l.hit)
            CHECK(l.offset == it->second);
        // PLAY times the note it plays with the hit.
        const auto d = decide(g, false, phaseOf(k, 16), 16, at(k), kSeed, kStarts);
        CHECK(d.play == l.hit);
        CHECK(d.offset == (l.hit ? l.offset : 0));
    }
}

TEST_CASE("generative patch: FREE timing follows the route", "[seq][generative][slide]")
{
    auto g = moving(kGenToSlide);
    g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
    int checked = 0;
    for (long long k = 0; k < 160; ++k)
    {
        const int phase = phaseOf(k, 16);
        const auto l = landAt(g, g.part, phase, 16, at(k), kSeed, kStarts);
        if (! l.hit || l.offset == 0)
            continue;
        ++checked;
        for (int route = 0; route < 3; ++route)
        {
            g.route = static_cast<std::uint8_t>(route);
            const auto bare = decide(g, false, phase, 16, at(k), kSeed, kStarts);
            const auto dressed = decide(g, true, phase, 16, at(k), kSeed, kStarts);
            // GATE only opens stored steps; PLAY and ADD voice the bare hit at its own time.
            CHECK(bare.offset == (route == 1 ? 0 : l.offset));
            // PLAY and GATE move the stored step with the hit. ADD plays a stored step where it was written.
            CHECK(dressed.offset == (route == 2 ? 0 : l.offset));
        }
        g.route = 0;
    }
    CHECK(checked > 0);
}

TEST_CASE("generative patch: SLIDE carries a hit across the loop and leaves a still cell alone",
          "[seq][generative][slide]")
{
    // A track loop of 12 steps with a cell of 5: the hits slide in time, so a hit near the loop's end can land in the
    // next pass and the pass that starts there finds it.
    auto g = moving(kGenToSlide);
    g.length = 5;
    g.hits = 2;
    g.input = static_cast<std::uint8_t>(model::GenInput::Stepped); // the raw sample: whole-step slides are common
    constexpr int kSpan = 12;
    std::map<long long, long long> expected; // landing step → the step its hit started on (the earliest, on a tie)
    for (long long k = -8; k < 248; ++k)
        if (engine::seq::genHit(g.hits, 5, 0, 0, phaseOf(k, kSpan)))
        {
            const auto c = woggleAt(g, 5, k, kSeed, kStarts);
            expected.emplace(k + c.slide / kGenSlideUnits, k);
        }
    const auto pass = [](long long k) { return (k - phaseOf(k, kSpan)) / kSpan; };
    int across = 0;
    for (long long k = 0; k < 240; ++k)
    {
        CAPTURE(k);
        const auto l = landAt(g, g.part, phaseOf(k, kSpan), kSpan, at(k), kSeed, kStarts);
        const auto it = expected.find(k);
        CHECK(l.hit == (it != expected.end()));
        if (l.hit && it != expected.end() && pass(it->second) != pass(k))
            ++across; // started in the pass before (or after) the one it plays in
    }
    CHECK(across > 0);

    // At WOGGLE 0, or with SLIDE unpatched, every step is the still cell.
    auto flat = g;
    flat.woggle = 0;
    auto unpatched = g;
    unpatched.dest = 0;
    for (long long k = 0; k < 48; ++k)
    {
        const bool home = engine::seq::genHit(g.hits, 5, 0, 0, phaseOf(k, kSpan));
        CHECK(decide(flat, false, phaseOf(k, kSpan), kSpan, at(k), kSeed, kStarts).play == home);
        CHECK(decide(unpatched, false, phaseOf(k, kSpan), kSpan, at(k), kSeed, kStarts).play == home);
        CHECK(decide(unpatched, false, phaseOf(k, kSpan), kSpan, at(k), kSeed, kStarts).offset == 0);
    }
}

TEST_CASE("generative patch: SMOOTH glides the woggled value across every clock edge", "[seq][generative][woggle]")
{
    // A clocked value that jumps once a period moves every hit in a block on the clock edge. SMOOTH glides from the
    // last period's value to the next, so with SMOOTH above 0 a step never moves further than the glide allows.
    for (int rate : {1, 2, 3})
        for (int smooth : {10, 35, 50, 100})
            for (int disturb : {0, 30, 100})
            {
                CAPTURE(rate, smooth, disturb);
                auto g = moving(kGenToSlide);
                g.rate = static_cast<std::uint8_t>(rate);
                g.smooth = static_cast<std::uint8_t>(smooth);
                g.disturb = static_cast<std::uint8_t>(disturb);
                const int period = engine::seq::kGenRateSteps[rate];
                // Full scale is ±1000; a glide over smooth % of the period moves at most 2000 a glide, per sixteenth.
                const int glideSteps = std::max(1, smooth * period / 100);
                const int most = (2000 + glideSteps - 1) / glideSteps + 2;
                int prev = woggleAt(g, 16, -1, kSeed, kStarts).woggled;
                int biggest = 0;
                for (long long clock = 0; clock < 256; ++clock)
                {
                    const int w = woggleAt(g, 16, clock, kSeed, kStarts).woggled;
                    biggest = std::max(biggest, std::abs(w - prev));
                    prev = w;
                }
                CHECK(biggest <= most);
            }
}

TEST_CASE("generative patch: SMOOTH 0 still steps on the clock edge", "[seq][generative][woggle]")
{
    auto g = moving(kGenToSlide);
    g.rate = 3;
    g.smooth = 0;
    g.disturb = 0;
    for (long long clock = 0; clock < 256; ++clock)
        if (! woggleAt(g, 16, clock, kSeed, kStarts).clockEdge)
            CHECK(woggleAt(g, 16, clock, kSeed, kStarts).woggled == woggleAt(g, 16, clock - 1, kSeed, kStarts).woggled);
}

TEST_CASE("generative patch: SLIDE FREE is finer than OFF SET", "[seq][generative][slide]")
{
    auto g = moving(kGenToSlide);
    g.slide = static_cast<std::uint8_t>(model::GenSlide::Free);
    g.rate = 3;
    g.smooth = 100;
    int finer = 0;
    for (long long clock = 0; clock < 256; ++clock)
        finer += woggleAt(g, 16, clock, kSeed, kStarts).slide % engine::seq::kGenSlidePerOffset != 0 ? 1 : 0;
    CHECK(finer > 0);
}
