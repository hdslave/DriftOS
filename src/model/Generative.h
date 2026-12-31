// Clocked Euclidean rhythm for one track (SEQUENCE's GENERATE mode). The pattern is a Euclidean cell — hits spread
// across a span, then turned — and one of four related parts of that cell. A second clock, divided from the same
// transport, samples a chaos value (stepped, slewed, or kicked). Its destinations are patched one by one: the hit
// count, the rotation, and VEL, the velocity accents. INPUT picks the stepped or the unstepped (woggled) value to
// feed them. Saved with the track. Defaults leave GENERATE off, so a project plays its steps as before, and patch
// HITS, ROTATE and VEL from the woggled value. DRIFT times every step that plays by that value, on its own depth.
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
inline constexpr int kGenFeelStart = 50;       // GROOVE on a track that gets its first KIT STYLE
inline constexpr int kGenRollStart = 25;       // and its FUNKY ROLL: about two short rolls in four bars
// The kit-wide feels GROOVE plays (engine/seq/GenStyles.h). Saved as the index: append, never reorder.
// ORIGINAL is the generator as it was before GROOVE, note for note.
inline constexpr std::array<std::string_view, 12> kGenStyles{"ORIGINAL", "HATS",      "DRIVE", "SHUFFLE",
                                                             "LAZY",     "HALF TIME", "CLAVE", "NEW JACK",
                                                             "TRAIN",    "BOOGALOO",  "FUNK",  "ELECTRO"};
inline constexpr int kGenStyleOriginal = 0, kGenStyleElectro = 11; // lint-ok: its place in the list
static_assert(kGenStyles[static_cast<std::size_t>(kGenStyleElectro)] == "ELECTRO");
// The beats of each style (engine/seq/GenBeats.h), then its kit seeds: whole beats without a name (GenSeeds.h). Saved
// as the index: append, never reorder.
inline constexpr int kGenBeats = 6, kGenKitSeeds = 32, kGenBeatPicks = kGenBeats + kGenKitSeeds;
inline constexpr std::array<std::string_view, kGenBeatPicks> kGenBeatNumbers{
    "1",   "2",   "3",   "4",   "5",   "6",   "S1",  "S2",  "S3",  "S4",  "S5",  "S6",  "S7",
    "S8",  "S9",  "S10", "S11", "S12", "S13", "S14", "S15", "S16", "S17", "S18", "S19", "S20",
    "S21", "S22", "S23", "S24", "S25", "S26", "S27", "S28", "S29", "S30", "S31", "S32"};
// AUTO MORPH: how many bars the kit takes from BEAT to MORPH TO and back.
inline constexpr std::array<std::string_view, 5> kGenTravels{"OFF", "4 BARS", "8 BARS", "16 BARS", "32 BARS"};

// What the cell is made of (CELL). EUCLID spreads HITS over LENGTH. The rhythms are traditional timelines, kept as
// they are usually written, 16 steps, 12 for the 12/8 bells, or the length of their own metre; HITS and LENGTH do not
// change them, ROTATE turns them, and the chaos turns them further (a moving offset, like CV on a Zularic CHILD).
// RANDOM gives each step a chance of HITS / LENGTH, drawn again on every pass. Indices are saved: append, never
// reorder. RANDOM keeps the index it had when there were fourteen rhythms, so the later ones follow it.

// The page of the library a rhythm is listed on. Not saved.
enum class GenRegion : std::uint8_t
{
    Basics,
    Africa,
    Caribbean,
    SouthAmerica,
    MiddleEast,
    Europe,
    SouthAsia,
    EastAsia
};
inline constexpr std::array<std::string_view, 8> kGenRegions{"BASICS",      "AFRICA", "CARIBBEAN",  "SOUTH AMERICA",
                                                             "MIDDLE EAST", "EUROPE", "SOUTH ASIA", "EAST ASIA"};
struct GenRhythm
{
    std::string_view name;
    std::uint8_t steps = 16;
    std::uint32_t hits = 0; // bit i = a hit on step i
    GenRegion region = GenRegion::Basics;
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
// bells; tresillo and cinquillo as 3+3+2 and 2+1+2+1+2 in each half bar. SOLI, TONADA, YORUBA and SORSONET are from
// his table of ten 12/8 bells (2003). The two 2-3 claves start on the two-stroke side.
// The later ones, by where they come from:
//   Africa, York Samai, Paydushko, Ruchenitsa, Aksak, Aksak Samai: Toussaint, "The Euclidean Algorithm Generates
//     Traditional Musical Rhythms" (2005). BENDIR is a Tuareg frame drum's.
//   The flamenco five: Diaz-Banez and others, "El Compas Flamenco: A Phylogenetic Analysis" (2004).
//   Brazil and Peru: the bell and surdo lines printed under "Clave (rhythm)" and "Lando" in Wikipedia.
//   Kalamatianos, Grancharsko, Kopanitsa, Bucimis: the first pulse of each group of their metres (7 = 3+2+2,
//     9 = 2+3+2+2, 11 = 2+2+3+2+2, 15 = 2+2+2+2+3+2+2).
//   Middle East: MaqamWorld's notation. Every stroke counts, except in the two DUM lines, which leave out the high
//     ones.
//   South Asia: the thekas of the talas. KEHERWA, DADRA, RUPAK, JHAPTAL and TEENTAL are the strokes that ring the bass
//     drum, DEEPCHANDI and DHAMAR all of them. CHAAL is the two sides of the dhol.
//   Korea: the changdan of the National Gugak Center. Java and Bali: LANCARAN's gongs, and the two halves of a kotekan.
// Left out because they are another one's loop: Ayyub, Karachi and Cumbia (GALLOP), Malfuf (TRESILLO), Samba-reggae
// (BOSSA), Saidi and Baladi with every stroke (MAQSUM).
inline constexpr int kGenFirstRhythms = 14; // before RANDOM
inline constexpr std::array<GenRhythm, 84> kGenRhythms{{
    {"SON", 16, gencell::at({0, 3, 6, 10, 12}), GenRegion::Caribbean},
    {"RUMBA", 16, gencell::at({0, 3, 7, 10, 12}), GenRegion::Caribbean},
    {"BOSSA", 16, gencell::at({0, 3, 6, 10, 13}), GenRegion::SouthAmerica},
    {"GAHU", 16, gencell::at({0, 3, 6, 10, 14}), GenRegion::Africa},
    {"SHIKO", 16, gencell::at({0, 4, 6, 10, 12}), GenRegion::Africa},
    {"SOUKOUS", 16, gencell::at({0, 3, 6, 10, 11}), GenRegion::Africa},
    {"BEMBE", 12, gencell::at({0, 2, 4, 5, 7, 9, 11}), GenRegion::Africa},
    {"FUME-FUME", 12, gencell::at({0, 2, 4, 7, 9}), GenRegion::Africa},
    {"TRESILLO", 16, gencell::at({0, 3, 6, 8, 11, 14}), GenRegion::Caribbean},
    {"CINQUILLO", 16, gencell::at({0, 2, 3, 5, 6, 8, 10, 11, 13, 14}), GenRegion::Caribbean},
    {"FOUR FLOOR", 16, gencell::at({0, 4, 8, 12}), GenRegion::Basics},
    {"BACKBEAT", 16, gencell::at({4, 12}), GenRegion::Basics},
    {"OFFBEAT", 16, gencell::at({2, 6, 10, 14}), GenRegion::Basics},
    {"3-3-3-3-4", 16, gencell::at({0, 3, 6, 9, 12}), GenRegion::Basics},
    {"SON 2-3", 16, gencell::at({2, 4, 8, 11, 14}), GenRegion::Caribbean},
    {"RUMBA 2-3", 16, gencell::at({2, 4, 8, 11, 15}), GenRegion::Caribbean},
    {"CASCARA", 16, gencell::at({0, 2, 3, 5, 7, 8, 10, 12, 13, 15}), GenRegion::Caribbean},
    {"PARTIDO", 16, gencell::at({0, 2, 5, 7, 9, 12, 14}), GenRegion::SouthAmerica},
    {"SAMBA", 16, gencell::at({1, 3, 5, 7, 8, 10, 12, 14}), GenRegion::SouthAmerica},
    {"MARACATU", 16, gencell::at({0, 2, 4, 6, 8, 9, 11, 12, 14}), GenRegion::SouthAmerica},
    {"RUMBA 6/8", 12, gencell::at({0, 2, 5, 7, 9}), GenRegion::Caribbean},
    {"SOLI", 12, gencell::at({0, 2, 4, 6, 8, 9, 11}), GenRegion::Africa},
    {"TONADA", 12, gencell::at({0, 2, 3, 5, 6, 8, 10}), GenRegion::Africa},
    {"YORUBA", 12, gencell::at({0, 2, 4, 5, 7, 9, 10}), GenRegion::Africa},
    {"SORSONET", 12, gencell::at({0, 1, 2, 4, 6, 8, 10}), GenRegion::Africa},
    {"HABANERA", 16, gencell::at({0, 3, 4, 6, 8, 11, 12, 14}), GenRegion::Caribbean},
    {"DEMBOW", 16, gencell::at({3, 6, 11, 14}), GenRegion::Caribbean},
    {"GALLOP", 16, gencell::at({0, 2, 3, 4, 6, 7, 8, 10, 11, 12, 14, 15}), GenRegion::Basics},
    {"12/8 SHUFFLE", 12, gencell::at({0, 2, 3, 5, 6, 8, 9, 11}), GenRegion::Basics},
    {"JAZZ RIDE", 12, gencell::at({0, 3, 5, 6, 9, 11}), GenRegion::Basics},
    {"MPRE", 12, gencell::at({0, 2, 3, 5, 7, 8, 10}), GenRegion::Africa},
    {"VENDA", 12, gencell::at({0, 3, 5, 8, 10}), GenRegion::Africa},
    {"GHANA CLAP", 16, gencell::at({0, 3, 5, 7, 10, 12, 14}), GenRegion::Africa},
    {"C AFRICA", 16, gencell::at({0, 2, 3, 5, 7, 9, 10, 12, 14}), GenRegion::Africa},
    {"AKA", 24, gencell::at({0, 3, 5, 7, 9, 11, 14, 16, 18, 20, 22}), GenRegion::Africa},
    {"AKA SANGHA", 24, gencell::at({0, 2, 3, 5, 7, 9, 11, 13, 14, 16, 18, 20, 22}), GenRegion::Africa},
    {"BENDIR", 8, gencell::at({0, 2, 3, 4, 5, 6, 7}), GenRegion::Africa},
    {"SAMBA BELL", 16, gencell::at({0, 1, 3, 5, 7, 8, 10, 12, 14}), GenRegion::SouthAmerica},
    {"MARACATU 3-2", 16, gencell::at({0, 1, 3, 4, 6, 8, 10, 12, 13, 15}), GenRegion::SouthAmerica},
    {"SURDO", 16, gencell::at({0, 4, 6, 8, 12, 13, 15}), GenRegion::SouthAmerica},
    {"IJEXA", 16, gencell::at({0, 1, 3, 5, 6, 8, 10, 12, 14}), GenRegion::SouthAmerica},
    {"LANDO", 12, gencell::at({0, 2, 4, 5, 7, 8, 10, 11}), GenRegion::SouthAmerica},
    {"LANDO BELL", 12, gencell::at({0, 1, 2, 4, 5, 6, 8, 9, 10}), GenRegion::SouthAmerica},
    {"MAQSUM", 8, gencell::at({0, 1, 3, 4, 6}), GenRegion::MiddleEast},
    {"MASMUDI", 8, gencell::at({0, 1, 3, 4, 6, 7}), GenRegion::MiddleEast},
    {"FALLAHI", 8, gencell::at({0, 1, 2, 3, 4, 6}), GenRegion::MiddleEast},
    {"SAIDI DUM", 8, gencell::at({0, 3, 4}), GenRegion::MiddleEast},
    {"BALADI DUM", 8, gencell::at({0, 1, 4}), GenRegion::MiddleEast},
    {"CIFTETELLI", 16, gencell::at({0, 2, 3, 5, 6, 8, 10, 12}), GenRegion::MiddleEast},
    {"SAMAI", 10, gencell::at({0, 3, 5, 6, 7}), GenRegion::MiddleEast},
    {"JURJINA", 10, gencell::at({0, 2, 3, 5, 7}), GenRegion::MiddleEast},
    {"DAWR HINDI", 7, gencell::at({0, 1, 2, 3, 5}), GenRegion::MiddleEast},
    {"NAWAKHT", 7, gencell::at({0, 2, 3, 5, 6}), GenRegion::MiddleEast},
    {"YORK SAMAI", 6, gencell::at({0, 2, 3, 4, 5}), GenRegion::MiddleEast},
    {"SOLEA", 12, gencell::at({2, 5, 7, 9, 11}), GenRegion::Europe},
    {"BULERIA", 12, gencell::at({2, 6, 7, 9, 11}), GenRegion::Europe},
    {"SEGUIRIYA", 12, gencell::at({0, 2, 4, 7, 10}), GenRegion::Europe},
    {"GUAJIRA", 12, gencell::at({0, 3, 6, 8, 10}), GenRegion::Europe},
    {"FANDANGO", 12, gencell::at({0, 3, 6, 9}), GenRegion::Europe},
    {"PAYDUSHKO", 5, gencell::at({0, 2}), GenRegion::Europe},
    {"RUCHENITSA", 7, gencell::at({0, 2, 4}), GenRegion::Europe},
    {"KALAMATIANOS", 7, gencell::at({0, 3, 5}), GenRegion::Europe},
    {"AKSAK", 9, gencell::at({0, 2, 4, 6}), GenRegion::Europe},
    {"AKSAK SAMAI", 9, gencell::at({0, 2, 4, 6, 8}), GenRegion::Europe},
    {"AKSAK 2", 9, gencell::at({0, 2, 4, 5, 6, 8}), GenRegion::Europe},
    {"GRANCHARSKO", 9, gencell::at({0, 2, 5, 7}), GenRegion::Europe},
    {"KOPANITSA", 11, gencell::at({0, 2, 4, 7, 9}), GenRegion::Europe},
    {"BUCIMIS", 15, gencell::at({0, 2, 4, 6, 8, 11, 13}), GenRegion::Europe},
    {"KEHERWA", 8, gencell::at({0, 1, 6}), GenRegion::SouthAsia},
    {"DADRA", 6, gencell::at({0, 1, 3}), GenRegion::SouthAsia},
    {"RUPAK", 7, gencell::at({3, 5}), GenRegion::SouthAsia},
    {"JHAPTAL", 10, gencell::at({0, 2, 3, 7, 8}), GenRegion::SouthAsia},
    {"TEENTAL", 16, gencell::at({0, 1, 2, 3, 4, 5, 6, 7, 8, 13, 14, 15}), GenRegion::SouthAsia},
    {"DEEPCHANDI", 14, gencell::at({0, 1, 3, 4, 5, 7, 8, 10, 11, 12}), GenRegion::SouthAsia},
    {"DHAMAR", 14, gencell::at({0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12}), GenRegion::SouthAsia},
    {"CHAAL", 16, gencell::at({0, 3, 4, 7, 8, 11, 12, 15}), GenRegion::SouthAsia},
    {"CHAAL BASS", 16, gencell::at({0, 11, 12}), GenRegion::SouthAsia},
    {"JAJINMORI", 12, gencell::at({0, 3, 6, 8, 9}), GenRegion::EastAsia},
    {"HWIMORI", 8, gencell::at({0, 2, 3, 4, 5, 6}), GenRegion::EastAsia},
    {"SEMACHI", 9, gencell::at({0, 3, 5, 6, 7}), GenRegion::EastAsia},
    {"GUTGEORI", 24, gencell::at({0, 4, 6, 8, 9, 10, 11, 12, 16, 18, 20, 21, 22, 23}), GenRegion::EastAsia},
    {"TELU POLOS", 16, gencell::at({0, 1, 3, 4, 6, 7, 9, 10, 12, 13, 15}), GenRegion::EastAsia},
    {"TELU SANGSIH", 16, gencell::at({1, 2, 4, 5, 7, 8, 10, 11, 13, 14}), GenRegion::EastAsia},
    {"LANCARAN", 16, gencell::at({3, 5, 7, 9, 11, 13, 15}), GenRegion::EastAsia},
}};
inline constexpr int kGenCellRandom = kGenFirstRhythms + 1;
inline constexpr int kGenCells = static_cast<int>(kGenRhythms.size()) + 2; // EUCLID, the rhythms, RANDOM
// The rhythm at CELL `cell`, or nullptr for EUCLID and RANDOM.
constexpr const GenRhythm* genRhythm(int cell) noexcept
{
    if (cell <= kGenCellEuclid || cell == kGenCellRandom || cell >= kGenCells)
        return nullptr;
    return &kGenRhythms[static_cast<std::size_t>(cell < kGenCellRandom ? cell - 1 : cell - 2)];
}

// The library as the screen pages through it: a region at a time, each in saved order. EUCLID and RANDOM open BASICS.
struct GenLibrary
{
    std::array<std::uint8_t, kGenCells> cells{};
    std::array<std::uint8_t, kGenRegions.size() + 1>
        starts{};                                 // region r holds cells[starts[r]] to cells[starts[r + 1] - 1]
    std::array<std::uint8_t, kGenCells> places{}; // where each cell is in `cells`
};
inline constexpr GenLibrary kGenLibrary = []
{
    GenLibrary out;
    std::size_t n = 0;
    const auto add = [&](int cell)
    {
        out.places[static_cast<std::size_t>(cell)] = static_cast<std::uint8_t>(n);
        out.cells[n++] = static_cast<std::uint8_t>(cell);
    };
    for (std::size_t region = 0; region < kGenRegions.size(); ++region)
    {
        out.starts[region] = static_cast<std::uint8_t>(n);
        if (region == 0)
        {
            add(kGenCellEuclid);
            add(kGenCellRandom);
        }
        for (std::size_t i = 0; i < kGenRhythms.size(); ++i)
            if (static_cast<std::size_t>(kGenRhythms[i].region) == region)
                add(static_cast<int>(i) + (i < static_cast<std::size_t>(kGenFirstRhythms) ? 1 : 2));
    }
    out.starts[kGenRegions.size()] = static_cast<std::uint8_t>(n);
    return out;
}();
static_assert(
    []
    {
        constexpr int kTiles = 16; // lint-ok: the rhythm keys of the library's page on GENERATE
        for (std::size_t region = 0; region < kGenRegions.size(); ++region)
            if (kGenLibrary.starts[region + 1] - kGenLibrary.starts[region] > kTiles)
                return false;
        return true;
    }(),
    "a region of the library no longer fits its page");

// DRUM MACHINE plays a drum for each KIT role. A note above the keys is AUTO: the track's own map decides (KitNotes.h).
inline constexpr int kGenDrums = 8, kGenDrumAuto = 120; // lint-ok: one above a step's highest NOTE

// Saved KIT choices. Auto is resolved from the assigned sample on the message thread. The parts from Bass on play notes
// (NOTES, engine/seq/GenNotes.h). They are chosen by hand, never by AUTO. Append, never reorder.
namespace kit
{
enum Role : std::uint8_t
{
    Off,
    Auto,
    Kick,
    Snare,
    Clap,
    Closed,
    Open,
    Shaker,
    Perc,
    Tom,
    Bass,
    Lead,
    Chords,
    Techno,
    Count
};
inline constexpr std::array<std::string_view, Count> names{
    "OFF",    "AUTO", "KICK", "SNARE", "CLAP", "CLOSED HAT", "OPEN HAT",
    "SHAKER", "PERC", "TOM",  "BASS",  "LEAD", "CHORDS",     "TECHNO"};
constexpr Role checked(int value) noexcept { return value > Off && value < Count ? static_cast<Role>(value) : Off; }
inline constexpr int kMelodies = Count - Bass;
constexpr bool melodic(int role) noexcept { return role >= Bass && role < Count; }
// The role as the drums of the kit see it: a part that plays notes is none of them.
constexpr Role drum(Role role) noexcept { return melodic(role) ? Off : role; }
static_assert(Bass - Kick == kGenDrums);
} // namespace kit

// NOTES: what the parts that play notes share. KEY is a note name, SCALE one of model::scales or the style's own, and
// each bar of a four-bar phrase has a chord on a degree of it, or the style's own. Saved as the index: append, never
// reorder.
inline constexpr int kGenChords = 4, kGenDegrees = 7, kGenScaleFirst = 1; // SCALE: the first of model::scales
inline constexpr std::array<std::string_view, 12> kGenKeys{"C",  "C#", "D",  "D#", "E",  "F",
                                                           "F#", "G",  "G#", "A",  "A#", "B"};
inline constexpr std::array<std::string_view, kGenDegrees + 1> kGenChordNames{"STYLE", "I", "II", "III",
                                                                             "IV",    "V", "VI", "VII"};
// How far a chord is stacked.
inline constexpr std::array<std::string_view, 5> kGenTones{"STYLE", "FIFTH", "TRIAD", "SEVENTH", "NINTH"};
inline constexpr int kGenLines = 24;                             // LINE: the beat's own line, then others
inline constexpr int kGenOctaves = 2;                            // OCTAVE, up or down
inline constexpr int kGenLengthStart = 50, kGenMotionStart = 50; // as the line is written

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
    // WOGGLE's patch: each destination on its own. Older projects carry no connection fields and default to all
    // three connected, from the woggled value.
    bool toHits = true;   // moves HITS
    bool toRotate = true; // turns the cell (ROTATE)
    bool toVel = true;    // shapes velocity accents (VEL)
    GenInput input = GenInput::Woggled;
    // DRIFT: how far the woggle's moving voltage times each step that plays, apart from WOGGLE. 0 (and every project
    // saved before it) plays on time; 100 reaches half a step early or late.
    int drift = 0; // 0–100
    // CLOCK: SYNC (every project saved before it) clocks the woggle at RATE; FREE at FREE RATE, in Hz.
    GenClockMode clock = GenClockMode::Sync;
    int freeRate = kGenFreeRateDefault; // index of kGenFreeHz
    // GROOVE keeps the cell intact. PATCH (false) recalls the saved HITS, ROTATE and VEL connections.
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
    int velDepth = 100; // VEL's velocity and accent depth, scaled by WOGGLE
    // GROOVE (0–100): how far each role's accents and timing lean, whatever WOGGLE does. 0 (and every project saved
    // before it) plays as before. Picking a KIT STYLE starts it at kGenFeelStart.
    int feel = 0;
    // The phrase also plays in REACT. Projects saved before it kept their phrase silent there, so only an edit of the
    // phrase sets it.
    bool phraseReact = false;
    // Which of kGenStyles GROOVE plays. The screen sets it for the whole kit. ORIGINAL keeps GROOVE out of it.
    int style = kGenStyleOriginal;
    // Which of the style's beats plays, and how far MORPH takes it to another one: by hand, or there and back over
    // `travel` bars (kGenTravels).
    int beat = 0;
    int nextBeat = 1;
    int morph = 0; // 0–100
    int travel = 0;
    // MY PARTS: the track plays the steps written on it, and the generator grooves around them and around the parts
    // written on the other tracks. Off, as in every project saved before it, PLAY replaces them.
    bool mine = false;
    // DRUM MACHINE: the track plays the whole kit, each drum on a note of its own (one instrument, many sounds). Off,
    // as in every project saved before it, the track is one voice of a kit.
    bool drums = false;
    std::array<std::uint8_t, kGenDrums> drumNotes = everyDrum(kGenDrumAuto); // KICK to TOM
    int drumsOff = 0;                                                        // bit d: drum d rests
    // NOTES, for the BASS, LEAD, CHORDS and TECHNO of a kit. KEY, SCALE and the chords are the whole kit's: the screen
    // sets them on all of its tracks.
    int key = 0;   // of kGenKeys
    int scale = 0; // 0 = the style's own, 1… = model::scales
    std::array<std::uint8_t, kGenChords> chords{}; // of kGenChordNames, one for each bar of the phrase
    int octave = 0;                                // −2…2
    int noteLength = kGenLengthStart;              // 0 short, 50 as written, 100 up to the next note
    int motion = kGenMotionStart;                  // 0 the root or one voicing, 50 as written, 100 always moving
    int tones = 0;                                 // of kGenTones
    int line = 0;                                  // 0 the beat's own, 1… others
    int sampleKey = 0;                             // SAMPLE tracks: the note the sample has at its own pitch
    static constexpr std::array<std::uint8_t, kGenDrums> everyDrum(int note) noexcept
    {
        std::array<std::uint8_t, kGenDrums> notes{};
        for (auto& n : notes)
            n = static_cast<std::uint8_t>(note);
        return notes;
    }
    Unknown unknown {};
    friend bool operator==(const GenerativeSettings&, const GenerativeSettings&) = default;
};
} // namespace model
