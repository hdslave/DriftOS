// GENERATE: WOGGLE's patch. Each destination (HITS, ROTATE, SLIDE) on its own, the INPUT that feeds them (the woggled
// or the stepped value), and SLIDE moving every hit from its own step, by whole steps (GRID) or 1/48 step (FREE).
#include "base/RetriggerRates.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"

#include <catch_amalgamated.hpp>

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
using engine::seq::kGenToVel;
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

TEST_CASE("The unit's folded WOGGLE draws preserve the full remainder", "[seq][generative][woggle]")
{
    using engine::seq::detail::foldedDraw;
    for (std::uint64_t h : {0ull, 1ull, 2000ull, 2001ull, 0xffffffffffffffffull})
        CHECK(foldedDraw(h) % 2001u == h % 2001ull);
    for (std::uint64_t i = 0; i < 4096; ++i)
    {
        const auto h = engine::seq::detail::mix64(i);
        CHECK(foldedDraw(h) % 2001u == h % 2001ull);
    }
}

TEST_CASE("Moving RANDOM HALF peers match cold lookups across wraps, edits and seeks", "[seq][generative][kit]")
{
    using namespace engine::seq;
    auto g = moving(kGenToHits | kGenToRotate | kGenToSlide, 95);
    g.cell = model::kGenCellRandom;
    g.part = 3;
    g.length = 0;
    g.hits = 29;
    g.roll = 76;
    g.role = model::kit::Closed;
    g.kitCell = true;
    g.phrase = 1;
    g.pins = 1u << 4;
    g.rests = 1u << 7;
    RandomHalf half;
    constexpr int span = 47;
    const auto read = [](int, bool&, bool&) { return true; };
    for (int stride : {12, 16, 24, 32, 48, 96})
        for (int mode = 0; mode < 8; ++mode)
        {
            g.slide = static_cast<std::uint8_t>(mode & 1);
            g.input = static_cast<std::uint8_t>((mode >> 1) & 1);
            g.clock = static_cast<std::uint8_t>(mode >> 2);
            g.freeSteps = 2.35f;
            g.slideDepth = static_cast<std::uint8_t>(mode % 3 == 0 ? 100 : 25);
            for (int i : {-1, 0, 1, 17, 18, 19, 19, 4, 46, 47, 48, 35, 6, 7, 8})
            {
                const int phase = phaseOf(i, span);
                const GenClock clock{i * stride, stride};
                RollRow row;
                row.observe(0, g, phase, span, clock, kSeed, kStarts, read, &half);
                for (int delta = -1; delta <= 1; ++delta)
                {
                    const int step = phaseOf(i + delta, span);
                    const auto cold = landAt(g, g.part, step, span, clock.advance(delta), kSeed, kStarts);
                    const bool predicted = delta < 0 ? row.before != 0 : delta > 0 ? row.after != 0 : row.here != 0;
                    CHECK(predicted == cold.hit);
                }
                const auto d = decide(g, false, phase, span, clock, kSeed, kStarts, &half);
                const auto cold = decide(g, false, phase, span, clock, kSeed, kStarts);
                CHECK(d.hit == cold.hit);
                CHECK(d.velocity == cold.velocity);
                CHECK(d.from == cold.from);
                CHECK(d.offset == cold.offset);
                CHECK(d.rollShape == cold.rollShape);
                CHECK(d.rollSpeed == cold.rollSpeed);
            }
        }
}

TEST_CASE("generative patch: WOGGLE moves only the destinations patched", "[seq][generative][woggle]")
{
    int hitMoves = 0, rotMoves = 0, slides = 0, velSwings = 0;
    for (long long clock = 0; clock < 256; ++clock)
    {
        const auto all =
            woggleAt(moving(kGenToHits | kGenToRotate | kGenToSlide | kGenToVel), 16, clock, kSeed, kStarts);
        const auto hits = woggleAt(moving(kGenToHits), 16, clock, kSeed, kStarts);
        const auto rotate = woggleAt(moving(kGenToRotate), 16, clock, kSeed, kStarts);
        const auto slide = woggleAt(moving(kGenToSlide), 16, clock, kSeed, kStarts);
        const auto vel = woggleAt(moving(kGenToVel), 16, clock, kSeed, kStarts);
        const auto none = woggleAt(moving(0), 16, clock, kSeed, kStarts);
        CHECK(hits.hitDelta == all.hitDelta);
        CHECK(hits.rotDelta == 0);
        CHECK(hits.slide == 0);
        CHECK(hits.velocity == 100);
        CHECK(rotate.rotDelta == all.rotDelta);
        CHECK(rotate.hitDelta == 0);
        CHECK(rotate.velocity == 100);
        CHECK(slide.slide == all.slide);
        CHECK(slide.hitDelta == 0);
        CHECK(slide.rotDelta == 0);
        CHECK(slide.velocity == 100);
        CHECK(vel.velocity == all.velocity);
        CHECK(vel.hitDelta == 0);
        CHECK(vel.rotDelta == 0);
        CHECK(vel.slide == 0);
        CHECK(none.hitDelta == 0);
        CHECK(none.rotDelta == 0);
        CHECK(none.slide == 0);
        CHECK(none.velocity == 100);
        // The source and the bursts do not depend on the patch.
        CHECK(none.woggled == all.woggled);
        CHECK(none.burstRatchet == all.burstRatchet);
        hitMoves += all.hitDelta != 0 ? 1 : 0;
        rotMoves += all.rotDelta != 0 ? 1 : 0;
        slides += all.slide != 0 ? 1 : 0;
        velSwings += all.velocity != 100 ? 1 : 0;
    }
    CHECK(hitMoves > 0);
    CHECK(rotMoves > 0);
    CHECK(slides > 0);
    CHECK(velSwings > 0);

    // With nothing patched the cell stands still and every hit stays at velocity 100.
    const auto none = moving(0);
    auto still = none;
    still.woggle = 0;
    for (int k = 0; k < 64; ++k)
    {
        const auto d = decide(none, false, k % 16, 16, at(k), kSeed, kStarts);
        CHECK(d.play == decide(still, false, k % 16, 16, at(k), kSeed, kStarts).play);
        CHECK(d.velocity == 100);
    }
}

TEST_CASE("generative patch: VEL scales its velocity swing with WOGGLE and VEL depth",
          "[seq][generative][woggle][vel]")
{
    const auto range = [](int woggle, int depth) {
        auto g = moving(kGenToVel, woggle);
        g.velDepth = static_cast<std::uint8_t>(depth);
        int low = 127, high = 0;
        for (long long clock = 0; clock < 128; ++clock)
        {
            const auto c = woggleAt(g, 16, clock, kSeed, kStarts);
            low = std::min(low, c.velocity);
            high = std::max(high, c.velocity);
        }
        return high - low;
    };
    const int full = range(100, 100);
    const int half = range(50, 100);
    const int quarter = range(25, 100);
    CHECK(full > 0);
    CHECK(half > 0);
    CHECK(quarter > 0);
    CHECK(full > half);
    CHECK(half > quarter);
    CHECK(range(0, 100) == 0);
    CHECK(range(100, 50) > 0);
    CHECK(range(100, 50) < full);
    CHECK(range(100, 0) == 0);
}

TEST_CASE("generative patch: the default patch is HITS, ROTATE and VEL from the woggled value",
          "[seq][generative][woggle]")
{
    const GenSpec g;
    CHECK(g.dest == (kGenToHits | kGenToRotate | kGenToVel));
    CHECK(g.input == static_cast<std::uint8_t>(model::GenInput::Woggled));

    const model::GenerativeSettings saved;
    const auto spec = engine::seq::specFrom(saved);
    CHECK(spec.dest == (kGenToHits | kGenToRotate | kGenToVel));
    CHECK(spec.input == 0);
    CHECK(spec.velDepth == 100);

    model::GenerativeSettings patched;
    patched.toHits = false;
    patched.toVel = false;
    patched.velDepth = 42;
    patched.input = model::GenInput::Stepped;
    const auto other = engine::seq::specFrom(patched);
    CHECK(other.dest == kGenToRotate);
    CHECK(other.input == 1);
    CHECK(other.velDepth == 42);
}

TEST_CASE("generative patch: INPUT STEPPED feeds the held sample, WOGGLED the slewed one", "[seq][generative][woggle]")
{
    auto woggled = moving(kGenToHits | kGenToRotate | kGenToSlide | kGenToVel);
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
    g.slide = 1; // FREE
    constexpr long long kFrom = 0, kTo = 160;
    std::map<long long, int> nearest; // owning step → the landing nearest to it, in 1/48 step from the step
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
    g.slide = 1; // FREE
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

TEST_CASE("GROOVE preserves each part and fades in its accents and timing", "[seq][generative][groove]")
{
    auto g = moving(kGenToHits | kGenToRotate | kGenToSlide);
    g.groove = true;
    g.slide = 1;
    g.seed = 7;
    CHECK_FALSE(engine::seq::slides(g));
    CHECK(engine::seq::timingReach(g) == 0.125);
    for (int cell = 0; cell < model::kGenCells; ++cell)
        for (int part = 0; part < 4; ++part)
        {
            g.cell = static_cast<std::uint8_t>(cell);
            g.part = static_cast<std::uint8_t>(part);
            g.rotate = 3;
            auto dry = g;
            dry.woggle = 0;
            auto light = g;
            light.woggle = 1;
            engine::seq::RandomHalf half;
            for (int i = 0; i < 32; ++i)
            {
                const auto a = decide(dry, false, i, 32, at(i), kSeed, kStarts);
                const auto b = decide(light, false, i, 32, at(i), kSeed, kStarts);
                const auto c = decide(g, false, i, 32, at(i), 99, 7, &half);
                CHECK(a.play == b.play);
                CHECK(a.play == c.play);
                CHECK(c.offset == 0);
                CHECK(c.from == 0);
                CHECK(b.velocity == 100);
                CHECK(std::abs(b.drift) <= 1);
                CHECK(c.velocity >= 74);
                CHECK(c.velocity <= 126);
                CHECK(std::abs(c.drift) <= engine::seq::kGenGrooveReach);
                if (i % engine::seq::cellSteps(g, 32) == 0)
                    CHECK(c.drift == 0);
            }
        }
    g.cell = 0;
    g.hits = 16;
    g.part = 0;
    int early = 0, late = 0;
    for (int i = 0; i < 128; ++i)
    {
        const auto hit = decide(g, false, i % 16, 16, at(i), kSeed, kStarts);
        if (i % 4 == 0)
            CHECK(hit.velocity >= 100);
        if (i % 2 == 1)
            CHECK(hit.velocity <= 90);
        early += hit.drift < 0;
        late += hit.drift > 0;
        auto add = g;
        add.route = 2;
        CHECK(decide(add, true, i % 16, 16, at(i), kSeed, kStarts).drift == 0);
    }
    CHECK(early > 0);
    CHECK(late > 0);
}

TEST_CASE("ACTIVITY fits the drum part and GROOVE keeps its ghost notes quiet", "[generative][kit][groove]")
{
    using namespace model::kit;
    std::array<GenSpec, 3> kit{};
    kit[0].role = Kick;
    kit[1].role = Snare;
    kit[2].role = Closed;
    for (auto& g : kit)
    {
        g.enabled = g.groove = true;
        g.woggle = 85;
    }
    engine::seq::arrangeKit(kit);
    for (int seed = 1; seed <= 16; ++seed)
    {
        for (auto& g : kit)
        {
            g.seed = static_cast<std::uint8_t>(seed);
            unsigned previous = 0;
            for (const int activity : {0, 15, 35, 50, 65, 75, 85, 100})
            {
                g.activity = static_cast<std::uint8_t>(activity);
                unsigned mask = 0;
                for (int i = 0; i < 16; ++i)
                {
                    const auto d = decide(g, false, i, 16, at(i), kSeed, kStarts);
                    if (d.play)
                        mask |= 1u << i;
                    CHECK(d.play == landAt<true>(g, 0, i, 16, at(i), kSeed, kStarts).hit);
                }
                CHECK((previous & mask) == previous);
                if (activity == 0)
                    CHECK(mask == 0);
                if (activity == 50)
                    CHECK(mask == g.kitHits);
                if (activity >= 15 && g.role == Snare)
                    CHECK((mask & g.kitHits) == g.kitHits);
                previous = mask;
            }
            g.activity = 75;
        }
        const auto hit = [&](int lane, int i) { return decide(kit[lane], false, i, 16, at(i), kSeed, kStarts); };
        for (int i : {4, 12})
        {
            CHECK(hit(1, i).drift > hit(2, i).drift);
            CHECK(hit(1, i).velocity > 100);
        }
        for (int i : {5, 11})
        {
            CHECK_FALSE(hit(0, i).play);
            REQUIRE(hit(1, i).bare);
            CHECK(hit(1, i).velocity < 55);
        }
        CHECK(hit(0, 6).drift < 0);
        CHECK(hit(2, 0).drift == 0);
    }
}

TEST_CASE("A twelve-pulse hat skips after two and four without filling the other beats", "[generative][groove]")
{
    GenSpec g;
    g.enabled = g.groove = g.kitCell = true;
    g.role = model::kit::Closed;
    g.length = 12;
    g.hits = 4;
    g.activity = 76;
    for (int seed = 1; seed <= 16; ++seed)
    {
        g.seed = static_cast<std::uint8_t>(seed);
        for (int i = 0; i < 12; ++i)
        {
            const GenClock clock{i * 32, 32};
            g.woggle = 0;
            const auto dry = decide(g, false, i, 12, clock, kSeed, kStarts);
            g.woggle = 100;
            const auto wet = decide(g, false, i, 12, clock, kSeed, kStarts);
            const bool skip = i == 5 || i == 11;
            CHECK(dry.play == (i % 3 == 0 || skip));
            CHECK(wet.play == dry.play);
            CHECK(dry.drift == 0);
            CHECK(std::abs(wet.drift) <= engine::seq::kGenGrooveReach);
            if (skip)
            {
                CHECK(wet.velocity < 90);
                CHECK(wet.velocity > 70);
            }
        }
    }
}

TEST_CASE("The open hat and clap leave room for the closed hat and snare", "[generative][kit]")
{
    using namespace model::kit;
    GenSpec g;
    g.enabled = true;
    g.hits = 0;
    g.activity = 75;
    for (int seed = 1; seed <= 16; ++seed)
    {
        g.seed = static_cast<std::uint8_t>(seed);
        g.role = Open;
        for (int i : {1, 9})
            CHECK_FALSE(decide(g, false, i, 16, at(i), kSeed, kStarts).play);
        g.role = Clap;
        for (int i : {5, 6, 11, 13})
            CHECK(decide(g, false, i, 16, at(i), kSeed, kStarts).play == (i == 6 || i == 13));
    }
    // A displaced clap waits for a clear subdivision, even on a steady line.
    for (auto role : {Clap, Snare, Closed})
    {
        engine::seq::KitWindow::Beat beat{};
        beat.fixed = 1;
        beat.fixedRoles = 1u << role;
        beat.roles[Clap] = beat.answer = 2;
        beat.settle(2, 1);
        CHECK(beat.sounding == (role == Closed ? 3u : 1u));
    }
}

TEST_CASE("ANSWER rotates each weak pulse once including a partial count", "[generative][perform]")
{
    for (auto cell : {model::kGenCellEuclid, model::kGenCellRandom})
        for (int length : {7, 10, 11, 12, 15, 16})
        {
            GenSpec g;
            g.enabled = true;
            g.cell = static_cast<std::uint8_t>(cell);
            g.length = static_cast<std::uint8_t>(length);
            const int beat = length == 12 ? 3 : 4;
            for (int rotate = 0; rotate < length; ++rotate)
            {
                g.rotate = static_cast<std::uint8_t>(rotate);
                g.hits = cell == model::kGenCellRandom ? 6 : 1;
                auto answer = g;
                answer.phrase = 1;
                for (int i = 0; i < length; ++i)
                {
                    const int to = i % beat == 0 ? i : i + 1 == length || (i + 1) % beat == 0 ? i - i % beat + 1 : i + 1;
                    const auto body = decide(g, false, i, length, at(i), kSeed, kStarts);
                    CHECK(decide(answer, false, to, length, at(to), kSeed, kStarts).hit == body.hit);
                }
            }
        }
}

TEST_CASE("Short loops follow the transport for fills, breaks and four-stroke turns", "[generative][perform]")
{
    GenSpec g;
    g.enabled = true;
    g.length = 4;
    g.hits = 0;
    g.activity = 38;
    g.phrase = 3;
    for (int i = 0; i < 16; ++i)
        CHECK(decide(g, false, i % 4, 4, at(i), kSeed, kStarts).play == (i == 13 || i == 15));
    g.hits = 4;
    g.activity = 75;
    g.phrase = 2;
    for (int i = 0; i < 16; ++i)
        CHECK(decide(g, false, i % 4, 4, at(i), kSeed, kStarts).play == (i < 8 || i >= 14));
    g.activity = 50;
    g.phrase = 0;
    g.roll = 100;
    g.seed = 1;
    for (int i = 0; i < 64; ++i)
        CHECK((decide(g, false, i % 4, 4, at(i), kSeed, kStarts).ratchet == 4) == (i == 31 || i == 63));
}

TEST_CASE("FILL splits the last count across voices in threes and fours", "[generative][perform]")
{
    using namespace model::kit;
    GenSpec g;
    g.enabled = true;
    g.hits = 0;
    g.activity = 38; // FILL adds 12. Isolate the written ending from ACTIVITY.
    g.phrase = 3;
    for (int steps : {12, 16})
    {
        g.length = static_cast<std::uint8_t>(steps);
        const int first = steps - steps / 4 + 1;
        for (const auto role : {Off, Kick, Snare, Closed})
        {
            g.role = role;
            for (int i = 0; i < steps; ++i)
            {
                const int stride = steps == 12 ? 32 : 24;
                const GenClock clock{i * stride, stride};
                const bool expected = role == Kick ? i == steps - 1
                                    : role == Snare ? i == first
                                    : role == Closed ? i == first + 1
                                                     : i == first || i == steps - 1;
                CHECK(decide(g, false, i, steps, clock, kSeed, kStarts).play == expected);
                CHECK_FALSE(decide(g, false, i, steps, clock.advance(steps), kSeed, kStarts).play);
            }
        }
    }
}

TEST_CASE("FUNKY ROLL trades space and adjusts double timing to the backing", "[generative][roll]")
{
    GenSpec g;
    g.enabled = true;
    g.hits = 16;
    g.seed = 1;
    g.roll = 85;
    g.maxCount = 2;
    engine::seq::RollContext parts{.before = 1, .after = 1, .selfIncluded = true};
    const auto hit = [&](int i) { return decide(g, false, i % 16, 16, at(i), kSeed, kStarts, nullptr, parts); };
    CHECK(hit(3).ratchet == 2);
    CHECK(hit(11).ratchet == 0);
    CHECK(hit(19).ratchet == 0);
    REQUIRE(hit(31).ratchet == 2);
    const auto skip = base::retrig::rate(hit(31).rollSpeed);
    CHECK(skip.numerator * 3 == skip.denominator * 2);
    parts.here = 1;
    REQUIRE(hit(31).ratchet == 2);
    CHECK(base::retrig::divisor(hit(31).rollSpeed) >= 3.0);
    parts.here = 0;
    parts.swing = model::musictime::kMaxSwing;
    REQUIRE(hit(31).ratchet == 2);
    CHECK(base::retrig::divisor(hit(31).rollSpeed) > 4.0);
}

TEST_CASE("LISTEN includes adjacent hits in the roll window without chaining replies", "[generative][kit][roll]")
{
    using namespace engine::seq;
    constexpr int length = 16;
    const auto grid = model::trackloop::gridOf(length, 0, length, model::TrackRate::Sixteenth, model::PhaseReset::Free);
    std::array<GenSpec, base::kTracks> tracks{};
    auto& follower = tracks[0];
    follower.enabled = follower.groove = true;
    follower.listen = 2;
    follower.hits = length;
    follower.rate = 1;
    follower.roll = follower.woggle = follower.drift = 100;
    const auto observe = [&](int i, int source) {
        KitWindow window;
        window.mainPhase = i % length;
        for (int t : {0, 1})
            window.observe(t, tracks[t], grid, false, at(i), 0, kSeed, kStarts,
                           [&](int step, GenClock, KitStep& info) {
                               info.stored = t == 1 && step == source;
                               return t == 0 || info.stored;
                           });
        return window.finish(tracks);
    };
    for (int mode : {1, 2, 3})
    {
        follower.relation = static_cast<std::uint8_t>(mode);
        const int sounding = mode == 1 ? 2 : 1;
        CHECK(observe(3, 2).before == sounding);
        CHECK(observe(3, 4).after == sounding);
        for (int i = 1; i < 64; i += 2)
        {
            const auto row = observe(i, -1);
            CHECK(row.before == 1);
            CHECK(row.after == 1);
            const auto d = decide(follower, false, i % length, length, at(i), kSeed, kStarts, nullptr,
                                  row.forTrack(0, model::musictime::kMaxSwing));
            if (! d.ratchet)
                continue;
            const auto next = decide(follower, false, (i + 1) % length, length, at(i + 1), kSeed, kStarts);
            const auto stroke = base::retrig::stroke(d.rollShape, d.ratchet - 1);
            const double tail = stroke.time / (100.0 * base::retrig::divisor(d.rollSpeed));
            CHECK(tail + static_cast<double>(d.drift - next.drift) / kGenDriftUnits < 0.25);
        }
    }
    follower.hits = 0;
    follower.relation = 2;
    CHECK(observe(3, 3).after == 1); // programmed hit invites a reply
    CHECK(observe(3, 2).after == 0); // a generated reply cannot invite another
}

TEST_CASE("An early POCKET on both hits keeps the same room for a swung roll", "[generative][roll]")
{
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.seed = 1;
    g.roll = 85;
    engine::seq::RollContext row{.before = 1, .after = 1, .selfIncluded = true, .swing = model::musictime::kMaxSwing};
    for (int i : {3, 31, 47, 63})
    {
        const auto onGrid = decide(g, false, i % 16, 16, at(i), kSeed, kStarts, nullptr, row);
        auto early = g;
        early.pocket = -24;
        early.retimePocket(120.0);
        const auto moved = decide(early, false, i % 16, 16, at(i), kSeed, kStarts, nullptr, row);
        CHECK(moved.drift < 0);
        CHECK(moved.rollShape == onGrid.rollShape);
        CHECK(moved.rollSpeed == onGrid.rollSpeed);
    }
}

TEST_CASE("Swung roll tails clear the next GROOVE hit in both preview and playback", "[generative][roll]")
{
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.woggle = 100;
    g.rate = 2;
    g.roll = 85;
    engine::seq::RollContext parts{.swing = model::musictime::kMaxSwing};
    for (const int drift : {0, 100})
    {
        int rolls = 0;
        g.drift = static_cast<std::uint8_t>(drift);
        for (const auto role : {model::kit::Off, model::kit::Snare, model::kit::Closed})
            for (int seed = 1; seed <= 16; ++seed)
                for (int i = 1; i < 64; i += 2)
                {
                    g.role = role;
                    g.seed = static_cast<std::uint8_t>(seed);
                    parts.defer = false;
                    const auto d = decide(g, false, i % 16, 16, at(i), kSeed, kStarts, nullptr, parts);
                    parts.defer = true;
                    auto live = decide(g, false, i % 16, 16, at(i), kSeed, kStarts, nullptr, parts);
                    engine::seq::funkyRoll(live, g, i % 16, 16, at(i), kSeed, kStarts, parts);
                    CHECK(live.burst == d.ratchet);
                    CHECK(live.rollSpeed == d.rollSpeed);
                    CHECK(live.rollShape == d.rollShape);
                    if (! d.ratchet)
                        continue;
                    ++rolls;
                    const auto next = decide(g, false, (i + 1) % 16, 16, at(i + 1), kSeed, kStarts);
                    const auto stroke = base::retrig::stroke(d.rollShape, d.ratchet - 1);
                    const double tail = stroke.time / (100.0 * base::retrig::divisor(d.rollSpeed));
                    const double swing = static_cast<double>(parts.swing) / model::musictime::kSwingPerStep;
                    CHECK(swing + tail + static_cast<double>(d.drift - next.drift) / engine::seq::kGenDriftUnits < 1.0);
                }
        CHECK(rolls > 0);
    }
}

TEST_CASE("FUNKY ROLL adds repeatable pickups without redrawing hits", "[engine][generative]")
{
    GenSpec g;
    g.enabled = g.groove = true;
    g.hits = 16;
    g.seed = 3;
    g.woggle = 45;
    for (const int stride : {12, 16, 24, 48})
    {
        std::set<int> counts;
        int pickups = 0, downbeats = 0;
        for (int tick = 0; tick < 512; ++tick)
        {
            const GenClock clock{tick * stride, stride};
            const int at = tick % 16;
            const auto plain = decide(g, false, at, 16, clock, 1, 2);
            REQUIRE(plain.play);
            int last = 0;
            for (const int amount : {20, 50, 100})
            {
                auto roll = g;
                roll.roll = static_cast<std::uint8_t>(amount);
                const auto d = decide(roll, false, at, 16, clock, 1, 2);
                const auto replay = decide(roll, false, at, 16, clock, 20, 30);
                CHECK(d.play == plain.play);
                CHECK(d.velocity == plain.velocity);
                CHECK(d.drift == plain.drift);
                CHECK(d.ratchet == replay.ratchet);
                CHECK(d.rollSpeed == replay.rollSpeed);
                CHECK(d.rollShape == replay.rollShape);
                CHECK(d.ratchet >= last);
                last = d.ratchet;
                if (! d.ratchet)
                {
                    CHECK(d.rollSpeed == -1);
                    continue;
                }
                CHECK(at != 0);
                CHECK(d.ratchet >= 2);
                CHECK(d.ratchet <= (amount == 20 ? 2 : amount == 50 ? 3 : 4));
                REQUIRE(d.rollSpeed >= 0);
                REQUIRE(d.rollSpeed < base::retrig::kCount);
                CHECK(base::retrig::strokes(d.rollShape) == d.ratchet);
                const auto tail = base::retrig::stroke(d.rollShape, d.ratchet - 1);
                CHECK(tail.time * GenClock::kTicks < 100 * stride * base::retrig::divisor(d.rollSpeed));
                if (amount == 100)
                {
                    counts.insert(d.ratchet);
                    const int beat = 4 * GenClock::kTicks / stride;
                    pickups += at % beat == beat - 1 || at == 15;
                    downbeats += at % beat == 0;
                }
            }
        }
        CHECK(counts.size() == 3);
        CHECK(pickups > downbeats * 2);
    }
}

TEST_CASE("Linked drums leave gaps for one another and retain their manual cells", "[generative][kit]")
{
    using namespace model::kit;
    std::array<GenSpec, 8> kit{};
    for (auto& g : kit)
    {
        g.enabled = true;
        g.cell = 3;
    }
    kit[0].role = Snare;
    kit[1].role = Clap;
    kit[2].role = Open;
    kit[3].role = Closed;
    for (int i = 4; i < 8; ++i)
        kit[static_cast<std::size_t>(i)].role = Perc;
    engine::seq::arrangeKit(kit);
    CHECK(kit[0].kitHits == model::gencell::at({4, 12}));
    CHECK((kit[0].kitHits & kit[1].kitHits) == 0);
    CHECK((kit[2].kitHits & kit[3].kitHits) == 0);
    unsigned played = 0;
    for (std::size_t i = 4; i < kit.size(); ++i)
    {
        CHECK(kit[i].kitHits != 0);
        CHECK((played & kit[i].kitHits) == 0);
        played |= kit[i].kitHits;
    }
    kit[0].enabled = kit[2].enabled = false;
    kit[4].role = Off;
    engine::seq::arrangeKit(kit);
    CHECK(kit[1].kitHits == model::gencell::at({4, 12}));
    CHECK(std::popcount(kit[3].kitHits) == 8);
    CHECK(kit[4].kitHits == 0);
    CHECK(kit[4].cell == 3);
    CHECK(kit[5].kitHits == model::gencell::at({3, 6, 11, 13}));
}

TEST_CASE("The first pulse of a shorter cell leaves the roll for an eligible part", "[generative][roll]")
{
    engine::seq::RollRow row;
    GenSpec g;
    g.enabled = true;
    g.length = g.hits = 3;
    g.roll = 100;
    const auto empty = [](int, bool&, bool&) { return true; };
    row.observe(0, g, 3, 16, {72}, 0, 1, empty);
    g.length = g.hits = 16;
    g.roll = 90;
    row.observe(1, g, 3, 16, {72}, 0, 1, empty);
    CHECK(row.leader == 1);
    CHECK(row.forTrack(1, 0).here == 1);
}
