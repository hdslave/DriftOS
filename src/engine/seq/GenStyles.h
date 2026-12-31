// The feels GROOVE can play (seq.gen.style, model::kGenStyles). A style is a way for the whole kit to play together:
// the figure of each role, the ghost strokes between its hits, where the accents fall, how late the weak steps land
// and where a roll belongs. Steps count from 0 in a bar of sixteen. Tables only, read by Generative.h.
#pragma once

#include "base/Limits.h"
#include "engine/seq/GenBeats.h"
#include "engine/seq/GenSeeds.h"
#include "model/Generative.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>

namespace engine::seq::style
{
enum Style : std::uint8_t
{
    Original, // the kit as it plays without GROOVE: one steady bar, straight and even (GenSpec::refeel)
    Hats,     // the hats lead over a tight kick and backbeat
    Drive,    // straight sixteenths over four on the floor
    Shuffle,  // swung sixteenths, the weak ones close to the next step
    Lazy,     // time kept by the hats, everything else behind them
    HalfTime, // one backbeat a bar, busy hat rolls
    Clave,    // the kit is built around the rhythm that plays in it
    NewJack,  // hard backbeat, sixteenths swung right onto the triplet
    Train,    // two-beat kick under a rolling, accented shuffle
    Boogaloo, // straight Latin eighths that lean into the next bar
    Funk,     // sixteenths shared out between the drums, ghosts around a steady backbeat
    Electro,  // a drum machine for breakers: a broken kick, claps, running hats and a cowbell, dead on the grid
    Count
};
static_assert(static_cast<std::size_t>(Count) == model::kGenStyles.size() && kBeatGrids.size() == Count);
static_assert(kBeats == model::kGenBeats && kSeeds == model::kGenKitSeeds);

// Which voices share a row below.
enum Part : std::uint8_t
{
    KickPart,
    SnarePart, // and claps
    HatPart,   // closed hats and shakers
    OpenPart,
    DrumPart, // percussion, toms, LEAD, CHORDS, TECHNO and voices without a role
    Parts
};
constexpr Part partOf(model::kit::Role role) noexcept
{
    using namespace model::kit;
    switch (role)
    {
    case Kick:
    case Bass: // the two sit together
        return KickPart;
    case Snare:
    case Clap:
        return SnarePart;
    case Closed:
    case Shaker:
        return HatPart;
    case Open:
        return OpenPart;
    default:
        return DrumPart;
    }
}

// What a role plays over a four-bar phrase: `a`, `b`, `a`, `c`. A groove is a bar that comes back, so most kits hold
// theirs for three bars and only lean into the turn at the end of the fourth. The rolls do the talking. DRIVE and
// CLAVE, whose pulse nothing can hide, also answer in the second bar. From kPhrase of GROOVE on. Below it, and in
// FIXED, a voice keeps its first bar. `second` is the part of another track with the same role. Ghosts come in with
// GROOVE: `soft` from kSoft, `busy` from kBusy.
struct Figure
{
    std::uint16_t a = 0, b = 0, c = 0, second = 0, soft = 0, busy = 0;

    constexpr std::uint16_t bar(int n) const noexcept { return (n & 1) == 0 ? a : (n & 2) == 0 ? b : c; }
    // The bar a voice repeats without the phrase. Some only speak in the answer or the turn.
    constexpr std::uint16_t still() const noexcept { return a ? a : b ? b : c; }
};
inline constexpr int kPhraseBars = 4, kPhrase = 40;
inline constexpr int kSoft = 30, kBusy = 70;
// Two hands never play two ghosts alike: they breathe around this level, on a cycle that no bar line repeats.
inline constexpr int kGhostVelocity = 54;
inline constexpr std::int8_t kBreath[] = {0, -6, 2, -3, 1, -9, 3, -1, -2, -5, 2, -8, 1, -4, 3, -7};
constexpr int ghostLevel(int style, int slot, int bar) noexcept
{
    if (style == Electro) // a machine does
        return kGhostVelocity;
    return kGhostVelocity + kBreath[static_cast<unsigned>(slot + 5 * bar) % std::size(kBreath)];
}

constexpr std::uint16_t on(std::initializer_list<int> steps) noexcept
{
    return static_cast<std::uint16_t>(model::gencell::at(steps));
}
inline constexpr std::uint16_t kNoSteps = 0;
inline constexpr int kFirstRole = model::kit::Kick, kRoles = model::kit::Bass - kFirstRole; // GenLines.h has the rest
// BEAT 1 of each style.
inline constexpr Figure kFigures[Count][kRoles] = {
    {}, // ORIGINAL: arrangeKit() has its own figures
    // HATS: the open hat answers in the holes the closed hat leaves, and the next soft stroke shuts it again.
    {
        {on({0, 6, 8, 10}), on({0, 6, 8, 10}), on({0, 6, 8, 10}), on({3, 11}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({3, 10, 15}), kNoSteps, on({15})},           // SNARE
        {on({12}), on({12}), on({12}), on({2, 9}), kNoSteps, kNoSteps},                             // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({1, 5, 9, 13}), on({3, 7, 11, 15}), on({1, 5, 9, 13})},                                        // CLOSED
        {on({6, 14}), on({6, 14}), on({6, 14}), on({3, 11}), kNoSteps, kNoSteps},                          // OPEN
        {on({1, 5, 9, 13}), on({1, 5, 9, 13}), on({1, 5, 9, 13}), on({3, 7, 11, 15}), kNoSteps, kNoSteps}, // SHAKER
        {on({3, 6, 11, 13}), on({3, 6, 11, 13}), on({3, 6, 11, 13}), on({2, 9, 15}), kNoSteps, kNoSteps},  // PERC
        {kNoSteps, kNoSteps, on({14}), on({6, 13}), kNoSteps, kNoSteps},                                   // TOM
    },
    // DRIVE: the kick and the open hat are the engine, the rest talks over them.
    {
        {on({0, 4, 8, 12}), on({0, 4, 8, 12}), on({0, 4, 8, 12, 15}), on({10, 14}), kNoSteps, kNoSteps},
        {on({4, 12}), on({4, 12}), on({4, 12, 14}), on({7, 15}), kNoSteps, on({15})},
        {kNoSteps, on({15}), on({7, 15}), on({7}), kNoSteps, kNoSteps},
        {on({0, 4, 8, 12}), on({0, 3, 4, 8, 11, 12}), on({0, 4, 7, 8, 12, 13}), on({3, 7, 11, 15}), on({3, 7, 11, 15}),
         on({1, 5, 9, 13})},
        {on({2, 6, 10, 14}), on({2, 6, 10, 14}), on({2, 6, 10}), on({7, 15}), kNoSteps, kNoSteps},
        {on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({2, 6, 10, 14}), on({1, 5, 9, 13}), kNoSteps},
        {on({3, 11}), on({3, 6, 11}), on({3, 6, 9, 11, 14}), on({5, 13}), on({5, 13}), on({8})},
        {on({9}), on({9, 15}), on({9, 10, 13}), on({11}), kNoSteps, kNoSteps},
    },
    // SHUFFLE: the same strong bar as HATS, its soft strokes creeping up on the beat in triplets.
    {
        {on({0, 6, 8, 10}), on({0, 6, 8, 10}), on({0, 6, 8, 10}), on({3, 11}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12}), on({9, 15}), on({15}), on({9})},                    // SNARE
        {on({12}), on({12}), on({12}), on({2, 9}), kNoSteps, kNoSteps},                             // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({1, 5, 9, 13}), on({3, 7, 11, 15}), kNoSteps},                        // CLOSED
        {on({6, 14}), on({6, 14}), on({6, 14}), on({3, 11}), kNoSteps, kNoSteps}, // OPEN
        {on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({2, 6, 10, 14}), kNoSteps,
         on({2, 6, 10, 14})},                                                                             // SHAKER
        {on({3, 6, 11, 13}), on({3, 6, 11, 13}), on({3, 6, 11, 13}), on({2, 9, 15}), kNoSteps, kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({14}), on({6, 13}), kNoSteps, kNoSteps},                                  // TOM
    },
    // LAZY: a kick that trips over itself, behind hats that never hurry.
    {
        {on({0, 3, 10}), on({0, 3, 10}), on({0, 3, 10}), on({7, 15}), kNoSteps, on({13})}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12}), on({9, 15}), on({7, 15}), on({9})},        // SNARE
        {on({12}), on({12}), on({12}), on({14}), kNoSteps, kNoSteps},                      // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({3, 11}),
         kNoSteps, on({3, 7, 11, 15})},                              // CLOSED
        {on({10}), on({10}), on({10}), on({6}), kNoSteps, kNoSteps}, // OPEN
        {on({2, 6, 10, 14}), on({2, 6, 10, 14}), on({2, 6, 10, 14}), on({3, 7, 11, 15}), kNoSteps,
         on({3, 11})},                                                          // SHAKER
        {on({6, 13}), on({6, 13}), on({6, 13}), on({2, 9}), on({9}), kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({14}), on({11}), kNoSteps, kNoSteps},           // TOM
    },
    // HALF TIME: one backbeat to a bar and long rolls on the hats. The hand drums keep to their two places.
    {
        {on({0, 6, 11}), on({0, 6, 11}), on({0, 6, 11}), on({3, 14}), kNoSteps, on({14})}, // KICK
        {on({8}), on({8}), on({8, 15}), on({4, 15}), kNoSteps, on({15})},                  // SNARE
        {on({8}), on({8}), on({8}), on({7}), kNoSteps, kNoSteps},                          // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({3, 7, 11, 15}), on({15}), on({3, 7, 11})},                                            // CLOSED
        {on({14}), on({14}), on({14}), on({6}), kNoSteps, kNoSteps},                               // OPEN
        {on({4, 12}), on({4, 12}), on({4, 12}), on({2, 6, 10, 14}), kNoSteps, on({2, 6, 10, 14})}, // SHAKER
        {on({5, 13}), on({5, 13}), on({5, 13}), on({3, 10}), kNoSteps, kNoSteps},                  // PERC
        {kNoSteps, kNoSteps, on({14}), on({7}), kNoSteps, kNoSteps},                               // TOM
    },
    // CLAVE: arrangeKit() lays kick, snare, percussion and toms around the rhythm.
    {
        {on({0, 6, 8, 14}), on({0, 6, 10, 14}), on({0, 3, 6, 8, 14}), on({3, 11}), kNoSteps, kNoSteps},
        {on({4, 12}), on({4, 12}), on({4, 9, 12}), on({2, 10}), kNoSteps, kNoSteps},
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({7}), kNoSteps, kNoSteps},
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({1, 5, 9, 13})},
        {on({14}), on({6}), on({14}), on({2}), kNoSteps, kNoSteps},
        {on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({1, 5, 9, 13}), kNoSteps, on({1, 5, 9, 13})},
        {on({2, 7, 10, 15}), on({5, 7, 13, 15}), on({2, 5, 7, 9, 10, 13}), on({5, 13}), kNoSteps, on({5, 13})},
        {kNoSteps, on({13}), on({5, 9, 13}), on({9}), kNoSteps, kNoSteps},
    },
    // NEW JACK: clap on the snare, and every "a" shoved up against the next beat.
    {
        {on({0, 6, 8, 11}), on({0, 6, 8, 11}), on({0, 6, 8, 11, 14}), on({3, 15}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({9, 14}), on({7}), on({9})},                     // SNARE
        {on({4, 12}), on({4, 12}), on({4, 12}), on({7}), kNoSteps, kNoSteps},                           // CLAP
        {on({0, 2, 3, 4, 6, 8, 10, 11, 12, 14}), on({0, 2, 3, 4, 6, 8, 10, 11, 12, 14}),
         on({0, 2, 3, 4, 6, 8, 10, 11, 12, 14}), on({7, 15}), kNoSteps, on({1, 5, 9, 13})}, // CLOSED
        {kNoSteps, kNoSteps, on({14}), on({10}), kNoSteps, kNoSteps},                       // OPEN
        {on({2, 3, 6, 7, 10, 11, 14, 15}), on({2, 3, 6, 7, 10, 11, 14, 15}), on({2, 3, 6, 7, 10, 11, 14, 15}),
         on({0, 4, 8, 12}), kNoSteps, on({0, 4, 8, 12})},                      // SHAKER
        {on({3, 6}), on({3, 6}), on({3, 6}), on({5, 13}), kNoSteps, on({13})}, // PERC
        {kNoSteps, kNoSteps, on({13}), on({7}), kNoSteps, kNoSteps},           // TOM
    },
    // TRAIN: boom, chick-a, chick-a. The kick walks in two, the hats and the brushes roll.
    {
        {on({0, 8, 10}), on({0, 8, 10}), on({0, 8, 10, 14}), on({4, 12}), kNoSteps, kNoSteps},            // KICK
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({7, 15}), on({2, 6, 10, 14}), on({3, 7, 11, 15})}, // SNARE
        {on({12}), on({12}), on({12}), on({4}), kNoSteps, kNoSteps},                                      // CLAP
        {on({2, 3, 6, 7, 10, 11, 14, 15}), on({2, 3, 6, 7, 10, 11, 14, 15}), on({2, 3, 6, 7, 10, 11, 14, 15}),
         on({1, 5, 9, 13}), on({0, 4, 8, 12}), kNoSteps},             // CLOSED
        {kNoSteps, kNoSteps, on({14}), on({10}), kNoSteps, kNoSteps}, // OPEN
        {on({0, 2, 3, 4, 6, 7, 8, 10, 11, 12, 14, 15}), on({0, 2, 3, 4, 6, 7, 8, 10, 11, 12, 14, 15}),
         on({0, 2, 3, 4, 6, 7, 8, 10, 11, 12, 14, 15}), on({2, 6, 10, 14}), kNoSteps, kNoSteps},       // SHAKER
        {on({3, 4, 11, 12}), on({3, 4, 11, 12}), on({3, 4, 11, 12}), on({6, 14}), kNoSteps, kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({10}), on({15}), kNoSteps, kNoSteps},                                  // TOM
    },
    // BOOGALOO: a skipping cymbal and hand drums that answer in pairs.
    {
        {on({0, 3, 6, 11}), on({0, 3, 6, 11}), on({0, 3, 6, 11, 14}), on({8, 15}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12}), on({2, 15}), on({7, 9}), kNoSteps},                     // SNARE
        {on({12}), on({12}), on({12}), on({14}), kNoSteps, kNoSteps},                                   // CLAP
        {on({0, 2, 3, 6, 8, 10, 11, 14}), on({0, 2, 3, 6, 8, 10, 11, 14}), on({0, 2, 3, 6, 8, 10, 11, 14}), on({4, 12}),
         on({4, 12}), on({7, 15})},                                  // CLOSED
        {on({10}), on({10}), on({10}), on({6}), kNoSteps, kNoSteps}, // OPEN
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({1, 3, 5, 7, 9, 11, 13, 15}), kNoSteps, on({1, 3, 5, 7, 9, 11, 13, 15})},                     // SHAKER
        {on({6, 7, 14, 15}), on({6, 7, 14, 15}), on({6, 7, 14, 15}), on({2, 10}), on({2, 10}), kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({13}), on({5}), kNoSteps, kNoSteps},                                      // TOM
    },
    // FUNK: one drum at a time, and ghosts all around the backbeat.
    {
        {on({0, 2, 10}), on({0, 2, 10}), on({0, 2, 10, 13}), on({7, 15}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({6, 8}), on({7, 9}), on({1, 11})},      // SNARE
        {on({12}), on({12}), on({12}), on({14}), kNoSteps, kNoSteps},                          // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({3, 11}),
         on({1, 3, 5, 7, 9, 11, 13, 15}), kNoSteps},               // CLOSED
        {on({7}), on({7}), on({7}), on({14}), kNoSteps, kNoSteps}, // OPEN
        {on({2, 6, 10, 14}), on({2, 6, 10, 14}), on({2, 6, 10, 14}), on({3, 7, 11, 15}), kNoSteps,
         on({3, 7, 11, 15})},                                                     // SHAKER
        {on({6, 11}), on({6, 11}), on({6, 11}), on({5, 13}), on({14}), kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({14}), on({1}), kNoSteps, kNoSteps},              // TOM
    },
    // ELECTRO: the kick breaks up the bar, clap and snare nail the backbeat, the cowbell calls twice from behind it.
    {
        {on({0, 6, 10}), on({0, 6, 10}), on({0, 6, 10, 14}), on({3, 11}), kNoSteps, kNoSteps}, // KICK
        {on({4, 12}), on({4, 12}), on({4, 12, 15}), on({7, 15}), kNoSteps, on({15})},          // SNARE
        {on({4, 12}), on({4, 12}), on({4, 12}), on({15}), kNoSteps, kNoSteps},                 // CLAP
        {on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}), on({0, 2, 4, 6, 8, 10, 12, 14}),
         on({3, 7, 11, 15}), on({1, 3, 5, 7, 9, 11, 13, 15}), kNoSteps}, // CLOSED
        {on({14}), on({14}), on({14}), on({6}), kNoSteps, kNoSteps},     // OPEN
        {on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({3, 7, 11, 15}), on({2, 6, 10, 14}), kNoSteps,
         on({1, 5, 9, 13})},                                                                           // SHAKER
        {on({2, 5, 10, 13}), on({2, 5, 10, 13}), on({2, 5, 10, 13}), on({7, 15}), kNoSteps, kNoSteps}, // PERC
        {kNoSteps, kNoSteps, on({13}), on({11}), kNoSteps, kNoSteps},                                  // TOM
    },
};

// The strokes that fall into the weakest gap of a bar first.
inline constexpr int kGaps[] = {15, 7, 11, 3, 13, 5, 9, 1, 14, 6, 10, 2, 12, 4, 8, 0};
constexpr std::uint16_t gapIn(unsigned taken) noexcept
{
    for (const int step : kGaps)
        if (! (taken >> step & 1u))
            return static_cast<std::uint16_t>(1u << step);
    return 0;
}

// The grids of GenBeats.h as figures. A mistake in one stops the build here.
void badBeatGrid();
consteval Figure figureOf(std::string_view row, const Figure& first)
{
    Figure f;
    int step = 0;
    for (const char c : row)
    {
        if (c == ' ')
            continue;
        const auto bit = static_cast<std::uint16_t>(1u << step++);
        const auto add = [bit](std::uint16_t& to) { to = static_cast<std::uint16_t>(to | bit); };
        const bool all = c == 'x';
        if (all || c == 'o' || c == '-')
            add(f.a);
        if (all || c == '+' || c == '-')
            add(f.b);
        if (all || c == '+' || c == '4' || c == 'S' || c == 'G')
            add(f.c);
        if (c == 's' || c == 'S')
            add(f.soft);
        if (c == 'g' || c == 'G')
            add(f.busy);
        if (std::string_view(".xo+-4sSgG").find(c) == std::string_view::npos)
            badBeatGrid();
    }
    const unsigned strokes = f.a | f.b | f.c;
    if (step != base::kStepsPerBar || strokes == 0)
        badBeatGrid();
    f.second = static_cast<std::uint16_t>(first.second & ~strokes);
    if (f.second == 0)
        f.second = gapIn(strokes);
    return f;
}
inline constexpr auto kBeatFigures = []() consteval
{
    std::array<std::array<std::array<Figure, kRoles>, kBeats - 1>, Count> all{};
    for (std::size_t s = Original + 1; s < all.size(); ++s)
        for (std::size_t b = 0; b < all[s].size(); ++b)
            for (std::size_t r = 0; r < all[s][b].size(); ++r)
                all[s][b][r] = figureOf(kBeatGrids[s][b].rows[r], kFigures[s][r]);
    return all;
}();
inline constexpr auto kElectroFigures = []() consteval
{
    std::array<std::array<Figure, kRoles>, kElectroSeeds.size()> all{};
    for (std::size_t b = 0; b < all.size(); ++b)
        for (std::size_t r = 0; r < all[b].size(); ++r)
            all[b][r] = figureOf(kElectroSeeds[b].rows[r], kFigures[Electro][r]);
    return all;
}();

inline constexpr auto kSeedBeatFigures = []() consteval
{
    std::array<std::array<std::array<Figure, kRoles>, 8>, Count> all{};
    for (std::size_t s = Original + 1; s < Electro; ++s)
        for (std::size_t b = 0; b < all[s].size(); ++b)
            for (std::size_t r = 0; r < all[s][b].size(); ++r)
                all[s][b][r] = figureOf(kSeedBeats[s - 1][b].rows[r], kFigures[s][r]);
    return all;
}();

// The parts a seed joins (GenSeeds.h), as figures.
constexpr const Figure& seedSource(int style, unsigned source, std::size_t role) noexcept
{
    const auto s = static_cast<std::size_t>(style);
    return style == Electro                         ? kElectroFigures[source][role]
           : source == 0                            ? kFigures[s][role]
           : source < static_cast<unsigned>(kBeats) ? kBeatFigures[s][source - 1][role]
                                                    : kSeedBeatFigures[s][source - kBeats][role];
}
constexpr Figure joined(const Figure& x, const Figure& y) noexcept
{
    const auto halves = [](unsigned first, unsigned last)
    { return static_cast<std::uint16_t>((first & 0x00ffu) | (last & 0xff00u)); };
    return {halves(x.a, y.a), halves(x.b, y.b), halves(x.c, y.c), 0, halves(x.soft, y.soft), halves(x.busy, y.busy)};
}
constexpr Figure seedFigure(int style, SeedMix mix, model::kit::Role role) noexcept
{
    using namespace model::kit;
    const auto r = static_cast<std::size_t>(role - kFirstRole);
    const auto from = [&](int part) { return mix >> (28 - 4 * part) & 15u; };
    const auto take = [&](int part) -> const Figure& { return seedSource(style, from(part), r); };
    Figure f;
    switch (role)
    {
    case Kick:
        f = joined(take(0), take(1));
        break;
    case Snare:
    case Clap:
        f = take(2);
        break;
    case Closed:
    case Open:
        f = take(3);
        break;
    case Shaker:
        f = take(4);
        break;
    case Perc:
        f = joined(take(5), take(6));
        break;
    default:
        f = take(7);
        break;
    }
    if (role == Kick && style != Drive && style != Clave && (f.a & on({0, 4, 8, 12})) != on({0, 4, 8, 12}))
    {
        // It stays off the backbeat it was joined to, unless it plays on every beat. In CLAVE the snare is a rhythm.
        const auto& snare = seedSource(style, from(2), Snare - kFirstRole);
        const unsigned clear = ~(unsigned{snare.a} | snare.b) | 1u;
        for (auto* bar : {&f.a, &f.b, &f.c})
            *bar = static_cast<std::uint16_t>(*bar & clear);
    }
    const unsigned strokes = f.a | f.b | f.c;
    f.soft = static_cast<std::uint16_t>(f.soft & ~strokes);
    f.busy = static_cast<std::uint16_t>(f.busy & ~strokes);
    f.second = static_cast<std::uint16_t>(kFigures[style][r].second & ~strokes);
    if (f.second == 0)
        f.second = gapIn(strokes);
    return f;
}
inline constexpr auto kSeedFigures = []() consteval
{
    std::array<std::array<std::array<Figure, kRoles>, kSeeds>, Count> all{};
    for (std::size_t s = Original + 1; s < all.size(); ++s)
        for (std::size_t n = 0; n < all[s].size(); ++n)
            for (std::size_t r = 0; r < all[s][n].size(); ++r)
                all[s][n][r] = seedFigure(static_cast<int>(s), kSeedMixes[s][n],
                                          static_cast<model::kit::Role>(static_cast<int>(r) + kFirstRole));
    return all;
}();
constexpr const Figure& figure(int style, int beat, model::kit::Role role) noexcept
{
    const auto s = static_cast<std::size_t>(style < Count ? style : 0);
    const auto r = static_cast<std::size_t>(model::kit::drum(role) >= kFirstRole ? role - kFirstRole : kRoles - 1);
    if (beat >= kBeats && beat < kBeats + kSeeds)
        return kSeedFigures[s][static_cast<std::size_t>(beat - kBeats)][r];
    return beat <= 0 || beat >= kBeats ? kFigures[s][r] : kBeatFigures[s][static_cast<std::size_t>(beat) - 1][r];
}
// Where a snare or a clap may stand in for a missing backbeat, in one bar of the phrase.
inline constexpr int kStill = -1; // the bar a voice repeats without the phrase
constexpr std::uint16_t backbeat(int style, int beat = 0, int bar = kStill) noexcept
{
    if (beat <= 0)
        return style == HalfTime ? on({8}) : on({4, 12});
    const auto& snare = figure(style, beat, model::kit::Snare);
    return static_cast<std::uint16_t>((bar == kStill ? snare.still() : snare.bar(bar)) & (snare.a | snare.b));
}

// MORPH takes a kit from one beat to another one step at a time. Each place in the bar belongs to one of the two beats
// and changes hands at its own point on the knob, so nothing doubles and no hole opens. The shakers and the drums go
// first, then the hats, then the kick, and the backbeat last. The weak places go before the strong ones.
enum Hand : std::uint8_t
{
    Extras,
    Cymbals,
    Foot,
    Backbeat,
    Hands
};
constexpr Hand handOf(model::kit::Role role) noexcept
{
    using namespace model::kit;
    return role == Kick || role == Bass                        ? Foot
           : role == Snare || role == Clap                     ? Backbeat
           : role == Closed || role == Open || role == Chords ? Cymbals
                                                               : Extras;
}
inline constexpr auto kCrossed = []() consteval
{
    // The third beat goes before the second, so a kit between a full and a half-time backbeat always has one.
    constexpr int kOrder[] = {13, 5, 11, 3, 9, 1, 15, 7, 10, 2, 14, 6, 12, 8, 4, 0};
    constexpr int kFrom[Hands] = {4, 14, 36, 56}, kTo[Hands] = {48, 66, 86, 98};
    std::array<std::array<std::uint16_t, 101>, Hands> table{};
    for (std::size_t hand = 0; hand < table.size(); ++hand)
        for (int at = 0; at < base::kStepsPerBar; ++at)
            for (int morph = kFrom[hand] + (kTo[hand] - kFrom[hand]) * at / (base::kStepsPerBar - 1); morph <= 100;
                 ++morph)
            {
                auto& steps = table[hand][static_cast<std::size_t>(morph)];
                steps = static_cast<std::uint16_t>(steps | 1u << kOrder[at]);
            }
    return table;
}();
// The steps of a bar that have gone over to the second beat.
constexpr std::uint16_t crossed(model::kit::Role role, int morph) noexcept
{
    return kCrossed[handOf(role)][static_cast<std::size_t>(morph < 0 ? 0 : morph > 100 ? 100 : morph)];
}
static_assert(crossed(model::kit::Kick, 0) == 0 && crossed(model::kit::Snare, 100) == 0xffff);
constexpr std::uint16_t blend(unsigned from, unsigned to, unsigned over) noexcept
{
    return static_cast<std::uint16_t>((from & ~over) | (to & over));
}
// AUTO MORPH by itself, bar by bar: a quarter of its length on each beat, and a quarter to go over and to come back.
inline constexpr int kTravelBars = 32;
inline constexpr auto kTravel = []() consteval
{
    std::array<std::array<std::uint8_t, kTravelBars>, model::kGenTravels.size()> levels{};
    for (std::size_t t = 1; t < levels.size(); ++t)
        for (int bar = 0; bar < kTravelBars; ++bar)
        {
            const int stay = 1 << (t - 1), at = bar % (4 * stay), steps = stay + 1;
            const int level = at < stay       ? 0
                              : at < 2 * stay ? (at - stay + 1) * 100 / steps
                              : at < 3 * stay ? 100
                                              : 100 - (at - 3 * stay + 1) * 100 / steps;
            levels[t][static_cast<std::size_t>(bar)] = static_cast<std::uint8_t>(level);
        }
    return levels;
}();

// Where a step sits in the bar: the four counts, the "and", and the two weak sixteenths around it.
enum Place : std::uint8_t
{
    One,
    Three,
    Back,
    And,
    E,
    A,
    Places
};
struct Lean
{
    std::int8_t accent; // added to 100, in percent
    std::uint16_t late; // 1/960 of a sixteenth
};
// At GROOVE 100. Every voice shares the delay of the weak sixteenths, so two that meet there stay together. The first
// beat never moves. A snare off its backbeat is a ghost, except in DRIVE and CLAVE. In HATS the kick and the backbeat
// stay within 2 ms of the beat at 120 BPM.
inline constexpr Lean kLean[Count][Parts][Places] = {
    {}, // ORIGINAL
    // HATS
    {
        {{16, 0}, {10, 0}, {4, 0}, {4, 0}, {-12, 100}, {-2, 120}},
        {{-10, 0}, {-10, 0}, {20, 12}, {-60, 0}, {-60, 100}, {-60, 120}},
        {{4, 0}, {2, 0}, {-8, 0}, {14, 0}, {-36, 100}, {-28, 120}},
        {{6, 0}, {4, 0}, {0, 0}, {16, 0}, {-8, 100}, {-6, 120}},
        {{8, 0}, {4, 0}, {2, 0}, {0, 0}, {-16, 100}, {-8, 120}},
    },
    // DRIVE
    {
        {{12, 0}, {6, 0}, {6, 0}, {-6, 0}, {-20, 20}, {-14, 26}},
        {{-10, 0}, {-10, 0}, {16, 0}, {-24, 0}, {-34, 20}, {-28, 26}},
        {{-10, 0}, {-12, 0}, {-12, 0}, {12, 0}, {-30, 20}, {-22, 26}},
        {{0, 0}, {0, 0}, {0, 0}, {16, 0}, {-12, 20}, {-10, 26}},
        {{4, 0}, {0, 0}, {0, 0}, {6, 0}, {-10, 20}, {0, 26}},
    },
    // SHUFFLE
    {
        {{18, 0}, {10, 0}, {4, 0}, {-4, 0}, {-14, 250}, {-6, 270}},
        {{-10, 0}, {-10, 0}, {20, 30}, {-60, 0}, {-60, 250}, {-60, 270}},
        {{10, 0}, {6, 0}, {-6, 0}, {2, 0}, {-36, 250}, {-14, 270}},
        {{6, 0}, {4, 0}, {0, 0}, {14, 0}, {-10, 250}, {-4, 270}},
        {{8, 0}, {4, 0}, {4, 0}, {-4, 0}, {-12, 250}, {6, 270}},
    },
    // LAZY
    {
        {{16, 0}, {6, 30}, {4, 30}, {-4, 60}, {-14, 130}, {-8, 150}},
        {{-10, 0}, {-10, 40}, {16, 110}, {-60, 60}, {-60, 150}, {-60, 160}},
        {{6, 0}, {0, 0}, {-10, 0}, {-4, 15}, {-34, 130}, {-26, 150}},
        {{4, 0}, {2, 0}, {0, 0}, {10, 30}, {-12, 130}, {-8, 150}},
        {{6, 0}, {2, 20}, {2, 40}, {0, 50}, {-14, 140}, {-6, 155}},
    },
    // HALF TIME
    {
        {{18, 0}, {2, 0}, {-2, 0}, {6, 0}, {-12, 40}, {4, 50}},
        {{-10, 0}, {22, 24}, {-20, 0}, {-60, 0}, {-60, 40}, {-60, 50}},
        {{10, 0}, {2, 0}, {4, 0}, {-12, 0}, {-28, 40}, {-18, 50}},
        {{6, 0}, {2, 0}, {0, 0}, {12, 0}, {-10, 40}, {-6, 50}},
        {{6, 0}, {2, 0}, {4, 0}, {0, 0}, {-8, 40}, {-2, 50}},
    },
    // CLAVE
    {
        {{4, 0}, {4, 0}, {2, 0}, {12, 0}, {-8, 60}, {2, 110}},
        {{10, 0}, {6, 0}, {10, 10}, {4, 0}, {-6, 60}, {6, 110}},
        {{-4, 0}, {-6, 0}, {4, 0}, {10, 0}, {-34, 60}, {-20, 110}},
        {{4, 0}, {4, 0}, {0, 0}, {14, 0}, {-10, 60}, {-4, 110}},
        {{8, 0}, {4, 0}, {2, 0}, {6, 0}, {-10, 60}, {4, 110}},
    },
    // NEW JACK
    {
        {{18, 0}, {10, 0}, {4, 0}, {4, 0}, {-12, 300}, {2, 310}},
        {{-10, 0}, {-10, 0}, {24, 0}, {-60, 0}, {-60, 300}, {-60, 310}},
        {{0, 0}, {-2, 0}, {-10, 0}, {14, 0}, {-34, 300}, {-14, 310}},
        {{4, 0}, {2, 0}, {0, 0}, {18, 0}, {-8, 300}, {-4, 310}},
        {{6, 0}, {2, 0}, {0, 0}, {8, 0}, {-10, 300}, {8, 310}},
    },
    // TRAIN
    {
        {{18, 0}, {14, 0}, {2, 0}, {-8, 0}, {-14, 270}, {-10, 280}},
        {{-10, 0}, {-10, 0}, {18, 0}, {-60, 0}, {-60, 270}, {-60, 280}},
        {{-16, 0}, {-18, 0}, {-14, 0}, {18, 0}, {-36, 270}, {-14, 280}},
        {{4, 0}, {2, 0}, {0, 0}, {16, 0}, {-8, 270}, {-4, 280}},
        {{4, 0}, {4, 0}, {12, 0}, {0, 0}, {-12, 270}, {-4, 280}},
    },
    // BOOGALOO
    {
        {{14, 0}, {4, 0}, {0, 0}, {10, 0}, {-10, 14}, {8, 20}},
        {{-10, 0}, {-10, 0}, {18, 0}, {-60, 0}, {-60, 14}, {-60, 20}},
        {{10, 0}, {8, 0}, {-12, 0}, {6, 0}, {-28, 14}, {-6, 20}},
        {{4, 0}, {4, 0}, {0, 0}, {16, 0}, {-8, 14}, {-2, 20}},
        {{4, 0}, {2, 0}, {0, 0}, {6, 0}, {-8, 14}, {12, 20}},
    },
    // FUNK
    {
        {{18, 0}, {8, 0}, {4, 0}, {6, 0}, {-8, 70}, {0, 90}},
        {{-10, 0}, {-10, 0}, {22, 14}, {-60, 14}, {-60, 70}, {-60, 90}},
        {{8, 0}, {4, 0}, {-4, 0}, {4, 0}, {-30, 70}, {-18, 90}},
        {{4, 0}, {2, 0}, {0, 0}, {14, 0}, {10, 70}, {14, 90}},
        {{6, 0}, {2, 0}, {0, 0}, {6, 0}, {-8, 70}, {4, 90}},
    },
    // ELECTRO: two levels, accent or not, and nothing leaves the grid
    {
        {{18, 0}, {10, 0}, {4, 0}, {10, 0}, {-8, 0}, {-8, 0}},
        {{-10, 0}, {-10, 0}, {22, 0}, {-60, 0}, {-60, 0}, {-60, 0}},
        {{8, 0}, {8, 0}, {-8, 0}, {8, 0}, {-30, 0}, {-30, 0}},
        {{4, 0}, {4, 0}, {4, 0}, {14, 0}, {-8, 0}, {-8, 0}},
        {{8, 0}, {8, 0}, {8, 0}, {8, 0}, {-4, 0}, {-4, 0}},
    },
};
// The styles that play a snare off the backbeat as a ghost. A beat that puts its backbeat elsewhere keeps it loud.
constexpr bool softSnares(int style) noexcept
{
    return kLean[style][SnarePart][A].accent <= -60;
}
constexpr int backAccent(int style) noexcept
{
    return kLean[style][SnarePart][style == HalfTime ? Three : Back].accent;
}
// Swung kits need their triplet early on the knob: the delay is complete at GROOVE 67.
constexpr bool swung(int style) noexcept
{
    return style == Shuffle || style == NewJack || style == Train;
}
constexpr int swingIn(int style, int feel) noexcept
{
    return swung(style) ? (feel >= 67 ? 100 : feel * 3 / 2) : feel;
}
// The line the hats and shakers sing over their even strokes. CLAVE takes it from the rhythm that plays. The kits whose
// open hat or backbeat already leads leave their hats level.
inline constexpr int kSung = 7, kUnsung = -4;
inline constexpr std::uint16_t kHatLine[Count] = {
    kNoSteps,                  // ORIGINAL
    kNoSteps,                  // HATS
    on({2, 6, 10, 14, 15}),    // DRIVE
    kNoSteps,                  // SHUFFLE
    kNoSteps,                  // LAZY
    on({0, 6, 12}),            // HALF TIME
    on({0, 3, 6, 10, 12}),     // CLAVE
    on({2, 3, 6, 10, 11, 14}), // NEW JACK
    on({2, 6, 10, 14}),        // TRAIN
    on({0, 3, 6, 10, 14}),     // BOOGALOO
    on({0, 3, 6, 8, 11, 14}),  // FUNK
    on({0, 6, 10}),            // ELECTRO: with the kick of each beat, as one accent for the whole machine
};
constexpr std::uint16_t hatLine(int style, int beat) noexcept
{
    return style == Electro ? figure(style, beat, model::kit::Kick).a : kHatLine[style];
}
static_assert(hatLine(Electro, 0) == kHatLine[Electro]);
constexpr int latest() noexcept
{
    int most = 0;
    for (const auto& style : kLean)
        for (const auto& part : style)
            for (const auto& place : part)
                most = place.late > most ? place.late : most;
    return most;
}

// FUNKY ROLL. In a swung kit the strokes stay on the triplets the swing already plays. A voice rolls on these steps
// once the knob passes `need`, one figure for each bar of a four-bar phrase: one roll into the backbeat of bar 2, a
// longer one out of bar 4, more as the knob opens up. `into` builds to the next beat. Otherwise the roll dies away
// after its hit. The kick, the open hat and the backbeat itself never roll.
inline constexpr int kNoRoll = 101;
struct RollSpot
{
    std::uint8_t step;
    std::array<std::uint8_t, 4> need;
    bool into;
};
inline constexpr RollSpot kHatRolls[] = {
    {15, {{70, 45, 80, 12}}, true}, {11, {{76, 20, 62, 84}}, true},  {3, {{90, 68, 38, 74}}, true},
    {7, {{94, 88, 82, 56}}, true},  {10, {{80, 92, 66, 48}}, false}, {2, {{58, 96, 90, 86}}, false},
    {14, {{96, 74, 60, 90}}, true}, {6, {{86, 64, 97, 78}}, false},
};
inline constexpr RollSpot kDrumRolls[] = {
    {7, {{72, 34, 82, 58}}, false}, {15, {{88, 70, 92, 30}}, true}, {3, {{52, 86, 74, 90}}, false},
    {11, {{92, 78, 54, 82}}, true}, {5, {{84, 48, 88, 66}}, false}, {13, {{90, 76, 64, 24}}, true},
    {6, {{66, 90, 80, 72}}, false}, {9, {{94, 72, 86, 60}}, true},
};
inline constexpr RollSpot kSnareRolls[] = {
    {15, {{92, 78, 94, 40}}, true},
    {9, {{96, 64, 90, 80}}, true},
    {7, {{94, 86, 70, 84}}, true},
};
// The styles whose hats and snare are known for their rolls ask for less of the knob. Hand drums never do.
inline constexpr std::int8_t kRollEase[Count] = {0, 0, -8, 0, -6, 18, 0, 16, -4, -6, 4, 10};
// The bar of the table a kit starts from, so that no two styles roll in the same places all the time.
inline constexpr std::uint8_t kRollTurn[Count] = {0, 0, 1, 0, 0, 0, 1, 2, 3, 0, 1, 0};
// Even rolls that swell or die away. The other kits also drag, gallop and bounce theirs.
constexpr bool plainRolls(int style) noexcept
{
    return style == Hats || style == Shuffle || style == Lazy || style == Electro;
}
// The snare and the hats take the end of the phrase in turns.
constexpr bool tradesTurn(int style) noexcept
{
    return style == Hats || style == Electro;
}
} // namespace engine::seq::style
