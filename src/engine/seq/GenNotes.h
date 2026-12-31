// NOTES: which notes a BASS, LEAD, CHORDS or TECHNO stroke of GENERATE plays, and for how long. The rhythm is a kit
// figure like any other (Generative.h). Here each of its strokes finds its note in the line it was written with
// (GenLines.h) and in the chord of the bar (GenHarmony.h). Pure, so playback, the screen and WRITE STEPS agree. No
// allocation.
#pragma once

#include "base/Limits.h"
#include "engine/seq/Generative.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace engine::seq
{
struct GenNotes
{
    // Lowest first, as MIDI notes. A sample has its own pitch at kSampleKey.
    std::array<std::int8_t, base::kMidiNotesPerStep> keys{};
    int count = 0;
    float length = 1.0f; // in steps of the track
    bool whole = false;  // a sample that moves as a whole: its PITCH is the note
};
inline constexpr int kSampleKey = 60, kSampleReach = 24;

namespace detail
{
inline constexpr float kApart = 0.05f; // steps between a held note and the next one
inline constexpr float kShortest = 0.1f;
// Where each part lies: the twelve semitones from here up. A sample is played around its own pitch instead.
struct Range
{
    int keys, sample;
};
constexpr Range rangeOf(model::kit::Role role) noexcept
{
    using namespace model::kit;
    return role == Bass     ? Range{33, 54}
           : role == Lead   ? Range{62, 54}
           : role == Techno ? Range{48, 54}
                            : Range{55, 54};
}
constexpr bool sampled(const GenSpec& g) noexcept
{
    return g.sounds == Sounds::Sample || g.sounds == Sounds::OneSample;
}
constexpr bool single(const GenSpec& g) noexcept
{
    return g.sounds == Sounds::OneKey || g.sounds == Sounds::OneSample;
}
// The lowest note at or above `low` that sounds `pitch` in some octave.
constexpr int upFrom(int low, int pitch) noexcept
{
    return low + harmony::within(pitch - low);
}

// The first `count` in rising order. (GCC 13 takes std::sort's long ranges for a write past these short arrays.)
template <class T, std::size_t N> constexpr void sortFirst(std::array<T, N>& values, std::size_t count) noexcept
{
    for (std::size_t i = 1; i < std::min(count, N); ++i)
        for (std::size_t k = i; k > 0 && values[k] < values[k - 1]; --k)
            std::swap(values[k], values[k - 1]);
}

struct LineNote
{
    int tone = 1, length = 1;
    bool written = true; // in the line, and not a stroke the generator put there since
};
inline LineNote lineNote(const GenSpec& g, const LineStep& at, GenClock clock) noexcept
{
    const auto& bar = at.written();
    const auto step = static_cast<std::size_t>(at.step);
    const unsigned strokes = bar.hits | bar.soft | bar.busy, here = 1u << at.step;
    if (g.role == model::kit::Techno && g.kit.now.hits)
    {
        // Its strokes made way for the other parts (makeRoom), and took their notes and accents along.
        const unsigned part = kitBar(g, clock).part;
        const bool loud = (riffAccents(g, clock) & here) != 0;
        if (part & here)
            for (const int way : {0, 1, -1, 2})
                if (const int from = at.step - way; from >= 0 && from < lines::kSteps)
                    if (const auto& source = at.line.at(at.bar, from);
                        ((source.hits & ~(part & ~here)) >> from & 1u) && (source.loud >> from & 1u) == unsigned{loud})
                        return {source.tone[static_cast<std::size_t>(from)],
                                source.length[static_cast<std::size_t>(from)], true};
        return {lines::Home, 1, false};
    }
    if (strokes & here)
    {
        int length = bar.length[step];
        if (at.step + length == lines::kSteps)
            length += at.line.at(at.next, 0).open;
        return {bar.tone[step], length, true};
    }
    if (g.role == model::kit::Bass && g.kit.now.hits)
    {
        // It moved here with the kick (withKick), or stands under a kick of its own.
        const unsigned part = kitBar(g, clock).part;
        for (const int from : {at.step + 1, at.step - 1})
            if (from >= 0 && from < lines::kSteps && (at.line.at(at.bar, from).hits & ~part) >> from & 1u)
            {
                const auto& source = at.line.at(at.bar, from);
                const auto moved = static_cast<std::size_t>(from);
                return {source.tone[moved], std::max(1, source.length[moved] + from - at.step), true};
            }
        if (part & here)
            return {1, 1, true};
    }
    return {bar.tone[step], 1, false};
}

// Steps until the line speaks again, counted on the track's own grid.
inline int gapAfter(const GenSpec& g, int phase, int span, GenClock clock) noexcept
{
    constexpr int kBar = base::kStepsPerBar, kLongest = 2 * kBar;
    if (g.kit.now.hits)
    {
        const int step = static_cast<int>(static_cast<unsigned>(phase - g.rotate) & unsigned{kBar - 1});
        const auto now = static_cast<std::uint32_t>(kitBar(g, clock).part);
        const auto then = static_cast<std::uint32_t>(kitBar(g, clock.advance(kBar - step)).part);
        const auto ahead = (now | then << kBar) >> step >> 1;
        return ahead ? std::countr_zero(ahead) + 1 : kLongest;
    }
    if (const auto rhythm = rhythmStep(g, phase); rhythm.steps)
        return rhythm.after;
    const int steps = cellSteps(g, span);
    if (g.cell == model::kGenCellRandom)
        return 1;
    for (int i = 1; i < std::min(steps, kBar); ++i)
        if (genHit(g.hits, steps, g.rotate, g.part, detail::wrap(phase + i, steps)))
            return i;
    return std::min(steps, kBar);
}
} // namespace detail

// The chord that plays at the clock. MORPH TO's chords take over whole bars, once more than half the kit went over. The
// end of a FILL or a TURNAROUND leads to the chord of the next bar.
inline harmony::Chord barChord(const harmony::Tune& tune, long long bar) noexcept
{
    const int morph =
        tune.travel ? style::kTravel[tune.travel][static_cast<std::uint32_t>(bar) % style::kTravelBars] : tune.morph;
    return harmony::chordOf(tune, tune.morphs && morph >= 50 ? tune.nextBeat : tune.beat, static_cast<int>(bar & 3));
}
inline harmony::Chord chordAt(const GenSpec& g, GenClock clock) noexcept
{
    const auto bar = barOf(clock);
    const int tick = tickInBar(clock);
    if ((g.fillBar && tick >= 2 * kBeatTicks) || (g.turnaround && tick >= 3 * kBeatTicks))
        return harmony::leading(g.kit.tune, barChord(g.kit.tune, bar + 1));
    return barChord(g.kit.tune, bar);
}
inline std::uint16_t scaleAt(const GenSpec& g, GenClock clock) noexcept
{
    const auto& tune = g.kit.tune;
    const auto bar = barOf(clock);
    const int morph =
        tune.travel ? style::kTravel[tune.travel][static_cast<std::uint32_t>(bar) % style::kTravelBars] : tune.morph;
    return harmony::scaleOf(tune, harmony::songOf(tune.style, tune.morphs && morph >= 50 ? tune.nextBeat : tune.beat));
}

namespace detail
{
// A bass note, in semitones above the key's own C. The next root is reached from the nearest side.
inline int bassNote(const GenSpec& g, int tone, GenClock clock, int low) noexcept
{
    const auto chord = chordAt(g, clock);
    const auto scale = scaleAt(g, clock);
    const int root = upFrom(low, g.kit.tune.key + chord.root);
    const auto above = [&](int half) // a note of the scale between the notes of the chord
    { return root + harmony::nearest(scale, 2 * chord.root + half) - chord.root; };
    switch (tone)
    {
    case lines::NextRoot:
    case lines::Approach:
    {
        const int next = upFrom(low, g.kit.tune.key + barChord(g.kit.tune, barOf(clock) + 1).root);
        if (tone == lines::NextRoot)
            return next;
        if (! harmony::ownScale(g.kit.tune))
            return next >= root ? next - 1 : next + 1;
        for (int step = 1; step <= 4; ++step) // the player's SCALE has no notes in between
            for (const int side : {-step, step})
                if (harmony::has(scale, next + side - g.kit.tune.key))
                    return next + side;
        return next;
    }
    case lines::LowFifth: return root + chord.tones[1] - 12;
    case lines::LowSeventh: return root + chord.tones[2] - 12;
    case 2: return above(4);
    case 3: return root + chord.tones[0];
    case 4: return above(10);
    case 5: return root + chord.tones[1];
    case 6: return above(18);
    case 7: return root + chord.tones[2];
    case 8: return root + 12;
    default: return root;
    }
}

// A melody note: a degree of the scale, on a note of the chord where the ear rests on it.
inline int leadNote(const GenSpec& g, int degree, bool rests, GenClock clock, int low) noexcept
{
    const auto& tune = g.kit.tune;
    const auto chord = chordAt(g, clock);
    const auto scale = scaleAt(g, clock);
    const int tonic = upFrom(low, tune.key);
    int note = model::scales::degreeCount(scale) == harmony::kDegrees
                   ? model::scales::degreeSemitones(degree - 1, scale)
                   : harmony::nearest(scale, 2 * model::scales::degreeSemitones(degree - 1, harmony::kIonian) - 1);
    const auto inChord = [&](int semitones)
    {
        const int above = harmony::within(semitones - chord.root);
        return above == 0 || above == chord.tones[0] || above == chord.tones[1] || above == chord.tones[2];
    };
    if (rests && ! inChord(note))
        for (const int step : {-1, 1, -2, 2})
            if (inChord(note + step))
            {
                note += step;
                break;
            }
    return tonic + note;
}

// TECHNO stays around one note, its home: the key's own, under every chord that has no note a semitone beside it. The
// other notes of its riff are always in the chord.
inline int riffNote(const GenSpec& g, int tone, GenClock clock, int low) noexcept
{
    if (tone != lines::Home && tone < lines::HomeUp)
        return leadNote(g, tone, true, clock, low);
    const auto chord = chordAt(g, clock);
    const auto inChord = [&](int away)
    {
        const int above = harmony::within(away - chord.root);
        return above == 0 || above == chord.tones[0] || above == chord.tones[1] || above == chord.tones[2];
    };
    const int away = inChord(0) ? 0 : inChord(-1) ? -1 : inChord(1) ? 1 : 0;
    return upFrom(low, g.kit.tune.key) + away + (tone == lines::HomeUp ? 12 : tone == lines::FarUp ? 24 : 0);
}

inline int foldInto(int key, int low, int high) noexcept
{
    while (key < low)
        key += 12;
    while (key > high)
        key -= 12;
    return key;
}

// CHORDS close together around the same place, so each one moves a little to the next. With BASS in the kit the root is
// the bass's. MOVEMENT 0 keeps every chord in the same shape, and a lot of it turns them over within the bar.
inline void voiceChord(GenNotes& notes, const GenSpec& g, const harmony::Chord& chord, int low, int lift) noexcept
{
    constexpr int kParallel = 25;
    const int root = upFrom(low, g.kit.tune.key + chord.root);
    if (single(g))
    {
        notes.keys[0] = static_cast<std::int8_t>(root);
        notes.count = 1;
        return;
    }
    const auto size = g.tones ? static_cast<harmony::Size>(g.tones) : harmony::kSizes[g.kit.tune.style];
    std::array<int, 5> pitches{root};
    std::size_t n = 1;
    unsigned taken = 1u << harmony::within(root);
    const auto add = [&](int tone)
    {
        const int pitch = root + chord.tones[static_cast<std::size_t>(tone)];
        if (const unsigned bit = 1u << harmony::within(pitch); ! (taken & bit))
        {
            taken |= bit;
            pitches[n++] = pitch;
        }
    };
    if (size != harmony::Fifth)
        add(0);
    add(1);
    if (size >= harmony::Seventh)
        add(2);
    if (size >= harmony::Ninth)
        add(3);
    const auto end = [&] { return pitches.begin() + static_cast<std::ptrdiff_t>(n); };
    const bool parallel = g.motion < kParallel;
    const bool rich = n > 3;
    if (rich && harmony::plays(g.kit.tune, model::kit::Bass))
        std::copy(pitches.begin() + 1, end(), pitches.begin()), --n;
    if (! parallel)
    {
        for (std::size_t i = 0; i < n; ++i)
            pitches[i] = upFrom(low, pitches[i]);
        if (rich && ! harmony::plays(g.kit.tune, model::kit::Bass))
            pitches[0] = root - 12; // nobody else has it: it goes below
    }
    sortFirst(pitches, n);
    for (int i = 0; i < lift; ++i)
    {
        pitches[0] += 12;
        sortFirst(pitches, n);
    }
    // Two notes side by side may rub inside a chord, not on top of it.
    for (int i = 0; i < 2 && n > 2 && pitches[n - 1] - pitches[n - 2] == 1; ++i)
    {
        pitches[n - 2] -= 12;
        sortFirst(pitches, n);
    }
    for (std::size_t i = 0; i < n; ++i)
        notes.keys[i] = static_cast<std::int8_t>(pitches[i]);
    notes.count = static_cast<int>(n);
}
} // namespace detail

// SAMPLE NOTE: how far above the key that plays it a sample sounds, by up to half an octave. Other sounds: 0.
constexpr int sampleShift(const GenSpec& g) noexcept
{
    constexpr int kHalfOctave = 6;
    return ! detail::sampled(g) ? 0 : g.sampleKey > kHalfOctave ? g.sampleKey - 12 : g.sampleKey;
}

// What a stroke of the line at `phase` of a loop of `span` steps plays. Only for a track with tonal() settings. `gap`:
// the steps until the line speaks again, 0 = as its figure has it.
inline GenNotes notesAt(const GenSpec& g, int phase, int span, GenClock clock, int gap = 0) noexcept
{
    using namespace model::kit;
    GenNotes notes;
    notes.whole = g.sounds == Sounds::OneSample;
    const auto at = detail::lineStep(g, phase, clock);
    const auto stroke = detail::lineNote(g, at, clock);
    const int slot = tickInBar(clock) / GenClock::kTicks, bar = phraseBar(clock);
    const int low = detail::sampled(g) ? detail::rangeOf(g.role).sample : detail::rangeOf(g.role).keys;
    if (gap == 0)
        gap = detail::gapAfter(g, phase, span, clock);
    const bool ends = slot == lines::kSteps - 1 || (g.fillBar && slot >= lines::kSteps - 2);
    int written = stroke.length;
    if (! g.kit.now.hits)
        written = std::min(gap, g.role == Chords ? 8 : g.role == Techno ? 1 : 4);

    // MOVEMENT picks its strokes in a fixed order, the same on every pass of the phrase.
    const int rank = stepRank(g, phase, clock, 911u + 57u * static_cast<unsigned>(bar) + 13u * g.line);
    const int still = std::max(0, 50 - int{g.motion}) * 2, moves = std::max(0, int{g.motion} - 50) * 7 / 5;
    int tone = stroke.tone;
    if (g.role == Bass)
    {
        if (! stroke.written && ends)
            tone = lines::Approach;
        if (tone != lines::NextRoot && rank < still)
            tone = 1;
        else if (tone == 1 && slot != 0 && rank < moves)
        {
            constexpr std::array<int, 4> kMoves{8, 5, 7, 3};
            tone = kMoves[static_cast<std::size_t>(rank) % kMoves.size()];
        }
        notes.keys[0] = static_cast<std::int8_t>(detail::bassNote(g, tone, clock, low));
        notes.count = 1;
    }
    else if (g.role == Lead)
    {
        const auto& line = at.written();
        const auto first = static_cast<std::size_t>(std::countr_zero(unsigned{line.hits} | 1u << 15));
        const bool strong = slot % 4 == 0 || written >= 3;
        if (rank < still)
            tone = line.tone[first];
        else if (! strong && rank < moves)
            tone += rank % 4 < 2 ? rank % 4 - 2 : rank % 4 - 1; // −2, −1, 1, 2
        else if (! stroke.written)
            tone += rank % 2 ? 1 : -1; // a step beside the last note
        notes.keys[0] = static_cast<std::int8_t>(detail::leadNote(g, tone, strong, clock, low));
        notes.count = 1;
    }
    else if (g.role == Techno)
    {
        // MOVEMENT 0 is one note, a drum with the accents of the riff. It is as written at 50 and the same in every
        // bar, and above that more of it leaves home, elsewhere in each bar. The strokes added since stay at home.
        const int steady = stepRank(g, phase, clock, 911u + 13u * g.line);
        if (! stroke.written || steady < still)
            tone = lines::Home;
        else if (tone == lines::Home && rank < moves)
        {
            constexpr std::array<int, 5> kLeaves{lines::HomeUp, 5, 3, 7, lines::FarUp};
            tone = kLeaves[static_cast<std::size_t>(rank) % kLeaves.size()];
        }
        notes.keys[0] = static_cast<std::int8_t>(detail::riffNote(g, tone, clock, low));
        notes.count = 1;
    }
    else
    {
        const bool early = tone == lines::ChordNext || (g.fillBar && slot >= lines::kSteps - 2);
        const auto chord = early ? barChord(g.kit.tune, barOf(clock) + 1) : chordAt(g, clock);
        const bool top = at.step == std::countr_zero(unsigned{at.line.at(at.bar, 0).hits} | 1u << 15);
        detail::voiceChord(notes, g, chord, low, ! top && rank < moves * 10 / 7 ? 1 + rank % 2 : 0);
    }

    constexpr int kLegato = 50;
    constexpr float kShort = 0.2f, kPluck = 0.5f;
    const int most = std::max(1, std::min(gap, 2 * lines::kSteps));
    written = std::clamp(written, 1, most);
    const auto amount = static_cast<float>(g.noteLength);
    float length = g.role == Techno && written == 1 ? kPluck : static_cast<float>(written);
    if (g.noteLength <= kLegato)
        length *= kShort + (1.0f - kShort) * amount / static_cast<float>(kLegato);
    else
        length += (static_cast<float>(most) - length) * (amount - static_cast<float>(kLegato)) / 50.0f;
    notes.length = std::max(detail::kShortest, std::min(length, static_cast<float>(most) - detail::kApart));

    const int shift = 12 * g.octave - sampleShift(g);
    const int lowest = detail::sampled(g) ? kSampleKey - kSampleReach : 0;
    const int highest = detail::sampled(g) ? kSampleKey + kSampleReach : 119; // what NOTE can hold
    for (int i = 0; i < notes.count; ++i)
    {
        auto& key = notes.keys[static_cast<std::size_t>(i)];
        key = static_cast<std::int8_t>(detail::foldInto(key + shift, lowest, highest));
    }
    detail::sortFirst(notes.keys, static_cast<std::size_t>(notes.count));
    const auto end = std::unique(notes.keys.begin(), notes.keys.begin() + notes.count);
    notes.count = static_cast<int>(end - notes.keys.begin());
    return notes;
}

// A step as the grid of its track brings it: when, its place in the loop, what the player put there, and how far SWING
// and an OFF SET of its own take it off its point, in steps of the track.
struct GridStep
{
    GenClock clock{};
    int phase = 0;
    bool stored = false, noted = false; // any trigger, and one that plays a note
    double late = 0.0;
};

// An OFF SET, in 1/48 of a sixteenth, as a part of the track's step.
inline double stepsOf(int offset, int stride) noexcept
{
    return static_cast<double>(offset * GenClock::kTicks) / (model::musictime::kOffsetsPerStep * std::max(1, stride));
}

// How long a note of `length` steps sounds when the next one starts `space` after it. It gives up its end for that one.
constexpr float heldFor(float length, double space) noexcept
{
    const auto whole = static_cast<double>(length);
    auto least = std::min(static_cast<double>(detail::kShortest), whole);
    if (space > 0.0)
        least = std::min(least, space / 2);
    return static_cast<float>(std::clamp(space - static_cast<double>(detail::kApart), least, whole));
}

// ... and as it sounds there. at(i) is the step the track plays `i` points on, 0 = this one, which GENERATE decided as
// `d`. The note ends where the track's next one starts: the line's own strokes, ghosts, ACTIVITY and fills among them,
// and the notes the player wrote in ADD and MY PARTS. It counts what GROOVE and DRIFT move as WRITE STEPS keeps it, so
// the written line ends in the same places. `forward`: the loop runs in the order of its steps.
template <class At>
GenNotes sungAt(const GenSpec& g, const GenDecision& d, int span, std::uint64_t seed, std::uint64_t starts,
                bool forward, const At& at) noexcept
{
    const auto strikes = [&](int i)
    {
        const GridStep next = at(i);
        return (next.noted && (g.route == 2 || keepsStep(g, next.phase, next.clock))) ||
               landAt<true>(g, g.part, next.phase, span, next.clock, seed, starts).hit;
    };
    int gap = 0;
    if (! forward)
        for (gap = 1; gap < 2 * lines::kSteps && ! strikes(gap);)
            ++gap;
    const GridStep here = at(0);
    const int stride = std::max(1, here.clock.stride);
    const auto drift = [&](const GenDecision& of) { return stepsOf(offsetFrom(of.drift, stride), stride); };
    auto notes = notesAt(g, here.phase, span, here.clock, gap);
    const double late = here.late + drift(d);
    // As far as the note reaches, and a step more: the next one can lean that far forward.
    const double reach = static_cast<double>(notes.length) + std::max(0.0, late) + 1.0;
    int next = 1;
    while (static_cast<double>(next) <= reach && ! strikes(next))
        ++next;
    if (static_cast<double>(next) > reach)
        return notes;
    const GridStep then = at(next);
    const auto after = decide(g, then.stored, then.phase, span, then.clock, seed, starts);
    const auto apart = static_cast<double>(static_cast<int>(then.clock.tick - here.clock.tick)) / stride;
    notes.length = heldFor(notes.length, apart + then.late + drift(after) - late);
    return notes;
}

// ... on a step of its own. A SLICE there has one pitch at a time.
template <class At>
GenNotes sungOn(const GenSpec& g, const GenDecision& d, bool slice, int span, std::uint64_t seed, std::uint64_t starts,
                bool forward, const At& at) noexcept
{
    if (! slice || g.sounds != Sounds::Sample)
        return sungAt(g, d, span, seed, starts, forward, at);
    auto one = g;
    one.sounds = Sounds::OneSample;
    return sungAt(one, d, span, seed, starts, forward, at);
}

// Whether a step GENERATE plays takes its notes from the line: all of them in PLAY, whatever they hold, and in ADD
// those the player wrote no note on (`noted`; a PARAM step has none). A step MY PARTS keeps has its own.
constexpr bool playsLine(const GenSpec& g, const GenDecision& d, bool noted) noexcept
{
    return g.tonal() && g.enabled && d.play && ! d.kept &&
           (d.bare || g.route == 0 || (g.route == 2 && d.hit && ! noted));
}
} // namespace engine::seq
