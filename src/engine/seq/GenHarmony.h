// The harmony BASS, LEAD, CHORDS and TECHNO share (GenNotes.h). Every style has four bars of chords for each of its
// beats, one chord to a bar, and they follow the transport like the phrase of the drums. KEY moves them. A SCALE of the
// player's own bends them into it, and a chord picked for a bar replaces the style's. Pure and constexpr: tables and
// arithmetic only.
#pragma once

#include "engine/seq/GenStyles.h"
#include "model/Generative.h"
#include "model/Scales.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace engine::seq::harmony
{
// The third, fifth, seventh and ninth above a root, in semitones.
using Tones = std::array<std::int8_t, 4>;
enum Quality : std::uint8_t
{
    Min,  // m7, m9
    Maj,  // maj7, maj9
    Dom,  // 7, 9
    Sus,  // 7sus4
    Half, // m7b5, with an eleventh for its ninth
    Six,  // 6, 6/9
    Sharp, // 7#9
    Flat,  // 7b9
    Qualities
};
inline constexpr std::array<Tones, Qualities> kQualities{{
    {3, 7, 10, 14},
    {4, 7, 11, 14},
    {4, 7, 10, 14},
    {5, 7, 10, 14},
    {3, 6, 10, 17},
    {4, 7, 9, 14},
    {4, 7, 10, 15},
    {4, 7, 10, 13},
}};

struct Chord
{
    std::int8_t root = 0; // semitones above the key, 0–11
    Tones tones = kQualities[Min];
    friend bool operator==(const Chord&, const Chord&) = default;
};
struct Step
{
    std::int8_t root = 0;
    Quality quality = Min;
};
// Four bars, and the mode a melody over them moves in (always seven notes).
struct Song
{
    std::uint16_t mode = 0;
    std::array<Step, model::kGenChords> bars{};
};
inline constexpr std::uint16_t kIonian = model::scales::kScaleMasks[1], kDorian = model::scales::kScaleMasks[2],
                               kPhrygian = model::scales::kScaleMasks[3], kMixo = model::scales::kScaleMasks[5],
                               kAeolian = model::scales::kScaleMasks[6]; // lint-ok: AEOLIAN in params::kScales

// clang-format off
inline constexpr std::array<std::array<Song, style::kBeats>, style::Count> kSongs{{
    {{ // ORIGINAL
        {kAeolian, {{{0, Min}, {0, Min}, {8, Maj}, {10, Dom}}}},
        {kAeolian, {{{0, Min}, {8, Maj}, {3, Maj}, {10, Dom}}}},
        {kAeolian, {{{0, Min}, {5, Min}, {0, Min}, {7, Min}}}},
        {kAeolian, {{{0, Min}, {10, Dom}, {8, Maj}, {10, Dom}}}},
        {kAeolian, {{{0, Min}, {5, Min}, {8, Maj}, {7, Min}}}},
        {kAeolian, {{{0, Min}, {3, Maj}, {5, Min}, {8, Maj}}}},
    }},
    {{ // HATS
        {kDorian,  {{{0, Min}, {0, Min}, {5, Dom}, {5, Dom}}}},
        {kAeolian, {{{0, Min}, {5, Min}, {10, Dom}, {3, Maj}}}},
        {kAeolian, {{{0, Min}, {10, Dom}, {8, Maj}, {10, Dom}}}},
        {kIonian,  {{{0, Maj}, {9, Min}, {5, Maj}, {7, Sus}}}},
        {kDorian,  {{{0, Min}, {3, Maj}, {5, Dom}, {5, Dom}}}},
        {kDorian,  {{{0, Min}, {7, Min}, {5, Dom}, {10, Maj}}}},
    }},
    {{ // DRIVE: short vamps that never leave the minor chord for long
        {kDorian,  {{{0, Min}, {0, Min}, {3, Maj}, {5, Dom}}}},
        {kAeolian, {{{0, Min}, {0, Min}, {8, Maj}, {10, Dom}}}},
        {kAeolian, {{{0, Min}, {5, Min}, {8, Maj}, {7, Min}}}},
        {kAeolian, {{{8, Maj}, {7, Min}, {0, Min}, {0, Min}}}},
        {kDorian,  {{{0, Min}, {0, Min}, {5, Dom}, {0, Min}}}},
        {kAeolian, {{{5, Min}, {7, Min}, {0, Min}, {0, Min}}}},
    }},
    {{ // SHUFFLE: round the fifths, or home through the dominant
        {kAeolian, {{{0, Min}, {5, Min}, {10, Dom}, {3, Maj}}}},
        {kAeolian, {{{0, Min}, {0, Min}, {8, Maj}, {7, Sharp}}}},
        {kAeolian, {{{2, Half}, {7, Flat}, {0, Min}, {0, Min}}}},
        {kAeolian, {{{5, Min}, {10, Dom}, {3, Maj}, {8, Maj}}}},
        {kAeolian, {{{0, Min}, {7, Min}, {5, Min}, {7, Sharp}}}},
        {kAeolian, {{{0, Min}, {3, Maj}, {8, Maj}, {7, Flat}}}},
    }},
    {{ // LAZY
        {kDorian,  {{{0, Min}, {5, Dom}, {0, Min}, {5, Dom}}}},
        {kIonian,  {{{2, Min}, {7, Dom}, {0, Maj}, {9, Flat}}}},
        {kIonian,  {{{5, Maj}, {4, Min}, {2, Min}, {7, Sus}}}},
        {kAeolian, {{{0, Min}, {8, Maj}, {5, Min}, {7, Sharp}}}},
        {kAeolian, {{{8, Maj}, {7, Sharp}, {0, Min}, {3, Maj}}}},
        {kIonian,  {{{0, Maj}, {9, Min}, {2, Min}, {7, Dom}}}},
    }},
    {{ // HALF TIME
        {kAeolian,  {{{0, Min}, {0, Min}, {8, Maj}, {7, Min}}}},
        {kPhrygian, {{{0, Min}, {0, Min}, {0, Min}, {1, Maj}}}},
        {kAeolian,  {{{0, Min}, {8, Maj}, {3, Maj}, {10, Dom}}}},
        {kAeolian,  {{{0, Min}, {5, Min}, {8, Maj}, {7, Flat}}}},
        {kAeolian,  {{{0, Min}, {0, Min}, {5, Min}, {8, Maj}}}},
        {kAeolian,  {{{8, Maj}, {10, Dom}, {0, Min}, {0, Min}}}},
    }},
    {{ // CLAVE
        {kAeolian, {{{0, Min}, {5, Min}, {7, Flat}, {5, Min}}}},
        {kAeolian, {{{0, Min}, {0, Min}, {2, Half}, {7, Flat}}}},
        {kMixo,    {{{0, Dom}, {5, Dom}, {7, Dom}, {5, Dom}}}},
        {kAeolian, {{{0, Min}, {10, Dom}, {8, Maj}, {7, Flat}}}},
        {kIonian,  {{{0, Maj}, {9, Min}, {2, Min}, {7, Dom}}}},
        {kIonian,  {{{2, Min}, {7, Dom}, {0, Six}, {0, Six}}}},
    }},
    {{ // NEW JACK
        {kAeolian, {{{0, Min}, {8, Maj}, {5, Min}, {7, Sharp}}}},
        {kDorian,  {{{0, Min}, {5, Dom}, {0, Min}, {5, Dom}}}},
        {kAeolian, {{{8, Maj}, {10, Dom}, {0, Min}, {0, Min}}}},
        {kAeolian, {{{0, Min}, {3, Maj}, {8, Maj}, {7, Sharp}}}},
        {kAeolian, {{{5, Min}, {7, Min}, {8, Maj}, {10, Dom}}}},
        {kAeolian, {{{0, Min}, {0, Min}, {5, Min}, {7, Sharp}}}},
    }},
    {{ // TRAIN
        {kIonian, {{{0, Six}, {5, Six}, {0, Six}, {7, Dom}}}},
        {kIonian, {{{0, Six}, {0, Six}, {5, Six}, {7, Dom}}}},
        {kIonian, {{{0, Six}, {9, Min}, {5, Six}, {7, Dom}}}},
        {kIonian, {{{0, Six}, {7, Dom}, {5, Six}, {0, Six}}}},
        {kMixo,   {{{0, Dom}, {0, Dom}, {5, Dom}, {7, Dom}}}},
        {kIonian, {{{9, Min}, {5, Six}, {0, Six}, {7, Dom}}}},
    }},
    {{ // BOOGALOO
        {kMixo,    {{{0, Dom}, {5, Dom}, {0, Dom}, {5, Dom}}}},
        {kDorian,  {{{0, Min}, {5, Dom}, {0, Min}, {5, Dom}}}},
        {kMixo,    {{{0, Dom}, {10, Six}, {5, Six}, {0, Dom}}}},
        {kAeolian, {{{0, Min}, {0, Min}, {5, Min}, {7, Flat}}}},
        {kMixo,    {{{5, Dom}, {5, Dom}, {0, Dom}, {0, Dom}}}},
        {kIonian,  {{{2, Min}, {7, Dom}, {2, Min}, {7, Dom}}}},
    }},
    {{ // FUNK
        {kMixo,   {{{0, Dom}, {0, Dom}, {0, Dom}, {5, Dom}}}},
        {kDorian, {{{0, Min}, {0, Min}, {0, Min}, {5, Dom}}}},
        {kDorian, {{{0, Sharp}, {0, Sharp}, {5, Dom}, {5, Dom}}}},
        {kDorian, {{{0, Min}, {3, Maj}, {5, Dom}, {0, Min}}}},
        {kMixo,   {{{0, Dom}, {0, Dom}, {10, Six}, {5, Dom}}}},
        {kDorian, {{{0, Min}, {5, Dom}, {0, Min}, {7, Sharp}}}},
    }},
    {{ // ELECTRO
        {kAeolian,  {{{0, Min}, {10, Dom}, {8, Maj}, {10, Dom}}}},
        {kAeolian,  {{{0, Min}, {0, Min}, {8, Maj}, {10, Dom}}}},
        {kAeolian,  {{{0, Min}, {3, Maj}, {10, Dom}, {5, Min}}}},
        {kPhrygian, {{{0, Min}, {0, Min}, {1, Maj}, {1, Maj}}}},
        {kAeolian,  {{{0, Min}, {5, Min}, {10, Dom}, {3, Maj}}}},
        {kAeolian,  {{{8, Maj}, {10, Dom}, {0, Min}, {7, Min}}}},
    }},
}};
// clang-format on

// How far each style stacks its chords, as model::kGenTones.
enum Size : std::uint8_t
{
    StyleSize,
    Fifth,
    Triad,
    Seventh,
    Ninth
};
inline constexpr std::array<Size, style::Count> kSizes{Triad,   Seventh, Seventh, Seventh, Ninth,   Triad,
                                                       Seventh, Ninth,   Triad,   Seventh, Ninth,   Triad};
static_assert(static_cast<std::size_t>(Ninth) + 1 == model::kGenTones.size());

// What the parts of one kit agree on: the beat whose chords play, and the player's own choices.
struct Tune
{
    std::uint8_t style = 0, beat = 0, nextBeat = 0, morph = 0, travel = 0;
    bool morphs = false;
    std::uint8_t key = 0, scale = 0;
    std::array<std::uint8_t, model::kGenChords> chords{};
    std::uint8_t parts = 0; // bit 0 BASS, 1 LEAD, 2 CHORDS, 3 TECHNO: which of them play
    friend bool operator==(const Tune&, const Tune&) = default;
};
constexpr bool plays(const Tune& tune, model::kit::Role role) noexcept
{
    return model::kit::melodic(role) && (tune.parts >> (role - model::kit::Bass) & 1u) != 0;
}

constexpr const Song& songOf(int style, int beat) noexcept
{
    // A kit seed takes one of the six. Neighbouring seeds get different ones.
    const int song = beat < style::kBeats ? beat : (beat * 5 + beat / style::kBeats) % style::kBeats;
    return kSongs[static_cast<std::size_t>(style)][static_cast<std::size_t>(song)];
}

// The player's SCALE, or 0 while the style brings its own. CHROMATIC has no chords of its own either.
constexpr std::uint16_t ownScale(const Tune& tune) noexcept
{
    return tune.scale > 1 ? model::scales::scaleMask(tune.scale - 1) : std::uint16_t{0};
}
constexpr std::uint16_t scaleOf(const Tune& tune, const Song& song) noexcept
{
    const auto own = ownScale(tune);
    return own ? own : song.mode;
}

constexpr int octaveOf(int semitones) noexcept
{
    return semitones >= 0 ? semitones / 12 : -((11 - semitones) / 12);
}
constexpr int within(int semitones) noexcept
{
    return semitones - 12 * octaveOf(semitones);
}
constexpr bool has(std::uint16_t scale, int semitones) noexcept
{
    return (scale >> within(semitones) & 1) != 0;
}
// The note of the scale nearest to `target` half semitones, the lower one of two equally near.
constexpr int nearest(std::uint16_t scale, int target) noexcept
{
    const int around = target >= 0 ? target / 2 : -((1 - target) / 2);
    int best = around, gap = 1000;
    for (int s = around - 6; s <= around + 6; ++s)
        if (const int away = s * 2 > target ? s * 2 - target : target - s * 2; has(scale, s) && away < gap)
        {
            best = s;
            gap = away;
        }
    return best;
}

inline constexpr int kDegrees = model::kGenDegrees;
// The chord on a degree (0–6) of a scale. Seven notes stack in thirds. Others take the notes nearest to where the
// degree and its thirds would be, so every note stays in the scale.
constexpr Chord chordOn(std::uint16_t scale, int degree) noexcept
{
    Chord chord;
    if (model::scales::degreeCount(scale) == kDegrees)
    {
        const int root = model::scales::degreeSemitones(degree, scale);
        chord.root = static_cast<std::int8_t>(root);
        for (int i = 0; i < 4; ++i)
            chord.tones[static_cast<std::size_t>(i)] =
                static_cast<std::int8_t>(model::scales::degreeSemitones(degree + 2 * (i + 1), scale) - root);
        return chord;
    }
    constexpr std::array<int, kDegrees> kRoots{0, 4, 7, 10, 14, 17, 21}; // half semitones
    constexpr std::array<int, 4> kStack{7, 14, 21, 28};
    const int root = nearest(scale, kRoots[static_cast<std::size_t>(degree)]);
    chord.root = static_cast<std::int8_t>(within(root));
    for (std::size_t i = 0; i < kStack.size(); ++i)
        chord.tones[i] = static_cast<std::int8_t>(nearest(scale, 2 * root + kStack[i]) - root);
    return chord;
}
constexpr int degreeAt(int semitones) noexcept
{
    constexpr std::array<std::int8_t, 12> kDegreeAt{0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
    return kDegreeAt[static_cast<std::size_t>(within(semitones))];
}

// The chord of one bar of the phrase, from one of the tune's two beats.
constexpr Chord chordOf(const Tune& tune, int beat, int bar) noexcept
{
    const auto& song = songOf(tune.style, beat);
    const auto at = static_cast<std::size_t>(bar & (model::kGenChords - 1));
    const auto own = ownScale(tune);
    if (const int pick = tune.chords[at]; pick > 0 && pick <= kDegrees)
        return chordOn(own ? own : song.mode, pick - 1);
    const auto step = song.bars[at];
    return own ? chordOn(own, degreeAt(step.root)) : Chord{step.root, kQualities[step.quality]};
}
// The chord that leads to `next`: its dominant, or the nearest thing the player's scale has.
constexpr Chord leading(const Tune& tune, const Chord& next) noexcept
{
    const int root = within(next.root + 7);
    if (const auto own = ownScale(tune))
        return chordOn(own, degreeAt(root));
    return {static_cast<std::int8_t>(root), kQualities[Dom]};
}

// Every song moves in seven notes, and every chord is spelled upwards.
static_assert(
    []
    {
        for (const auto& songs : kSongs)
            for (const auto& song : songs)
            {
                if (model::scales::degreeCount(song.mode) != kDegrees)
                    return false;
                for (const auto& step : song.bars)
                    if (step.root < 0 || step.root > 11)
                        return false;
            }
        return true;
    }());
} // namespace engine::seq::harmony
