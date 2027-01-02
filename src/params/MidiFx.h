// MIDI FX (ported from tristantinus's SP-16 APP, its own code): the note effects a MIDI, AS-1 or PLUGIN track can
// put in its three MIDI FX slots, as data — type numbers, names, knobs with ranges, defaults and value texts. The
// engine (engine/notes/mfx) plays them, the screens show them, the files store a slot as its type number and twelve
// values (model::MidiFxSlot).
//
//   GATE       note length: SCALE 10–400 % of the note, or a FIXED note value
//   VELOCITY   RATE 0–200 %, OFFSET ±127, RANDOM ±0–127, CURVE ±100
//   SHIFT      later or earlier by up to one step: TICK (1/24 step) or MS
//   NOTE ECHO  REPEATS 1–16, TIME (synced, or ms with SYNC OFF), FEEDBACK, PITCH per repeat, GATE, SCALE
//   ARP        the held notes one at a time: MODE, RATE, OCTAVES, GATE, LATCH, ORDER
//   RATCHET    a note becomes 2–8 hits inside its length or one step: RAMP, PROBABILITY, GATE
//   SWING      a groove on a 1/32, 1/16 or 1/8 grid: SWING 50–75 %, LAID BACK, SHUFFLE, DRUNK
//   PITCH      TRANSPOSE ±24 (semitones, or MASTER KEY scale degrees with SCALE ON), RANDOM
//
//   HARMONIZE, QUANTIZE, STRUM, HUMANIZE and CHANCE use EMBER16's slot IDs 9–13.
//   UNISON, PLAY FX, MIDI DELAY and GRID GROOVE are DriftOS extensions (14–17).
//   GRID GROOVE stores its full 16-cell grid alongside the five focused values.
//
// Knob order is the value order: values 0–5 are knobs 1–6, 6–11 the SHIFT layer. Type numbers are stored: never
// renumber them.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace params::midifx
{
inline constexpr int kSlots = 3;   // MIDI FX1–FX3 per track, in series
inline constexpr int kValues = 12; // knobs 1–6, then the SHIFT layer's six
inline constexpr int kTypes = 17;

enum class Type : std::uint8_t
{
    None = 0,
    Gate = 1,
    Velocity = 2,
    Shift = 3,
    Echo = 4,
    Arp = 5,
    Ratchet = 6,
    Swing = 7,
    Pitch = 8,
    Harmonize = 9,
    Quantize = 10,
    Strum = 11,
    Humanize = 12,
    Chance = 13,
    Stack = 14,
    Play = 15,
    Delay = 16,
    Grid = 17
};

// The value indices of each effect.
namespace gate
{
enum : int { Length, Mode, Fixed, kCount };
}
namespace velocity
{
enum : int { Rate, Offset, Random, Curve, kCount };
}
namespace shift
{
enum : int { Mode, Ticks, Ms, kCount };
}
namespace echo
{
enum : int { Repeats, Time, Feedback, Pitch, Gate, Scale, Sync, Ms, kCount };
}
namespace arp
{
enum : int { Mode, Rate, Octaves, Gate, Latch, Order, kCount };
enum : int { Up, Down, UpDown, Random, Played, Alternate };
} // namespace arp
namespace ratchet
{
enum : int { Repeats, Span, Ramp, Prob, Gate, kCount };
}
namespace swing
{
enum : int { Amount, Grid, Groove, Drunk, kCount };
}
namespace pitch
{
enum : int { Transpose, Scale, Random, kCount };
}

inline constexpr std::array<double, 11> stretchRatios {
    0.25, 1.0 / 3, 0.5, 2.0 / 3, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0};
inline constexpr int normalStretch = 5;
static_assert(stretchRatios[normalStretch] == 1.0);
using Values = std::array<int, kValues>;

struct Value
{
    std::string_view name;
    int lo = 0, hi = 0, def = 0;
    std::span<const std::string_view> names {}; // value list (empty: numbers)
};

struct Def
{
    Type type = Type::None;
    std::string_view treeName; // a name that never changes (other formats store the type by name)
    std::string_view name;     // picker caption and page title ("NOTE ECHO")
    std::string_view rowName;  // TRACK MENU tile ("ECHO")
    int count = 0;             // values in use
    std::array<Value, kValues> values {};
};

// The note-value table of synced times (steps = 1/16): 1/32 … 1/2 with triplets and dotted values, ascending.
inline constexpr int kSyncCount = 13;
double syncSteps(int index) noexcept;
std::string_view syncName(int index) noexcept;
// GATE FIXED: 1/64 … 1 BAR in steps.
inline constexpr int kGateFixedCount = 10;
double gateFixedSteps(int index) noexcept;

std::span<const Def> all() noexcept;             // in type order (the picker's order)
const Def* def(Type) noexcept;                   // null for None and unknown numbers
const Def* def(int type) noexcept;               // a stored number
const Def* byTreeName(std::string_view) noexcept;
Values defaults(Type) noexcept;                  // unused values are 0
int clampValue(Type, int k, int v) noexcept;     // into the value's range (0 for an unused index)
// Is value k a knob the page shows now (NOTE ECHO TIME vs TIME MS by SYNC, GATE LENGTH vs FIXED by MODE, …)?
bool shown(Type, int k, const Values&) noexcept;
// The value as the screen writes it ("1/16", "+3", "150%", "UP"); returns the length (as snprintf).
int format(char* buf, int size, Type, int k, int v) noexcept;
// The TRACK MENU tile's text after the name ("UP", "x3", "+5").
int summary(char* buf, int size, Type, const Values&) noexcept;
} // namespace params::midifx
