// GENERATE's beats: every KIT STYLE has six, MORPH takes the kit from one to another step by step, AUTO MORPH travels
// by itself, and MY PARTS plays the steps the player wrote and fits the kit around them.
#include "SeqRig.h"

#include "engine/seq/GenPerformance.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace engine::seq;
using namespace model;

namespace
{
constexpr std::uint64_t kSeed = 0x5EED, kStarts = 2;
constexpr int kBar = base::kStepsPerBar;
constexpr std::size_t kKick = 0, kSnare = 1, kClap = 2, kClosed = 3, kOpen = 4, kShaker = 5, kPerc = 6, kTom = 7;
constexpr std::size_t kVoices = 8;
using Kit = std::array<GenSpec, base::kTracks>;

constexpr std::uint16_t steps(std::initializer_list<int> on)
{
    unsigned bits = 0;
    for (const int s : on)
        bits |= 1u << s;
    return static_cast<std::uint16_t>(bits);
}

struct Setup
{
    int style = style::Hats, beat = 0, nextBeat = 0, morph = 0, travel = 0, feel = 60, roll = 0;
    bool mine = false;
    unsigned off = 0; // tracks that do not generate
};
// Track 1 KICK, 2 SNARE and so on, each on its role's beat, around the steps written on them.
Kit kitOf(const Setup& setup, const KitSteps& written = {})
{
    Kit tracks{};
    for (int role = kit::Kick; role < kit::Count; ++role)
    {
        const auto i = static_cast<std::size_t>(role - kit::Kick);
        GenerativeSettings s;
        s.enabled = (setup.off >> i & 1u) == 0;
        s.feel = setup.feel;
        s.style = setup.style;
        s.beat = setup.beat;
        s.nextBeat = setup.nextBeat;
        s.morph = setup.morph;
        s.travel = setup.travel;
        s.mine = setup.mine;
        s.roll = setup.roll;
        s.groove = true;
        s.seed = 3;
        s.kitRole = role;
        tracks[i] = specFrom(s);
        tracks[i].sampleRole = static_cast<kit::Role>(role);
    }
    arrangeKit(tracks, written);
    return tracks;
}
KitSteps write(std::initializer_list<std::pair<std::size_t, std::uint16_t>> parts)
{
    KitSteps out;
    for (const auto& [track, bits] : parts)
        out.any[track] = out.every[track] = bits;
    return out;
}

struct Bar
{
    std::array<std::uint16_t, kVoices> hits{};
    std::array<std::array<int, kBar>, kVoices> velocity{}, timing{}, burst{};
    friend bool operator==(const Bar&, const Bar&) = default;
};
Bar playBar(const Kit& tracks, long long bar, const KitSteps& written = {})
{
    Bar out;
    trackloop::Grid grid;
    grid.start = 0;
    grid.length = kBar;
    const auto stored = [&](std::size_t track, int step) { return (written.any[track] >> (step % kBar) & 1u) != 0; };
    for (int step = 0; step < kBar; ++step)
    {
        const GenClock clock{(bar * kBar + step) * GenClock::kTicks};
        KitWindow window;
        window.mainPhase = step;
        for (int i = 0; i < base::kTracks; ++i)
        {
            const auto t = static_cast<std::size_t>(i);
            window.observe(i, tracks[t], grid, false, clock, 0, kSeed, kStarts,
                           [&](int s, GenClock, KitStep& cell)
                           {
                               cell.stored = stored(t, s);
                               return cell.stored || tracks[t].enabled;
                           });
        }
        const auto context = window.finish(tracks);
        for (std::size_t i = 0; i < kVoices; ++i)
        {
            const auto s = static_cast<std::size_t>(step);
            bool plays = stored(i, step);
            if (tracks[i].enabled)
            {
                const auto d = decide(tracks[i], plays, step, kBar, clock, kSeed, kStarts, nullptr,
                                      context.forTrack(static_cast<int>(i), 0));
                CHECK((! d.kept || (d.play && ! d.bare && plays && tracks[i].kit.keeps)));
                plays = d.play;
                out.velocity[i][s] = plays ? d.velocity : 0;
                out.timing[i][s] = plays ? d.drift : 0;
                out.burst[i][s] = plays ? d.burst : 0;
            }
            out.hits[i] = static_cast<std::uint16_t>(out.hits[i] | (plays ? 1u << step : 0u));
        }
    }
    return out;
}
std::array<Bar, style::kPhraseBars> phrase(const Kit& tracks, const KitSteps& written = {})
{
    std::array<Bar, style::kPhraseBars> out;
    for (int bar = 0; bar < style::kPhraseBars; ++bar)
        out[static_cast<std::size_t>(bar)] = playBar(tracks, bar, written);
    return out;
}
} // namespace

TEST_CASE("Every KIT STYLE has six beats of its own", "[generative][groove][beat]")
{
    static_assert(style::kBeats == kGenBeats);
    static_assert(style::kSeeds == kGenKitSeeds);
    for (int s = style::Hats; s < style::Count; ++s)
    {
        std::vector<std::array<Bar, style::kPhraseBars>> seen;
        for (int beat = 0; beat < kGenBeatPicks; ++beat)
        {
            CAPTURE(s, beat);
            CHECK_FALSE(style::beatName(s, beat).empty());
            for (int other = 0; other < beat; ++other)
                CHECK(style::beatName(s, beat) != style::beatName(s, other));
            for (int role = kit::Kick; role < kit::Count; ++role)
                CHECK(style::figure(s, beat, static_cast<kit::Role>(role)).still() != 0);

            const auto bars = phrase(kitOf({.style = s, .beat = beat}));
            for (std::size_t n = 0; n < bars.size(); ++n)
            {
                CAPTURE(n);
                const auto& bar = bars[n];
                CHECK((bar.hits[kKick] & 1u) != 0); // the one
                CHECK(bar.timing[kKick][0] == 0);
                CHECK((bar.hits[kClosed] & bar.hits[kOpen]) == 0);
                CHECK(std::popcount(unsigned{bar.hits[kClosed]} | bar.hits[kOpen] | bar.hits[kShaker]) >= 6);
                CHECK(std::popcount(unsigned{bar.hits[kPerc]}) <= 7);
                int most = 0;
                for (int step = 0; step < kBar; ++step)
                    most = std::max(
                        most, static_cast<int>(std::count_if(bar.hits.begin(), bar.hits.end(), [&](std::uint16_t hits)
                                                             { return (hits >> step & 1u) != 0; })));
                CHECK(most <= 5);
                if (s == style::Clave)
                    continue; // follows the rhythm a track plays
                const auto loud = style::backbeat(s, beat, static_cast<int>(n));
                CHECK((bar.hits[kSnare] & loud) == loud);
                if (n == 0)
                    CHECK(loud != 0);
                for (const std::size_t step : {4u, 8u, 12u})
                    if ((loud >> step & 1u) != 0 && s != style::Train)
                        CHECK(bar.velocity[kSnare][step] >= 95);
            }
            if (beat >= kGenBeats)
                continue; // the seeds have a distance of their own, below
            // Another beat, and not a variation: a good part of the kit plays elsewhere. DRIVE keeps its kick.
            for (const auto& other : seen)
            {
                int apart = 0, body = 0;
                for (std::size_t i = 0; i < kVoices; ++i)
                {
                    const int voice = std::popcount(unsigned{bars[0].hits[i]} ^ other[0].hits[i]);
                    apart += voice;
                    body += i <= kSnare ? voice : 0;
                }
                CHECK(apart >= 14);
                CHECK((body >= 2 || s == style::Drive));
            }
            seen.push_back(bars);
        }
    }
}

TEST_CASE("KIT SEED redraws every part of the kit at once", "[generative][groove][beat][seed]")
{
    const auto apart = [](const Bar& x, const Bar& y)
    {
        int steps = 0;
        for (std::size_t i = 0; i < kVoices; ++i)
            steps += std::popcount(unsigned{x.hits[i]} ^ y.hits[i]);
        return steps;
    };
    for (int s = style::Hats; s < style::Count; ++s)
    {
        const auto& mixes = style::kSeedMixes[static_cast<std::size_t>(s)];
        std::vector<Bar> bars;
        for (int beat = 0; beat < kGenBeatPicks; ++beat)
            bars.push_back(playBar(kitOf({.style = s, .beat = beat}), 0));
        std::vector<std::uint16_t> kicks;
        for (int seed = 0; seed < kGenKitSeeds; ++seed)
        {
            CAPTURE(s, seed);
            const int beat = kGenBeats + seed;
            CHECK(style::beatName(s, beat) == "S" + std::to_string(seed + 1));
            // It joins beats that exist: the six of the style and its sources, or ELECTRO's own.
            const auto mix = mixes[seed];
            for (int part = 0; part < 8; ++part)
                CHECK((mix >> (4 * part) & 15u) <
                      (s == style::Electro ? style::kElectroSeeds.size() : kGenBeats + style::kSeedBeats[0].size()));
            CHECK(std::count(std::begin(mixes), std::end(mixes), mix) == 1);
            // The two halves of the kick may come from two beats. It leaves the backbeat alone all the same. In CLAVE
            // the snare is no backbeat, and the kick may meet it.
            const auto& kick = style::figure(s, beat, kit::Kick);
            const auto& snare = style::figure(s, beat, kit::Snare);
            const auto four = steps({0, 4, 8, 12});
            if (s != style::Drive && s != style::Clave && (kick.a & four) != four)
                CHECK(((kick.a | kick.b | kick.c) & (snare.a | snare.b) & ~1u) == 0);
            if (std::find(kicks.begin(), kicks.end(), kick.a) == kicks.end())
                kicks.push_back(kick.a);
            // One step on is another beat, and no two beats of a style are the same.
            if (seed > 0)
                CHECK(apart(bars[static_cast<std::size_t>(beat)], bars[static_cast<std::size_t>(beat) - 1]) >= 15);
            for (std::size_t other = 0; other < static_cast<std::size_t>(beat); ++other)
                CHECK(apart(bars[static_cast<std::size_t>(beat)], bars[other]) >= 6);
        }
        // DRIVE is four on the floor, and in CLAVE the whole kick comes from one beat.
        CHECK(kicks.size() >= (s == style::Drive ? 4u : s == style::Clave ? 12u : 15u));
    }

    // Each of ELECTRO's sources is also a seed, whole.
    const auto& electro = style::kSeedMixes[static_cast<std::size_t>(style::Electro)];
    for (std::size_t n = 0; n < style::kElectroSeeds.size(); ++n)
    {
        const auto whole =
            std::find(std::begin(electro), std::end(electro), static_cast<style::SeedMix>(n * 0x11111111u));
        REQUIRE(whole != std::end(electro));
        for (int role = kit::Kick; role < kit::Count; ++role)
        {
            CAPTURE(n, role);
            const auto& seed = style::figure(style::Electro, kGenBeats + static_cast<int>(whole - std::begin(electro)),
                                             static_cast<kit::Role>(role));
            const auto& source = style::kElectroFigures[n][static_cast<std::size_t>(role - kit::Kick)];
            CHECK(seed.a == source.a);
            CHECK(seed.b == source.b);
            CHECK(seed.c == source.c);
        }
    }

    // The small strokes are drawn again too: the same figure under a seed's number opens and rolls elsewhere.
    const auto as = [](int beat)
    {
        auto kit = kitOf({.style = style::Funk, .roll = 60});
        for (auto& g : kit)
        {
            g.beat = static_cast<std::uint8_t>(beat);
            g.activity = 80;
        }
        return phrase(kit);
    };
    const auto named = as(0), first = as(kGenBeats + 2), second = as(kGenBeats + 6); // the same bars for the rolls
    const auto differ = [](const auto& x, const auto& y)
    {
        bool hits = false, rolls = false;
        for (std::size_t bar = 0; bar < x.size(); ++bar)
        {
            hits |= x[bar].hits != y[bar].hits;
            rolls |= x[bar].burst != y[bar].burst;
        }
        return std::pair{hits, rolls};
    };
    CHECK(differ(named, first) == std::pair{true, true});
    CHECK(differ(first, second) == std::pair{true, true});
}

TEST_CASE("The beats of a style roll in bars of their own", "[generative][groove][beat][roll]")
{
    // The bars of the phrase in which the hats roll before the last beat.
    const auto rolling = [](int beat)
    {
        unsigned bars = 0;
        const auto played = phrase(kitOf({.style = style::Funk, .beat = beat, .roll = 45}));
        for (std::size_t bar = 0; bar < played.size(); ++bar)
            for (const std::size_t voice : {kClosed, kShaker})
                for (std::size_t step = 0; step < 12; ++step)
                    bars |= played[bar].burst[voice][step] >= 2 ? 1u << bar : 0u;
        return bars;
    };
    std::vector<unsigned> seen;
    for (int beat = 0; beat < kGenBeats; ++beat)
        if (const auto bars = rolling(beat); std::find(seen.begin(), seen.end(), bars) == seen.end())
            seen.push_back(bars);
    CHECK(seen.size() >= 3);

    // The same figure under another beat's number rolls in other bars, and four beats on in the same ones.
    const auto as = [](int beat)
    {
        auto kit = kitOf({.style = style::Funk, .roll = 60});
        for (auto& g : kit)
            g.beat = static_cast<std::uint8_t>(beat);
        std::vector<int> rolls;
        for (const auto& bar : phrase(kit))
            rolls.insert(rolls.end(), bar.burst[kClosed].begin(), bar.burst[kClosed].begin() + 12);
        return rolls;
    };
    CHECK(as(1) != as(0));
    CHECK(as(4) == as(0));
}

TEST_CASE("MORPH starts on one beat, ends on the other and changes hands a step at a time",
          "[generative][groove][beat][morph]")
{
    for (int s = style::Hats; s < style::Count; ++s)
        for (const auto& [from, to] :
             {std::pair{0, 1}, std::pair{0, 5}, std::pair{4, 2}, std::pair{3, 0}, std::pair{0, kGenBeats},
              std::pair{kGenBeats + 9, kGenBeats + 10}, std::pair{kGenBeatPicks - 1, 2}})
        {
            CAPTURE(s, from, to);
            const auto a = phrase(kitOf({.style = s, .beat = from, .roll = 60}));
            const auto b = phrase(kitOf({.style = s, .beat = to, .roll = 60}));
            CHECK(phrase(kitOf({.style = s, .beat = from, .nextBeat = to, .roll = 60})) == a);
            CHECK(phrase(kitOf({.style = s, .beat = from, .nextBeat = to, .morph = 100, .roll = 60})) == b);
        }
    // Each step of a role's bar is one beat's or the other's, and once it has gone over it stays.
    for (int role = kit::Kick; role < kit::Count; ++role)
    {
        CAPTURE(role);
        const auto r = static_cast<kit::Role>(role);
        CHECK(style::crossed(r, 0) == 0);
        CHECK(style::crossed(r, 100) == 0xffff);
        for (int morph = 1; morph <= 100; ++morph)
        {
            const unsigned before = style::crossed(r, morph - 1), now = style::crossed(r, morph);
            CHECK((before & ~now) == 0);
            CHECK(std::popcount(now & ~before) <= 1);
        }
    }
    // The hand drums lead, the backbeat follows last.
    CHECK(style::crossed(kit::Perc, 48) == 0xffff);
    CHECK(style::crossed(kit::Snare, 50) == 0);
    CHECK(style::crossed(kit::Kick, 30) == 0);
    // There is a kick on the one and a backbeat wherever the knob stands.
    for (int s = style::Hats; s < style::Count; ++s)
        for (int to = 1; to < kGenBeatPicks; ++to)
            for (int morph = 0; morph <= 100; morph += 10)
            {
                CAPTURE(s, to, morph);
                const auto bar = playBar(kitOf({.style = s, .nextBeat = to, .morph = morph}), 0);
                CHECK((bar.hits[kKick] & 1u) != 0);
                CHECK((bar.hits[kSnare] | bar.hits[kClap]) != 0);
            }
}

TEST_CASE("AUTO MORPH stays on each beat for a quarter of its length and travels between them",
          "[generative][groove][beat][morph]")
{
    constexpr int kBars[] = {0, 4, 8, 16, 32};
    static_assert(std::size(kBars) == kGenTravels.size());
    CHECK(morphAt({.morph = 37}, GenClock{5 * kBarTicks}) == 37);
    for (int travel = 1; travel < static_cast<int>(kGenTravels.size()); ++travel)
    {
        const int length = kBars[travel], quarter = length / 4;
        CHECK(kGenTravels[static_cast<std::size_t>(travel)].starts_with(std::to_string(length)));
        GenSpec g;
        g.morph = 37; // the hand's place is not heard
        g.travel = static_cast<std::uint8_t>(travel);
        const auto level = [&](long long bar) { return morphAt(g, GenClock{bar * kBarTicks + kBarTicks / 2}); };
        for (int bar = 0; bar < length; ++bar)
        {
            CAPTURE(travel, bar);
            const int part = bar / quarter, now = level(bar);
            if (part == 0)
                CHECK(now == 0);
            else if (part == 2)
                CHECK(now == 100);
            else
            {
                CHECK(now > 0);
                CHECK(now < 100);
                CHECK((part == 1 ? now > level(bar - 1) : now < level(bar - 1)));
            }
            CHECK(level(bar + length) == now);
            CHECK(level(bar - 4LL * length) == now);
        }
    }
    // What is heard is the beat of the bar.
    const auto kit = kitOf({.style = style::Electro, .nextBeat = 3, .travel = 2}); // 8 bars
    CHECK(playBar(kit, 0) == playBar(kitOf({.style = style::Electro}), 0));
    CHECK(playBar(kit, 5) == playBar(kitOf({.style = style::Electro, .beat = 3}), 5));
}

TEST_CASE("MY PARTS plays the steps written on a track as its part", "[generative][groove][mine]")
{
    const auto kick = steps({0, 3, 7, 10});
    const auto written = write({{kKick, kick}});
    for (int s = style::Original; s < style::Count; ++s)
        for (int beat = 0; beat < kGenBeatPicks; ++beat)
        {
            CAPTURE(s, beat);
            const auto kit = kitOf({.style = s, .beat = beat, .roll = 80, .mine = true}, written);
            CHECK(kit[kKick].kit.keeps);
            for (long long bar = 0; bar < 3; ++bar)
            {
                const auto played = playBar(kit, bar, written);
                CHECK(played.hits[kKick] == kick);
                for (const int burst : played.burst[kKick])
                    CHECK(burst == 0); // as they were written
            }
            CHECK((playBar(kit, 3, written).hits[kKick] & kick) == kick); // the turn may add a pickup
        }

    // OFF is the generator as it was: the steps change nothing.
    for (const bool mine : {false, true})
    {
        const Setup setup{.style = style::Funk, .roll = 40, .mine = mine};
        CHECK((phrase(kitOf(setup, written), written) == phrase(kitOf({.style = style::Funk, .roll = 40}), written)) ==
              ! mine);
    }
    // ON with nothing written is the same kit too.
    CHECK(phrase(kitOf({.style = style::Funk, .roll = 40, .mine = true})) ==
          phrase(kitOf({.style = style::Funk, .roll = 40})));

    // A rest pinned on FEEL silences a written step, and MORPH leads away from the written part.
    auto kit = kitOf({.style = style::Funk, .mine = true}, written);
    kit[kKick].rests = 1u << 3;
    CHECK(playBar(kit, 0, written).hits[kKick] == steps({0, 7, 10}));
    const Setup gone{.style = style::Funk, .nextBeat = 2, .morph = 100, .mine = true};
    CHECK(playBar(kitOf(gone, written), 0, written).hits[kKick] ==
          playBar(kitOf({.style = style::Funk, .beat = 2}), 0).hits[kKick]);
    // ADD keeps filling the gaps with the beat, on one figure or on a rhythm of its own.
    for (const bool cell : {false, true})
    {
        const auto add = [&](bool mine)
        {
            auto tracks = kitOf({.style = style::Funk, .mine = mine});
            tracks[kPerc].route = 2;
            tracks[kPerc].kitCell = cell;
            const auto line = write({{kPerc, steps({0, 3, 10})}});
            arrangeKit(tracks, line);
            return playBar(tracks, 1, line).hits[kPerc];
        };
        CAPTURE(cell);
        CHECK((add(true) & steps({0, 3, 10})) == steps({0, 3, 10}));
        CHECK(add(true) == add(false));
        CHECK(add(true) != steps({0, 3, 10}));
    }
    // GATE chooses among the steps of the pattern itself.
    GenerativeSettings gate;
    gate.enabled = gate.mine = true;
    gate.route = GenRoute::Gate;
    gate.kitRole = kit::Kick;
    Kit gated{};
    gated[kKick] = specFrom(gate);
    arrangeKit(gated, written);
    CHECK_FALSE(gated[kKick].kit.keeps);
}

TEST_CASE("MY PARTS fits the kit around what the player wrote", "[generative][groove][mine]")
{
    const auto all = [](const std::array<Bar, style::kPhraseBars>& bars, std::size_t voice)
    {
        unsigned hits = 0;
        for (const auto& bar : bars)
            hits |= bar.hits[voice];
        return hits;
    };
    for (int s = style::Hats; s < style::Count; ++s)
        for (int beat = 0; beat < kGenBeatPicks; ++beat)
            for (const bool generates : {true, false}) // a track with GEN off counts as well
            {
                CAPTURE(s, beat, generates);
                const auto with = [&](const KitSteps& written, std::size_t track)
                {
                    return phrase(
                        kitOf({.style = s, .beat = beat, .mine = true, .off = generates ? 0u : 1u << track}, written),
                        written);
                };
                // A half-time snare: the clap joins it, and the kick leaves it alone.
                const auto half = with(write({{kSnare, steps({8})}}), kSnare);
                CHECK((all(half, kClap) & steps({4, 12})) == 0);
                CHECK((all(half, kClap) & steps({8})) != 0);
                if (s != style::Drive && (style::backbeat(s, beat) & steps({8})) == 0)
                    CHECK((half[0].hits[kKick] & steps({8})) == 0);
                CHECK((half[0].hits[kKick] & 1u) != 0);
                // Written hats and generated ones never share a step.
                const auto open = with(write({{kOpen, steps({2, 6, 10, 14})}}), kOpen);
                CHECK((all(open, kClosed) & steps({2, 6, 10, 14})) == 0);
                for (const auto& bar : open)
                    CHECK(bar.hits[kClosed] != 0);
                const Setup setup{.style = s, .beat = beat, .mine = true}; // not only when the two meet
                for (const unsigned theirs :
                     {0x4444u, 0x5555u, 0x7fffu}) // the offbeats, all eighths, all but the last step
                {
                    const auto hats = kitOf(setup, write({{kOpen, theirs}}))[kClosed].kit.now.hits;
                    CHECK((hats & theirs) == 0);
                    CHECK(hats != 0);
                }
                const auto closed = with(write({{kClosed, steps({0, 2, 4, 6, 8, 10, 12, 14})}}), kClosed);
                CHECK(all(closed, kOpen) != 0);
                // Hand drums answer in the gaps, and the figure always keeps some answer for ACTIVITY to open.
                const auto conga = steps({0, 3, 6, 7, 10, 14});
                const auto drums = with(write({{kPerc, conga}}), kPerc);
                CHECK((drums[0].hits[kTom] & conga) == 0);
                const auto tom = kitOf(setup, write({{kPerc, conga}}))[kTom].kit.now.hits;
                CHECK((tom & conga) == 0);
                CHECK(tom != 0);
            }

    // A second kick with the player's own kick beside it answers instead of doubling.
    auto two = kitOf({.style = style::Funk, .off = 1u << kTom});
    auto written = write({{kTom, steps({0, 4, 10})}});
    two[kTom].enabled = false;
    two[kTom].role = kit::Kick;
    for (auto& g : two)
        g.mine = true;
    arrangeKit(two, written);
    CHECK((playBar(two, 0, written).hits[kKick] & steps({0, 4, 10})) == 0);

    // A loop that is not in step with the bar plays, and the kit does not lean on it.
    written = write({{kSnare, steps({8})}});
    written.loose = 1u << kSnare;
    const auto loose = kitOf({.style = style::Funk, .mine = true}, written);
    CHECK(loose[kSnare].kit.keeps);
    CHECK(loose[kClap].kit == kitOf({.style = style::Funk})[kClap].kit);
    // A freeze of the generator's own hits is heard like a written part, and not taken for one.
    written.loose = 0;
    written.printed = 1u << kSnare;
    const auto printed = kitOf({.style = style::Funk, .mine = true}, written);
    CHECK_FALSE(printed[kSnare].kit.keeps);
    CHECK((printed[kClap].kit.now.hits & steps({4, 12})) == 0);
}

TEST_CASE("The strokes of a pattern fold into one bar", "[generative][mine]")
{
    KitSteps s;
    const auto at = [](std::vector<int> on)
    { return [on](int i) { return std::find(on.begin(), on.end(), i) != on.end(); }; };
    s.fold(0, 32, true, at({0, 6, 16, 28}));
    CHECK(s.any[0] == steps({0, 6, 12}));
    CHECK(s.every[0] == steps({0}));
    s.fold(1, 4, true, at({2}));
    CHECK(s.any[1] == steps({2, 6, 10, 14}));
    CHECK(s.every[1] == s.any[1]);
    CHECK(s.loose == 0);
    s.fold(2, 12, true, at({0, 4}));
    s.fold(3, 16, false, at({0}));
    CHECK(s.loose == 0b1100);
    s.fold(2, 16, true, at({0, 4})); // the same track again
    CHECK(s.loose == 0b1000);
    CHECK(s.any[2] == steps({0, 4}));
    KitSteps other;
    other.fold(3, 16, true, at({5}));
    other.printed = 1u << 3;
    s.take(other, 3);
    CHECK(s.loose == 0);
    CHECK(s.any[3] == steps({5}));
    CHECK(s.printed == 1u << 3);
}

TEST_CASE("MY PARTS through the sequencer: written notes once, PARAM steps silent, each pattern its own kit",
          "[seq][generative][groove][mine]")
{
    using namespace seqtest;
    Rig r;
    auto first = pattern(16, 0, {0, 3, 10}, 77);
    first.cells[0][6].trig = model::Trig::Param; // carries locks only
    first.setLock({10, 0, model::LockSlot::RetriggerCount, 3.0});
    first.cells[1][8].trig = model::Trig::Full; // a half-time snare on a track with GEN off
    for (const std::size_t s : {0u, 4u, 8u, 12u, 15u})
        first.cells[3][s].trig = model::Trig::Full; // hats, where FUNKY ROLL likes to be
    r.setPattern(0, 0, first);
    r.setPattern(0, 1, pattern(16, 9, {}));
    const auto install = [&](bool mine, unsigned off, int beat = 0)
    {
        const auto kit = kitOf({.style = style::Funk, .beat = beat, .roll = 80, .mine = mine, .off = off});
        for (std::size_t i = 0; i < kVoices; ++i)
            r.seq.setGenerative(0, static_cast<int>(i), kit[i]);
    };
    const auto heard = [&](int track, double from)
    {
        std::array<int, kBar> notes{};
        for (const auto& h : r.of(NoteKind::On, track))
        {
            const double step = (static_cast<double>(h.frame) * r.clock.ppqPerFrame() - from) / 0.25;
            const int slot = static_cast<int>(std::floor(step + 0.2)); // GROOVE plays at most a little late
            if (slot >= 0 && slot < kBar)
                ++notes[static_cast<std::size_t>(slot)];
        }
        std::uint16_t hits = 0;
        for (int s = 0; s < kBar; ++s)
            hits = static_cast<std::uint16_t>(hits | (notes[static_cast<std::size_t>(s)] ? 1u << s : 0u));
        return std::pair{hits, notes};
    };
    install(true, 1u << kSnare);
    r.clock.play();
    r.runUntilPpq(7.9);
    for (const double from : {0.0, 4.0})
    {
        const auto [kick, count] = heard(0, from);
        CHECK(kick == steps({0, 3, 10}));
        for (const std::size_t s : {0u, 3u, 10u})
            CHECK(count[s] == 1);
        CHECK((heard(2, from).first & steps({4, 12})) == 0); // the clap stays with the written snare
        const auto [hats, strokes] = heard(3, from);
        for (const std::size_t s : {0u, 4u, 8u, 12u, 15u})
            CHECK(strokes[s] == 1);
        CHECK((hats & steps({0, 4, 8, 12, 15})) == steps({0, 4, 8, 12, 15}));
    }
    for (const auto& h : r.of(NoteKind::On, 0))
        CHECK(h.e.velocity == 77);

    // Another BEAT while it plays: the shaker's part follows, the written kick stays.
    const auto written = write({{kKick, steps({0, 3, 10})}, {kSnare, steps({8})}, {kClosed, steps({0, 4, 8, 12, 15})}});
    const auto shaker = [&](int beat, long long bar)
    {
        const Setup setup{.style = style::Funk, .beat = beat, .roll = 80, .mine = true, .off = 1u << kSnare};
        return playBar(kitOf(setup, written), bar, written).hits[kShaker];
    };
    CHECK(heard(5, 4.0).first == shaker(0, 1));
    install(true, 1u << kSnare, 4);
    r.runUntilPpq(15.9);
    CHECK(heard(0, 12.0).first == steps({0, 3, 10}));
    CHECK(heard(5, 12.0).first == shaker(4, 3));
    CHECK(shaker(4, 3) != shaker(0, 3));

    // MY PARTS off while it plays: the generator's own kick again, without a new pattern.
    install(false, 1u << kSnare);
    r.runUntilPpq(23.9);
    CHECK(heard(0, 20.0).first == playBar(kitOf({.style = style::Funk}), 5).hits[kKick]);
}

TEST_CASE("Every kit seed keeps the pocket of its style", "[generative][groove][beat][seed]")
{
    const unsigned four = steps({0, 4, 8, 12}), swung = steps({3, 7, 11, 15});
    for (int s = style::Hats; s < style::Electro; ++s)
    {
        const bool half = s == style::HalfTime, swings = s == style::Shuffle || s == style::NewJack;
        const unsigned pair = half ? steps({8}) : steps({4, 12});
        int whole = 0;
        for (int seed = 0; seed < kGenKitSeeds; ++seed)
        {
            CAPTURE(s, seed);
            const int beat = kGenBeats + seed;
            const auto mix = style::kSeedMixes[static_cast<std::size_t>(s)][seed];
            const auto part = [&](int n) { return mix >> (28 - 4 * n) & 15u; };
            const auto bars = phrase(kitOf({.style = s, .beat = beat}));
            for (std::size_t n = 0; n < bars.size(); ++n)
            {
                CAPTURE(n);
                const auto written = [&](kit::Role role)
                { return unsigned{style::figure(s, beat, role).bar(static_cast<int>(n))}; };
                const unsigned kick = written(kit::Kick), snare = written(kit::Snare), clap = written(kit::Clap);
                const bool fill = n == 3, dances = (kick & four) == four;
                CHECK((bars[n].hits[kKick] & 1u) != 0);
                if (s == style::Clave)
                    continue;
                if (s == style::Drive)
                {
                    CHECK(dances);
                    CHECK(((bars[n].hits[kSnare] | bars[n].hits[kClap]) & pair) == pair);
                    continue;
                }
                // The backbeat stays where it is, and only a pickup or a late clap goes around it.
                CHECK((bars[n].hits[kSnare] & pair) == pair);
                if (! fill)
                {
                    CHECK((snare & ~(pair | steps({15}))) == 0);
                    CHECK((clap & ~(pair | steps({11, 14, 15}))) == 0);
                    CHECK((written(kit::Tom) & (half ? 0x0fu : 0xffu)) == 0);
                }
                // The kick is a dance kick or it breaks around the backbeat, never half of each.
                if (! dances && ! fill)
                {
                    CHECK((kick & (half ? steps({8, 9}) : steps({1, 4, 5, 12, 13}))) == 0);
                    CHECK((half || std::popcount(kick & four) < 3));
                    CHECK(std::popcount(kick) >= 2);
                    CHECK(std::popcount(kick) <= 5);
                }
                if (swings)
                    CHECK(std::popcount((written(kit::Closed) | written(kit::Open) | written(kit::Shaker)) & swung) >=
                          2);
                if (s == style::Train && ! dances)
                    CHECK((kick & steps({0, 8})) == steps({0, 8})); // it walks in two
            }
            if (s == style::Clave)
            {
                // One rhythm between the snare and the percussion, over one whole kick.
                CHECK(part(2) == part(5));
                CHECK(part(2) == part(6));
                CHECK(part(0) == part(1));
            }
            // A source that is a seed by itself comes through as it was written.
            const auto source = part(0) - unsigned{kGenBeats};
            if (part(0) < unsigned{kGenBeats} || mix != part(0) * 0x11111111u)
                continue;
            ++whole;
            for (int role = kit::Kick; role < kit::Count; ++role)
            {
                CAPTURE(source, role);
                const auto& played = style::figure(s, beat, static_cast<kit::Role>(role));
                const auto& from = style::kSeedBeatFigures[static_cast<std::size_t>(s)][source]
                                                          [static_cast<std::size_t>(role - kit::Kick)];
                CHECK(played.a == from.a);
                CHECK(played.b == from.b);
                CHECK(played.c == from.c);
            }
        }
        CHECK(whole >= 4);
    }
}

TEST_CASE("Every ELECTRO seed is a drum machine's beat", "[generative][groove][beat][seed]")
{
    const unsigned pair = steps({4, 12});
    for (int seed = 0; seed < kGenKitSeeds; ++seed)
    {
        const auto bars = phrase(kitOf({.style = style::Electro, .beat = kGenBeats + seed}));
        const auto& kick = style::figure(style::Electro, kGenBeats + seed, kit::Kick);
        CAPTURE(seed);
        CHECK(((kick.a | kick.b) & steps({6, 10})) != 0); // the pushes that make the style
        for (std::size_t n = 0; n < bars.size(); ++n)
        {
            CAPTURE(n);
            const auto& hits = bars[n].hits;
            // Two and four, on every bar. All the snare may add is the pickup into the next one.
            CHECK((hits[kSnare] & pair) == pair);
            CHECK((hits[kSnare] & ~(pair | steps({15}))) == 0);
            CHECK((hits[kClap] & steps({12})) != 0);
            CHECK((hits[kClap] & ~(pair | steps({14, 15}))) == 0);
            // The kick breaks up the bar around them: never on them, never just after.
            CHECK((hits[kKick] & 1u) != 0);
            CHECK((hits[kKick] & steps({1, 4, 5, 9, 12, 13})) == 0);
            CHECK(std::popcount(unsigned{hits[kKick]}) >= 2);
            CHECK(std::popcount(unsigned{hits[kKick]}) <= 5);
            // Something always runs, and the bell has a line.
            const unsigned run = unsigned{hits[kClosed]} | hits[kOpen];
            CHECK((run & steps({0, 8})) == steps({0, 8}));
            CHECK(std::popcount(run | hits[kShaker]) >= 11);
            CHECK(std::popcount(unsigned{hits[kPerc]}) >= 3);
            // Drum fills wait for the end of the bar.
            CHECK((hits[kTom] & 0xffu) == 0);
        }
    }
}

TEST_CASE("The sequencer plays the kit seeds, up to the last", "[seq][generative][groove][beat][seed]")
{
    using namespace seqtest;
    const auto kicks = [](const Kit& kit)
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        for (std::size_t i = 0; i < kVoices; ++i)
            r.seq.setGenerative(0, static_cast<int>(i), kit[i]);
        r.clock.play();
        r.runUntilPpq(3.99);
        std::uint16_t hits = 0;
        for (const auto& h : r.of(NoteKind::On, 0))
            hits = static_cast<std::uint16_t>(
                hits |
                1u << static_cast<int>(std::floor(static_cast<double>(h.frame) * r.clock.ppqPerFrame() / 0.25 + 0.2)));
        return hits;
    };
    for (const int beat : {kGenBeats, kGenBeatPicks - 1})
    {
        const Setup seed{.style = style::Electro, .beat = beat},
            there{.style = style::Electro, .nextBeat = beat, .morph = 100};
        const auto expected = playBar(kitOf(seed), 0).hits[kKick];
        CHECK(kicks(kitOf(seed)) == expected);
        CHECK(kicks(kitOf(there)) == expected);
    }
    auto beyond = kitOf({.style = style::Electro});
    for (auto& g : beyond)
        g.beat = 200;
    CHECK(kicks(beyond) == playBar(kitOf({.style = style::Electro, .beat = kGenBeatPicks - 1}), 0).hits[kKick]);
}

TEST_CASE("The sequencer arranges the kit around the pattern that plays", "[seq][generative][groove][mine]")
{
    using namespace seqtest;
    const auto kit = kitOf({.style = style::Hats, .mine = true});
    const auto kickOf = [&](const model::Pattern& p)
    {
        Rig r;
        r.setPattern(0, 0, p);
        for (std::size_t i = 0; i < kVoices; ++i)
            r.seq.setGenerative(0, static_cast<int>(i), kit[i]);
        r.clock.play();
        r.runUntilPpq(3.99);
        std::uint16_t hits = 0;
        for (const auto& h : r.of(NoteKind::On, 0))
            hits = static_cast<std::uint16_t>(
                hits |
                1u << static_cast<int>(std::floor(static_cast<double>(h.frame) * r.clock.ppqPerFrame() / 0.25 + 0.2)));
        // The same rig with the steps taken out while it plays.
        r.setPattern(0, 0, pattern(16, 0, {}));
        r.hits.clear();
        r.runUntilPpq(16.0 + 3.99);
        std::uint16_t after = 0;
        for (const auto& h : r.of(NoteKind::On, 0))
            if (const double step = static_cast<double>(h.frame) * r.clock.ppqPerFrame() / 0.25; step >= 63.8)
                after = static_cast<std::uint16_t>(after | 1u << static_cast<int>(std::floor(step - 64 + 0.2)));
        CHECK(after == playBar(kitOf({.style = style::Hats}), 4).hits[kKick]);
        return hits;
    };
    CHECK(kickOf(pattern(16, 0, {0, 5, 9})) == steps({0, 5, 9}));
    CHECK(kickOf(pattern(16, 0, {})) == playBar(kitOf({.style = style::Hats}), 0).hits[kKick]);
}

namespace
{
using seqtest::Rig;
void install(Rig& r, const Kit& kit, int scene = 0)
{
    for (std::size_t i = 0; i < kVoices; ++i)
        r.seq.setGenerative(scene, static_cast<int>(i), kit[i]);
}
// The steps every track played in bar `bar` of the run, and how loud.
std::array<std::array<int, kBar>, kVoices> barOf(const Rig& r, int bar)
{
    std::array<std::array<int, kBar>, kVoices> out{};
    for (const auto& h : r.of(seqtest::NoteKind::On))
    {
        const double step = static_cast<double>(h.frame) * r.clock.ppqPerFrame() / 0.25 - bar * kBar;
        const int slot = static_cast<int>(std::floor(step + 0.2));
        if (slot >= 0 && slot < kBar && h.e.track < static_cast<int>(kVoices))
            out[static_cast<std::size_t>(h.e.track)][static_cast<std::size_t>(slot)] = h.e.velocity;
    }
    return out;
}
} // namespace

TEST_CASE("A scene without a generator never plays the kit of the scene before it", "[seq][generative][groove][mine]")
{
    using namespace seqtest;
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 3, 10}));
    r.setPattern(1, 0, pattern(16, 1, {2, 7}, 77)); // where the snare of that kit never plays
    install(r, kitOf({.style = style::Funk, .roll = 80, .mine = true}));
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(1, 0);
    r.runUntilPpq(3.9);
    r.hits.clear();
    r.runUntilPpq(11.9);
    const auto notes = r.of(NoteKind::On);
    CHECK(notes.size() == 4); // the two written steps, twice
    for (const auto& h : notes)
    {
        CHECK(h.e.track == 1);
        CHECK(h.e.velocity == 77);
    }
}

TEST_CASE("A held gesture follows the steps the player writes under it, and back", "[seq][generative][groove][mine]")
{
    using namespace seqtest;
    const auto kit = kitOf({.style = style::Funk, .mine = true});
    const auto first = pattern(16, 0, {0, 6}), second = pattern(16, 0, {0, 3, 10, 13});
    const auto playing = [&](std::initializer_list<const model::Pattern*> edits)
    {
        Rig r;
        r.setPattern(0, 0, **edits.begin());
        install(r, kit);
        r.clock.play();
        r.runUntilPpq(0.5);
        r.seq.perform(0, 2); // LAY BACK
        int bar = 0;
        for (const auto* p : edits)
        {
            r.runUntilPpq(4.0 * bar + 3.5);
            r.setPattern(0, 0, *p);
            ++bar;
        }
        r.runUntilPpq(31.9);
        return barOf(r, 6);
    };
    const auto before = playing({&first}), after = playing({&second});
    CHECK(before != after);
    CHECK(playing({&first, &second}) == after);
    CHECK(playing({&first, &second, &first}) == before);
}

TEST_CASE("No note leaves the MIDI range, whatever pushes it", "[generative][perform]")
{
    int loudest = 0, quietest = 127;
    for (const int feel : {0, 100})
        for (auto g : kitOf({.style = style::Funk, .feel = feel, .roll = 60}))
        {
            if (! g.enabled)
                continue;
            g.woggle = g.activity = 100; // WOGGLE's accents come on top of a FILL that builds up
            g.fillBar = true;
            for (int seed = 1; seed <= 40; ++seed)
                for (int step = 0; step < 8 * kBar; ++step)
                {
                    g.seed = static_cast<std::uint8_t>(seed);
                    const auto d =
                        decide(g, false, step % kBar, kBar, GenClock{step * GenClock::kTicks}, kSeed, kStarts);
                    if (! d.play)
                        continue;
                    loudest = std::max(loudest, d.velocity);
                    quietest = std::min(quietest, d.velocity);
                }
        }
    CHECK(loudest == 127); // the limit is reached
    CHECK(quietest >= 1);
}

TEST_CASE("What playback remembers of a voice is what it plays", "[generative][performance]")
{
    // Any mix of settings, in and out of a kit, met in order, twice and after a jump.
    std::uint32_t state = 7;
    const auto roll = [&](int below)
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 16) % static_cast<std::uint32_t>(below));
    };
    int rests = 0, sounds = 0, wrong = 0;
    for (int round = 0; round < 300; ++round)
    {
        Kit kit{};
        const bool grooves = roll(3) != 0;
        for (std::size_t i = 0; i < kVoices; ++i)
        {
            GenerativeSettings s;
            s.enabled = true;
            s.feel = grooves ? roll(101) : 0;
            s.style = roll(static_cast<int>(kGenStyles.size()));
            s.beat = roll(kGenBeatPicks);
            s.nextBeat = roll(kGenBeatPicks);
            s.morph = roll(3) * 50;
            s.travel = roll(3) == 0 ? roll(static_cast<int>(kGenTravels.size())) : 0;
            s.mine = roll(2) != 0;
            s.roll = roll(101);
            s.groove = roll(4) != 0;
            s.woggle = roll(2) * roll(101);
            s.seed = roll(4);
            s.activity = roll(2) != 0 ? 50 : roll(101);
            s.rotate = roll(4) == 0 ? roll(16) : 0;
            s.route = static_cast<GenRoute>(roll(3));
            s.cell = roll(3) == 0 ? roll(kGenCells) : 0;
            s.kitRole = roll(kit::Count);
            s.listen = roll(5) == 0 ? 1 + roll(8) : 0;
            s.relation = roll(4);
            s.response = roll(3) == 0 ? roll(101) : 100;
            kit[i] = specFrom(s);
            kit[i].fillBar = roll(6) == 0;
            kit[i].pins = static_cast<std::uint16_t>(roll(5) == 0 ? 1 << roll(16) : 0);
            kit[i].rests = static_cast<std::uint16_t>(roll(5) == 0 ? 1 << roll(16) : 0);
        }
        arrangeKit(kit, write({{kKick, steps({0, 6})}, {kSnare, steps({4, 12, 15})}}));
        std::array<KitMemory, kVoices> memories;
        std::uint32_t turns = 0;
        KitMemory turned; // one voice whose knobs all move between two looks at the same step
        for (const int at : {0, 1, 1, 2, 3, 4, 3, 5, 6, 47, 48, 49, 50, 113, 2, 3, 4, 63, 64, 65})
        {
            const GenClock clock{at * GenClock::kTicks};
            const int phase = at % kBar;
            for (std::size_t i = 0; i < kVoices; ++i)
            {
                const auto& g = kit[i];
                memories[i].follow(g, kSeed, kStarts, 1);
                const auto point = memories[i].at(g, phase, kBar, clock, kSeed, kStarts, nullptr);
                turned.follow(g, kSeed, kStarts, ++turns);
                const auto fresh = turned.at(g, phase, kBar, clock, kSeed, kStarts, nullptr);
                wrong += fresh.hit != point.hit || fresh.kept != point.kept || fresh.option != point.option;
                bool idle = true;
                for (const int by : {-1, 0, 1})
                    idle = idle &&
                           KitPoint::of(g, (phase + by + kBar) % kBar, kBar, clock.advance(by), kSeed, kStarts, nullptr)
                               .idle;
                wrong += memories[i].idleAround(g, phase, kBar, clock, kSeed, kStarts, nullptr) != idle;
                wrong += memories[i].rolls(g, phase, kBar, clock, kSeed, kStarts, nullptr) !=
                         KitPoint::rolls(g, phase, kBar, clock, kSeed, kStarts);
                const auto empty = decide(g, false, phase, kBar, clock, kSeed, kStarts, nullptr, {.defer = true});
                const auto written = decide(g, true, phase, kBar, clock, kSeed, kStarts, nullptr, {.defer = true});
                const bool silent = ! empty.hit && ! empty.play && ! empty.option;
                wrong += point.rests(g) != silent;
                wrong += point.kept != written.kept || (! point.kept && point.hit != empty.hit);
                ++(silent ? rests : sounds);
            }
        }
    }
    CHECK(wrong == 0);
    CHECK(rests > 10000);
    CHECK(sounds > 10000);
}

TEST_CASE("ORIGINAL ignores the beats it has none of", "[generative][groove][beat][seed]")
{
    for (const int feel : {0, 60})
        for (const int beat : {3, kGenBeats, kGenBeats + 7, kGenBeatPicks - 1})
        {
            CAPTURE(feel, beat);
            const auto busy = [](const Setup& setup)
            {
                auto kit = kitOf(setup);
                for (auto& g : kit)
                    g.activity = 90; // the strokes it adds are drawn too
                return phrase(kit);
            };
            const auto plain = busy({.style = style::Original, .feel = feel, .roll = 70});
            CHECK(busy({.style = style::Original, .beat = beat, .feel = feel, .roll = 70}) == plain);
            CHECK(busy({.style = style::Original, .nextBeat = beat, .morph = 100, .feel = feel, .roll = 70}) == plain);
        }
}

TEST_CASE("The strokes that carry the beat stay whole wherever ROTATE takes them", "[generative][groove][roll]")
{
    int moved = 0;
    for (int s = style::Hats; s < style::Count; ++s)
        for (int beat = 0; beat < kGenBeats; ++beat)
            for (int rotate = 0; rotate < kBar; ++rotate)
            {
                auto kit = kitOf({.style = s, .beat = beat, .feel = 80, .roll = 100});
                for (auto& g : kit)
                    g.rotate = static_cast<std::int8_t>(rotate);
                arrangeKit(kit);
                const unsigned loud = kit[kSnare].kit.now.loud;
                for (long long bar = 0; bar < style::kPhraseBars; ++bar)
                {
                    const auto played = playBar(kit, bar);
                    for (int step = 0; step < kBar; ++step)
                        if (loud >> step & 1u)
                        {
                            CAPTURE(s, beat, rotate, bar, step);
                            const auto at = static_cast<std::size_t>((step + rotate) % kBar);
                            CHECK(played.burst[kSnare][at] == 0);
                            moved += rotate != 0;
                        }
                }
            }
    CHECK(moved > 1000);
}

TEST_CASE("A roll at the end of an odd loop leaves room for its first step", "[generative][groove][roll]")
{
    namespace rt = base::retrig;
    int rolls = 0, ends = 0;
    for (int s = style::Hats; s < style::Count; ++s)
        for (const std::size_t i : {kSnare, kClosed, kShaker, kPerc, kTom})
            for (const int span : {5, 7, 13, 15})
            {
                const auto g = kitOf({.style = s, .feel = 80, .roll = 100})[i];
                const auto play = [&](int n) {
                    return decide(g, false, n % span, span, GenClock{static_cast<long long>(n) * GenClock::kTicks},
                                  kSeed, kStarts);
                };
                for (int n = 0; n < span * 16; ++n)
                {
                    const auto d = play(n);
                    if (! d.play || d.burst < 2)
                        continue;
                    int next = n + 1;
                    while (next < n + 4 && ! play(next).play)
                        ++next;
                    CAPTURE(s, i, span, n, next);
                    const auto rate = rt::rate(d.rollSpeed);
                    const int gap = GenClock::kTicks * rate.numerator / rate.denominator;
                    const int late = d.drift * GenClock::kTicks / kGenDriftUnits;
                    CHECK(late + gap * rt::stroke(d.rollShape, d.burst - 1).time / 100 < GenClock::kTicks * (next - n));
                    ++rolls;
                    ends += n % span == span - 1;
                }
            }
    CHECK(rolls > 500);
    CHECK(ends > 20);
}

TEST_CASE("A rhythm without a role keeps its ghosts beside other tracks without one", "[generative][groove][mine]")
{
    auto kit = kitOf({.style = style::Funk, .mine = true});
    for (const auto i : {kPerc, kTom})
    {
        kit[i].role = kit::Off;
        kit[i].sampleRole = kit::Off;
    }
    arrangeKit(kit, write({{kTom, steps({2, 9})}}));
    CHECK(kit[kPerc].kit.ghosts);
    // A second drum of one role still leaves them to the first.
    kit[kTom].role = kit[kTom].sampleRole = kit::Snare;
    arrangeKit(kit);
    CHECK(kit[kSnare].kit.ghosts);
    CHECK_FALSE(kit[kTom].kit.ghosts);
}

TEST_CASE("Two tracks that trade places leave the kit as it would be set up that way", "[seq][generative][groove]")
{
    using namespace seqtest;
    // CLAVE takes its strokes from the first named rhythm it finds, whatever the track is.
    auto kit = kitOf({.style = style::Clave});
    for (const auto& [track, cell] : {std::pair{kPerc, 1}, std::pair{kTom, 2}})
    {
        kit[track].role = kit[track].sampleRole = kit::Off;
        kit[track].cell = static_cast<std::uint8_t>(cell);
    }
    auto swapped = kit;
    std::swap(swapped[kPerc], swapped[kTom]);
    const auto kick = [&](const Kit& tracks, bool exchange)
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 9, {}));
        install(r, tracks);
        r.clock.play();
        r.runUntilPpq(3.5);
        if (exchange)
            r.seq.exchangeTracks(0, static_cast<int>(kPerc), static_cast<int>(kTom), true);
        r.runUntilPpq(11.9);
        return barOf(r, 2)[kKick];
    };
    CHECK(kick(kit, false) != kick(swapped, false));
    CHECK(kick(kit, true) == kick(swapped, false));
}

TEST_CASE("A voice whose KIT is switched off while it plays leaves the kit at once", "[seq][generative][groove][roll]")
{
    using namespace seqtest;
    // Without a kit, a roll hears only the tracks on its own grid. The hats here loop over 12 steps.
    auto p = pattern(16, 2, {1, 3, 5, 7, 9, 11}, 90);
    p.loops.length[2] = 12;
    Kit kit{};
    for (const std::size_t i : {0u, 1u})
    {
        GenerativeSettings s;
        s.enabled = s.groove = true;
        s.hits = 7;
        s.seed = 3;
        s.roll = i ? 100 : 0;
        kit[i] = specFrom(s);
    }
    auto joined = kit;
    joined[0].role = kit::Kick;
    const auto rolls = [&](const Kit& first)
    {
        Rig r;
        r.setPattern(0, 0, p);
        install(r, first);
        r.clock.play();
        r.runUntilPpq(3.5);
        r.seq.setGenerative(0, 0, kit[0]);
        r.runUntilPpq(7.9);
        r.hits.clear();
        r.runUntilPpq(39.9);
        std::vector<std::array<int, 4>> out;
        for (const auto& h : r.of(NoteKind::On, 1))
            out.push_back({static_cast<int>(h.frame), h.e.velocity, h.e.ratchet, h.e.ratchetSpeed});
        return out;
    };
    CHECK(rolls(joined) == rolls(kit));
}

TEST_CASE("TRADE HITS barks after the backbeat AUTO MORPH has reached", "[seq][generative][groove][beat][perform]")
{
    using namespace seqtest;
    constexpr int kThere = 3;
    REQUIRE(style::backbeat(style::Hats) != style::backbeat(style::Hats, kThere));
    // Nobody but the open hat is left to trade.
    const auto kit = kitOf({.style = style::Hats,
                            .nextBeat = kThere,
                            .travel = 1,
                            .off = 1u << kClap | 1u << kShaker | 1u << kPerc | 1u << kTom});
    Rig r;
    r.setPattern(0, 0, pattern(16, 9, {}));
    install(r, kit);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.perform(0, 3);
    r.runUntilPpq(35.9);
    std::array<int, 2> seen{};
    for (int bar = 1; bar < 9; ++bar)
    {
        const bool there = morphAt(kit[kOpen], GenClock{bar * static_cast<long long>(kBarTicks)}) > 50;
        std::uint16_t open = 0;
        const auto played = barOf(r, bar)[kOpen];
        for (std::size_t s = 0; s < played.size(); ++s)
            open = static_cast<std::uint16_t>(open | (played[s] ? 1u << s : 0u));
        CAPTURE(bar, there);
        CHECK(open == turned(style::backbeat(style::Hats, there ? kThere : 0), kKitCycle, 1));
        ++seen[there];
    }
    CHECK((seen[0] > 0 && seen[1] > 0));
}

TEST_CASE("The engine counts the times it ended the gestures itself", "[seq][generative][perform]")
{
    using namespace seqtest;
    Rig r;
    r.setPattern(0, 0, pattern(16, 9, {}));
    install(r, kitOf({.style = style::Hats}));
    r.clock.play();
    r.runUntilPpq(0.5);
    const auto before = r.seq.performancesEnded();
    r.seq.perform(0, 1);
    r.seq.perform(1, 40);
    r.runUntilPpq(9.0);
    r.seq.perform(0, 0);
    r.runUntilPpq(10.0);
    CHECK(r.seq.performancesEnded() == before);
    r.seq.perform(0, 2);
    r.clock.stop();
    r.step();
    CHECK(r.seq.performancesEnded() > before);
}

TEST_CASE("The first bar of a phrase comes back as the third in every kit", "[seq][generative][groove][beat]")
{
    // arrangeBeat() works it out once.
    int wrong = 0;
    GenSpec g;
    for (int style = 1; style < static_cast<int>(kGenStyles.size()); ++style)
        for (int beat = 0; beat < kGenBeatPicks; ++beat)
            for (int role = kit::Kick; role < kit::Count; ++role)
                for (const unsigned present : {0u, 1u << kit::Snare, 1u << kit::Open, ~0u})
                    for (const std::uint32_t rhythm : {0u, 0x9124u, 0x5449u})
                    {
                        g.style = static_cast<std::uint8_t>(style);
                        g.role = static_cast<kit::Role>(role);
                        wrong += styledHits(g, beat, false, present, rhythm, 0) !=
                                 styledHits(g, beat, false, present, rhythm, 2);
                        wrong += style::backbeat(style, beat, 0) != style::backbeat(style, beat, 2);
                    }
    CHECK(wrong == 0);
}

TEST_CASE("A caller that counts no changes has its settings compared", "[generative][performance]")
{
    KitMemory memory;
    GenSpec a, b;
    a.enabled = b.enabled = true;
    a.hits = 3;
    b.hits = 5;
    const auto first = memory.follow(a, 0, 0, 0);
    CHECK(memory.follow(a, 0, 0, 0) == first);
    CHECK(memory.follow(b, 0, 0, 0) != first);
    const auto counted = memory.follow(b, 0, 0, 7);
    CHECK(memory.follow(a, 0, 0, 0) != counted);
    CHECK(memory.follow(b, 0, 0, 7) != counted); // the count stood still, but another caller came between
}
