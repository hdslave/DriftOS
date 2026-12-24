// GENERATE: GROOVE's styles, accents, timing, ghosts and rolls, the four-bar phrase in REACT, and what each JAM gesture
// does to a kit.
#include "SeqRig.h"

#include "engine/seq/GenPerformance.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine::seq;
using namespace model;

namespace
{
constexpr std::uint64_t kSeed = 0x5EED, kStarts = 2;
constexpr int kBar = base::kStepsPerBar;
using Kit = std::array<GenSpec, base::kTracks>;

GenClock at(long long step)
{
    return GenClock{step * GenClock::kTicks};
}

GenDecision alone(const GenSpec& g, long long step, bool stored = false)
{
    return decide(g, stored, static_cast<int>(step % kBar), kBar, at(step), kSeed, kStarts);
}

GenSpec voice(kit::Role role, int feel)
{
    GenerativeSettings s;
    s.enabled = true;
    s.seed = 3;
    s.hits = s.length = kBar;
    s.feel = feel;
    s.style = style::Hats;
    auto g = specFrom(s);
    g.sampleRole = role;
    return g;
}

// Track 1 KICK, 2 SNARE and so on, each on its role's beat. `without` leaves roles out (bit = role).
struct KitSetup
{
    int from = kit::Kick, feel = 0, style = style::Hats, roll = 0;
    unsigned without = 0;
    int percussion = 0; // the rhythm PERC plays instead of its role's beat
};
Kit wholeKit(const KitSetup& setup = {})
{
    Kit tracks{};
    for (int role = kit::Kick; role < kit::Count; ++role)
    {
        GenerativeSettings s;
        s.enabled = role >= setup.from && (setup.without >> role & 1u) == 0;
        s.feel = setup.feel;
        s.style = setup.style;
        s.roll = setup.roll;
        if (role == kit::Perc && setup.percussion)
        {
            s.kitCell = true;
            s.cell = setup.percussion;
        }
        s.groove = true;
        s.seed = 3;
        s.kitRole = role;
        auto& g = tracks[static_cast<std::size_t>(role - kit::Kick)];
        g = specFrom(s);
        g.sampleRole = static_cast<kit::Role>(role);
    }
    arrangeKit(tracks);
    return tracks;
}

struct Bar
{
    std::uint32_t hits = 0;
    std::array<int, kBar> velocity{}, timing{}, burst{}, shape{}, speed{};
};
std::array<Bar, base::kTracks> playBar(const Kit& tracks, long long bar, std::array<std::uint32_t, 2> programmed = {},
                                       int swing = 0)
{
    std::array<Bar, base::kTracks> out;
    trackloop::Grid grid;
    grid.start = 0;
    grid.length = kBar;
    const auto stored = [&](int track, int step)
    { return track < 2 && (programmed[static_cast<std::size_t>(track)] >> (step & (kBar - 1)) & 1u) != 0; };
    for (int step = 0; step < kBar; ++step)
    {
        const auto clock = at(bar * kBar + step);
        KitWindow window;
        window.mainPhase = step;
        for (int i = 0; i < base::kTracks; ++i)
            window.observe(i, tracks[static_cast<std::size_t>(i)], grid, false, clock, 0, kSeed, kStarts,
                           [&](int s, GenClock, KitStep& cell)
                           {
                               cell.stored = stored(i, s);
                               return cell.stored || tracks[static_cast<std::size_t>(i)].enabled;
                           });
        const auto context = window.finish(tracks);
        for (int i = 0; i < base::kTracks; ++i)
        {
            const auto& g = tracks[static_cast<std::size_t>(i)];
            auto& b = out[static_cast<std::size_t>(i)];
            if (! g.enabled)
            {
                b.hits |= static_cast<std::uint32_t>(stored(i, step)) << step;
                continue;
            }
            const auto d = decide(g, false, step, kBar, clock, kSeed, kStarts, nullptr, context.forTrack(i, swing));
            b.hits |= static_cast<std::uint32_t>(d.play) << step;
            b.velocity[static_cast<std::size_t>(step)] = d.velocity;
            b.timing[static_cast<std::size_t>(step)] = d.drift;
            b.burst[static_cast<std::size_t>(step)] = d.play ? d.burst : 0;
            b.shape[static_cast<std::size_t>(step)] = d.rollShape;
            b.speed[static_cast<std::size_t>(step)] = d.rollSpeed;
        }
    }
    return out;
}

Kit gesture(const Kit& tracks, int action, int value)
{
    GenPerformance performance;
    performance.begin(0, 0, tracks, 120);
    performance.control(action, value);
    performance.begin(0, 4, tracks, 120);
    REQUIRE(performance.active);
    return performance.live;
}
constexpr std::size_t kKick = 0, kSnare = 1, kClap = 2, kClosed = 3, kOpen = 4, kShaker = 5, kPerc = 6, kTom = 7;
constexpr int kGhost = 62; // a stroke softer than this only fills in
bool plays(const Bar& bar, int step)
{
    return (bar.hits >> step & 1u) != 0;
}
constexpr std::uint32_t kFirstHalf = 0x00FF, kLastCount = 0xF000;
} // namespace

TEST_CASE("GROOVE leans each role's accents and timing without WOGGLE", "[generative][groove]")
{
    for (int role = 0; role < kit::Count; ++role)
    {
        CAPTURE(role);
        const auto plain = voice(static_cast<kit::Role>(role), 0), full = voice(static_cast<kit::Role>(role), 100);
        int softest = 127, loudest = 0, latest = 0;
        for (int step = 0; step < kBar; ++step)
        {
            CAPTURE(step);
            const auto before = alone(plain, step), after = alone(full, step);
            CHECK(before.velocity == 100); // GROOVE off changes nothing
            CHECK(before.drift == 0);
            CHECK(after.play == before.play); // it never moves a hit to another step
            CHECK(after.drift >= 0);
            CHECK(after.drift <= kGenFeelReach);
            softest = std::min(softest, static_cast<int>(after.velocity));
            loudest = std::max(loudest, static_cast<int>(after.velocity));
            latest = std::max(latest, after.drift);
        }
        CHECK(alone(full, 0).drift == 0); // step 1 holds the time
        CHECK(loudest - softest >= 20);
        CHECK(latest >= kGenDriftUnits / 11);
    }
    // The snare's backbeat is strong and behind the kick's beat, its inner strokes are ghosts.
    const auto snare = voice(kit::Snare, 100), kick = voice(kit::Kick, 100);
    CHECK(alone(snare, 4).velocity > 100);
    CHECK(alone(snare, 4).drift > alone(kick, 4).drift);
    CHECK(alone(snare, 5).velocity < 70);
    // The amount scales both.
    const auto half = voice(kit::Snare, 50);
    CHECK(alone(half, 5).velocity > alone(snare, 5).velocity);
    CHECK(alone(half, 5).drift < alone(snare, 5).drift);
}

TEST_CASE("GROOVE works in every mode, keeps programmed steps in ADD and counts twelve-step cells in threes",
          "[generative][groove]")
{
    auto g = voice(kit::Closed, 100);
    const auto want = alone(g, 5);
    for (const bool react : {false, true})
        for (const bool fixed : {false, true})
        {
            g.groove = react;
            g.fixed = fixed;
            CHECK(alone(g, 5).velocity == want.velocity);
            CHECK(alone(g, 5).drift == want.drift);
        }
    g.route = 2;
    CHECK(alone(g, 5, true).drift == 0);
    CHECK(alone(g, 5, false).drift == want.drift);

    auto triplets = voice(kit::Off, 100);
    triplets.hits = triplets.length = 12;
    for (int phase = 0; phase < 12; ++phase)
    {
        const auto d = decide(triplets, false, phase, 12, at(phase), kSeed, kStarts);
        CAPTURE(phase);
        CHECK((d.drift > 0) == (phase % 3 != 0));
    }

    // Triplets swing by themselves, so the style only leaves a trace of its delay on them.
    const auto latest = [](int length)
    {
        auto hat = voice(kit::Closed, 100);
        hat.style = style::Shuffle;
        hat.hits = hat.length = static_cast<std::uint8_t>(length);
        int most = 0;
        for (int phase = 0; phase < length; ++phase)
            most = std::max(most, decide(hat, false, phase, length, at(phase), kSeed, kStarts).drift);
        return most;
    };
    CHECK(latest(12) > 0);
    CHECK(latest(12) * 3 < latest(16));
}

TEST_CASE("A phrase edited in REACT plays there, and an older project's stays silent", "[generative][perform]")
{
    GenerativeSettings s;
    s.enabled = s.groove = true;
    s.seed = 3;
    s.cell = 1;
    s.phrase = 0b11'10'01'00; // BODY, ANSWER, BREAK, FILL
    const auto bar = [](const GenSpec& g, int n)
    {
        std::uint32_t hits = 0;
        for (int step = 0; step < kBar; ++step)
            hits |= static_cast<std::uint32_t>(alone(g, n * kBar + step).play) << step;
        return hits;
    };
    const auto older = specFrom(s);
    s.phraseReact = true;
    const auto react = specFrom(s);
    s.fixed = true;
    const auto fixed = specFrom(s);
    s.fixed = s.groove = false;
    const auto evolve = specFrom(s);
    const auto body = bar(older, 0);
    for (int n = 0; n < 4; ++n)
    {
        CAPTURE(n);
        CHECK(bar(older, n) == body);
        CHECK(bar(fixed, n) == body);
        CHECK(bar(react, n) == bar(evolve, n));
        CHECK((bar(react, n) == body) == (n == 0));
    }
}

TEST_CASE("LAY BACK holds the kick and drops the other parts behind it", "[generative][perform]")
{
    const auto tracks = wholeKit();
    const auto before = playBar(tracks, 1), after = playBar(gesture(tracks, 0, 2), 1);
    for (std::size_t i = 0; i < 8; ++i)
    {
        CAPTURE(i);
        CHECK(after[i].hits == before[i].hits);
        for (std::size_t step = 0; step < static_cast<std::size_t>(kBar); ++step)
            if ((after[i].hits >> step & 1u) != 0)
                CHECK((after[i].timing[step] > before[i].timing[step]) == (i != kKick));
    }
    CHECK(after[kSnare].timing[4] > after[kClosed].timing[4]); // the backbeat furthest
}

TEST_CASE("TRADE HITS answers a generated kick and snare as it does programmed ones", "[generative][perform]")
{
    const auto generated = wholeKit();
    const auto before = playBar(generated, 1), after = playBar(gesture(generated, 0, 3), 1);
    CHECK(after[kKick].hits == before[kKick].hits); // the leads keep their part
    CHECK(after[kSnare].hits == before[kSnare].hits);
    int changed = 0;
    for (std::size_t i = 2; i < 8; ++i)
        changed += after[i].hits != before[i].hits;
    CHECK(changed >= 4);

    // The same kick and snare as programmed steps get the same answers.
    const auto programmed = wholeKit({.from = kit::Clap});
    const std::array rows{before[kKick].hits, before[kSnare].hits};
    const auto traded = playBar(gesture(programmed, 0, 3), 1, rows);
    CHECK(traded[kKick].hits == rows[0]);
    int same = 0;
    for (std::size_t i = 2; i < 8; ++i)
        same += traded[i].hits == after[i].hits;
    CHECK(same == 6);
}

TEST_CASE("TURNAROUND touches the last beat of a bar and FILL builds its second half", "[generative][perform]")
{
    const auto tracks = wholeKit();
    const auto before = playBar(tracks, 1);
    const auto turned = playBar(gesture(tracks, 0, 4), 1), filled = playBar(gesture(tracks, 2, 1), 1);
    std::uint32_t pickup = 0, build = 0;
    for (std::size_t i = 0; i < 8; ++i)
    {
        CAPTURE(i);
        const auto moved = turned[i].hits ^ before[i].hits;
        CHECK((moved & ~kLastCount) == 0);
        pickup |= moved;
        build |= filled[i].hits ^ before[i].hits;
    }
    CHECK(pickup != 0);
    CHECK((build & kFirstHalf & ~turned[kKick].hits) != build);
    // FILL is the bigger of the two: the kick and snare play it too, and the snare rises into the next bar.
    for (const auto i : {kKick, kSnare})
        CHECK(((filled[i].hits ^ before[i].hits) & ~kFirstHalf) != 0);
    CHECK(filled[kSnare].velocity[15] > filled[kSnare].velocity[12]);
    CHECK(filled[kSnare].velocity[12] > filled[kSnare].velocity[10]);
}

TEST_CASE("GROOVE and the gestures keep every hit through the sequencer", "[seq][generative][groove][perform]")
{
    using namespace seqtest;
    const auto tracks = wholeKit({.feel = 100, .roll = 100});
    std::array<std::vector<int>, 8> levels; // of the plain run, in time order
    const auto run = [&](int action, int value)
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        for (int i = 0; i < 8; ++i)
            r.seq.setGenerative(0, i, tracks[static_cast<std::size_t>(i)]);
        r.clock.play();
        r.step();
        if (action >= 0)
            r.seq.perform(action, value);
        r.runUntilPpq(15.9);
        std::array<int, 8> notes{};
        for (int i = 0; i < 8; ++i)
        {
            const auto ons = r.of(NoteKind::On, i);
            notes[static_cast<std::size_t>(i)] = static_cast<int>(ons.size());
            if (action < 0)
                for (const auto& h : ons)
                    levels[static_cast<std::size_t>(i)].push_back(h.e.velocity);
        }
        return notes;
    };
    const auto plain = run(-1, 0), late = run(0, 2), traded = run(0, 3);
    std::array<Bar, base::kTracks> bars[4];
    for (int n = 0; n < 4; ++n)
        bars[n] = playBar(tracks, n);
    for (std::size_t i = 0; i < 8; ++i)
    {
        CAPTURE(i);
        CHECK(plain[i] == std::popcount(bars[0][i].hits) + std::popcount(bars[1][i].hits) +
                              std::popcount(bars[2][i].hits) + std::popcount(bars[3][i].hits));
        CHECK(late[i] == plain[i]);
        std::vector<int> expected; // a roll's own first level included
        for (const auto& bar : bars)
            for (int step = 0; step < kBar; ++step)
                if (plays(bar[i], step))
                    expected.push_back(bar[i].velocity[static_cast<std::size_t>(step)]);
        CHECK(levels[i] == expected);
    }
    CHECK(traded != plain);
}

TEST_CASE("Every kit's rolls sound through the sequencer at the level they were worked out at",
          "[seq][generative][groove][roll][style]")
{
    using namespace seqtest;
    for (int style = style::Hats; style < style::Count; ++style)
    {
        const auto tracks = wholeKit({.feel = 100, .style = style, .roll = 100});
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        for (int i = 0; i < 8; ++i)
            r.seq.setGenerative(0, i, tracks[static_cast<std::size_t>(i)]);
        r.clock.play();
        r.runUntilPpq(15.9);
        std::array<std::vector<int>, 8> expected;
        for (int n = 0; n < style::kPhraseBars; ++n)
        {
            const auto bar = playBar(tracks, n);
            for (std::size_t i = 0; i < 8; ++i)
                for (std::size_t step = 0; step < kBar; ++step)
                    if (plays(bar[i], static_cast<int>(step)))
                        expected[i].push_back(bar[i].velocity[step]);
        }
        for (int i = 0; i < 8; ++i)
        {
            CAPTURE(style, i);
            std::vector<int> heard;
            for (const auto& h : r.of(NoteKind::On, i))
                heard.push_back(h.e.velocity);
            CHECK(heard == expected[static_cast<std::size_t>(i)]);
        }
    }
}

TEST_CASE("ORIGINAL plays as the generator did before GROOVE, whatever GROOVE says", "[generative][groove][style]")
{
    CHECK(kGenStyles[style::Original] == "ORIGINAL");
    CHECK(kGenStyleOriginal == static_cast<int>(style::Original));
    CHECK(GenerativeSettings{}.style == kGenStyleOriginal);
    for (const int roll : {0, 45, 100})
    {
        const auto before = wholeKit({.style = style::Original, .roll = roll});
        for (const int feel : {40, 100})
        {
            const auto kit = wholeKit({.feel = feel, .style = style::Original, .roll = roll});
            for (int n = 0; n < 8; ++n)
            {
                const auto want = playBar(before, n), got = playBar(kit, n);
                for (std::size_t i = 0; i < 8; ++i)
                {
                    CAPTURE(roll, feel, n, i);
                    CHECK(got[i].hits == want[i].hits);
                    CHECK(got[i].velocity == want[i].velocity);
                    CHECK(got[i].timing == want[i].timing);
                    CHECK(got[i].burst == want[i].burst);
                    CHECK(got[i].shape == want[i].shape);
                    CHECK(got[i].speed == want[i].speed);
                }
            }
        }
        // Another kit picks the same knob up again.
        auto turned = wholeKit({.feel = 70, .style = style::Original, .roll = roll});
        turned[kClosed].style = style::Shuffle;
        turned[kClosed].refeel();
        CHECK(turned[kClosed].feel == 70);
    }
}

TEST_CASE("Each KIT STYLE plays a kit of its own around a strong backbeat", "[generative][groove][style]")
{
    std::vector<std::array<std::uint32_t, 8 * style::kPhraseBars>> seen;
    for (int style = style::Hats; style < style::Count; ++style)
        for (const int feel : {50, 100})
        {
            const auto tracks = wholeKit({.feel = feel, .style = style});
            std::array<std::uint32_t, 8 * style::kPhraseBars> figure{};
            for (int n = 0; n < style::kPhraseBars; ++n)
            {
                CAPTURE(style, feel, n);
                const auto bar = playBar(tracks, n);
                CHECK(plays(bar[kKick], 0));
                CHECK(bar[kKick].timing[0] == 0);
                const auto back = style == style::Clave ? 0u : std::uint32_t{style::backbeat(style)};
                const bool pulse = style == style::Drive || style == style::Clave; // their snares may answer out loud
                CHECK((bar[kSnare].hits & back) == back);
                int voicesAtOnce = 0, hats = 0;
                for (int step = 0; step < kBar; ++step)
                {
                    CAPTURE(step);
                    const auto s = static_cast<std::size_t>(step);
                    CHECK_FALSE((plays(bar[kClosed], step) && plays(bar[kOpen], step))); // one pair of cymbals
                    hats += plays(bar[kClosed], step) || plays(bar[kOpen], step);
                    int voices = 0;
                    for (std::size_t i = 0; i < 8; ++i)
                    {
                        voices += plays(bar[i], step);
                        figure[static_cast<std::size_t>(n) * 8 + i] = bar[i].hits;
                    }
                    voicesAtOnce = std::max(voicesAtOnce, voices);
                    if (! plays(bar[kSnare], step) || style == style::Clave)
                        continue;
                    if ((back >> step & 1u) != 0)
                        CHECK(bar[kSnare].velocity[s] > 100);
                    else if (! pulse)
                        CHECK(bar[kSnare].velocity[s] <= bar[kSnare].velocity[4 + 4 * (style == style::HalfTime)] - 35);
                }
                CHECK(hats >= 8);
                CHECK(voicesAtOnce <= 4);
            }
            if (feel == 50)
            {
                CHECK(std::find(seen.begin(), seen.end(), figure) == seen.end());
                seen.push_back(figure);
            }
        }
}

TEST_CASE("A groove holds for three bars and leans into the turn", "[generative][groove][style]")
{
    const auto hits = [](const Kit& tracks, int bar)
    {
        std::array<std::uint32_t, 8> out{};
        const auto played = playBar(tracks, bar);
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = played[i].hits;
        return out;
    };
    for (int style = style::Hats; style < style::Count; ++style)
        for (const int feel : {style::kPhrase, 100})
        {
            CAPTURE(style, feel);
            const auto still = wholeKit({.feel = style::kPhrase - 1, .style = style});
            const auto talks = wholeKit({.feel = feel, .style = style});
            auto fixed = talks;
            for (auto& g : fixed)
                g.fixed = true;
            for (int bar = 1; bar < style::kPhraseBars; ++bar)
            {
                CAPTURE(bar);
                CHECK(hits(still, bar) == hits(still, 0));
                CHECK(hits(fixed, bar) == hits(fixed, 0));
                const auto first = playBar(still, 0)[kClosed], later = playBar(still, bar)[kClosed];
                for (std::size_t step = 0; step < kBar; ++step)
                    if (first.velocity[step] > kGhost) // ghosts breathe at any GROOVE
                        CHECK(later.velocity[step] == first.velocity[step]);
            }
            const auto first = hits(talks, 0), answer = hits(talks, 1), turn = hits(talks, 3);
            CHECK(hits(talks, 2) == first);
            // Only the kits with a pulse nothing can hide answer in the second bar.
            // At full GROOVE their ghosts already fill what the answer adds.
            if (style != style::Drive && style != style::Clave)
                CHECK(answer == first);
            else if (feel == style::kPhrase)
                CHECK(answer != first);
            if (style != style::Drive && style != style::Clave)
                for (std::size_t i = 0; i < turn.size(); ++i)
                {
                    CAPTURE(i);
                    // A voice adds one stroke at most, late in the bar, and keeps the ones it has. Only a cymbal that
                    // opens there takes the place of softer ones.
                    CHECK(std::popcount(turn[i] & ~first[i]) <= 1);
                    CHECK(((turn[i] ^ first[i]) & kFirstHalf) == 0);
                    if (i != kClosed && i != kShaker)
                        CHECK((first[i] & ~turn[i]) == 0);
                }
            for (int bar = 0; bar < style::kPhraseBars; ++bar)
                CHECK(hits(talks, bar + 4 * 25) == hits(talks, bar)); // every phrase starts over
            const auto turns = [](const Kit& kit) { return std::ranges::any_of(kit, &GenSpec::turns); };
            CHECK(turns(talks));
            CHECK_FALSE(turns(fixed));
            CHECK_FALSE(turns(still));
        }
    // Where the open hat of DRIVE rests in the turn, the closed one leaves the hole open.
    const auto drive = wholeKit({.feel = 50, .style = style::Drive});
    const auto pump = playBar(drive, 0), gap = playBar(drive, 3);
    CHECK(plays(pump[kOpen], 14));
    CHECK_FALSE(plays(gap[kOpen], 14));
    CHECK_FALSE(plays(gap[kClosed], 14));
    // Turning GROOVE up while it plays starts the conversation.
    using namespace seqtest;
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    const auto quiet = wholeKit({.feel = style::kPhrase - 1, .style = style::Clave}),
               talks = wholeKit({.feel = style::kPhrase + 10, .style = style::Clave});
    for (const auto* played : {&quiet, &talks})
        for (int i = 0; i < 8; ++i)
            r.seq.setGenerative(0, i, (*played)[static_cast<std::size_t>(i)]);
    r.clock.play();
    r.runUntilPpq(7.9);
    std::array<std::uint32_t, 2> kick{};
    for (const auto& h : r.of(NoteKind::On, static_cast<int>(kKick)))
    {
        const auto step = static_cast<int>((h.frame + frameOf(0.05)) / frameOf(0.25));
        kick[step < kBar ? 0 : 1] |= 1u << (step % kBar);
    }
    CHECK(kick[0] == playBar(talks, 0)[kKick].hits);
    CHECK(kick[1] == playBar(talks, 1)[kKick].hits);

    // A track that starts the run in the middle of a phrase, and one far into a set.
    CHECK(phraseBar(at(-1)) == 3);
    CHECK(phraseBar(at(kBar * (4LL * 50'000'000 + 2))) == 2);
}

TEST_CASE("NEW JACK claps on the snare and swings onto the triplet", "[generative][groove][style]")
{
    const auto tracks = wholeKit({.feel = 70, .style = style::NewJack, .roll = 60});
    for (int n = 0; n < style::kPhraseBars; ++n)
    {
        CAPTURE(n);
        const auto bar = playBar(tracks, n);
        for (const std::size_t step : {4, 12})
        {
            CHECK(plays(bar[kClap], static_cast<int>(step)));
            CHECK(bar[kClap].velocity[step] < bar[kSnare].velocity[step]);
            CHECK(bar[kClap].timing[step] == bar[kSnare].timing[step]);
        }
        // The weak sixteenth is a third of a step late: two thirds of the way through its pair.
        int weak = 0;
        for (std::size_t step = 1; step < kBar; step += 2)
            if (plays(bar[kClosed], static_cast<int>(step)))
            {
                ++weak;
                // Three strokes that run up to the beat start a quarter in.
                CHECK(bar[kClosed].timing[step] >= kGenDriftUnits * (bar[kClosed].burst[step] == 3 ? 25 : 30) / 100);
                CHECK(bar[kClosed].timing[step] <= kGenFeelReach);
            }
        CHECK(weak >= 1);
        CHECK(bar[kClosed].timing[2] == 0);
    }
    // A snare you programmed is loud enough by itself.
    const auto yours = playBar(wholeKit({.from = kit::Clap, .feel = 70, .style = style::NewJack}), 0,
                               {std::uint32_t{0x0541}, std::uint32_t{0x1010}});
    CHECK_FALSE(plays(yours[kClap], 4));
    CHECK_FALSE(plays(yours[kClap], 12));
}

TEST_CASE("Each kit rolls in bars of its own", "[generative][groove][roll][style]")
{
    // The hats' roll into beat two, the first a phrase opens: which bar has it depends on the kit.
    std::array<int, style::kPhraseBars> kits{};
    for (int style = style::Hats; style < style::Count; ++style)
    {
        const auto tracks = wholeKit({.feel = 60, .style = style, .roll = 60});
        for (int n = 0; n < style::kPhraseBars; ++n)
            kits[static_cast<std::size_t>(n)] += playBar(tracks, n)[kClosed].burst[3] > 1;
    }
    for (const int count : kits)
        CHECK(count >= 1);
}

TEST_CASE("The hats sing a line over even strokes and lift into the next phrase", "[generative][groove][style]")
{
    constexpr unsigned kHatsOnly = ~(1u << kit::Closed);
    for (int style = style::Hats; style < style::Count; ++style)
    {
        CAPTURE(style);
        const auto tracks = wholeKit({.feel = 100, .style = style, .without = kHatsOnly});
        const auto first = playBar(tracks, 0)[kClosed], third = playBar(tracks, 2)[kClosed],
                   turn = playBar(tracks, 3)[kClosed];
        const auto line = style::kHatLine[style];
        auto level = tracks;
        level[kClosed].kit.now.line = 0;
        const auto plain = playBar(level, 0)[kClosed];
        int sung = 0, under = 0, lifted = 0;
        for (std::size_t step = 0; step < kBar; ++step)
        {
            CAPTURE(step);
            if (first.velocity[step] <= kGhost || ! plays(first, static_cast<int>(step)))
                continue;
            CHECK(third.velocity[step] == first.velocity[step]);
            if (plays(turn, static_cast<int>(step)) && turn.velocity[step] > kGhost)
            {
                CHECK(turn.velocity[step] >= first.velocity[step]);
                lifted += step >= 8 && turn.velocity[step] > first.velocity[step];
                if (step < 8)
                    CHECK(turn.velocity[step] == first.velocity[step]);
            }
            sung += first.velocity[step] > plain.velocity[step];
            under += first.velocity[step] < plain.velocity[step];
            if ((line >> step & 1u) != 0)
                CHECK(first.velocity[step] >= plain.velocity[step]);
            else
                CHECK(first.velocity[step] <= plain.velocity[step]);
        }
        CHECK(lifted > 0);
        CHECK((sung > 0) == (line != 0));
        CHECK((under > 0) == (line != 0));
    }
}

TEST_CASE("The hats and the snare of some kits roll sooner, hand drums never do", "[generative][groove][roll][style]")
{
    int sooner = 0;
    for (const auto role : {kit::Closed, kit::Perc})
        for (long long step = 0; step < 4 * kBar; ++step)
        {
            const auto margin = [&](int style)
            {
                auto g = voice(role, 50);
                g.style = static_cast<std::uint8_t>(style);
                g.roll = 60;
                return rollPlace(g, static_cast<int>(step % kBar), at(step), kSeed, kStarts).margin;
            };
            // Both read the table from its first bar.
            static_assert(style::kRollTurn[style::Hats] == 0 && style::kRollTurn[style::HalfTime] == 0);
            const int plain = margin(style::Hats), eased = margin(style::HalfTime);
            CAPTURE(role, step);
            if (role == kit::Perc)
                CHECK(eased == plain);
            else if (plain >= 0)
                CHECK(eased >= plain);
            sooner += role == kit::Closed && eased >= plain + 10;
        }
    CHECK(sooner >= 4);
}

TEST_CASE("Under SWING a roll still ends before the next hit", "[generative][groove][roll]")
{
    namespace rt = base::retrig;
    int rolls = 0;
    for (int style = style::Hats; style < style::Count; ++style)
        for (const int percent : {15, 40, 60})
        {
            const int swing = model::musictime::kSwingPerStep * percent / 100;
            const auto tracks = wholeKit({.feel = 50, .style = style, .roll = 100});
            for (int n = 0; n < style::kPhraseBars; ++n)
            {
                const auto bar = playBar(tracks, n, {}, swing);
                for (std::size_t i = 0; i < 8; ++i)
                    for (std::size_t s = 0; s < kBar; ++s)
                    {
                        if (bar[i].burst[s] == 0)
                            continue;
                        CAPTURE(style, percent, n, i, s);
                        const auto rate = rt::rate(bar[i].speed[s]);
                        const int gap = GenClock::kTicks * rate.numerator / rate.denominator;
                        const int late = bar[i].timing[s] * GenClock::kTicks / kGenDriftUnits;
                        const int last = gap * rt::stroke(bar[i].shape[s], bar[i].burst[s] - 1).time / 100;
                        const bool pair = style::swung(style) && s % 2 == 0 && ! plays(bar[i], static_cast<int>(s) + 1);
                        CHECK(late + last + 3 <= GenClock::kTicks * (pair ? 200 - percent : 100 - percent) / 100);
                        ++rolls;
                    }
            }
        }
    CHECK(rolls > 100);
}

TEST_CASE("No two ghost strokes in a row are alike", "[generative][groove][style]")
{
    const auto tracks = wholeKit({.feel = 60, .style = style::Funk});
    std::array<std::vector<int>, 2> bars;
    for (int n = 0; n < 2; ++n)
    {
        const auto bar = playBar(tracks, 2 * n);
        for (int step = 1; step < kBar; step += 2)
            if (plays(bar[kClosed], step))
                bars[static_cast<std::size_t>(n)].push_back(bar[kClosed].velocity[static_cast<std::size_t>(step)]);
        REQUIRE(bars[static_cast<std::size_t>(n)].size() >= 6);
        for (const int velocity : bars[static_cast<std::size_t>(n)])
            CHECK(velocity < kGhost);
    }
    const auto [softest, loudest] = std::minmax_element(bars[0].begin(), bars[0].end());
    CHECK(*loudest - *softest >= 6);
    CHECK(bars[0] != bars[1]); // the same bar of the figure, played by a hand

    // ELECTRO is a machine: every bar has the same strokes at the same levels.
    const auto machine = wholeKit({.feel = 60, .style = style::Electro});
    const auto one = playBar(machine, 0), three = playBar(machine, 2);
    CHECK(std::ranges::count_if(one[kClosed].velocity, [](int v) { return v > 0 && v < kGhost; }) >= 6);
    for (std::size_t i = 0; i < 8; ++i)
        for (std::size_t step = 0; step < kBar; ++step)
            if (plays(one[i], static_cast<int>(step)))
                CHECK(three[i].velocity[step] == one[i].velocity[step]);
}

TEST_CASE("In HATS the open hat answers in the closed hat's gaps over a tight kick and snare",
          "[generative][groove][style]")
{
    const auto full = playBar(wholeKit({.feel = 100}), 0);
    constexpr int kTight = kGenDriftUnits / 60; // 2 ms at 120 BPM
    for (const int step : {0, 4, 8, 12})
    {
        CHECK(full[kKick].timing[static_cast<std::size_t>(step)] <= kTight);
        CHECK(full[kSnare].timing[static_cast<std::size_t>(step)] <= kTight);
    }
    for (const int step : {6, 14})
    {
        CHECK(plays(full[kOpen], step));
        CHECK(full[kOpen].velocity[static_cast<std::size_t>(step)] > 100);
        CHECK(plays(full[kClosed], step + 1)); // shuts it again
        CHECK(full[kClosed].velocity[static_cast<std::size_t>(step + 1)] < kGhost);
    }
    // The hats carry the accents: the "and" is the loudest closed hat, the late sixteenths the softest.
    CHECK(full[kClosed].velocity[2] > full[kClosed].velocity[0]);
    CHECK(full[kClosed].velocity[0] > full[kClosed].velocity[4]);
    CHECK(full[kClosed].velocity[4] > full[kClosed].velocity[3]);
    CHECK(full[kClosed].timing[3] > full[kClosed].timing[2]);
}

TEST_CASE("Ghost strokes come in with GROOVE and thin out with ACTIVITY", "[generative][groove][style]")
{
    const auto closed = [](int feel, int activity)
    {
        auto tracks = wholeKit({.feel = feel});
        tracks[kClosed].activity = static_cast<std::uint8_t>(activity);
        return playBar(tracks, 0)[kClosed];
    };
    const auto ghosts = [](const Bar& bar)
    {
        int count = 0;
        for (int step = 0; step < kBar; ++step)
            count += plays(bar, step) && bar.velocity[static_cast<std::size_t>(step)] < kGhost;
        return count;
    };
    CHECK(ghosts(closed(25, 50)) == 0);
    CHECK(ghosts(closed(50, 50)) == 4);
    CHECK(ghosts(closed(100, 50)) == 8);
    CHECK(ghosts(closed(100, 20)) == 0);
    CHECK(ghosts(closed(50, 20)) == 0);
}

TEST_CASE("GROOVE keeps every stroke of a named rhythm and takes its accents from them", "[generative][groove][rhythm]")
{
    for (int cell = 1; cell < kGenCells; ++cell)
        for (const int rotate : {0, 3})
        {
            const auto* rhythm = genRhythm(cell);
            if (rhythm == nullptr)
                continue;
            CAPTURE(rhythm->name, rotate);
            GenerativeSettings s;
            s.enabled = s.groove = true;
            s.seed = 3;
            s.cell = cell;
            s.rotate = rotate;
            s.feel = 100;
            s.style = style::Hats;
            auto g = specFrom(s);
            g.sampleRole = kit::Perc;
            const int n = rhythm->steps;
            const auto stroke = [&](int step) { return (rhythm->hits >> ((step - rotate + 2 * n) % n) & 1u) != 0; };
            std::vector<GenDecision> played;
            for (int step = 0; step < n; ++step)
                played.push_back(decide(g, false, step, n, at(step), kSeed, kStarts));
            for (int step = 0; step < n; ++step)
            {
                CAPTURE(step);
                const auto& d = played[static_cast<std::size_t>(step)];
                if (stroke(step))
                {
                    CHECK(d.play);
                    CHECK(d.velocity > kGhost);
                    // The first of a pair leads up to the second.
                    if (step > 0 && ! stroke(step - 1) && stroke((step + 1) % n) && step + 1 < n)
                        CHECK(d.velocity < played[static_cast<std::size_t>(step + 1)].velocity);
                }
                else if (d.play)
                {
                    CHECK(d.velocity < kGhost);
                    CHECK(stroke((step + 1) % n));
                }
            }
        }
}

TEST_CASE("CLAVE lays the kit around the rhythm a track plays, and follows its ROTATE",
          "[seq][generative][groove][style]")
{
    constexpr int kSon = 1;
    const auto tracks = wholeKit({.feel = 50, .style = style::Clave, .percussion = kSon});
    const auto son = std::uint32_t{genRhythm(kSon)->hits};
    for (int n = 0; n < style::kPhraseBars; ++n)
    {
        CAPTURE(n);
        const auto bar = playBar(tracks, n);
        CHECK(bar[kPerc].hits == son); // the rhythm never gives a stroke away
        const auto push = (n & 1) != 0 ? std::uint32_t{style::on({14})} : 0u;
        CHECK((bar[kKick].hits & ~(son | 1u | push)) == 0); // the one, then only the rhythm's own strokes
        CHECK(std::popcount(bar[kKick].hits) >= 3);
        CHECK((bar[kSnare].hits & style::backbeat(style::Clave)) == style::backbeat(style::Clave));
        for (const auto i : {kClap, kOpen, kTom})
            CHECK((bar[i].hits & son) == 0);
    }
    const auto bar = playBar(tracks, 0);

    using namespace seqtest;
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    for (int i = 0; i < 8; ++i)
        r.seq.setGenerative(0, i, tracks[static_cast<std::size_t>(i)]);
    r.clock.play();
    r.runUntilPpq(3.9);
    auto turnedKit = tracks;
    turnedKit[kPerc].rotate = 1;
    r.seq.setGenerative(0, static_cast<int>(kPerc), turnedKit[kPerc]);
    arrangeKit(turnedKit);
    const auto after = playBar(turnedKit, 1);
    CHECK(after[kKick].hits != playBar(tracks, 1)[kKick].hits);
    r.runUntilPpq(7.9);
    std::array<std::uint32_t, 2> kick{};
    for (const auto& h : r.of(NoteKind::On, static_cast<int>(kKick)))
    {
        const auto step = static_cast<int>((h.frame + frameOf(0.05)) / frameOf(0.25));
        kick[step < kBar ? 0 : 1] |= 1u << (step % kBar);
    }
    CHECK(kick[0] == bar[kKick].hits);
    CHECK(kick[1] == after[kKick].hits);

    // Whatever rhythm plays, a hat covers every eighth: the closed one takes over where the open one stands aside.
    for (int cell = 1; cell < kGenCells; ++cell)
    {
        const auto* rhythm = genRhythm(cell);
        if (rhythm == nullptr || rhythm->steps != kBar)
            continue;
        const auto around = wholeKit({.feel = 50, .style = style::Clave, .percussion = cell});
        for (int n = 0; n < style::kPhraseBars; ++n)
        {
            CAPTURE(cell, n);
            const auto hats = playBar(around, n);
            CHECK((hats[kOpen].hits & rhythm->hits) == 0);
            constexpr std::uint32_t kEighths = 0x5555;
            CHECK(((hats[kClosed].hits | hats[kOpen].hits) & kEighths) == kEighths);
            // It plays them out loud, as it does with no open hat in the kit.
            const auto aside = style::figure(style::Clave, 0, kit::Open).bar(n) & rhythm->hits;
            for (std::size_t step = 0; step < kBar; ++step)
                if ((aside >> step & 1u) != 0)
                    CHECK(hats[kClosed].velocity[step] > 100);
        }
    }
}

TEST_CASE("GROOVE's rolls belong to the hats and the drums, and fit before the next hit", "[generative][groove][roll]")
{
    namespace rt = base::retrig;
    constexpr int kBars = 8;
    std::array<int, 3> hatRolls{};
    int triplets = 0;
    unsigned shapes = 0;
    for (int run = 2 * style::Hats; run < 2 * style::Count; ++run)
        for (std::size_t amount = 0; amount < hatRolls.size(); ++amount)
        {
            const int style = run / 2, feel = run % 2 ? 100 : 50, roll = std::array{25, 60, 100}[amount];
            CAPTURE(style, feel, roll);
            const auto tracks = wholeKit({.feel = feel, .style = style, .roll = roll});
            for (int n = 0; n < kBars; ++n)
            {
                const auto bar = playBar(tracks, n);
                for (std::size_t i = 0; i < 8; ++i)
                    for (int step = 0; step < kBar; ++step)
                    {
                        const auto s = static_cast<std::size_t>(step);
                        if (bar[i].burst[s] == 0)
                            continue;
                        CAPTURE(i, n, step);
                        CHECK(i != kKick);
                        CHECK(i != kOpen);
                        if (i == kSnare || i == kClap)
                            CHECK((style::backbeat(style) >> step & 1u) == 0);
                        CHECK(bar[i].burst[s] >= 2);
                        CHECK(bar[i].burst[s] <= 4);
                        const auto rate = rt::rate(bar[i].speed[s]);
                        const int gap = GenClock::kTicks * rate.numerator / rate.denominator;
                        const int late = bar[i].timing[s] * GenClock::kTicks / kGenDriftUnits;
                        const int shape = bar[i].shape[s];
                        REQUIRE(rt::strokes(shape) == bar[i].burst[s]);
                        const int last = gap * rt::stroke(shape, bar[i].burst[s] - 1).time / 100;
                        // A swung kit stays on its triplets, and may take the whole pair where the voice rests after
                        // it.
                        const bool swung = style::swung(style);
                        const bool pair = swung && step % 2 == 0 && ! plays(bar[i], step + 1);
                        CHECK(late + last + 3 <= GenClock::kTicks * (pair ? 2 : 1));
                        if (pair)
                            CHECK(bar[i].burst[s] >= 3); // two strokes would leave the triplet hanging
                        // Every stroke is on the step's thirds or its quarters, and a roll that builds runs on
                        // evenly into the next step.
                        const auto sits = [&](int stroke)
                        {
                            const int at =
                                bar[i].timing[s] + kGenDriftUnits * rate.numerator * stroke / (rate.denominator * 100);
                            const auto off = [&](int parts)
                            {
                                const int grid = kGenDriftUnits / parts, rest = at % grid;
                                return std::min(rest, grid - rest);
                            };
                            constexpr int kOnTheGrid = kGenDriftUnits / 50; // under 3 ms at 120 BPM
                            return std::pair{off(3) <= kOnTheGrid || off(4) <= kOnTheGrid, off(1) <= kOnTheGrid};
                        };
                        for (int k = 0; k < bar[i].burst[s]; ++k)
                            CHECK(sits(rt::stroke(shape, k).time).first);
                        if (shape <= rt::Rise4 || shape == rt::Drag3 || shape == rt::Gallop3)
                            CHECK(sits(rt::stroke(shape, bar[i].burst[s] - 1).time + 100).second);
                        triplets += pair && bar[i].burst[s] == 3 && bar[i].speed[s] == 8;
                        shapes |= 1u << shape;
                        // It builds from a soft first stroke, or falls away from a full one.
                        const bool builds = shape <= rt::Rise4 || shape == rt::Drag3 || shape == rt::Gallop3;
                        CHECK(bar[i].velocity[s] >= (builds ? 45 : 64)); // softer where another voice has the step
                        CHECK(bar[i].velocity[s] <= (builds ? 84 : 127));
                        hatRolls[amount] += i == kClosed;
                    }
            }
        }
    // A kick keeps its hits single on a named rhythm too, where percussion rolls.
    for (const auto role : {kit::Kick, kit::Perc})
    {
        GenerativeSettings s;
        s.enabled = s.groove = true;
        s.seed = 3;
        s.cell = kGenCellRandom + 1;
        s.feel = 50;
        s.style = style::Hats;
        s.roll = 100;
        auto g = specFrom(s);
        g.sampleRole = role;
        int rolls = 0;
        for (int step = 0; step < kBars * kBar; ++step)
            rolls += alone(g, step).burst > 0;
        CAPTURE(role);
        CHECK((rolls > 0) == (role == kit::Perc));
        CHECK(staysSingle(g) == (role == kit::Kick));
    }
    CHECK(triplets > 0);
    for (const int shape : {rt::Rise2, rt::Rise3, rt::Rise4, rt::Fall2, rt::Fall3, rt::Drag3, rt::Gallop3, rt::Bounce3})
    {
        CAPTURE(shape);
        CHECK((shapes >> shape & 1u) == 1u);
    }
    CHECK(hatRolls[0] >= kBars);
    CHECK(hatRolls[1] > hatRolls[0]);
    CHECK(hatRolls[2] > hatRolls[1]);
}

TEST_CASE("STRIP BACK leaves the kick, the backbeat and the offbeat hat", "[generative][perform]")
{
    for (int style = 0; style < style::Count; ++style)
        for (const int feel : {0, 100})
        {
            CAPTURE(style, feel);
            const auto tracks = wholeKit({.feel = feel, .style = style, .roll = 100});
            const auto before = playBar(tracks, 1), after = playBar(gesture(tracks, 0, 1), 1);
            CHECK(after[kClosed].hits == std::uint32_t{style::on({2, 6, 10, 14})});
            for (const auto i : {kClap, kOpen, kShaker, kPerc, kTom})
                CHECK(after[i].hits == 0);
            CHECK((after[kKick].hits & ~before[kKick].hits) == 0);
            CHECK((after[kSnare].hits & ~before[kSnare].hits) == 0);
            CHECK(after[kSnare].hits != 0);
            for (const int burst : after[kClosed].burst)
                CHECK(burst == 0);
        }
}

TEST_CASE("TRADE HITS keeps the closed hat's time while the others take turns", "[generative][perform]")
{
    const auto tracks = wholeKit({.feel = 50});
    const auto after = playBar(gesture(tracks, 0, 3), 1);
    CHECK(std::popcount(after[kClosed].hits) >= 12);
    CHECK(after[kOpen].hits == 0);
    CHECK(after[kClap].hits == 0);
    CHECK(after[kShaker].hits != 0);
    CHECK(after[kPerc].hits != 0);
    for (int step = 0; step < kBar; ++step)
    {
        CAPTURE(step);
        CHECK(plays(after[kKick], step) + plays(after[kSnare], step) + plays(after[kShaker], step) +
                  plays(after[kPerc], step) + plays(after[kTom], step) <=
              2);
    }
    // With only the two hats, the open one answers the backbeat.
    const auto small =
        playBar(gesture(wholeKit({.feel = 50,
                                  .without = 1u << kit::Clap | 1u << kit::Shaker | 1u << kit::Perc | 1u << kit::Tom}),
                        0, 3),
                1);
    CHECK(small[kOpen].hits == std::uint32_t{style::on({5, 13})});
}

TEST_CASE("FILL and TURNAROUND always have a voice that runs into the next bar", "[generative][perform]")
{
    constexpr unsigned kNoDrums = 1u << kit::Clap | 1u << kit::Perc | 1u << kit::Tom | 1u << kit::Shaker;
    const std::array rows{std::uint32_t{0x0541}, std::uint32_t{0x1010}};
    struct Case
    {
        KitSetup kit;
        std::size_t runner;
    };
    for (const auto& c :
         {Case{{.feel = 50, .roll = 25}, kSnare}, Case{{.from = kit::Clap, .feel = 50, .roll = 25}, kTom},
          Case{{.from = kit::Clap, .feel = 50, .roll = 25, .without = kNoDrums}, kClosed}})
    {
        CAPTURE(c.runner);
        const auto tracks = wholeKit(c.kit);
        const auto before = playBar(tracks, 1, rows);
        const auto filled = playBar(gesture(tracks, 2, 1), 1, rows), turned = playBar(gesture(tracks, 0, 4), 1, rows);
        const auto& run = filled[c.runner];
        for (const int step : {13, 14, 15})
            CHECK(plays(run, step));
        CHECK(run.burst[15] >= 3); // the longest roll last
        CHECK(run.burst[15] >= run.burst[14]);
        CHECK(run.burst[13] <= run.burst[14]);
        CHECK((run.hits & kFirstHalf) == (before[c.runner].hits & kFirstHalf));
        std::uint32_t pickup = 0;
        int rolls = 0;
        for (std::size_t i = 0; i < 8; ++i)
        {
            const auto moved = turned[i].hits ^ before[i].hits;
            CHECK((moved & ~kLastCount) == 0);
            pickup |= moved;
            for (int step = 12; step < kBar; ++step)
                rolls += turned[i].burst[static_cast<std::size_t>(step)] > 0;
        }
        CHECK(pickup != 0);
        CHECK(rolls >= 1);
        if (c.runner == kSnare)
            continue;
        // The runner keeps the phrase as well: what it says in the turn, it still says before the last beat.
        const auto turn = playBar(tracks, 3, rows), last = playBar(gesture(tracks, 0, 4), 3, rows);
        CHECK(((last[c.runner].hits ^ turn[c.runner].hits) & ~kLastCount) == 0);
        for (std::size_t step = 0; step < 12; ++step)
            CHECK(last[c.runner].velocity[step] == turn[c.runner].velocity[step]);
        // Your own drums fill the last beat: the runner keeps its place and the others make room.
        const auto busy = playBar(gesture(tracks, 0, 4), 1, {std::uint32_t{0xF541}, std::uint32_t{0x1010}});
        for (const int step : {13, 14, 15})
            CHECK(plays(busy[c.runner], step));
    }
    // The run is its own crescendo: GROOVE does not accent it again.
    const auto plain = playBar(gesture(wholeKit(), 2, 1), 1), felt = playBar(gesture(wholeKit({.feel = 100}), 2, 1), 1);
    for (const int step : {10, 12})
        CHECK(felt[kSnare].velocity[static_cast<std::size_t>(step)] ==
              plain[kSnare].velocity[static_cast<std::size_t>(step)]);
}

TEST_CASE("Rhythms added to the library keep every saved number", "[generative][rhythm]")
{
    static constexpr std::string_view kSaved[] = {"SON",        "RUMBA",    "BOSSA",     "GAHU",     "SHIKO",
                                                  "SOUKOUS",    "BEMBE",    "FUME-FUME", "TRESILLO", "CINQUILLO",
                                                  "FOUR FLOOR", "BACKBEAT", "OFFBEAT",   "3-3-3-3-4"};
    for (int cell = 1; cell <= static_cast<int>(std::size(kSaved)); ++cell)
        CHECK(genRhythm(cell)->name == kSaved[cell - 1]);
    CHECK(kGenCellRandom == 15);
    CHECK(genRhythm(0) == nullptr);
    CHECK(genRhythm(kGenCellRandom) == nullptr);
    std::vector<std::pair<int, std::uint32_t>> seen;
    for (int cell = 1; cell < kGenCells; ++cell)
        if (const auto* r = genRhythm(cell))
        {
            CAPTURE(cell, r->name);
            CHECK(r->steps >= 5);
            CHECK(r->steps <= 24);
            CHECK(r->hits != 0);
            CHECK(r->hits >> r->steps == 0);
            // No two rhythms are the same loop written at two lengths.
            const std::pair loop{static_cast<int>(r->steps), std::uint32_t{r->hits}};
            for (const auto& [steps, hits] : seen)
            {
                bool same = true;
                for (int step = 0; step < steps * r->steps && same; ++step)
                    same = (hits >> (step % steps) & 1u) == (r->hits >> (step % r->steps) & 1u);
                CHECK_FALSE(same);
            }
            seen.push_back(loop);
        }
    CHECK(seen.size() == kGenRhythms.size());
    // Every cell is on one page of the library.
    std::array<int, kGenCells> listed{};
    for (std::size_t place = 0; place < kGenLibrary.cells.size(); ++place)
    {
        const auto cell = kGenLibrary.cells[place];
        ++listed[cell];
        CHECK(kGenLibrary.places[cell] == place);
    }
    CHECK(std::ranges::all_of(listed, [](int times) { return times == 1; }));
    CHECK(kGenLibrary.cells[0] == kGenCellEuclid);
    CHECK(kGenLibrary.cells[1] == kGenCellRandom);
}

TEST_CASE("GROOVE's late strokes all sound on a track with its own loop", "[seq][generative][groove]")
{
    using namespace seqtest;
    GenerativeSettings s;
    s.enabled = s.groove = true;
    s.seed = 3;
    s.hits = s.length = kBar;
    s.feel = 100;
    s.style = style::Shuffle;
    auto g = specFrom(s);
    g.sampleRole = kit::Perc;
    auto p = pattern(16, 0, {});
    p.loops.length[0] = 8;
    Rig r;
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(7.95);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 2 * kBar);
    int late = 0;
    for (std::size_t i = 0; i < ons.size(); ++i)
        late += ons[i].frame > frameOf(static_cast<double>(i) * 0.25) + frameOf(0.02);
    CHECK(late == kBar); // every weak sixteenth
}

TEST_CASE("A hit recorded just before GROOVE's late stroke sounds once in that pass",
          "[seq][generative][groove][record]")
{
    using namespace seqtest;
    for (const bool own : {false, true})
    {
        CAPTURE(own);
        GenerativeSettings s;
        s.enabled = s.groove = true;
        s.seed = 3;
        s.hits = s.length = kBar;
        s.feel = 100;
        s.style = style::Shuffle;
        auto g = specFrom(s);
        g.sampleRole = kit::Perc;
        Rig r;
        auto p = pattern(16, 0, {});
        if (own)
            p.loops.length[0] = 8;
        r.setPattern(0, 0, p);
        r.seq.setGenerative(0, 0, g);
        r.seq.setRecordArmed(true);
        r.seq.setRecordQuantize(QuantizeUnit::Step);
        r.clock.play();
        constexpr int kStep = 3; // a weak sixteenth, late by a quarter of a step
        r.runUntilPpq(kStep * 0.25 + 0.01);
        r.step({{.pad = 0, .track = 0, .velocity = 90}});
        r.step({{.pad = 0, .track = 0, .velocity = 0}});
        r.runUntilPpq((kStep + 1) * 0.25 - 0.02);
        int struck = 0;
        for (const auto& h : r.of(NoteKind::On, 0))
            struck += h.frame > frameOf(kStep * 0.25 - 0.02);
        CHECK(struck == 1);
    }
}
