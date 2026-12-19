// Clocked Euclidean rhythm for one track (SEQUENCE's GENERATE mode). The pattern is a Euclidean cell — hits spread
// across a span, then turned — and one of four related parts of that cell. A second clock, divided from the same
// transport, samples a chaos value (stepped, slewed, or kicked). Its destinations are patched one by one: the hit
// count, the rotation, and SLIDE, which moves each hit from its own step, on the grid or off it. INPUT picks the
// stepped or the unstepped (woggled) value to feed them; velocity always follows it. Saved with the track. Defaults
// leave GENERATE off, so a project plays its steps as before, and patch HITS and ROTATE from the woggled value. DRIFT
// times every step that plays by that value, on its own depth.
#pragma once

#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace model
{
enum class GenPart : std::uint8_t
{
    Body,  // the cell itself
    Echo,  // the same cell, half a cycle later
    Ghost, // the rests of the body
    Half   // half the hits, same downbeat
};
enum class GenRoute : std::uint8_t
{
    Play, // the cell is the rhythm; a programmed step dresses the hit that lands on it
    Gate, // a programmed step plays only when the cell also hits it
    Add   // programmed steps always play; the cell fills the empty ones
};
// What feeds WOGGLE's destinations: the slewed and disturbed value (the scope's WOGGLED trace, unstepped) or the raw
// sample held for each RATE (STEPPED).
enum class GenInput : std::uint8_t
{
    Woggled,
    Stepped
};
// What clocks the woggle (CLOCK): RATE's note values, locked to the tempo (SYNC), or FREE RATE in Hz, free of it.
enum class GenClockMode : std::uint8_t
{
    Sync,
    Free
};
// FREE RATE's speeds in Hz (seq.gen.freeRate indexes it). Saved as the index: append, never reorder.
inline constexpr std::array<float, 24> kGenFreeHz {0.05f, 0.07f, 0.1f, 0.13f, 0.17f, 0.25f, 0.33f, 0.5f,
                                                   0.67f, 0.8f,  1.0f, 1.25f, 1.5f,  2.0f,  2.5f,  3.0f,
                                                   4.0f,  5.0f,  6.0f, 8.0f,  10.0f, 12.0f, 16.0f, 20.0f};
inline constexpr int kGenFreeRateDefault = 10; // 1 Hz
// How SLIDE moves a hit: by whole steps (GRID, gridded) or by 1/48 step off the grid (FREE, ungridded).
enum class GenSlide : std::uint8_t
{
    Grid,
    Free
};

// What the cell is made of (CELL). EUCLID spreads HITS over LENGTH. The rhythms are traditional timelines, kept as
// they are usually written (16 steps, or 12 for the 12/8 bells); HITS and LENGTH do not change them, ROTATE turns
// them, and the chaos turns them further (a moving offset, like CV on a Zularic CHILD). RANDOM gives each step a
// chance of HITS / LENGTH, drawn again on every pass. Indices are saved: append, never reorder.
struct GenRhythm
{
    std::string_view name;
    std::uint8_t steps = 16;
    std::uint32_t hits = 0; // bit i = a hit on step i
    bool newWorld = false;  // the bank it is listed in: OLD WORLD (timelines) or NEW WORLD (pop and dance figures)
};
namespace gencell
{
constexpr std::uint32_t at(std::initializer_list<int> steps) noexcept
{
    std::uint32_t m = 0;
    for (const int s : steps)
        m |= std::uint32_t {1} << s;
    return m;
}
} // namespace gencell
inline constexpr int kGenCellEuclid = 0;
// Toussaint, "The Geometry of Musical Rhythm" (2nd ed., ch. 3 and 4), for the six 16-pulse timelines and the 12/8
// bells; tresillo and cinquillo as 3+3+2 and 2+1+2+1+2 in each half bar.
inline constexpr std::array<GenRhythm, 14> kGenRhythms {{
    {"SON", 16, gencell::at({0, 3, 6, 10, 12}), false},
    {"RUMBA", 16, gencell::at({0, 3, 7, 10, 12}), false},
    {"BOSSA", 16, gencell::at({0, 3, 6, 10, 13}), false},
    {"GAHU", 16, gencell::at({0, 3, 6, 10, 14}), false},
    {"SHIKO", 16, gencell::at({0, 4, 6, 10, 12}), false},
    {"SOUKOUS", 16, gencell::at({0, 3, 6, 10, 11}), false},
    {"BEMBE", 12, gencell::at({0, 2, 4, 5, 7, 9, 11}), false},
    {"FUME-FUME", 12, gencell::at({0, 2, 4, 7, 9}), false},
    {"TRESILLO", 16, gencell::at({0, 3, 6, 8, 11, 14}), true},
    {"CINQUILLO", 16, gencell::at({0, 2, 3, 5, 6, 8, 10, 11, 13, 14}), true},
    {"FOUR FLOOR", 16, gencell::at({0, 4, 8, 12}), true},
    {"BACKBEAT", 16, gencell::at({4, 12}), true},
    {"OFFBEAT", 16, gencell::at({2, 6, 10, 14}), true},
    {"3-3-3-3-4", 16, gencell::at({0, 3, 6, 9, 12}), true},
}};
inline constexpr int kGenCellRandom = static_cast<int>(kGenRhythms.size()) + 1;
inline constexpr int kGenCells = kGenCellRandom + 1; // EUCLID, the rhythms, RANDOM
// The rhythm at CELL `cell`, or nullptr for EUCLID and RANDOM.
constexpr const GenRhythm* genRhythm(int cell) noexcept
{
    return cell >= 1 && cell <= static_cast<int>(kGenRhythms.size()) ? &kGenRhythms[static_cast<std::size_t>(cell - 1)]
                                                                     : nullptr;
}

// Saved KIT choices. Auto is resolved from the assigned sample on the message thread.
namespace kit
{
enum Role : std::uint8_t { Off, Auto, Kick, Snare, Clap, Closed, Open, Shaker, Perc, Tom, Count };
inline constexpr std::array<std::string_view, Count> names{
    "OFF", "AUTO", "KICK", "SNARE", "CLAP", "CLOSED HAT", "OPEN HAT", "SHAKER", "PERC", "TOM"};
constexpr Role checked(int value) noexcept { return value > Off && value < Count ? static_cast<Role>(value) : Off; }
} // namespace kit

struct GenerativeSettings
{
    bool enabled = false;
    int hits = 4;   // pulses in the cell, 0–32
    int length = 16; // steps in the cell, 1–32; 0 = the track's loop (or the pattern)
    int rotate = 0; // 0–31, steps the cell is turned
    GenPart part = GenPart::Body;
    int woggle = 0;  // 0–100, how far the chaos moves hits and rotation
    int rate = 3;     // 0–5: 1/16, 1/8, 1/4, 1 bar, 2 bars, 4 bars
    int smooth = 35;  // 0–100, slew between chaos samples (0 = a hard step)
    int disturb = 30; // 0–100, mix toward a second random kick
    int burst = 0;    // legacy clock bursts, preserved until FUNKY ROLL is edited
    GenRoute route = GenRoute::Play;
    int seed = 0; // 0 = one chaos stream shared by every track, new each PLAY; 1–16 = a private stream that repeats
    int cell = kGenCellEuclid; // 0 EUCLID, 1… a rhythm of kGenRhythms, kGenCellRandom = RANDOM
    // WOGGLE's patch: each destination on its own. Older projects read HITS and ROTATE from the woggled value.
    bool toHits = true;   // moves HITS
    bool toRotate = true; // turns the cell (ROTATE)
    bool toSlide = false; // slides each hit from its own step
    GenInput input = GenInput::Woggled;
    GenSlide slide = GenSlide::Grid;
    // DRIFT: how far the woggle's moving voltage times each step that plays, apart from WOGGLE. 0 (and every project
    // saved before it) plays on time; 100 reaches half a step early or late.
    int drift = 0; // 0–100
    // CLOCK: SYNC (every project saved before it) clocks the woggle at RATE; FREE at FREE RATE, in Hz.
    GenClockMode clock = GenClockMode::Sync;
    int freeRate = kGenFreeRateDefault; // index of kGenFreeHz
    // GROOVE keeps the cell intact. PATCH (false) recalls the saved HITS, ROTATE and SLIDE connections.
    bool groove = false;
    int roll = 0; // 0–100, seeded fills on generated notes
    int kitRole = kit::Off;
    // Performance controls. Keep the role and cell independent. Defaults preserve the original pattern.
    // LISTEN is 1-based (0 = kit), relation 0 AUTO, 1 WITH, 2 ANSWER, 3 AVOID.
    // PHRASE packs four 2-bit bar shapes. Pins and rests repeat every 16 track steps.
    bool kitCell = false;
    bool fixed = false;
    int activity = 50;
    int pocket = 0;
    int maxCount = 4;
    int response = 100;
    int listen = 0;
    int relation = 0;
    int phrase = 0;
    int balance = 50;
    int pins = 0;
    int rests = 0;
    int hitDepth = 100;
    int turnDepth = 100;
    int slideDepth = 100;
    int accentDepth = 100;
    Unknown unknown {};
    friend bool operator==(const GenerativeSettings&, const GenerativeSettings&) = default;
};
} // namespace model
