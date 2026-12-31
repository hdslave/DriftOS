// What BASS, LEAD, CHORDS and TECHNO play in each style, written like the beats of GenBeats.h: one character for each
// sixteenth of a bar. A line is a four-bar phrase, `a`, `b`, `a`, `c`, as the drums have it. Without a `b` the first bar
// comes back. Tables only, read by GenNotes.h.
//
//   all      . rest, - the note rings on (at the start of a bar, the last note of the bar before)
//   BASS     notes of the chord: 1 root, 2-7 the notes above it, 8 its octave, b the fifth below, s the seventh below,
//            r the root of the next bar's chord, n a step under that root. g a ghost of the last note, o a busier one.
//   LEAD     notes of the scale: 1-7, a-e the octave and the four notes above it, x y z the fifth, sixth and seventh
//            below the 1. q a ghost of the last note.
//   CHORDS   x the chord, X with an accent, > the next bar's chord early, g a ghost
//   TECHNO   1 its home note, 3 5 7 8 the notes of the scale above it, x two octaves up. The ones that leave home have
//            the accent. g a ghost of the last stroke, o a busier one. Most strokes stay at home: it is a riff for the
//            ear to hear as percussion. It moves out of the way of the other parts (Generative.h makeRoom), so a line
//            may land anywhere.
#pragma once

#include "engine/seq/GenStyles.h"
#include "model/Generative.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace engine::seq::lines
{
inline constexpr int kSteps = base::kStepsPerBar;

// How a stroke finds its note.
enum Tone : std::int8_t
{
    LowFifth = -3, // BASS
    LowSeventh = -2,
    NextRoot = -1,
    Approach = 0, // 1–8 are the notes themselves
    ChordNow = 1, // CHORDS
    ChordNext = 2,
    Home = 1, // TECHNO: 3, 5 and 7 are degrees of the scale
    HomeUp = 8,
    FarUp = 9,
    LeadLow = -2, // LEAD: the lowest degree, x. 1 is the key note and 8 its octave
    LeadHigh = 12
};

struct Bar
{
    std::uint16_t hits = 0, soft = 0, busy = 0, loud = 0;
    std::uint8_t open = 0;                  // how long the note of the bar before rings into this one
    std::array<std::int8_t, kSteps> tone{}; // of the stroke on each step, or of the last one before it
    std::array<std::uint8_t, kSteps> length{};
    bool written = false;
};
struct Line
{
    Bar a{}, b{}, c{};

    constexpr const Bar& bar(int n) const noexcept
    {
        return n == 3 && c.written ? c : n == 1 && b.written ? b : a;
    }
};
struct Text
{
    std::string_view a, b{}, c{};
};

struct Stroke
{
    bool plays = false, ghost = false, busy = false, loud = false;
    int tone = 0;
};
consteval Stroke strokeOf(model::kit::Role role, char c, int last)
{
    using namespace model::kit;
    const auto ghost = [&](bool busy) { return Stroke{true, ! busy, busy, false, last}; };
    const auto note = [](int tone, bool loud = false) { return Stroke{true, false, false, loud, tone}; };
    if (role == Chords)
        switch (c)
        {
        case 'x': return note(ChordNow);
        case 'X': return note(ChordNow, true);
        case '>': return note(ChordNext);
        case 'g': return ghost(false);
        default: throw "CHORDS: x X > g - ."; // rt-ok: a compile error, consteval
        }
    if (role == Techno)
        switch (c)
        {
        case '1': return note(Home);
        case '3':
        case '5':
        case '7': return note(c - '0', true);
        case '8': return note(HomeUp, true);
        case 'x': return note(FarUp, true);
        case 'g': return ghost(false);
        case 'o': return ghost(true);
        default: throw "TECHNO: 1 3 5 7 8 x g o - ."; // rt-ok: as above
        }
    if (role == Lead)
    {
        if (c >= '1' && c <= '7')
            return note(c - '0');
        if (c >= 'a' && c <= 'e')
            return note(c - 'a' + 8);
        if (c >= 'x' && c <= 'z')
            return note(c - 'x' + LeadLow);
        if (c == 'q')
            return ghost(false);
        throw "LEAD: 1-7 a-e x-z q - ."; // rt-ok: as above
    }
    if (c >= '1' && c <= '8')
        return note(c - '0');
    switch (c)
    {
    case 'b': return note(LowFifth);
    case 's': return note(LowSeventh);
    case 'r': return note(NextRoot);
    case 'n': return note(Approach);
    case 'g': return ghost(false);
    case 'o': return ghost(true);
    default: throw "BASS: 1-8 b s r n g o - ."; // rt-ok: as above
    }
}
consteval Bar parse(model::kit::Role role, std::string_view text)
{
    Bar bar;
    if (text.empty())
        return bar;
    bar.written = true;
    int step = 0, last = 1, from = -1;
    for (const char c : text)
    {
        if (c == ' ')
            continue;
        if (step == kSteps)
            throw "a bar has sixteen steps"; // rt-ok: as above
        const auto at = static_cast<std::size_t>(step);
        const auto bit = static_cast<std::uint16_t>(1u << step);
        if (c == '-')
        {
            if (from >= 0)
                ++bar.length[static_cast<std::size_t>(from)];
            else if (bar.open == step)
                ++bar.open;
            else
                throw "nothing rings here"; // rt-ok: as above
        }
        else if (c == '.')
            from = -2;
        else
        {
            const auto stroke = strokeOf(role, c, last);
            (stroke.busy ? bar.busy : stroke.ghost ? bar.soft : bar.hits) |= bit;
            bar.loud |= stroke.loud ? bit : std::uint16_t{0};
            last = stroke.tone;
            from = step;
            bar.length[at] = 1;
        }
        bar.tone[at] = static_cast<std::int8_t>(last);
        ++step;
    }
    if (step != kSteps)
        throw "a bar has sixteen steps"; // rt-ok: as above
    if (role != model::kit::Chords) // a note that rings is the one the ear follows
        for (std::size_t i = 0; i < bar.length.size(); ++i)
            if (bar.length[i] >= 3)
                bar.loud |= static_cast<std::uint16_t>(1u << i);
    return bar;
}
consteval Line parse(model::kit::Role role, const Text& text)
{
    return {parse(role, text.a), parse(role, text.b), parse(role, text.c)};
}
template <std::size_t N>
consteval std::array<std::array<Line, N>, style::Count> parse(
    model::kit::Role role, const std::array<std::array<Text, N>, style::Count>& text)
{
    std::array<std::array<Line, N>, style::Count> lines{};
    for (std::size_t s = 0; s < lines.size(); ++s)
        for (std::size_t i = 0; i < N; ++i)
            lines[s][i] = parse(role, text[s][i]);
    return lines;
}

// clang-format off
inline constexpr auto kBass = parse<4>(model::kit::Bass, {{
    {{ // ORIGINAL
        {"1--. ..1- 1-1. ....", "",                    "1--. ..1- 1-3- 5-n-"},
        {"1-1- 1-1- 1-1- 1-1-", "",                    "1-1- 1-1- 1-1- 5-n-"},
        {"1--- ..5- 8--- 7-5-", "",                    "1--- ..5- 6--- 5-n-"},
        {"1--1 --1- 1--1 --s-", "",                    "1--1 --3- 5--5 --n-"},
    }},
    {{ // HATS: tight, with the kick
        {"1-.g ..1- 1.1. ..s.", "",                    "1-.g ..1- 1.3. 5.n."},
        {"1--. ..8. 1.1. ..b.", "1--. ..8. 1.1. .7.5", "1--. ..8. 1.1. ..s."},
        {"1-1. ..5. 7.8. .5..", "",                    "1-1. ..5. 7.5. 3.n."},
        {"1--- --3- 4-.. ..s-", "",                    "1--- --3- 4-5- 7-n-"},
    }},
    {{ // DRIVE: between the kicks
        {"..1- ..1- ..1- ..1-", "",                    "..1- ..1- ..1- .1n."},
        {".g11 .g11 .g11 .g8.", ".g11 .g11 .g11 .g5.", ".g11 .g11 .g33 .g5n"},
        {"..11 ..1. .11. 8.7.", "",                    "..11 ..1. .11. 5.n."},
        {"..1. .8.. ..1. .8.5", "..1. .8.. ..1. .7.5", "..1. .8.. ..5. .7.n"},
    }},
    {{ // SHUFFLE: long notes that skip
        {"1--. ..1- --.. .15.", "",                    "1--. ..1- --.. .5n."},
        {"1-.. 8.1- ..5. ..7.", "",                    "1-.. 8.1- ..5. 3.n."},
        {"1--. 3--. 5--. 6--5", "1--. s--. b--. s--n", "1--. 3--. 5--. n--."},
        {"1--1 ..5- .7.8 ..s.", "",                    "1--1 ..5- .7.5 ..n."},
    }},
    {{ // LAZY: behind the beat, with room
        {"1--1 ---. ..1- ..s-", "",                    "1--1 ---. ..3- 5-n-"},
        {"1-.. ..s1 ---. ..5-", "1-.. ..s1 ---. ....", "1-.. ..s1 ---. 5-n-"},
        {"1--- --5- 7--- 5-3-", "",                    "1--- --5- 3--- 2-n-"},
        {"1-.g 8-.. ..7. 5-.s", "",                    "1-.g 8-.. ..5. 3-.n"},
    }},
    {{ // HALF TIME: long and low
        {"1--- --1- ---1 ----", "",                    "1--- --1- ---1 --8-"},
        {"1--- ---- ..1- --b-", "1--- ---- ..1- --s-", "1--- ---- ..1- 8-n-"},
        {"1--1 --1- ...1 -8--", "",                    "1--1 --1- ...5 -3--"},
        {"1--- --3- ---1 --s-", "",                    "1--- --3- ---5 --n-"},
    }},
    {{ // CLAVE: a tumbao that lands early on the next chord
        {"1--- --5- ---- r---", "---- --5- ---- r---", "---- --5- ---- r---"},
        {"1--. ..5- ..8. r---", "---. ..5- ..8. r---", "---. ..5- ..8. 5-r-"},
        {"1--- ---. 5--- b--.", "",                    "1--- ---. 5--- n--."},
        {"1--1 ..5- ..8. 5-s-", "",                    "1--1 ..5- ..8. 5-n-"},
    }},
    {{ // NEW JACK
        {"1-.. ..1- 1.81 ..s.", "",                    "1-.. ..1- 1.81 .3n."},
        {"1.1. ..8. ..1. s.1.", "1.1. ..8. ..1. 5.7.", "1.1. ..8. ..1. 5.n."},
        {"1--. .3.. 4--. .5.7", "",                    "1--. .3.. 4--. .5.n"},
        {"1... 8..1 ..1. .7.5", "",                    "1... 8..1 ..3. 5..n"},
    }},
    {{ // TRAIN: root and fifth, and it walks to the next chord
        {"1--. .... b--. ....", "",                    "1-.. s-.. b-.. n-.."},
        {"1-.. 3-.. 5-.. 6-..", "8-.. 6-.. 5-.. 3-..", "8-.. 6-.. 5-.. n-.."},
        {"1--. 8--. b--. 5--.", "",                    "1--. 5--. b--. n--."},
        {"1--. ..1. b--. ..b.", "",                    "1--. ..1. 5-6- 5-n-"},
    }},
    {{ // BOOGALOO
        {"1--1 ..5- ..8. 5-..", "",                    "1--1 ..5- ..3. 4-n-"},
        {"1--8 --5- 1--8 --5-", "",                    "1--8 --5- 6--5 --n-"},
        {"1.1. .5.. 7.8. .5.3", "",                    "1.1. .5.. 7.5. .3.n"},
        {"1--- 3-5- 6-5- 3-s-", "",                    "1--- 3-5- 7-5- 3-n-"},
    }},
    {{ // FUNK: on the one, then around it
        {"1.1g ..8. .g1. .s1.", "",                    "1.1g ..8. .g1. 3.4n"},
        {"1--. .... ..s1 ..8.", "1--. .... ..s1 ....", "1--. ..o. 5.7. 8.7n"},
        {"1..g 1.7. 8..g 5.7.", "",                    "1..g 1.7. 5..g 3.n."},
        {"1... 3.41 ..1. .8.7", "",                    "1... 3.41 ..1. 5.6n"},
    }},
    {{ // ELECTRO: a machine
        {"1.8. 1.8. 1.8. 1.8.", "",                    "1.8. 1.8. 1.8. 7.5."},
        {"1..1 ..1. 1..1 ..8.", "1..1 ..1. 1..1 ..5.", "1..1 ..1. 1..3 ..5."},
        {"1.11 .1.1 1.11 .8.7", "",                    "1.11 .1.1 1.11 .5.3"},
        {"1-.. ..1. ..1. 3.5.", "",                    "1-.. ..1. ..5. 3.s."},
    }},
}});

inline constexpr auto kLead = parse<3>(model::kit::Lead, {{
    {{ // ORIGINAL
        {"5--- --4- 3--- ----", "3--- --2- 1--- ....", "5--- --4- 3-2- 1---"},
        {"1-3- 5--- --4- 3---", "1-3- 4--- --3- 2---", "..5- 4-3- 2--- 1---"},
        {"..3- 3-4- 5--- ....", "..3- 3-4- 2--- ....", "..5- 5-4- 3-2- 1---"},
    }},
    {{ // HATS
        {"..5. 5.4. 3--- ....", "..5. 5.7. a--- ....", "..5. 4.3. 1--- ...."},
        {"a--- ..7. 5-.. 4.5.", "7--- ..5. 4-.. ....", "a-7- 5-4- 3-.. 1---"},
        {"...5 ..7. a... ..7.", "...5 ..4. 3--- ....", "...5 ..4. 3.1. z.1-"},
    }},
    {{ // DRIVE: few notes, over and over
        {"1..1 ..3. .1.. 5...", "1..1 ..3. .1.. 4...", "1..1 ..3. .5.. 7.5."},
        {"..5- ..5- ..4- ..3-", "..5- ..5- ..7- ..5-", "..5- ..4- ..3- ..1-"},
        {"a..7 ..5. .... ....", ".... .... ..5. .7..", "a..7 ..5. ..4. .3.."},
    }},
    {{ // SHUFFLE
        {"5-.. 4.5. ..7- --..", "5-.. 4.3. ..1- --..", "3.4. 5... 4.3. 1---"},
        {"..1. 3.5. 7--. ..5.", "..1. 3.5. 4--. ....", "7.5. 4.3. 1--. ...."},
        {"a--- 7.5. 4--- ....", "5--- 4.3. 1--- ....", "a.7. 5.4. 3.1. z-1-"},
    }},
    {{ // LAZY: starts late and takes its time
        {".... 5-.7 --5- ....", ".... 4-.5 --3- 1---", "..3- 4-5- --3- 1---"},
        {"a--- ---- 7-5- ----", "4--- ---- 5-.. ....", "7--- 5--- 4-3- 1---"},
        {"..3. 4.5- --.. .3.4", "..5- --4. 3-1- ....", "..3. 4.5- 7-5- 4---"},
    }},
    {{ // HALF TIME: bells
        {"1..3 ..5. ..4. 3...", "1..3 ..5. ..7. 5...", "a..7 ..5. ..4. 3.2."},
        {"5--- ---- 4--- 3---", "1--- ---- ---- ....", "5--- ---- 6--- 7---"},
        {"a.5. a.5. 7.5. 7.5.", "a.5. a.5. 6.5. 6.5.", "a.5. a.5. 7.5. 4.3."},
    }},
    {{ // CLAVE
        {"5..5 ..5. ..4. 3...", "..3. 4... 5..4 ..3.", "5..4 ..3. ..2. 1..."},
        {"a--7 --5- ---- ..4.", "5--4 --3- ---- ....", "3-4- 5-7- a--- ...."},
        {"1.3. 5..5 .5.4 .3..", "1.3. 4..4 .4.3 .2..", "5.4. 3..3 .2.1 .z1-"},
    }},
    {{ // NEW JACK
        {"5.5. .7.5 ..4. 3.1.", ".... .... 5.7. a---", "a.7. .5.4 ..3. 1---"},
        {"a--. ..7a --.. 5.7.", "5--. ..45 --.. ....", "a--. ..7. 5.4. 3.1."},
        {"..3. 4..5 --.. ....", "..5. 4..3 --.. ....", "..3. 4..5 ..7. a---"},
    }},
    {{ // TRAIN
        {"1-.. 3-.. 5--- 6-5-", "3--- ---- ..2- 1-..", "5-.. 3-.. 2--- 1---"},
        {"5.6. 5.3. 1--- ....", "2.3. 2.1. y--- ....", "5.6. a.6. 5.3. 1---"},
        {"..3. 5-.. a--- 6-5-", "..3. 5-.. 3--- ....", "a-6- 5-3- 2-3- 1---"},
    }},
    {{ // BOOGALOO
        {"5--5 --6- 5-3- ....", "3--3 --4- 3-1- ....", "5--6 --a- 6-5- 3-1-"},
        {"1.3. 5.a. ..a. 6.5.", "1.3. 5.6. ..5. 3...", "a.6. 5.3. ..2. 1---"},
        {"..5. 5..5 ..6. a...", "..5. 5..5 ..3. 1...", "..5. 6..a ..6. 5.3."},
    }},
    {{ // FUNK: short answers
        {"1.1. .3.4 ..3. 1.z.", ".... .... ..5. 7.a.", "1.1. .3.4 ..5. 4.31"},
        {"..a. .7a. .... ....", "..a. .75. 4.3. 1...", "a.7. .5.4 .3.1 ..z1"},
        {"5... .4.5 ..7. ..q.", "5... .4.3 ..1. ....", "5.7. .5.4 ..3. 1---"},
    }},
    {{ // ELECTRO
        {"1.1. a.1. 7.1. 5.1.", "1.1. a.1. 7.1. a.1.", "1.1. a.1. 7.5. 4.3."},
        {"5--- 3--- 4--- ..3.", "1--- ---- ..1. 3.4.", "5--- 7--- a--- ...."},
        {"a..5 ..7. ..5. ....", "a..5 ..4. ..3. ....", "a..5 ..7. a.7. 5.4."},
    }},
}});

inline constexpr auto kChords = parse<3>(model::kit::Chords, {{
    {{ // ORIGINAL
        {"X--- ---- ---- ----", "",                    ""},
        {"X--- --x- ---- ....", "",                    "X--- --x- ---- ..>-"},
        {"X-.. x-.. X-.. x-..", "",                    "X-.. x-.. X-.. x->-"},
    }},
    {{ // HATS: stabs off the beat
        {"..X- ...x ..x- ....", "",                    "..X- ...x ..x- ..>-"},
        {"X--- ..x. .x.. x...", "",                    "X--- ..x. .x.. x.>-"},
        {"...X ..x. .g.. ..x-", "",                    "...X ..x. .g.. ..>-"},
    }},
    {{ // DRIVE
        {"X--. .x-. ..x- .g..", "",                    "X--. .x-. ..x- .x>-"},
        {"...X -..x -..X -...", "",                    "...X -..x -..X -.>-"},
        {"X--- ---- ---- ----", "",                    "X--- ---- ---- --x-"},
    }},
    {{ // SHUFFLE: an organ
        {"..X. ..x. ..X. ..x.", "",                    "..X. ..x. ..X. .x>."},
        {"X-.. .x-. ..x- ...g", "",                    "X-.. .x-. ..x- ..>-"},
        {"...X --.. .x.. ....", "",                    "...X --.. .x.. x.>-"},
    }},
    {{ // LAZY: one chord to sink into, and a late answer
        {"X--- ---- ---- --g-", "",                    "X--- ---- --x- ..>-"},
        {"X--- --x- ---. ....", "",                    "X--- --x- ---. ..>-"},
        {"..X- ---- ..x- ----", "",                    "..X- ---- ..x- --x-"},
    }},
    {{ // HALF TIME
        {"X--- ---- ---- ----", "",                    ""},
        {"X-.. ..x- x--- ----", "",                    "X-.. ..x- x--- --x-"},
        {"X--x --x- ...x ----", "",                    "X--x --x- ...x --x-"},
    }},
    {{ // CLAVE: a montuno, stabs between it, and a cha cha
        {"X.x. xx.x .x.x .x.x", "",                    "X.x. xx.x .x.x .x.>"},
        {"..X- ..x- ..X- ..x-", "",                    "..X- ..x- ..X- ..>-"},
        {"X... x... X.x. x...", "",                    "X... x... X.x. x.>."},
    }},
    {{ // NEW JACK
        {"X-.. ..x. ...x ....", "",                    "X-.. ..x. ...x ..>-"},
        {"X..x ..X- .... .g..", "",                    "X..x ..X- .... x.>-"},
        {"..x. .X.. ..x. .X-.", "",                    "..x. .X.. ..x. .X>-"},
    }},
    {{ // TRAIN: boom, chick
        {"..X. ..X. ..X. ..X.", "",                    "..X. ..X. ..X. ..Xx"},
        {"X--- ..x. X--- ..x.", "",                    "X--- ..x. x-x- x-x-"},
        {"..X. ..xx ..X. ..xx", "",                    "..X. ..xx ..X. x.xx"},
    }},
    {{ // BOOGALOO
        {"X-.x -.x. ..X- .x..", "",                    "X-.x -.x. ..X- .x>-"},
        {"..x. X..x ..x. X..x", "",                    "..x. X..x ..x. X.>-"},
        {"X--x --x- ..x- x-..", "",                    "X--x --x- ..x- x->-"},
    }},
    {{ // FUNK: a scratched ninth
        {"...X g..g ..X. .g..", "",                    "...X g..g ..X. .xx."},
        {"X... .... ..x. xg..", "",                    "X... .... ..x. xg>."},
        {".x.. ..X. .g.. ..x-", "",                    ".x.. ..X. .g.x ..>-"},
    }},
    {{ // ELECTRO
        {"X-.. ..x- ..x- ....", "",                    "X-.. ..x- ..x- x-x-"},
        {"X--- ---- ---- ----", "",                    ""},
        {"..x. ..X. ..xx ..x.", "",                    "..x. ..X. ..xx .xx."},
    }},
}});

inline constexpr auto kTechno = parse<3>(model::kit::Techno, {{
    {{ // ORIGINAL
        {"..1. .1.. 1..1 ..8.", "",                    "..1. .1.. 1..1 .1.5"},
        {"..11 ...1 ..13 ...1", "",                    "..11 ...1 ..13 .1.8"},
        {"...1 --.. ..1. .7..", "",                    "...1 --.. ..1. .71."},
    }},
    {{ // HATS
        {".1.1 ..8. .1.1 ...1", "",                    ".1.1 ..8. .1.1 .35."},
        {"..11 .... ..11 .5..", "..11 .... ..11 .3..", "..11 .... ..11 .5.x"},
        {"..1- -..1 ...1 ..7.", "",                    "..1- -..1 ...1 .57."},
    }},
    {{ // DRIVE: it gallops between the kicks
        {"..11 ..11 ..11 ..81", "..11 ..11 ..11 ..31", "..11 ..11 ..11 .358"},
        {".111 .113 .111 .115", "",                    ".111 .113 .111 .85x"},
        {"...1 ..1. .8.. ...1", "",                    "...1 ..1. .8.. .7.1"},
    }},
    {{ // SHUFFLE: on the skip
        {"...1 ..11 ...1 ..81", "",                    "...1 ..11 ...1 ..58"},
        {"..1. ...5 ..1. ...1", "..1. ...3 ..1. ...1", "..1. ...5 ..1. ..7x"},
        {".g.1 .g.1 .g.8 .g.1", "",                    ".g.1 .g.1 .g.8 ..35"},
    }},
    {{ // LAZY: one that hangs, and little else
        {"...1 --.. ..1. ...3", "",                    "...1 --.. ..1. .51."},
        {"..1. ...g .1.. ..8.", "",                    "..1. ...g .1.. ...x"},
        {"..1- ...1 ...5 -...", "",                    "..1- ...1 ...5 -.1."},
    }},
    {{ // HALF TIME: in the long gaps
        {"..1. ..11 ...1 ..8.", "",                    "..1. ..11 ...1 .135"},
        {"...1 ---- ..1. .7..", "",                    "...1 ---- ..1. .7xx"},
        {".1.1 ..3. .1.. 1.5.", "",                    ".1.1 ..3. .1.. 1.7x"},
    }},
    {{ // CLAVE: its own accents on the timeline
        {"...1 ..1. ..8. 1...", "",                    "...1 ..1. ..8. 1.5."},
        {".1.. 1..1 ..1. .3..", ".1.. 1..1 ..1. .5..", ".1.. 1..1 ..1. .8.x"},
        {"..1. .7.1 ..1. ...1", "",                    "..1. .7.1 ..1. .5.3"},
    }},
    {{ // NEW JACK
        {"..11 .... ..18 .1..", "",                    "..11 .... ..18 .5.3"},
        {".1.. ..81 .1.. ...1", "",                    ".1.. ..81 .1.. .7.x"},
        {"...1 ..1. .g.5 ..11", "...1 ..1. .g.3 ..11", "...1 ..1. .g.5 .138"},
    }},
    {{ // TRAIN: the engine
        {"..11 ..11 ..11 ..15", "..11 ..11 ..11 ..13", "..11 ..11 ..11 .531"},
        {".1.. .1.1 .1.. .1.8", "",                    ".1.. .1.1 .1.. .8.x"},
        {"...1 .gg1 ...1 .gg5", "",                    "...1 .gg1 ...1 .375"},
    }},
    {{ // BOOGALOO
        {"..1. .1.. ..1. ...8", "",                    "..1. .1.. ..1. .5.3"},
        {"..1. ..11 .3.o ..1.", "",                    "..1. ..11 .3.o .3.8"},
        {".1.. ...1 .5.. ...1", ".1.. ...1 .3.. ...1", ".1.. ...1 .5.. .7.x"},
    }},
    {{ // FUNK
        {"..1. .1.g ...8 ..1.", "",                    "..1. .1.g ...8 .35."},
        {".1.. ...1 .13. ....", "",                    ".1.. ...1 .13. .1.8"},
        {".1.1 ...5 ..1. .o.1", ".1.1 ...3 ..1. .o.1", ".1.1 ...5 ..1. .7.1"},
    }},
    {{ // ELECTRO: a machine that counts
        {"..1. 8.1. ..1. 8.1.", "..1. 8.1. ..1. 7.1.", "..1. 8.1. ..1. 5.3."},
        {"..11 .8.. ..11 .3..", "",                    "..11 .8.. ..11 .3.x"},
        {".1.1 ..7. .1.1 ...5", "",                    ".1.1 ..7. .1.1 .7.8"},
    }},
}});
// clang-format on

// BASS moves onto the kick in these styles, and has a line of its own beside it in the others.
constexpr bool followsKick(int style) noexcept
{
    return style != style::Drive && style != style::Clave && style != style::Train;
}

// A line of the style: one of those above whole, or the first half of one, the second half of another and the turn of a
// third. They all come from the same style, so any of them fit together.
struct Pick
{
    const Line* first = nullptr;
    const Line* second = nullptr;
    const Line* turn = nullptr;

    // The bar a step belongs to: bar 3 turns the phrase around.
    constexpr const Bar& at(int bar, int step) const noexcept
    {
        const auto& line = step < kSteps / 2 ? *first : *second;
        return (bar & 3) == 3 && step >= kSteps / 2 ? turn->bar(3) : line.bar(bar & 3);
    }
};
template <std::size_t N> constexpr Pick pickFrom(const std::array<Line, N>& lines, int beat, int line) noexcept
{
    constexpr int n = static_cast<int>(N), all = n * n * n;
    // The first beats have the whole lines, a seed any of the joins. LINE walks through every join once.
    const int from = beat < style::kBeats ? beat : beat * 11 + 5;
    const int code = (from + line * (all / 2 + (n == 4 ? 5 : 1))) % all;
    const int first = code % n, second = (first + code / n) % n, turn = (second + code / (n * n)) % n;
    const auto of = [&](int i) { return &lines[static_cast<std::size_t>(i)]; };
    return {of(first), of(second), of(turn)};
}
constexpr Pick pick(model::kit::Role role, int style, int beat, int line) noexcept
{
    const auto s = static_cast<std::size_t>(style);
    return role == model::kit::Bass     ? pickFrom(kBass[s], beat, line)
           : role == model::kit::Lead   ? pickFrom(kLead[s], beat, line)
           : role == model::kit::Techno ? pickFrom(kTechno[s], beat, line)
                                        : pickFrom(kChords[s], beat, line);
}

constexpr std::uint16_t joined(const Pick& line, int bar, std::uint16_t Bar::*which) noexcept
{
    constexpr std::uint16_t kFirstHalf = 0xff;
    return static_cast<std::uint16_t>((line.at(bar, 0).*which & kFirstHalf) |
                                      (line.at(bar, kSteps / 2).*which & ~kFirstHalf));
}
} // namespace engine::seq::lines
