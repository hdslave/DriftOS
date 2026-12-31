// GENERATE (model/Generative.h): the Euclidean cell and the clocked chaos that moves it. Pure, so the audio thread,
// the sequence grid and TO STEPS all hear the same rhythm. No allocation, no hidden state: a step's result is a
// function of the settings and the step's clock and, under SEED LINK only, the session seed and how many times the
// transport has started.
//
//   cell     CELL EUCLID: hits placed by (i * hits) % length < hits, so a hit lands on step 0 and the rest are as
//            even as the pair allows. LENGTH 0 uses the span the track is looping (the pattern, or its own loop).
//            A rhythm (model::kGenRhythms) is its own steps; HITS and LENGTH leave it alone and the chaos only turns
//            it. RANDOM: each step hits with a chance of HITS / LENGTH, drawn again on every pass.
//   parts    BODY is that cell turned by ROTATE. ECHO is the same cell half a cycle later. GHOST is BODY's rests
//            (silent when the body is empty or full). HALF keeps BODY's downbeat with half the hits: for EUCLID the
//            Euclidean cell of half the hits, for a rhythm or RANDOM every other hit of BODY.
//   chaos    every RATE steps (CLOCK SYNC), or FREE RATE times a second at the tempo (CLOCK FREE), a new sample is
//            drawn. SMOOTH glides from the previous sample to it (0 = hold the new sample). DISTURB mixes in a second
//            sample, the kick. INPUT feeds the destinations that woggled value (unstepped) or the stepped sample
//            itself, and WOGGLE scales how far it moves each one patched: HITS, ROTATE (the cell turns under the
//            playhead) and VEL (the hits' velocity). At WOGGLE 0 the original hits use velocity 100. ACTIVITY adds
//            softer notes in the gaps.
//   roll     FUNKY ROLL adds two to four strokes to selected generated hits (empty or PARAM steps). Old
//            projects keep their clocked BURST (2–8 strokes) until the first roll edit.
//   groove   GROOVE bypasses the three patch jacks. WOGGLE now fades in accents and small timing changes together.
//            The start of each cell stays on the grid and weaker notes can move further. DRIFT and FUNKY ROLL are
//            still independent. The patch stays intact for switching back.
//   feel     GROOVE (0–100) is how much of `style` plays, in every mode and whatever WOGGLE does (GenStyles.h): the
//            role figures and their ghost strokes, accents, late weak steps and where FUNKY ROLL lands. A named rhythm
//            keeps its strokes and takes its accents, ghosts and rolls from them. GROOVE 0 plays none of it.
//   beat     BEAT picks one of the style's beats (GenBeats.h). MORPH takes the kit to a second one, one step of the bar
//            at a time, so each place always belongs to one of the two. AUTO MORPH does it by itself, there and back.
//   drums    DRUM MACHINE: the track is a whole kit instead of one voice. Its eight drums play on a sequencer of their
//   own
//            (DrumMachine.h), and this track's own generator stays out of it.
//   notes    BASS, LEAD, CHORDS and TECHNO are parts of the kit that play notes (GenNotes.h). Their lines come from the
//            style and its beats too (GenLines.h) and share one harmony (GenHarmony.h). They have no place among the
//            drums to win or to lose, so they never answer, roll or make way for one. TECHNO's line is laid around the
//            other parts and the player's steps when the kit is arranged (makeRoom).
//   mine     MY PARTS: the steps written on a generated track are its part, and the generator only adds to them. The
//            kit is arranged around those and around every track the player wrote (arrangeKit). MORPH leads away from
//            them.
//   drift    DRIFT times every step that plays by the woggle's voltage at that moment (driftWave): a wave that heads
//            for each new sample as a struck spring does and never sits still, so the timing keeps moving between
//            clock edges too. DRIFT is how far: up to half a step early or late at DRIFT 100, in 1/960 step. It
//            moves no hit to another step and changes nothing in the rhythm, so DRIFT 0 plays exactly what GENERATE
//            played without it. It is its own depth, apart from WOGGLE and INPUT.
//   clock    RANDOM draws at the track rate. Modulation uses transport sixteenths since the run began. The
//            cell's own phase is `phase` within `span`, so a short cell tiles across the loop.
//   seed     SEED LINK (0) is one stream for every linked track, drawn anew on every PLAY and in every session.
//            SEED 1–16 is a fixed stream of its own: the same chaos and RANDOM hits from every PLAY at the same
//            place, after a reload, and in RENDER AUDIO.
#pragma once

#include "base/IntMath.h"
#include "base/RetriggerRates.h"
#include "engine/seq/GenHarmony.h"
#include "engine/seq/GenLines.h"
#include "engine/seq/GenStyles.h"
#include "engine/seq/KitSteps.h"
#include "model/Generative.h"
#include "model/MusicTime.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>

namespace engine::seq
{
// WOGGLE's destinations (GenSpec::dest), patched one by one.
inline constexpr std::uint8_t kGenToHits = 1, kGenToRotate = 2, kGenToVel = 4;
// DRIFT counts 1/960 of a step (about 0.13 ms at 120 BPM on 1/16), so a step follows the woggled value with no audible
// grid. At DRIFT 100 a step moves up to half a step either way, so DRIFT alone never moves it past its neighbour.
inline constexpr int kGenDriftUnits = 960;
inline constexpr int kGenDriftReach = kGenDriftUnits / 2;
inline constexpr int kGenGrooveReach = kGenDriftUnits / 8;
inline constexpr int kGenFeelReach = kGenDriftUnits / 3;
static_assert(style::latest() <= kGenFeelReach);
inline constexpr int kGenDriftPerOffset = kGenDriftUnits / model::musictime::kOffsetsPerStep; // per OFF SET unit
static_assert(kGenDriftUnits % model::musictime::kOffsetsPerStep == 0);
// A drift as the OFF SET that WRITE STEPS keeps, in 1/48 of a sixteenth, on a grid of `stride` ticks a step (GenClock).
constexpr int offsetFrom(int drift, int stride) noexcept
{
    constexpr int kTicksPerSixteenth = 24, kUnits = kGenDriftPerOffset * kTicksPerSixteenth;
    const int moved = drift * stride;
    return (moved < 0 ? moved - kUnits / 2 : moved + kUnits / 2) / kUnits;
}

// What a kit voice plays of one beat. Bit i is step i of the bar, before ROTATE.
struct KitVoice
{
    std::uint16_t hits = 0;                                // the bar it repeats. Zero leaves the manual cell active
    std::array<std::uint16_t, style::kPhraseBars> turns{}; // the steps GROOVE's phrase changes in each bar of four
    std::uint16_t soft = 0, busy = 0;                      // GROOVE's ghost strokes
    std::uint16_t loud = 0; // the snares and claps that carry the beat. TECHNO: `line` in the last bar of the phrase
    std::uint16_t line = 0; // the strokes a hat or a line of notes leans on with GROOVE, and TECHNO always
    friend bool operator==(const KitVoice&, const KitVoice&) = default;
};
// What arrangeKit() works out for a track from the whole kit. Never set by hand.
struct KitPart
{
    KitVoice now{}, next{}; // BEAT, and MORPH TO
    std::uint16_t own = 0;  // MY PARTS: the steps the player wrote, which the generator leaves alone
    std::uint16_t beats = 0, taken = 0; // TECHNO: the steps of the kick and the backbeat, and of any other part
    std::uint16_t still = 0;            // ... and those of `beats` that its own PHRASE does not move along with it
    bool apart = false;                 // ... `beats` goes from beat to beat in its own way, or leaves no step free
    bool keeps = false;     // MY PARTS: the player's steps play
    bool morphs = false;    // `next` is another part
    bool ghosts = true;     // GROOVE's ghost strokes. They belong to the first voice of a role
    bool covers = true;     // the voice may stand in for a missing one of its kind
    harmony::Tune tune{};   // NOTES: the chords all of the kit's lines play over
    friend bool operator==(const KitPart&, const KitPart&) = default;
};

// NOTES: what the track can sound (engine/scene/SceneImage.h soundsOf).
enum class Sounds : std::uint8_t
{
    Keys,      // a plug-in or MIDI: any notes
    OneKey,    // the AS-1: one note at a time
    Sample,    // a sample, which plays chords too
    OneSample, // a sample that only plays one pitch at a time: with TIME STRETCH, or a slice
};

struct GenSpec
{
    bool enabled = false;
    std::uint8_t hits = 4;
    std::uint8_t length = 16;
    std::uint8_t rotate = 0;
    std::uint8_t part = 0;
    std::uint8_t woggle = 0;
    std::uint8_t rate = 3;
    std::uint8_t smooth = 35;
    std::uint8_t disturb = 30;
    std::uint8_t burst = 0; // legacy projects
    std::uint8_t roll = 0;
    model::kit::Role role = model::kit::Off;
    KitPart kit{};
    std::uint8_t route = 0; // model::GenRoute
    std::uint8_t seed = 0;
    std::uint8_t cell = 0; // model::kGenCellEuclid, a rhythm, or model::kGenCellRandom
    std::uint8_t dest = kGenToHits | kGenToRotate | kGenToVel; // what WOGGLE moves (kGenTo… bits)
    std::uint8_t input = 0; // model::GenInput: 0 the woggled value, 1 the stepped sample
    std::uint8_t drift = 0; // 0–100: how far the woggle's voltage (driftWave) times each step (100 = half a step)
    std::uint8_t clock = 0; // model::GenClockMode: 0 RATE (SYNC), 1 FREE RATE (FREE)
    std::uint8_t freeRate = static_cast<std::uint8_t>(model::kGenFreeRateDefault); // index of model::kGenFreeHz
    bool groove = false; // bypass the patch without changing the connections
    bool kitCell = false;
    // Transient JAM state, never saved and independent of the patch.
    bool turnaround = false; // TURNAROUND: a pickup in every bar's last count
    bool fillBar = false;    // FILL: this bar builds into the next one
    bool lead = false;       // TRADE HITS: the others answer this generated voice
    std::uint8_t run = 0;    // who runs into the next bar: 0 each voice its own strokes, 1 this voice, 2 another one
    bool fixed = false;
    bool holds = false; // JAM: this voice keeps its place while it runs, and the kit answers around it
    std::uint8_t activity = 50;
    std::int8_t pocket = 0;
    std::uint8_t maxCount = 4;
    std::uint8_t response = 100;
    std::uint8_t listen = 0;
    std::uint8_t relation = 0;
    std::uint8_t phrase = 0;
    std::uint8_t balance = 50;
    std::uint16_t pins = 0;
    std::uint16_t rests = 0;
    std::uint8_t hitDepth = 100;
    std::uint8_t turnDepth = 100;
    std::uint8_t velDepth = 100;   // VEL: velocity accents, scaled by WOGGLE
    std::uint8_t amount = 0;       // GROOVE as it is set
    std::uint8_t feel = 0;         // how much of it plays, apart from WOGGLE: none in ORIGINAL
    std::uint8_t style = 0;        // style::Style, one of model::kGenStyles
    std::uint8_t beat = 0, nextBeat = 1; // of the style: BEAT and MORPH TO
    std::uint8_t morph = 0;              // 0–100, how far between the two
    std::uint8_t travel = 0;             // AUTO MORPH, one of model::kGenTravels
    bool mine = false;                   // MY PARTS
    bool drums = false;                  // DRUM MACHINE: DrumMachine.h plays the track's kit
    bool phraseReact = false;            // the phrase plays in REACT too
    // NOTES (model::GenerativeSettings)
    std::uint8_t key = 0, scale = 0;
    std::array<std::uint8_t, model::kGenChords> chords{};
    std::int8_t octave = 0;
    std::uint8_t noteLength = model::kGenLengthStart, motion = model::kGenMotionStart;
    std::uint8_t tones = 0, line = 0, sampleKey = 0;
    Sounds sounds = Sounds::Keys;
    std::int16_t pocketUnits = 0; // 1/960 sixteenth at the current tempo
    // After a change of GROOVE or KIT STYLE.
    void refeel() noexcept { feel = style == style::Original ? std::uint8_t{0} : amount; }
    // One voice of the kit on this track. DRUM MACHINE plays its own eight elsewhere.
    constexpr bool plays() const noexcept { return enabled && ! drums; }
    // DRUM MACHINE: the written notes play too with MY PARTS and in ADD. PLAY and GATE only read them.
    constexpr bool playsWritten() const noexcept { return route == 2 || (mine && route == 0); }
    // The track's own steps are GENERATE's to decide: a voice's, or the written notes beside a kit's drums.
    constexpr bool decides() const noexcept { return enabled && (! drums || playsWritten()); }
    void fitNotes() noexcept
    {
        const auto most = [](std::uint8_t& value, std::size_t last)
        { value = std::min(value, static_cast<std::uint8_t>(last)); };
        most(key, model::kGenKeys.size() - 1);
        most(scale, static_cast<std::size_t>(model::scales::kScales));
        for (auto& chord : chords)
            most(chord, model::kGenDegrees);
        octave = std::clamp<std::int8_t>(octave, -model::kGenOctaves, model::kGenOctaves);
        most(noteLength, 100);
        most(motion, 100);
        most(tones, model::kGenTones.size() - 1);
        most(line, model::kGenLines - 1);
        most(sampleKey, model::kGenKeys.size() - 1);
    }
    // The kit is worked out around the steps the player wrote: with MY PARTS, and always for TECHNO.
    constexpr bool readsSteps() const noexcept { return plays() && (mine || role == model::kit::Techno); }
    // It plays BASS, LEAD, CHORDS or TECHNO.
    constexpr bool tonal() const noexcept { return model::kit::melodic(role) && ! drums; }
    constexpr bool rolls() const noexcept { return roll != 0 && ! tonal(); } // FUNKY ROLL is for drums
    bool linked() const noexcept { return role > model::kit::Auto || kit.now.hits != 0; }
    // What the voice is: its KIT role, or the role its sample suggests while it plays on its own.
    model::kit::Role voice() const noexcept { return linked() ? role : sampleRole; }
    bool reacts() const noexcept { return ! fixed && response && ! tonal() && (linked() || (listen && relation)); }
    // FIXED repeats one bar. REACT keeps the hits of its cell, and follows the phrase once the phrase was edited there.
    bool phrases() const noexcept { return phrase && (! groove || (phraseReact && ! fixed)); }
    bool shaped() const noexcept
    {
        return activity != 50 || balance != 50 || pins || rests || turnaround || fillBar || phrases() || ghosted();
    }
    // GROOVE's kit figures answer each other over four bars. FIXED repeats the first.
    bool converses() const noexcept { return feel >= style::kPhrase && ! fixed && kit.now.hits; }
    // The part changes from bar to bar: with the phrase, or on its way to another beat.
    bool turns() const noexcept
    {
        const auto phrased = [](const KitVoice& voice) { return voice.turns != decltype(voice.turns){}; };
        return (converses() && (phrased(kit.now) || (kit.morphs && phrased(kit.next)))) || (kit.morphs && travel);
    }
    // GROOVE can add strokes between the hits of a kit figure or of a named rhythm.
    bool ghosted() const noexcept
    {
        return feel && kit.ghosts && route != 1 && (kit.now.hits || model::genRhythm(cell));
    }
    void retimePocket(double bpm) noexcept
    {
        pocketUnits =
            static_cast<std::int16_t>(std::lround(pocket * std::clamp(bpm, 20.0, 999.0) * (kGenDriftUnits / 15000.0)));
    }
    model::kit::Role sampleRole = model::kit::Off; // identifies programmed peers, never enables a generator
    // FREE: the woggle's period in sixteenths at the tempo it plays at (freePeriod). Whoever plays the spec sets it
    // from its tempo: the sequencer from the transport's, the screen from the engine's or the project's.
    float freeSteps = 8.0f;
    friend bool operator==(const GenSpec&, const GenSpec&) = default;
};
// Equal settings, for playback: bytes compare faster than members. A difference in the padding alone also counts as a
// change, which only works the same step out again.
inline bool sameBytes(const GenSpec& a, const GenSpec& b) noexcept
{
    static_assert(std::is_trivially_copyable_v<GenSpec>);
    return std::memcmp(&a, &b, sizeof a) == 0;
}
// Whether arrangeKit() works out the same kit with either of them on its track. It reads none of the settings listed
// here, which only change how a track plays its own part. Any other difference arranges the kit again.
inline bool arrangesAlike(const GenSpec& a, const GenSpec& b) noexcept
{
    auto like = b;
    like.kit = a.kit;
    like.woggle = a.woggle;
    like.rate = a.rate;
    like.smooth = a.smooth;
    like.disturb = a.disturb;
    like.burst = a.burst;
    like.roll = a.roll;
    like.seed = a.seed;
    like.dest = a.dest;
    like.input = a.input;
    like.drift = a.drift;
    like.clock = a.clock;
    like.freeRate = a.freeRate;
    like.freeSteps = a.freeSteps;
    like.activity = a.activity;
    like.pocket = a.pocket;
    like.pocketUnits = a.pocketUnits;
    like.maxCount = a.maxCount;
    like.response = a.response;
    like.listen = a.listen;
    like.relation = a.relation;
    like.balance = a.balance;
    like.pins = a.pins;
    like.rests = a.rests;
    like.hitDepth = a.hitDepth;
    like.turnDepth = a.turnDepth;
    like.velDepth = a.velDepth;
    like.octave = a.octave;
    like.noteLength = a.noteLength;
    like.motion = a.motion;
    like.tones = a.tones;
    like.sampleKey = a.sampleKey;
    like.sounds = a.sounds;
    return sameBytes(a, like);
}

constexpr std::uint32_t turned(std::uint32_t strokes, int steps, int by) noexcept
{
    const auto all = (std::uint32_t{1} << steps) - 1;
    while (by >= steps)
        by -= steps;
    return ((strokes << by) | (strokes >> (steps - by))) & all;
}
// The strokes that PART leaves of a cell.
constexpr std::uint32_t parted(std::uint32_t strokes, int steps, std::uint8_t part) noexcept
{
    switch (static_cast<model::GenPart>(part & 3))
    {
    case model::GenPart::Body:
        break;
    case model::GenPart::Echo:
        strokes = turned(strokes, steps, steps / 2);
        break;
    case model::GenPart::Ghost:
        strokes = ~strokes & ((std::uint32_t{1} << steps) - 1);
        break;
    case model::GenPart::Half:
        for (auto rest = strokes; rest;)
        {
            rest &= rest - 1; // keeps this one
            strokes &= ~(rest & (0u - rest));
            rest &= rest - 1;
        }
        break;
    }
    return strokes;
}
// A named rhythm's strokes in the part it plays, turned by ROTATE: bit i = a stroke on step i. 0 for EUCLID, RANDOM and
// a kit figure.
inline std::uint32_t strokesOf(const GenSpec& g) noexcept
{
    const auto* rhythm = g.kit.now.hits ? nullptr : model::genRhythm(g.cell);
    return rhythm == nullptr ? 0 : turned(parted(rhythm->hits, rhythm->steps, g.part), rhythm->steps, g.rotate);
}
// How one step sits in a named rhythm. `steps` is 0 when the track plays another kind of cell.
struct RhythmStep
{
    int steps = 0, at = 0;
    bool stroke = false;
    int before = 0, after = 0; // steps since the last stroke and until the next one, this step left out
};
inline RhythmStep rhythmStep(const GenSpec& g, int phase) noexcept
{
    const auto strokes = strokesOf(g);
    if (strokes == 0)
        return {};
    const int steps = model::genRhythm(g.cell)->steps;
    const int at = (steps & (steps - 1)) == 0 ? phase & (steps - 1) : base::modNear(phase, steps);
    const auto ahead = turned(strokes, steps, steps - at); // this step is bit 0
    const auto others = ahead & ~1u;
    return {steps, at, (ahead & 1u) != 0, others ? steps - 31 + std::countl_zero(others) : steps,
            others ? std::countr_zero(others) : steps};
}

// GROOVE's figure for a role in one bar of the phrase, or the bar it repeats without one (kStill). The closed hat
// leaves the open hat its strokes, and plays them itself when there is none. BEAT 1 of CLAVE lays the kit around the
// rhythm another track plays: the kick picks up its strokes around the backbeat, and claps, open hats, percussion and
// toms stay in its rests. With no rhythm in the kit the snare plays SON itself. The other beats of CLAVE bring a rhythm
// of their own, and leave room for the one another track plays.
using style::kStill;
constexpr std::uint16_t barOf(const style::Figure& figure, int bar) noexcept
{
    return bar == kStill ? figure.still() : figure.bar(bar);
}
inline std::uint16_t styledHits(const GenSpec& g, int beat, bool second, unsigned present, std::uint32_t timeline,
                                int bar) noexcept
{
    using namespace model::kit;
    const auto has = [&](Role role) { return (present >> role & 1u) != 0; };
    const auto& figure = style::figure(g.style, beat, g.role);
    if (second)
        return figure.second;
    const bool around = g.style == style::Clave;
    if (g.role == Clap && ! has(Snare))
        return beat == 0 ? style::backbeat(g.style)
               : around  ? barOf(figure, bar)
                         : static_cast<std::uint16_t>(style::backbeat(g.style, beat, bar) | barOf(figure, bar));
    const auto rhythm = static_cast<std::uint16_t>(! around   ? 0u
                                                   : timeline ? timeline
                                                   : beat     ? 0u
                                                              : model::genRhythm(1)->hits);
    const auto hits = barOf(figure, bar);
    if (g.role == Closed)
    {
        const auto open = barOf(style::figure(g.style, beat, Open), bar) & ~rhythm;
        return static_cast<std::uint16_t>(has(Open) ? hits & ~open : hits | open);
    }
    if (! around || g.role == Shaker || (beat && g.role == Kick))
        return hits;
    if (g.role == Kick && timeline)
    {
        // Every second bar the kick also leans into the next one.
        const auto push =
            bar != kStill && (bar & 1) && ! (rhythm & style::on({15})) ? style::on({14}) : style::kNoSteps;
        return static_cast<std::uint16_t>(style::on({0}) | push | (rhythm & style::on({3, 6, 7, 10, 11})));
    }
    if (g.role == Snare && ! timeline)
        return beat ? hits : rhythm;
    if (g.role == Kick)
        return hits;
    const auto clear = static_cast<std::uint16_t>(hits & ~rhythm);
    if (beat && g.role == Snare)
        return std::popcount(clear) > 1 ? clear : style::backbeat(g.style);
    const auto backbeat = g.role == Snare ? style::backbeat(g.style) : style::kNoSteps;
    const auto rests = static_cast<std::uint16_t>(backbeat | clear);
    return rests || bar != kStill ? rests : hits; // a kit part always has a bar to repeat
}

// The kit's own figures without GROOVE.
constexpr std::uint16_t plainHits(model::kit::Role role, bool second, unsigned present) noexcept
{
    using namespace model::kit;
    using model::gencell::at;
    const auto pick = [&](std::uint32_t first, std::uint32_t other)
    { return static_cast<std::uint16_t>(second ? other : first); };
    switch (role)
    {
    case Kick:
        return pick(at({0, 6, 8, 10}), at({3, 11}));
    case Snare:
        return pick(at({4, 12}), at({3, 10, 15}));
    case Clap:
        return pick((present & (1u << Snare)) ? at({7, 14}) : at({4, 12}), at({2, 9}));
    case Closed:
        return pick((present & (1u << Open)) ? at({0, 2, 4, 8, 10, 12}) : at({0, 2, 4, 6, 8, 10, 12, 14}),
                    at({1, 5, 9, 13}));
    case Open:
        return pick(at({6, 14}), at({3, 11}));
    case Shaker:
        return pick(at({1, 5, 9, 13}), at({3, 7, 11, 15}));
    case Perc:
        return pick(at({3, 6, 11, 13}), at({2, 9, 15}));
    case Tom:
        return pick(at({7, 15}), at({6, 13}));
    default:
        return 0;
    }
}

// GROOVE's figures also follow the style, its beats and, in CLAVE, the rhythm of any track.
inline bool restyled(const GenSpec& a, const GenSpec& b) noexcept
{
    return (a.feel != 0) != (b.feel != 0) || (a.feel >= style::kPhrase) != (b.feel >= style::kPhrase) ||
           a.style != b.style || a.beat != b.beat || a.nextBeat != b.nextBeat || a.mine != b.mine || a.cell != b.cell ||
           a.rotate != b.rotate || a.part != b.part || a.plays() != b.plays() ||
           (b.tonal() && (a.line != b.line || a.key != b.key || a.scale != b.scale || a.chords != b.chords ||
                          a.morph != b.morph || a.travel != b.travel));
}

// The parts a player wrote for the other tracks, by role, on the steps of the voice that listens.
struct Players
{
    std::array<std::uint16_t, model::kit::Count> any{};
    unsigned all = 0;

    unsigned drums() const noexcept // everything a hand drum has to talk around
    {
        using namespace model::kit;
        return any[Kick] | any[Snare] | any[Clap] | any[Perc] | any[Tom] | any[Off];
    }
};
inline constexpr int kKitCycle = base::kStepsPerBar;
constexpr std::uint16_t unturned(unsigned steps, int rotate) noexcept
{
    return static_cast<std::uint16_t>(turned(steps, kKitCycle, kKitCycle - (rotate & (kKitCycle - 1))));
}
template <class Tracks>
inline Players playersAround(const Tracks& tracks, const KitSteps& steps, std::size_t listener, bool next) noexcept
{
    Players players;
    std::size_t i = 0;
    for (const auto& g : tracks)
    {
        const auto at = i++;
        const auto bit = 1u << at;
        const bool written = ! g.enabled || (steps.printed & bit) || (g.kit.keeps && ! (next && g.kit.morphs));
        const bool machine = g.enabled && g.drums; // a kit of its own
        if (at == listener || ! written || machine || (steps.loose & bit) || ! steps.any[at])
            continue;
        const auto role = model::kit::checked(g.role > model::kit::Auto ? g.role : g.sampleRole);
        if (model::kit::melodic(role)) // no drum has to talk around it
            continue;
        const auto part = unturned(steps.any[at], tracks[listener].rotate);
        players.any[role == model::kit::Auto ? model::kit::Off : role] |= part;
        players.all |= part;
    }
    return players;
}

// MY PARTS: a generated part makes room for the ones the player wrote. The kick stays off their backbeat unless the
// beat puts one there itself, snare and clap join it, the hats share one pair of cymbals, and the hand drums answer in
// the gaps.
inline std::uint16_t fitted(const GenSpec& g, int beat, std::uint16_t hits, const Players& players, int bar) noexcept
{
    using namespace model::kit;
    const auto& any = players.any;
    unsigned fits = hits;
    switch (g.role)
    {
    case Kick:
        if (g.style != style::Drive)
            fits &= ~((any[Snare] | any[Clap]) & ~style::backbeat(g.style, beat, bar)) | 1u;
        break;
    case Snare:
    case Clap:
        if (const unsigned other = g.role == Snare ? any[Clap] : any[Snare])
        {
            const unsigned strong = other & style::on({4, 8, 12}), back = strong ? strong : other;
            fits = hits & back ? hits & back : back;
        }
        break;
    case Closed:
        fits &= ~unsigned{any[Open]};
        if (hits && ! fits)
        {
            // Theirs are where this one wanted to be: keep time on the beat, or answer once in a gap.
            const auto beats = style::on({0, 4, 8, 12}) & ~unsigned{any[Open]};
            fits = beats ? beats : unsigned{style::gapIn(any[Open])};
        }
        break;
    case Open:
        if (const unsigned clear = hits & ~unsigned{any[Closed]})
            fits = clear;
        break;
    case Shaker:
        if (const unsigned clear = hits & ~unsigned{any[Closed]}; std::popcount(clear) > 1)
            fits = clear;
        break;
    default:
        fits &= ~players.drums();
        if (hits && ! fits)
        {
            // Nothing is left of the figure: answer right after the kick and the backbeat instead, or in the last gap.
            const auto answers = turned(any[Kick] | any[Snare] | any[Clap], kKitCycle, 1) & ~players.drums();
            const auto weak = answers & style::on({1, 5, 7, 11, 13, 15});
            fits = weak ? weak : answers ? answers : unsigned{style::gapIn(players.drums())};
        }
        break;
    }
    return fits || bar != kStill ? static_cast<std::uint16_t>(fits) : hits;
}

// NOTES: the style and the beat a line of notes comes from. Without GROOVE it plays ORIGINAL, as the drums do.
constexpr int lineStyle(const GenSpec& g) noexcept
{
    return g.feel ? int{g.style} : int{style::Original};
}
constexpr int lineBeat(const GenSpec& g, bool next) noexcept
{
    return ! g.feel ? 0 : next ? int{g.nextBeat} : int{g.beat};
}
// A kit that does not phrase plays one bar of the line over and over: the first, or the one that turns it around.
constexpr int lineBar(const GenSpec& g) noexcept { return g.feel < style::kPhrase && g.line % 2 != 0 ? 3 : 0; }
// BASS plays with the kick: a stroke right beside one moves onto it, and a kick on its own gets a note.
constexpr std::uint16_t withKick(unsigned line, unsigned kicks) noexcept
{
    constexpr int kSteps = base::kStepsPerBar;
    unsigned bass = line;
    for (int k = 0; k < kSteps; ++k)
    {
        const unsigned here = 1u << k, before = k > 0 ? here >> 1 : 0u, after = k + 1 < kSteps ? here << 1 : 0u;
        if (! (kicks & here) || (bass & here))
            continue;
        const unsigned free = bass & ~kicks;
        bass = (bass & ~(free & after ? after : free & before)) | here;
    }
    return static_cast<std::uint16_t>(bass);
}
inline bool genHit(int hits, int steps, int rotate, int part, int index) noexcept;
// TECHNO plays where the others do not. It stays off the kick and the backbeat, and off the other parts where it can: a
// stroke in their way moves to the next step, the one before or the one after that, or is left out.
struct Room
{
    std::array<std::uint16_t, style::kPhraseBars> beat{}, notes{}; // in each bar: what it never touches, and the rest
    std::uint16_t still = 0; // KitPart
    bool apart = false;

    static constexpr std::uint16_t all(const decltype(beat)& bars) noexcept
    {
        return static_cast<std::uint16_t>(bars[0] | bars[1] | bars[2] | bars[3]);
    }
};
struct Strokes
{
    std::uint16_t hits = 0, loud = 0;
};
constexpr Strokes makeRoom(unsigned line, unsigned loud, unsigned beat, unsigned notes) noexcept
{
    constexpr int kSteps = base::kStepsPerBar;
    unsigned hits = 0, strong = 0;
    for (int step = 0; step < kSteps; ++step)
    {
        if (! (line >> step & 1u))
            continue;
        const unsigned ahead = line & ~((2u << step) - 1u); // the strokes after it have their places
        int to = -1;
        for (const unsigned busy : {beat | notes, beat})
            for (const int way : {0, 1, -1, 2})
                if (const int at = step + way;
                    to < 0 && at >= 0 && at < kSteps && ! ((busy | hits | ahead) >> at & 1u))
                    to = at;
        if (to < 0)
            continue;
        hits |= 1u << to;
        strong |= (loud >> step & 1u) << to;
    }
    return {static_cast<std::uint16_t>(hits), static_cast<std::uint16_t>(strong)};
}
// The steps of the bar where a rhythm of the player's own plays, a named one or EUCLID, on a track that loops after
// `loop` steps. 0 when it wanders through a long loop.
inline std::uint16_t cellBar(const GenSpec& g, int loop) noexcept
{
    const auto* rhythm = model::genRhythm(g.cell);
    const int steps = rhythm != nullptr ? rhythm->steps : g.length ? int{g.length} : loop;
    const bool even = kKitCycle % steps == 0;
    if (g.cell == model::kGenCellRandom || (! even && steps != loop && loop > 2 * kKitCycle))
        return 0;
    const auto strokes = strokesOf(g);
    unsigned bar = 0;
    const int last = even ? kKitCycle : std::max(loop, kKitCycle);
    for (int step = 0, phase = 0, at = 0; step < last; ++step)
    {
        if (rhythm != nullptr ? (strokes >> at & 1u) != 0 : genHit(g.hits, steps, g.rotate, g.part, at))
            bar |= 1u << step % kKitCycle;
        at = at + 1 == steps ? 0 : at + 1;
        if (++phase == loop)
            phase = at = 0;
    }
    return static_cast<std::uint16_t>(bar);
}
// Where an ANSWER bar plays the strokes of a bar (landAt): those between the beats change places.
constexpr unsigned answered(unsigned strokes) noexcept
{
    constexpr auto kOn = style::on({0, 4, 8, 12}), kE = style::on({1, 5, 9, 13}), kAnd = style::on({2, 6, 10, 14}),
                   kA = style::on({3, 7, 11, 15});
    return (strokes & kOn) | (strokes & (kE | kAnd)) << 1 | (strokes & kA) >> 2;
}
// How a voice goes from BEAT to MORPH TO: two that go the same way change on the same steps.
constexpr int morphWay(const GenSpec& g) noexcept
{
    constexpr int kAuto = 101; // above every place of the knob
    const bool goes = g.kit.morphs || (g.drums && g.feel && g.nextBeat != g.beat);
    return ! goes ? 0 : g.travel ? kAuto + g.travel : int{g.morph};
}
// PART on a figure. On the way to another beat HALF counts the strokes of both together, so any of them may play.
constexpr unsigned anyParted(const GenSpec& g, unsigned figure) noexcept
{
    const bool half = (g.part & 3) == static_cast<std::uint8_t>(model::GenPart::Half);
    return half && (g.kit.morphs || g.drums) ? figure : parted(figure, kKitCycle, g.part);
}
// The kick, the snare and the clap that a DRUM MACHINE plays by itself (DrumKit.h voiceOf), before its ROTATE.
inline unsigned machineBeat(const GenSpec& g, bool next, int bar) noexcept
{
    using namespace model::kit;
    constexpr unsigned kDrums = (1u << Bass) - (1u << Kick);
    const auto* rhythm = g.kitCell ? model::genRhythm(g.cell) : nullptr;
    const auto timeline = rhythm != nullptr && rhythm->steps == kKitCycle
                              ? turned(parted(rhythm->hits, kKitCycle, g.part), kKitCycle, g.rotate & (kKitCycle - 1))
                              : 0u;
    unsigned strokes = 0;
    auto drum = g;
    for (const auto role : {Kick, Snare, Clap})
    {
        drum.role = role;
        strokes |= anyParted(g, g.feel ? styledHits(drum, lineBeat(g, next), false, kDrums, timeline, bar)
                                       : plainHits(role, false, kDrums));
    }
    return strokes;
}
// What the other tracks play, on the steps of the one that listens. Their voices are worked out already. The hats run
// through every gap, so nobody makes room for them. Without a kick or a snare the ones of the beat count.
template <class Tracks>
inline Room roomAround(const Tracks& tracks, const KitSteps& steps, std::size_t listener, bool next) noexcept
{
    using namespace model::kit;
    const auto& self = tracks[listener];
    const auto phrases = [](const GenSpec& g) { return g.feel >= style::kPhrase && ! g.fixed; };
    Room room;
    bool kick = false, back = false;
    // Whether the kick or backbeat of `g` keeps the distance that this voice was placed at.
    const auto compare = [&](const GenSpec& g, unsigned strokes, bool figure)
    {
        const int way = morphWay(self), other = morphWay(g);
        constexpr int kThere = 100;
        if (figure) // a rhythm of the player's own is the same in both beats
            room.apart = room.apart || way != other || (way != 0 && way != kThere && g.rotate % kKitCycle != 0);
        if (g.phrases() == self.phrases() && (! self.phrases() || g.phrase == self.phrase))
            return;
        room.still |= unturned(strokes, self.rotate);
        if (g.phrases())
            for (auto& bar : room.beat)
                bar |= unturned(answered(strokes) | style::on({13, 15}), self.rotate); // and LIFT adds pickups
    };
    // Strokes that no track of the kit has worked out: `figure` has them for each bar.
    const auto add = [&](const GenSpec& g, int rotate, auto figure)
    {
        unsigned all = 0;
        for (std::size_t bar = 0; bar < room.beat.size(); ++bar)
        {
            const unsigned strokes = turned(figure(phrases(g) ? static_cast<int>(bar) : kStill), kKitCycle, rotate);
            all |= strokes;
            room.beat[bar] |= unturned(strokes, self.rotate);
        }
        return all;
    };
    std::size_t i = 0;
    for (const auto& g : tracks)
    {
        const auto at = i++;
        const auto bit = 1u << at;
        const bool printed = (steps.printed & bit) != 0;
        if (g.enabled && g.drums && ! printed && at != listener && g.route != 1)
        {
            compare(g, add(g, g.rotate & (kKitCycle - 1), [&](int bar) { return machineBeat(g, next, bar); }),
                    true);
            kick = back = true;
            continue;
        }
        const auto role = checked(g.role > Auto ? g.role : g.sampleRole);
        if (at == listener || (g.enabled && g.drums) || role == Closed || role == Shaker ||
            (role == Techno && at > listener)) // the first of two leads
            continue;
        const bool generated = g.plays() && g.route != 1 && ! printed;
        const int loop = steps.cycle[at];
        // Steps that are out of step with the bar still are in step with a track that loops as they do.
        const bool heard = ! (steps.loose & bit) || (loop && loop == steps.cycle[listener]);
        const bool both = g.route == 2 || (g.kit.keeps && g.kitCell); // the steps, and a rhythm beside them
        const unsigned written = (! generated || both) && heard ? unsigned{steps.any[at]} : 0u;
        const bool over = next && g.kit.morphs;
        const auto& voice = over ? g.kit.next : g.kit.now;
        const unsigned kept = over ? 0u : unsigned{g.kit.own};
        const unsigned cell = generated && ! voice.hits ? unsigned{cellBar(g, loop ? loop : kKitCycle)} : 0u;
        if (! written && ! cell && ! (generated && voice.hits))
            continue;
        const auto turnedBy = [&](unsigned strokes) { return turned(strokes, kKitCycle, g.rotate & (kKitCycle - 1)); };
        // Two of them never play on top of each other either.
        const bool beats = role == Kick || role == Snare || role == Clap || role == Techno;
        auto& to = beats ? room.beat : room.notes;
        unsigned moving = cell;
        for (std::size_t bar = 0; bar < to.size(); ++bar)
        {
            unsigned own = 0;
            if (generated && voice.hits)
            {
                const unsigned hits = voice.hits ^ (phrases(g) ? unsigned{voice.turns[bar]} : 0u);
                own = turnedBy(anyParted(g, hits & ~kept));
                moving |= own;
                own |= turnedBy(kept);
            }
            to[bar] |= unturned(own | cell | written, self.rotate);
            if (generated && g.feel >= style::kSoft && g.kit.ghosts) // its ghosts are heard too
                room.notes[bar] |= unturned(turnedBy(voice.soft), self.rotate);
        }
        if (beats)
        {
            room.still |= unturned(written | (generated ? turnedBy(kept) : 0u), self.rotate);
            if (generated)
                compare(g, moving, voice.hits != 0);
        }
        kick = kick || role == Kick;
        back = back || role == Snare || role == Clap;
    }
    if (! kick || ! back)
        add(self, 0, [&](int bar)
        {
            const int style = lineStyle(self), beat = lineBeat(self, next);
            const unsigned kicks = self.feel ? barOf(style::figure(style, beat, Kick), bar) : plainHits(Kick, false, 0);
            const unsigned backs = self.feel ? style::backbeat(style, beat, bar) : plainHits(Snare, false, 0);
            return (kick ? 0u : kicks) | (back ? 0u : backs);
        });
    if (! phrases(self)) // one bar plays against all of theirs
    {
        room.beat.fill(Room::all(room.beat));
        room.notes.fill(Room::all(room.notes));
    }
    room.apart = room.apart || room.beat[0] == 0xffffu;
    return room;
}
// One line of notes over the phrase, in one of the kit's two beats.
inline KitVoice notesVoice(const GenSpec& g, const Players& players, bool next, const Room* room = nullptr) noexcept
{
    const int style = lineStyle(g), beat = lineBeat(g, next);
    const auto line = lines::pick(g.role, style, beat, g.line);
    const auto placed = [&](int bar)
    {
        const auto at = static_cast<std::size_t>(bar);
        return makeRoom(lines::joined(line, bar, &lines::Bar::hits), lines::joined(line, bar, &lines::Bar::loud),
                        room->beat[at], room->notes[at]);
    };
    const auto figure = [&](int bar)
    {
        const auto strokes = lines::joined(line, bar, &lines::Bar::hits);
        if (room != nullptr)
            return placed(bar).hits;
        if (g.role != model::kit::Bass || ! lines::followsKick(style))
            return strokes;
        const unsigned kicks = players.any[model::kit::Kick]
                                   ? unsigned{players.any[model::kit::Kick]}
                               : g.feel ? unsigned{barOf(style::figure(style, beat, model::kit::Kick), bar)}
                                        : unsigned{plainHits(model::kit::Kick, false, 0)};
        return withKick(strokes, kicks);
    };
    KitVoice voice;
    voice.hits = figure(lineBar(g));
    if (room != nullptr && ! voice.hits) // no room for any of it: without a stroke the track's own cell would play
        voice.hits = std::max(style::gapIn(room->beat[0]), std::uint16_t{1});
    const bool turns = g.feel >= style::kPhrase && ! g.kitCell;
    if (turns)
        voice.turns = {0, static_cast<std::uint16_t>(voice.hits ^ figure(1)), 0,
                       static_cast<std::uint16_t>(voice.hits ^ figure(3))};
    for (const int bar : {0, 1, 3})
    {
        voice.soft |= lines::joined(line, bar, &lines::Bar::soft);
        voice.busy |= lines::joined(line, bar, &lines::Bar::busy);
    }
    voice.line = lines::joined(line, 0, &lines::Bar::loud);
    if (room != nullptr)
    {
        const auto first = placed(lineBar(g)), second = turns ? placed(1) : first;
        voice.line = static_cast<std::uint16_t>(first.loud | (second.loud & ~first.hits));
        voice.loud = turns ? placed(3).loud : first.loud;
        const unsigned free = ~unsigned{Room::all(room->beat)};
        voice.soft = static_cast<std::uint16_t>(voice.soft & free);
        voice.busy = static_cast<std::uint16_t>(voice.busy & free);
    }
    return voice;
}

// One beat of the kit. A second drum with the same role takes an alternate figure instead of doubling the first.
template <class Tracks>
inline void arrangeBeat(Tracks& tracks, const KitSteps& steps, bool anyWritten, unsigned present, std::uint32_t rhythm,
                        bool next) noexcept
{
    using namespace model::kit;
    unsigned occupied = 0;
    std::array<unsigned, Count> played{};
    const auto sing = [&](GenSpec& g, std::size_t at, const Players& players, const Room* room)
    {
        const bool to = next && g.kit.morphs;
        if (next && ! to)
            return;
        auto voice = notesVoice(g, players, to, room);
        if (g.kit.keeps && ! to && g.route != 2) // the player's steps are the line
        {
            g.kit.own = g.kitCell ? std::uint16_t{0} : unturned(steps.any[at], g.rotate);
            voice = {};
            voice.hits = g.kit.own;
        }
        if (g.kitCell)
            voice.hits = 0;
        (to ? g.kit.next : g.kit.now) = voice;
        g.kit.covers = false;
    };
    std::size_t i = 0;
    for (auto& g : tracks)
    {
        const auto at = i++;
        const auto role = checked(g.role);
        if (role == Techno) // once the others have their places
            continue;
        const bool to = next && g.kit.morphs;
        const int beat = to ? g.nextBeat : g.beat;
        const bool feels = g.feel && role > Auto;
        const auto players = g.mine && anyWritten ? playersAround(tracks, steps, at, next) : Players{};
        if (g.tonal())
        {
            sing(g, at, players, nullptr);
            continue;
        }
        const bool second = played[role] != 0 || players.any[role] != 0;
        // CLAVE also hears a rhythm the player wrote for the percussion.
        constexpr int kFewest = 3, kMost = 8;
        const int written = std::popcount(players.any[Perc]);
        const bool plays = ! rhythm && g.style == style::Clave && written >= kFewest && written <= kMost;
        const auto timeline = plays ? std::uint32_t{players.any[Perc]} : rhythm;
        const auto figure = [&](int bar)
        {
            const auto hits =
                feels ? styledHits(g, beat, second, present, timeline, bar) : plainHits(role, second, present);
            return players.all && ! second ? fitted(g, beat, hits, players, bar) : hits;
        };
        const auto& style = style::figure(g.style, beat, g.role);
        const bool phrases = feels && g.feel >= style::kPhrase && ! g.kitCell;
        KitVoice voice;
        if (g.kit.keeps && ! to && g.route != 2) // ADD fills the gaps between them with the beat
        {
            // The player's steps are the part. The generator only turns a phrase that comes back every bar.
            g.kit.own = g.kitCell || role <= Auto ? std::uint16_t{0} : unturned(steps.any[at], g.rotate);
            voice.hits = g.kit.own;
            if (phrases && steps.any[at] == steps.every[at])
                voice.turns[style::kPhraseBars - 1] = static_cast<std::uint16_t>(
                    figure(style::kPhraseBars - 1) & ~(style.a | style.b | g.kit.own) & style::on({12, 13, 14, 15}));
        }
        else if (role > Auto)
        {
            voice.hits = figure(kStill);
            if (phrases && ! second)
            {
                const auto turn = [&](int bar) { return static_cast<std::uint16_t>(voice.hits ^ figure(bar)); };
                voice.turns = {turn(0), turn(1), 0, turn(3)};
                voice.turns[2] = voice.turns[0]; // the first bar comes back: Figure::bar()
            }
            // With three or more drums in a role, give the extra voices one
            // answering stroke each. Prefer a gap in the kit, then in this role.
            const unsigned taken = played[role] | players.any[role];
            if (second && (taken & voice.hits))
            {
                const unsigned free = voice.hits & ~taken, all = occupied | players.all;
                voice.hits = players.any[role] && free ? static_cast<std::uint16_t>(free)
                             : all != 0xffffu          ? style::gapIn(all)
                             : taken != 0xffffu        ? style::gapIn(taken)
                                                       : voice.hits;
            }
        }
        if (feels)
        {
            const auto taken = static_cast<unsigned>(voice.hits | players.any[role]);
            const bool mine = g.kit.keeps || players.any[role] != 0;
            voice.soft = static_cast<std::uint16_t>(mine ? style.soft & ~taken : style.soft);
            voice.busy = static_cast<std::uint16_t>(mine ? style.busy & ~taken : style.busy);
            if (beat && (role == Snare || role == Clap))
                voice.loud = role == Clap && ! (present >> Snare & 1u) ? voice.hits
                                                                       : static_cast<std::uint16_t>(style.a | style.b);
            // The line is in steps of the bar, and the other parts were turned to this voice's own.
            const auto heard = [&](unsigned part)
            { return static_cast<std::uint16_t>(turned(part, kKitCycle, g.rotate & (kKitCycle - 1))); };
            const auto line = style::hatLine(g.style, beat);
            voice.line = g.style == style::Clave && timeline
                             ? (plays ? heard(timeline) : static_cast<std::uint16_t>(timeline))
                         : line && players.any[Kick] ? heard(players.any[Kick])
                                                     : line;
        }
        if (g.kitCell)
            voice.hits = 0;
        if (g.plays())
        {
            occupied |= voice.hits;
            played[role] |= voice.hits;
        }
        if (! next)
        {
            g.kit.now = voice;
            g.kit.ghosts = role <= Auto || ! second; // a track without a role never doubles another one
            // A voice that stands in for a missing one has nothing to do once the player wrote that part.
            const unsigned stood = role == Closed                  ? unsigned{players.any[Open]}
                                   : role == Snare || role == Clap ? unsigned{players.any[Snare]} | players.any[Clap]
                                                                   : unsigned{players.any[role]};
            g.kit.covers = ! g.kit.keeps && ! stood;
        }
        else if (to)
            g.kit.next = voice;
    }
    for (std::size_t at = 0; at < tracks.size(); ++at)
        if (auto& g = tracks[at]; g.role == Techno && ! g.drums)
        {
            const auto room = roomAround(tracks, steps, at, next);
            sing(g, at, {}, &room);
            g.kit.beats = static_cast<std::uint16_t>(g.kit.beats | Room::all(room.beat));
            g.kit.taken = static_cast<std::uint16_t>(g.kit.taken | Room::all(room.notes));
            g.kit.still = static_cast<std::uint16_t>(g.kit.still | room.still);
            g.kit.apart = g.kit.apart || room.apart;
        }
}

// NOTES: one harmony for the whole kit. The first CHORDS that plays leads, else BASS, else LEAD, else TECHNO. While
// none plays, a part with GEN OFF shows its own.
template <class Tracks> inline void shareTune(Tracks& tracks) noexcept
{
    using namespace model::kit;
    const GenSpec* leader = nullptr;
    unsigned parts = 0;
    const auto rank = [](Role role) { return role == Chords ? 3 : role == Bass ? 2 : role == Lead ? 1 : 0; };
    for (const auto& g : tracks)
        if (g.plays() && g.tonal())
        {
            if (leader == nullptr || rank(g.role) > rank(leader->role))
                leader = &g;
            parts |= 1u << (g.role - Bass);
        }
    const auto tuneOf = [parts](const GenSpec& g)
    {
        harmony::Tune tune;
        tune.style = static_cast<std::uint8_t>(lineStyle(g));
        tune.beat = static_cast<std::uint8_t>(lineBeat(g, false));
        tune.nextBeat = static_cast<std::uint8_t>(lineBeat(g, true));
        tune.morph = g.morph;
        tune.travel = g.travel;
        tune.morphs = g.feel && tune.nextBeat != tune.beat;
        tune.key = g.key;
        tune.scale = g.scale;
        tune.chords = g.chords;
        tune.parts = static_cast<std::uint8_t>(parts);
        return tune;
    };
    const auto tune = leader != nullptr ? tuneOf(*leader) : harmony::Tune{};
    for (auto& g : tracks)
        if (g.tonal())
            g.kit.tune = leader != nullptr ? tune : tuneOf(g);
}

// Compose only when kit membership, the style or the player's steps change. Preserve the user's CELL, ROTATE, PART and
// clock. `steps` are the pattern's own strokes, for the tracks with MY PARTS.
template <class Tracks> inline void arrangeKit(Tracks& tracks, const KitSteps& steps = {}) noexcept
{
    using namespace model::kit;
    unsigned present = 0;
    std::uint32_t timeline = 0; // the first sixteen-step rhythm that plays for itself
    bool morphs = false, machine = false;
    std::size_t i = 0;
    for (auto& g : tracks)
    {
        const auto at = i++;
        const bool printed = (steps.printed >> at & 1u) != 0;
        g.kit = {};
        g.kit.keeps = g.plays() && g.mine && g.route != 1 && ! printed && steps.any[at] != 0;
        g.kit.morphs = g.feel && g.role > Auto && ! g.kitCell && (g.nextBeat != g.beat || g.kit.keeps);
        morphs = morphs || g.kit.morphs;
        machine = machine || (g.enabled && g.drums && morphWay(g) != 0);
        if (g.plays())
        {
            present |= 1u << checked(g.role);
            const auto* rhythm = timeline || (g.role && ! g.kitCell) ? nullptr : model::genRhythm(g.cell);
            if (rhythm != nullptr && rhythm->steps == base::kStepsPerBar)
                timeline = strokesOf(g);
        }
    }
    shareTune(tracks);
    const bool written = steps.any != decltype(steps.any){};
    arrangeBeat(tracks, steps, written, present, timeline, false);
    if (morphs || (machine && (present >> Techno & 1u) != 0)) // TECHNO hears both beats of a DRUM MACHINE
        arrangeBeat(tracks, steps, written, present, timeline, true);
}

struct GenDecision
{
    bool play = false;
    bool bare = false; // a hit the generator added on a step with no trigger of its own
    bool hit = false;  // the cell hits this step (whatever ROUTE does with it)
    bool kept = false; // MY PARTS: the player's own step, which plays as it was written
    bool option = false; // a timed rest the linked part can use, subject to live gates
    int velocity = 100;
    int ratchet = 0; // 0 = the track's retrigger; 2–8 = a burst on a bare hit
    int burst = 0;   // 2–8 when the chaos bursts this hit (bare or not); the caller decides who plays it
    int rollSpeed = -1; // native retrigger rate, -1 keeps the track speed
    int rollVelocity = 0;        // a rising roll starts this soft, 0 keeps the hit's own velocity
    std::int16_t rollSample = 0; // keep the source voltage while a note waits to sound
    std::uint8_t rollShape = 0; // timing and velocity of the individual strokes
    int drift = 0;   // DRIFT plus GROOVE, in kGenDriftUnits (negative = early)
};

struct GenChaos
{
    int stepped = 0;      // −1000…1000 raw stepped sample
    int woggled = 0;      // −1000…1000 slewed + disturbed sample
    int hitDelta = 0;     // signed shift applied to hits
    int rotDelta = 0;     // signed shift applied to rotate
    int velocity = 100;   // 1…127 velocity driven by INPUT
    int burstRatchet = 0; // 0 = no burst; 2–8 = burst count when stepped is hot
    bool clockEdge = false;
};

// FREE RATE's period in sixteenths at `bpm`: a woggle at `hz` changes that often, whatever the tempo.
inline float freePeriod(int freeRate, double bpm) noexcept
{
    const int last = static_cast<int>(model::kGenFreeHz.size()) - 1;
    const float hz = model::kGenFreeHz[static_cast<std::size_t>(std::clamp(freeRate, 0, last))];
    const double sixteenthsPerSecond = std::clamp(bpm, 20.0, 999.0) / 15.0;
    return static_cast<float>(sixteenthsPerSecond / static_cast<double>(hz));
}

inline constexpr int kGenRates = 6;
inline constexpr int kGenRateSteps[kGenRates] = {1, 2, 4, 16, 32, 64};

static_assert(
    []
    {
        for (const int period : kGenRateSteps)
            if (! std::has_single_bit(static_cast<unsigned>(period)))
                return false;
        return true;
    }());

// `bpm`: the tempo FREE RATE plays at (GenSpec::freeSteps).
inline GenSpec specFrom(const model::GenerativeSettings& s, double bpm = 120.0) noexcept
{
    GenSpec g;
    g.enabled = s.enabled;
    g.role = model::kit::checked(s.kitRole);
    g.hits = static_cast<std::uint8_t>(std::clamp(s.hits, 0, 32));
    g.length = static_cast<std::uint8_t>(std::clamp(s.length, 0, 32));
    g.rotate = static_cast<std::uint8_t>(std::clamp(s.rotate, 0, 31));
    g.part = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.part), 0, 3));
    g.woggle = static_cast<std::uint8_t>(std::clamp(s.woggle, 0, 100));
    g.rate = static_cast<std::uint8_t>(std::clamp(s.rate, 0, kGenRates - 1));
    g.smooth = static_cast<std::uint8_t>(std::clamp(s.smooth, 0, 100));
    g.disturb = static_cast<std::uint8_t>(std::clamp(s.disturb, 0, 100));
    g.burst = static_cast<std::uint8_t>(std::clamp(s.burst, 0, 100));
    g.route = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.route), 0, 2));
    g.seed = static_cast<std::uint8_t>(std::clamp(s.seed, 0, 16));
    g.cell = static_cast<std::uint8_t>(std::clamp(s.cell, 0, model::kGenCells - 1));
    g.dest = static_cast<std::uint8_t>((s.toHits ? kGenToHits : 0) | (s.toRotate ? kGenToRotate : 0) |
                                       (s.toVel ? kGenToVel : 0));
    g.input = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.input), 0, 1));
    g.drift = static_cast<std::uint8_t>(std::clamp(s.drift, 0, 100));
    g.clock = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.clock), 0, 1));
    g.freeRate = static_cast<std::uint8_t>(std::clamp(s.freeRate, 0, static_cast<int>(model::kGenFreeHz.size()) - 1));
    g.groove = s.groove;
    g.kitCell = s.kitCell;
    g.fixed = s.fixed;
    g.activity = static_cast<std::uint8_t>(std::clamp(s.activity, 0, 100));
    g.pocket = static_cast<std::int8_t>(std::clamp(s.pocket, -24, 24));
    g.maxCount = static_cast<std::uint8_t>(std::clamp(s.maxCount, 1, 4));
    g.response = static_cast<std::uint8_t>(std::clamp(s.response, 0, 100));
    g.listen = static_cast<std::uint8_t>(std::clamp(s.listen, 0, 16));
    g.relation = static_cast<std::uint8_t>(std::clamp(s.relation, 0, 3));
    g.phrase = static_cast<std::uint8_t>(std::clamp(s.phrase, 0, 255));
    g.balance = static_cast<std::uint8_t>(std::clamp(s.balance, 0, 100));
    g.pins = static_cast<std::uint16_t>(std::clamp(s.pins, 0, 65535));
    g.rests = static_cast<std::uint16_t>(std::clamp(s.rests, 0, 65535));
    g.hitDepth = static_cast<std::uint8_t>(std::clamp(s.hitDepth, 0, 100));
    g.turnDepth = static_cast<std::uint8_t>(std::clamp(s.turnDepth, 0, 100));
    g.velDepth = static_cast<std::uint8_t>(std::clamp(s.velDepth, 0, 100));
    g.amount = static_cast<std::uint8_t>(std::clamp(s.feel, 0, 100));
    g.phraseReact = s.phraseReact;
    g.beat = static_cast<std::uint8_t>(std::clamp(s.beat, 0, model::kGenBeatPicks - 1));
    g.nextBeat = static_cast<std::uint8_t>(std::clamp(s.nextBeat, 0, model::kGenBeatPicks - 1));
    g.morph = static_cast<std::uint8_t>(std::clamp(s.morph, 0, 100));
    g.travel = static_cast<std::uint8_t>(std::clamp(s.travel, 0, static_cast<int>(model::kGenTravels.size()) - 1));
    g.mine = s.mine;
    g.style = static_cast<std::uint8_t>(std::clamp(s.style, 0, static_cast<int>(model::kGenStyles.size()) - 1));
    g.refeel();
    g.retimePocket(bpm);
    g.roll = static_cast<std::uint8_t>(std::clamp(s.roll, 0, 100));
    g.freeSteps = freePeriod(g.freeRate, bpm);
    g.key = static_cast<std::uint8_t>(std::clamp(s.key, 0, static_cast<int>(model::kGenKeys.size()) - 1));
    g.scale = static_cast<std::uint8_t>(std::clamp(s.scale, 0, model::scales::kScales));
    for (std::size_t i = 0; i < g.chords.size(); ++i)
        g.chords[i] = std::min<std::uint8_t>(s.chords[i], model::kGenDegrees);
    g.octave = static_cast<std::int8_t>(std::clamp(s.octave, -model::kGenOctaves, model::kGenOctaves));
    g.noteLength = static_cast<std::uint8_t>(std::clamp(s.noteLength, 0, 100));
    g.motion = static_cast<std::uint8_t>(std::clamp(s.motion, 0, 100));
    g.tones = static_cast<std::uint8_t>(std::clamp(s.tones, 0, static_cast<int>(model::kGenTones.size()) - 1));
    g.line = static_cast<std::uint8_t>(std::clamp(s.line, 0, model::kGenLines - 1));
    g.sampleKey = static_cast<std::uint8_t>(std::clamp(s.sampleKey, 0, static_cast<int>(model::kGenKeys.size()) - 1));
    return g;
}

// True when the woggle runs at FREE RATE (CLOCK FREE).
constexpr bool freeClock(const GenSpec& spec) noexcept
{
    return spec.clock == static_cast<std::uint8_t>(model::GenClockMode::Free);
}

// The woggle's period, in sixteenths: RATE's note value (SYNC), or FREE RATE at the tempo (FREE).
inline double wogglePeriod(const GenSpec& spec) noexcept
{
    if (freeClock(spec))
        return std::clamp(static_cast<double>(spec.freeSteps), 1.0 / 64, 4096.0);
    return kGenRateSteps[spec.rate < kGenRates ? spec.rate : kGenRates - 1];
}

constexpr bool grooves(const GenSpec& spec) noexcept
{
    return spec.groove && spec.woggle != 0;
}

// True when WOGGLE changes which steps the cell hits: VEL alone leaves the rhythm still.
constexpr bool movesCell(const GenSpec& spec) noexcept
{
    return ! spec.groove && spec.woggle != 0 && (spec.dest & (kGenToHits | kGenToRotate)) != 0;
}

// The playback scan and recording suppression must cover the same window in track steps.
// WOGGLE's groove, GROOVE and DRIFT are independent and add up.
constexpr double timingReach(const GenSpec& spec) noexcept
{
    if (spec.drums)
        return spec.drift != 0 ? 0.5 : 0.0; // the written notes beside the kit (decide())
    return (grooves(spec) ? static_cast<double>(kGenGrooveReach) / kGenDriftUnits : 0.0) +
           (spec.feel != 0 ? static_cast<double>(kGenFeelReach) / kGenDriftUnits : 0.0) +
           (spec.drift != 0 || spec.pocket != 0 ? 0.5 : 0.0);
}

// The most a track on the pattern's own grid can play ahead of a step, in OFF SET units: DRIFT, POCKET and GROOVE can
// all pull a note forward, KIT GROOVE only holds one back.
constexpr int mostEarly(const GenSpec& spec) noexcept
{
    const int units = (grooves(spec) ? kGenGrooveReach : 0) +
                      (spec.drift != 0 ? kGenDriftReach : std::clamp<int>(-spec.pocketUnits, 0, kGenDriftReach));
    return (units + kGenDriftPerOffset - 1) / kGenDriftPerOffset;
}
constexpr bool timesOffGrid(const GenSpec& spec) noexcept
{
    return spec.decides() && timingReach(spec) != 0.0;
}

// The 16th sounding at `heardPpq` since the run began at `runStartPpq`.
inline long long masterStep(double heardPpq, double runStartPpq) noexcept
{
    const double steps = (heardPpq - runStartPpq) / model::musictime::kQuartersPerStep;
    return static_cast<long long>(std::floor(steps + 1e-9));
}

// Keep every grid point distinct, including triplets and 1/32. Wogglebug still reads the nearest
// transport sixteenth. RANDOM uses the finer grid and delays its draws in track steps.
struct GenClock
{
    static constexpr int kTicks = 24; // per sixteenth, as in STEP PROBABILITY
    long long tick = 0;
    int stride = kTicks;

    static GenClock at(double sinceRun, double step = model::musictime::kQuartersPerStep) noexcept
    {
        constexpr double scale = kTicks / model::musictime::kQuartersPerStep;
        return {std::llround(sinceRun * scale), static_cast<int>(std::lround(step * scale))};
    }

    GenClock advance(int steps) const noexcept { return {tick + static_cast<long long>(steps) * stride, stride}; }
    // Which step of its own grid it is, counted from the start of the run.
    long long index() const noexcept
    {
        constexpr long long kWord = 0xffffffffLL; // the unit divides 32 bits, and by a constant, much faster than 64
        if (tick < 0 || tick > kWord || stride < 1)
            return base::floorDivNear(tick, static_cast<std::int64_t>(std::max(1, stride)));
        const auto at = static_cast<std::uint32_t>(tick);
        return stride == kTicks ? at / static_cast<std::uint32_t>(kTicks) : at / static_cast<std::uint32_t>(stride);
    }
    long long sixteenth() const noexcept { return (tick + (tick < 0 ? -kTicks / 2 : kTicks / 2)) / kTicks; }
};
static_assert(offsetFrom(kGenDriftUnits, GenClock::kTicks) == model::musictime::kOffsetsPerStep);

// A phrase follows the transport even when the lane loops before beat four.
inline constexpr int kBeatTicks = 4 * GenClock::kTicks;
inline constexpr int kBarTicks = 4 * kBeatTicks;

// Whole beats or bars since the run began. It stays below 2^32 ticks for months, which divides without a library call.
template <int Ticks> constexpr long long wholeIn(GenClock clock) noexcept
{
    if (clock.tick >= 0 && clock.tick <= std::numeric_limits<std::uint32_t>::max())
        return static_cast<std::uint32_t>(clock.tick) / std::uint32_t{Ticks};
    return base::floorDivNear(clock.tick, Ticks);
}
constexpr long long beatOf(GenClock clock) noexcept
{
    return wholeIn<kBeatTicks>(clock);
}
constexpr long long barOf(GenClock clock) noexcept
{
    return wholeIn<kBarTicks>(clock);
}

// The bar of a four-bar phrase.
constexpr int phraseBar(GenClock clock) noexcept
{
    return static_cast<int>(barOf(clock) & 3);
}

// How far the kit is on its way from BEAT to MORPH TO.
constexpr int morphAt(const GenSpec& g, GenClock clock) noexcept
{
    if (! g.travel)
        return g.morph;
    return style::kTravel[g.travel][static_cast<std::uint32_t>(barOf(clock)) % style::kTravelBars];
}
// The steps of the bar where a role plays the second beat already.
constexpr std::uint16_t crossedAt(const GenSpec& g, model::kit::Role role, GenClock clock) noexcept
{
    return g.kit.morphs ? style::crossed(role, morphAt(g, clock)) : style::kNoSteps;
}

// On the way to the other beat the kick and the backbeat go over at steps of their own, and may land on a stroke of
// TECHNO that was placed around them. These steps it leaves out.
constexpr std::uint16_t contested(const GenSpec& g, GenClock clock) noexcept
{
    using namespace model::kit;
    if (g.role != Techno)
        return 0;
    if (g.kit.apart)
        return g.kit.beats;
    if (! g.kit.morphs)
        return 0;
    const int morph = morphAt(g, clock);
    const unsigned over = style::crossed(Techno, morph);
    const auto others = [&](Role role) { return over ^ unturned(style::crossed(role, morph), g.rotate); };
    return static_cast<std::uint16_t>(g.kit.beats & (others(Kick) | others(Snare)));
}
// What a kit voice plays in the bar the clock is in, with the steps the player wrote (`part`), and those steps alone.
struct KitBar
{
    std::uint16_t part = 0, own = 0;
};
inline KitBar kitBar(const GenSpec& g, GenClock clock) noexcept
{
    const int bar = g.converses() ? phraseBar(clock) : kStill;
    const auto of = [bar](const KitVoice& voice)
    {
        return bar == kStill ? voice.hits
                             : static_cast<std::uint16_t>(voice.hits ^ voice.turns[static_cast<std::size_t>(bar)]);
    };
    const auto now = of(g.kit.now);
    const unsigned leaves = contested(g, clock);
    if (! g.kit.morphs)
        return {static_cast<std::uint16_t>(now & ~leaves), g.kit.own};
    const auto over = crossedAt(g, g.role, clock);
    const auto own = static_cast<std::uint16_t>(g.kit.own & ~over);
    const auto part = style::blend(now, of(g.kit.next), over);
    return {static_cast<std::uint16_t>(part & ~(leaves & ~own)), own};
}
// The strokes the generator brings itself.
inline std::uint16_t kitStrokes(const GenSpec& g, GenClock clock) noexcept
{
    const auto bar = kitBar(g, clock);
    return static_cast<std::uint16_t>(bar.part & ~bar.own);
}
// Another role's figure in that bar, and the backbeat it keeps.
template <class Read>
inline std::uint16_t inBeats(const GenSpec& g, model::kit::Role role, GenClock clock, Read read) noexcept
{
    const int bar = g.converses() ? phraseBar(clock) : kStill;
    const std::uint16_t now = read(g.beat, bar);
    return g.kit.morphs ? style::blend(now, read(g.nextBeat, bar), crossedAt(g, role, clock)) : now;
}
inline std::uint16_t figureStrokes(const GenSpec& g, model::kit::Role role, GenClock clock) noexcept
{
    return inBeats(g, role, clock, [&](int beat, int bar) { return barOf(style::figure(g.style, beat, role), bar); });
}
inline std::uint16_t backbeatStrokes(const GenSpec& g, GenClock clock) noexcept
{
    return inBeats(g, model::kit::Snare, clock, [&](int beat, int bar) { return style::backbeat(g.style, beat, bar); });
}
// One of the marks a voice carries for its strokes (KitVoice), from the beat each step belongs to.
inline std::uint16_t marks(const GenSpec& g, std::uint16_t KitVoice::*which, GenClock clock) noexcept
{
    return g.kit.morphs ? style::blend(g.kit.now.*which, g.kit.next.*which, crossedAt(g, g.role, clock))
                        : g.kit.now.*which;
}

// The audible transport snapshot. CONTINUE can put the start of the pass before the run boundary.
struct GenPosition
{
    double heard = 0, runStart = 0, phaseOrigin = 0, patternStart = 0;
    std::uint64_t seed = 0, starts = 0;
    long long patternPass = 0;

    // A track cycle can straddle the master pattern boundary.
    long long passAt(GenClock point, int length, int conditionLength = 0) const noexcept
    {
        const auto start = GenClock::at(patternStart - runStart);
        const int passes = model::trackloop::conditionPasses(length, conditionLength);
        const int ticks = (std::max(1, length) / passes) * GenClock::kTicks;
        return patternPass * passes + base::floorDivNear(point.tick - start.tick, ticks);
    }

    // First grid point of the current track cycle. Preview and writing must use the same origin as emitGrid.
    // An odd-length loop swaps the swung and straight positions on alternate cycles within a segment.
    GenClock cycle(const model::trackloop::Grid& g, model::PhaseReset reset, bool* oddStart = nullptr) const noexcept
    {
        if (oddStart != nullptr)
            *oddStart = false;
        if (! g.independent)
            return GenClock::at(patternStart - runStart);
        double origin = reset == model::PhaseReset::Pattern ? patternStart : phaseOrigin;
        if (g.period > 0 && reset != model::PhaseReset::Pattern)
            origin += std::floor(std::max(0.0, heard - origin) / g.period + 1e-9) * g.period;
        const auto k = static_cast<long long>(std::max(0.0, heard - origin) / g.step + 1e-6);
        const auto first = k - g.cyclePoint(k);
        if (oddStart != nullptr)
            *oddStart = (first & 1) != 0;
        return GenClock::at(origin - runStart + static_cast<double>(first) * g.step, g.step);
    }

    GenClock cycle(int length, model::trackloop::Loop loop, model::TrackRate rate, model::PhaseReset reset,
                   bool* oddStart = nullptr) const noexcept
    {
        return cycle(model::trackloop::gridOf(length, loop.start, loop.length, rate, reset), reset, oddStart);
    }
};

namespace detail
{
constexpr int wrap(int value, int length) noexcept
{
    if (length <= 1)
        return 0;
    if ((length & (length - 1)) == 0)
        return value & (length - 1);
    int m = base::modNear(value, length);
    return m < 0 ? m + length : m;
}

inline std::uint64_t mix64(std::uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Fold four base-65536 digits modulo 2001 before taking the remainder.
// Each coefficient is below 2001, so the sum fits in a 32-bit word.
constexpr unsigned foldedDraw(std::uint64_t h) noexcept
{
    constexpr unsigned base = 65536u % 2001u;
    constexpr unsigned square = base * base % 2001u;
    constexpr unsigned cube = square * base % 2001u;
    const auto lo = static_cast<unsigned>(h);
    const auto hi = static_cast<unsigned>(h >> 32);
    return (lo & 0xffffu) + (lo >> 16) * base + (hi & 0xffffu) * square + (hi >> 16) * cube;
}

inline int bipolar(std::uint64_t h) noexcept
{
    if constexpr (sizeof(std::size_t) == 4) // avoid a 64-bit divide on the unit
        return static_cast<int>(foldedDraw(h) % 2001u) - 1000;
    return static_cast<int>(h % 2001ull) - 1000; // −1000…1000
}

// The draw for `key`. Only SEED LINK hears the session seed and the transport starts; SEED 1–16 ignores both, so it
// repeats on every PLAY, after a reload and offline.
inline std::uint64_t draw(std::uint8_t streamSeed, std::uint64_t seed, std::uint64_t starts, std::uint64_t key) noexcept
{
    if (streamSeed != 0)
        seed = starts = 0;
    return mix64(seed ^ mix64(starts ^ mix64(key)));
}
} // namespace detail

// True when step `index` of a cell of `steps` is a hit of `part` (0 body, 1 echo, 2 ghost, 3 half).
inline bool genHit(int hits, int steps, int rotate, int part, int index) noexcept
{
    if (steps < 1)
        return false;
    // Only one point is needed. Evaluate the same Euclidean test directly at its rotated index.
    const int mode = part & 3;
    const int k = std::clamp(hits, 0, steps);
    const int count = mode == 3 ? k / 2 : k;
    if (count == 0 || count == steps)
        return count == steps && mode != 2;
    const int at = detail::wrap(index - rotate - (mode == 1 ? steps / 2 : 0), steps);
    const int product = at * count;
    const int remainder = (steps & (steps - 1)) == 0 ? product & (steps - 1) : product % steps;
    const bool hit = remainder < count;
    return mode == 2 ? ! hit : hit;
}

namespace detail
{
// The woggle's draw for bucket `index` (salt 0: the stepped sample; 0xD15B0B: DISTURB's kick): −1000…1000.
inline int woggleSample(const GenSpec& spec, long long index, std::uint64_t salt, std::uint64_t seed,
                        std::uint64_t starts) noexcept
{
    const auto key = static_cast<std::uint64_t>(index) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ salt;
    return bipolar(draw(spec.seed, seed, starts, key));
}

// `value` (−1000…1000) at `amount` (0–100) of `swing`, rounded, so a moderate depth still reaches the cell. The divisor
// is the full-scale product 1000 × 100.
constexpr int scaled(int value, int amount, int swing) noexcept
{
    // DRIFT is the widest excursion (1000 × 100 × 480). The combined
    // accent uses up to 30000 × 100 × 1. Both fit a signed word on ARM.
    const int num = value * amount * swing;
    constexpr int den = 100000;
    return (num + (num >= 0 ? den / 2 : -den / 2)) / den;
}

// The raw draws of one woggle bucket. Neighbouring steps share a bucket, so a caller that reads the woggle at many
// steps of one spec, seed and run keeps one of these and draws each bucket once. The values are the same either way.
struct WoggleDraws
{
    long long bucket = std::numeric_limits<long long>::min();
    int next = 0, prev = 0, disturb = 0;
};

// The woggle's voltage at `clock`, before any destination. `steppedOnly` leaves out the woggled value; such a pass
// never shares its draw cache with a full one.
inline GenChaos voltageAt(const GenSpec& spec, long long clock, std::uint64_t seed, std::uint64_t starts,
                          WoggleDraws* draws, bool steppedOnly = false) noexcept
{
    GenChaos c;
    const auto sample = [&](long long index, std::uint64_t salt) noexcept {
        return detail::woggleSample(spec, index, salt, seed, starts);
    };
    long long bucket = 0;
    int period = 1, pos = 0, shift = 0;
    double freeLen = 0.0, freeAt = 0.0; // FREE: the period and how far into it, 0–1
    if (freeClock(spec))
    {
        freeLen = wogglePeriod(spec);
        const double cycles = base::toDouble(clock) / freeLen;
        const double b = std::floor(cycles);
        bucket = static_cast<long long>(b);
        freeAt = cycles - b;
        c.clockEdge = std::floor(base::toDouble(clock - 1) / freeLen) != b;
    }
    else
    {
        period = kGenRateSteps[spec.rate < kGenRates ? spec.rate : kGenRates - 1];
        // All clock divisions are powers of two. Signed right shift rounds down, including before a restart.
        shift = std::countr_zero(static_cast<unsigned>(period));
        bucket = clock >> shift;
        pos = static_cast<int>(clock - bucket * period);
        c.clockEdge = pos == 0;
    }
    WoggleDraws local;
    WoggleDraws& b = draws != nullptr ? *draws : local;
    if (steppedOnly)
    {
        if (b.bucket != bucket)
        {
            b.next = sample(bucket + 1, 0);
            b.bucket = bucket;
        }
        c.stepped = b.next;
        return c;
    }
    const bool slews = (freeLen > 0.0 ? freeLen > 1.0 : period > 1) && spec.smooth != 0;
    if (b.bucket != bucket)
    {
        // A step's next sample is the following bucket's previous one, so walking the clock reuses one draw.
        const bool after = b.bucket != std::numeric_limits<long long>::min() && b.bucket == bucket - 1;
        const bool before = b.bucket == bucket + 1;
        const int known = after ? b.next : before && slews ? b.prev : 0;
        b.next = before && slews ? known : sample(bucket + 1, 0);
        b.prev = slews ? (after ? known : sample(bucket, 0)) : 0;
        b.disturb = spec.disturb != 0 ? sample(bucket, 0xD15B0B) : 0;
        b.bucket = bucket;
    }
    const int next = b.next;
    int w = next;
    if (slews)
    {
        const int prev = b.prev;
        // Signed division truncates toward zero, including on a falling edge.
        const int delta = (next - prev) * pos;
        const int slewed = prev + (freeLen > 0.0 ? static_cast<int>((next - prev) * freeAt)
                                                 : (delta + (delta < 0 ? period - 1 : 0)) >> shift);
        w = slewed + (next - slewed) * (100 - spec.smooth) / 100;
    }
    if (spec.disturb != 0)
        w += (b.disturb - w) * static_cast<int>(spec.disturb) / 100;
    c.stepped = next;
    c.woggled = w;
    return c;
}

constexpr int inputOf(const GenSpec& spec, const GenChaos& c) noexcept
{
    return spec.input == static_cast<std::uint8_t>(model::GenInput::Stepped) ? c.stepped : c.woggled;
}

inline void patchNote(GenChaos& c, const GenSpec& spec, int n) noexcept
{
    const int depth = spec.woggle;
    const int in = inputOf(spec, c);
    const int hitSwing = std::max(1, n / 4);
    const int rotSwing = std::max(1, n / 2);
    const int dest = spec.groove ? 0 : spec.dest;
    const auto amount = [depth](int level) { return (level * depth + 50) / 100; };
    c.hitDelta = (dest & kGenToHits) != 0 ? scaled(in, amount(spec.hitDepth), hitSwing) : 0;
    c.rotDelta = (dest & kGenToRotate) != 0 ? scaled(in, amount(spec.turnDepth), rotSwing) : 0;
    if ((dest & kGenToVel) != 0 && depth > 0)
    {
        const int unit = (in + 1000) / 2; // 0…1000
        c.velocity = 100 + (unit * 87 / 1000 - 60) * amount(spec.velDepth) / 100;
    }
    if (spec.burst > 0 && spec.roll == 0)
    {
        const int hot = (c.stepped + 1000) / 2;
        if (hot * 100 > (100 - static_cast<int>(spec.burst)) * 1000)
            c.burstRatchet = std::clamp(2 + (spec.burst * hot * 6 + 50000) / 100000, 2, 8); // 2 … 8 at BURST 100
    }
}
} // namespace detail

// Clocked Wogglebug sample at transport 16th `clock` for a cell of `steps` steps. `draws`, when given, must only ever
// see this spec, seed and starts.
inline GenChaos woggleAt(const GenSpec& spec, int steps, long long clock, std::uint64_t seed, std::uint64_t starts,
                         detail::WoggleDraws* draws = nullptr) noexcept
{
    const int n = std::clamp(steps, 1, 128);
    auto c = detail::voltageAt(spec, clock, seed, starts, draws);
    detail::patchNote(c, spec, n);
    return c;
}

// DRIFT's woggle: a voltage that never stops moving, like the Wogglebug's woggle output. At each clock edge (RATE, or
// FREE RATE) it heads for a new level, the stepped sample pulled toward DISTURB's kick as on the woggled trace, and
// gets there as a struck spring does: it overshoots by about a quarter, rings and settles. SMOOTH sets how fast: at 0
// it lands within a few hundredths of a period (close to the stepped trace); at 100 it is still on its way when the
// next edge comes, so it wanders and never sits still. Read at any time since the run began, between steps too:
// −1000…1000.
inline int driftWave(const GenSpec& spec, double sixteenths, std::uint64_t seed, std::uint64_t starts) noexcept
{
    constexpr double zeta = 0.4;                         // damping: about 25 % overshoot
    const double ring = std::sqrt(1.0 - zeta * zeta);
    const double period = wogglePeriod(spec);
    const double tau = period * (0.06 + 1.44 * static_cast<double>(spec.smooth) / 100.0); // how fast the ring dies
    const double omega = ring / (zeta * tau);            // the ring's angular speed, per sixteenth
    const double lean = zeta / ring;
    // Every edge is a step response that has died to e^−7 (under 0.1 %) after 7 τ: the edges before then have settled.
    const int edges = std::clamp(static_cast<int>(std::ceil(7.0 * tau / period)) + 1, 2, 16);
    const double b = std::floor(sixteenths / period);
    const auto j = static_cast<long long>(b);
    const double since = sixteenths - b * period; // since the latest edge
    const auto level = [&](long long k) noexcept {
        int v = detail::woggleSample(spec, k + 1, 0, seed, starts);
        if (spec.disturb != 0)
            v += (detail::woggleSample(spec, k, 0xD15B0B, seed, starts) - v) * static_cast<int>(spec.disturb) / 100;
        return v;
    };
    // y = L(j) − Σ (L(k) − L(k − 1)) e^(−t/τ) (cos ωt + lean · sin ωt), t the time since edge k: each edge's step
    // response, walked back one period at a time by turning and shrinking one phasor.
    double decay = std::exp(-since / tau), cs = std::cos(omega * since), sn = std::sin(omega * since);
    const double shrink = std::exp(-period / tau);
    const double turnCos = std::cos(omega * period), turnSin = std::sin(omega * period);
    int upper = level(j);
    double y = upper;
    for (int e = 0; e < edges; ++e)
    {
        const int lower = level(j - e - 1);
        y -= static_cast<double>(upper - lower) * decay * (cs + lean * sn);
        upper = lower;
        const double nc = cs * turnCos - sn * turnSin;
        sn = sn * turnCos + cs * turnSin;
        cs = nc;
        decay *= shrink;
    }
    return static_cast<int>(std::clamp(std::lround(y), -1000L, 1000L));
}

// How far DRIFT times a step whose grid point is `clock`, in kGenDriftUnits (±480, half a step, at DRIFT 100): the
// woggle's voltage at that moment, scaled by DRIFT alone (whatever WOGGLE and INPUT are).
inline int driftAt(const GenSpec& spec, GenClock clock, std::uint64_t seed, std::uint64_t starts) noexcept
{
    if (spec.drift == 0)
        return 0;
    const double at = static_cast<double>(clock.tick) / GenClock::kTicks;
    return detail::scaled(driftWave(spec, at, seed, starts), spec.drift, kGenDriftReach);
}

// Steps in the cell: a rhythm's own; else LENGTH, or the span (LENGTH 0).
inline int cellSteps(const GenSpec& spec, int span) noexcept
{
    if (spec.kit.now.hits != 0)
        return 16;
    if (const auto* r = model::genRhythm(spec.cell))
        return r->steps;
    return spec.length == 0 ? std::clamp(span, 1, 128) : std::clamp(static_cast<int>(spec.length), 1, 32);
}

// The 12/8 bells ride in threes, and so do the named rhythms of six and twenty-four steps. Every other cell counts in
// fours, along with the bar.
inline bool threes(const GenSpec& spec, int steps) noexcept
{
    constexpr int kBell = 12;
    return steps == kBell || ((steps == kBell / 2 || steps == 2 * kBell) && spec.kit.now.hits == 0 &&
                              model::genRhythm(spec.cell) != nullptr);
}

namespace detail
{
// Preserve the original draw on whole sixteenths. Subdivisions have their own salt.
inline bool chance(const GenSpec& spec, int hits, int steps, GenClock clock, std::uint64_t seed, std::uint64_t starts) noexcept
{
    if (steps < 1 || hits < 1)
        return false;
    if (hits >= steps)
        return true;
    const auto whole = base::floorDivNear(clock.tick, static_cast<std::int64_t>(GenClock::kTicks));
    const auto fraction = static_cast<std::uint64_t>(clock.tick - whole * GenClock::kTicks);
    const auto key = static_cast<std::uint64_t>(whole) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ (fraction << 56);
    const auto h = draw(spec.seed, seed, starts, key ^ 0x52A9D0Full);
    if ((steps & (steps - 1)) == 0)
        return (static_cast<int>(h) & (steps - 1)) < hits;
    return static_cast<int>(h % static_cast<std::uint64_t>(steps)) < hits;
}
} // namespace detail

// One optional checkpoint per track or preview pass. HALF needs the parity of the preceding RANDOM hits.
// Key it by the complete draw inputs, including the cell origin and track grid, so it is safe across edits,
// loops, seeks and changes of source. A cold lookup still gives the same answer from the clock alone.
struct RandomHalf
{
    GenSpec spec{};
    GenClock origin{};
    std::uint64_t seed = 0, starts = 0;
    int steps = 0, next = 0;
    bool keep = true;
};

// True when step `index` of the cell is a hit of `part`, with `hits` (EUCLID, RANDOM) and `rotate` already moved by
// the chaos. `clock` identifies the track grid point. Only RANDOM draws on it. Under
// SEED LINK every RANDOM track draws from one stream: give tracks their own SEED for independent chances.
inline bool cellHit(const GenSpec& spec, int hits, int steps, int rotate, int part, int index, GenClock clock,
                    std::uint64_t seed, std::uint64_t starts, RandomHalf* half = nullptr) noexcept
{
    if (steps < 1)
        return false;
    if (spec.kit.now.hits == 0 && spec.cell == model::kGenCellRandom)
    {
        const int k = std::clamp(hits, 0, steps);
        // ROTATE delays the draw, so a turned RANDOM track repeats another's hits `rotate` steps later.
        const auto draw = clock.advance(-rotate);
        if (part == 1)
            return detail::chance(spec, k, steps, draw.advance(-steps / 2), seed, starts);
        const bool body = detail::chance(spec, k, steps, draw, seed, starts);
        if (part == 2)
            return k > 0 && k < steps && ! body;
        if (part != 3 || (! body && half == nullptr))
            return body;

        // HALF keeps the first, third, ... BODY hit in this cell. In order, no history needs re-drawing.
        const int phase = detail::wrap(index, steps);
        if ((spec.woggle == 0 || spec.groove) && k == steps)
            return (phase & 1) == 0;
        const auto origin = clock.advance(-phase);
        int first = 0;
        bool keep = true;
        if (half != nullptr)
        {
            if (half->steps == steps && half->origin.tick == origin.tick && half->origin.stride == origin.stride &&
                half->seed == seed && half->starts == starts && half->spec == spec)
            {
                first = half->next;
                keep = half->keep;
            }
            else
                *half = {spec, origin, seed, starts, steps};
        }
        // A sparse GATE can skip straight to a rest. Defer filling that gap until a hit needs it.
        if (! body && first != phase)
            return false;
        if (first == phase + 1)
            return ! keep; // this BODY hit just toggled parity at the checkpoint
        // Offsets, swing and fade lookahead can visit a point twice or out of order. Toggling a hit
        // undoes it too. Use the shorter path from the checkpoint or the start of the cell.
        if (first - phase > phase)
        {
            first = 0;
            keep = true;
        }
        const bool moves = movesCell(spec); // else the earlier draws need no woggle
        detail::WoggleDraws draws;
        for (int i = std::min(first, phase); i < std::max(first, phase); ++i)
        {
            const auto prev = origin.advance(i);
            const auto c = moves ? woggleAt(spec, steps, prev.sixteenth(), seed, starts, &draws) : GenChaos {};
            if (detail::chance(spec, spec.hits + c.hitDelta, steps, prev.advance(-spec.rotate - c.rotDelta), seed, starts))
                keep = ! keep;
        }
        if (half != nullptr)
        {
            half->next = phase + 1;
            half->keep = keep != body;
        }
        return body && keep;
    }
    const auto* rhythm = model::genRhythm(spec.cell);
    if (rhythm == nullptr && spec.kit.now.hits == 0)
        return genHit(hits, steps, rotate, part, index);
    const auto mask = spec.kit.now.hits != 0 ? std::uint32_t{kitStrokes(spec, clock)} : rhythm->hits;
    const int at = detail::wrap(index - rotate, steps);
    const auto bit = [](int i) { return i < 32 ? std::uint32_t{1} << i : 0u; };
    const auto point = bit(at);
    const bool body = (mask & point) != 0;
    if ((part & 3) != 0 && spec.role == model::kit::Techno && (spec.kit.beats & point) != 0)
        return false; // the echo and the rests of its line still make room
    switch (part & 3)
    {
    case 1:
        return (mask & bit(detail::wrap(at - steps / 2, steps))) != 0;
    case 2:
        return ! body;
    case 3:
        return body && (std::popcount(mask & (point - 1)) & 1) == 0;
    default:
        return body;
    }
}

// Emphasise the pulse without drawing another random stream. The loop's first step and each cell
// start stay put. Group the 12/8 rhythms in threes, the other cells in fours. Between pulses the
// same INPUT that shades the accent pushes or pulls the note, by at most 1/8 of a track step.
struct Groove
{
    int velocity = 100;
    int timing = 0;
};

constexpr int grooveReach(int at, bool triple) noexcept
{
    if (at == 0)
        return 0;
    if (triple ? at % 3 == 0 : at % 4 == 0)
        return kGenGrooveReach / 4;
    return ! triple && at % 4 == 2 ? kGenGrooveReach / 2 : kGenGrooveReach;
}

inline Groove grooveAt(const GenSpec& spec, const GenChaos& c, int phase, int steps) noexcept
{
    const int at = detail::wrap(phase, steps);
    const bool triple = threes(spec, steps);
    const bool beat = triple ? at % 3 == 0 : at % 4 == 0;
    const bool backbeat = ((triple ? at / 3 : at / 4) & 1) != 0;
    const bool half = ! triple && at % 4 == 2;
    const bool skip = triple && at % 3 == 2;
    int accent = at == 0 ? 18 : beat ? 8 : half ? -6 : skip ? -10 : -18;
    const int in = detail::inputOf(spec, c);
    // Let the snare sit behind the hat on two and four. The kick leans into
    // the next count. Keep some of INPUT's movement on either side of each bias.
    using namespace model::kit;
    int timing = skip || (! triple && at % 4 == 1) ? 350 + in * 13 / 20 : in;
    if ((spec.role == Snare || spec.role == Clap) && beat && backbeat)
    {
        accent = 18;
        timing = 700 + in * 3 / 10;
    }
    else if (spec.role == Kick && ! beat)
    {
        accent = half ? 2 : -5;
        timing = -420 + in / 2;
    }
    else if (spec.role == Closed || spec.role == Open || spec.role == Shaker)
    {
        // A light downstroke and a brighter offbeat, or a ride skip in threes.
        accent = beat ? (backbeat ? 10 : -6) : half || skip ? 5 : -22;
        timing = beat ? -300 + in / 2 : (half || skip ? 300 : 500) + in / 2;
    }
    // One rounding after scaling the accent and its ±8 velocity variation. At depth 0 even a strong beat is 100.
    return {100 + detail::scaled(accent * 1000 + in * 8, (spec.woggle * spec.velDepth + 50) / 100, 1),
            detail::scaled(timing, spec.woggle, grooveReach(at, triple))};
}

// A rest is only a candidate. No extra draws or probability rolls are consumed.
// Keep explicit parts and moving patches under the player's control.
enum class KitOption { None, Cover, Answer, Pickup };
inline KitOption kitOption(const GenSpec& g, int phase, int span, GenClock clock) noexcept
{
    using namespace model::kit;
    if (! g.kit.now.hits || g.route == 1 || g.part || (! g.groove && g.woggle && g.dest))
        return KitOption::None;
    constexpr unsigned kCycleMask = 16u - 1; // one bit per pulse of the part
    const auto slot = static_cast<unsigned>(phase - g.rotate) & kCycleMask;
    const unsigned bit = 1u << slot, strokes = kitBar(g, clock).part;
    if (strokes & bit)
        return KitOption::None;
    // The spare voice can cover beats one and three, the backbeat or an absent open hat.
    if (! g.kit.covers)
    {
        // The player wrote this voice, with its rests.
    }
    else if (g.feel)
    {
        const unsigned cover = g.role == Kick     ? style::on({0})
                               : g.role == Closed ? figureStrokes(g, Open, clock)
                               : (g.role == Snare || g.role == Clap) && g.style != style::Clave
                                   ? backbeatStrokes(g, clock)
                                   : style::kNoSteps;
        if (bit & cover)
            return KitOption::Cover;
    }
    else if ((g.role == Kick && (bit & model::gencell::at({0, 8}))) ||
             ((g.role == Snare || g.role == Clap) && (bit & model::gencell::at({4, 12}))) ||
             (g.role == Closed && (bit & model::gencell::at({6, 14}))))
        return KitOption::Cover;
    if ((phase & 3) == 0 || span < 2 || (g.role != Perc && g.role != Shaker && g.role != Tom && g.role != Clap))
        return KitOption::None;
    // Answer one subdivision later. A hit on the last sixteenth of a beat
    // answers early instead, so the next downbeat is always left alone.
    if (strokes & (1u << ((slot - 1) & kCycleMask)))
        return KitOption::Answer;
    return (phase & 3) == 2 && phase + 1 < span && (strokes & (1u << ((slot + 1) & kCycleMask))) ? KitOption::Pickup
                                                                                                 : KitOption::None;
}

// The figure puts this clap right on the snare, as one bigger backbeat.
inline bool doublesSnare(const GenSpec& g, int phase, GenClock clock) noexcept
{
    using namespace model::kit;
    constexpr unsigned kCycleMask = 16u - 1;
    return g.feel && g.kit.now.hits && g.role == Clap &&
           (kitBar(g, clock).part & figureStrokes(g, Snare, clock)) >>
                   (static_cast<unsigned>(phase - g.rotate) & kCycleMask) &
               1;
}

enum class KitAction { Keep, Rest, Soften, Fill };
struct RollContext
{
    int before = 0, here = 0, after = 0;
    bool otherRoll = false;
    bool selfIncluded = false;
    int swing = 0;
    bool defer = false; // live playback resolves the accompaniment only at note emission
    KitAction action = KitAction::Keep;
};

// One rank per subdivision. Turning ACTIVITY adds notes without reshuffling the ones already chosen.
constexpr unsigned stepBit(int phase) noexcept
{
    return 1u << (static_cast<unsigned>(phase) % 16u);
}

constexpr int tickInBar(GenClock clock) noexcept
{
    if (clock.tick >= 0 && clock.tick <= std::numeric_limits<std::uint32_t>::max())
        return static_cast<int>(static_cast<std::uint32_t>(clock.tick) % std::uint32_t{kBarTicks});
    const int tick = static_cast<int>(clock.tick % kBarTicks);
    return tick < 0 ? tick + kBarTicks : tick;
}

// GROOVE's place in the bar. A 12/8 rhythm rides in threes, everything else in fours: the beats, the "and"
// between them, and the "e" and "a" on either side of it. Finer or triplet grids count as the inner stroke they are
// nearest to.
struct Feel
{
    int accent = 0; // percent, added to 100
    int timing = 0; // kGenDriftUnits, never early
};

inline style::Place feelPlace(const GenSpec& g, GenClock clock, int phase, int steps) noexcept
{
    if (threes(g, steps))
    {
        const int at = detail::wrap(phase, steps);
        return at == 0           ? style::One
               : at % 3 == 1     ? style::E
               : at % 3 == 2     ? style::A
               : at == steps / 2 ? style::Three
                                 : style::Back;
    }
    const int tick = tickInBar(clock), beat = tick / kBeatTicks, inside = tick % kBeatTicks;
    if (inside == 0)
        return beat == 0 ? style::One : beat == 2 ? style::Three : style::Back;
    return inside == kBeatTicks / 2 ? style::And : inside < kBeatTicks / 2 ? style::E : style::A;
}

// A named rhythm carries its own accents. A stroke on its first step is the strongest, one that rings before a long gap
// comes next, and one that runs straight into another leads up to it.
inline int strokeAccent(const RhythmStep& step) noexcept
{
    return step.at == 0       ? 16
           : step.after == 1  ? (step.before == 1 ? -10 : -16)
           : step.after >= 4  ? 12
           : step.after == 3  ? 8
           : step.before == 1 ? 6
                              : 0;
}

// The strokes of TECHNO's riff that leave its home note, or stay on it for longer, in the bar the clock is in.
inline std::uint16_t riffAccents(const GenSpec& g, GenClock clock) noexcept
{
    const bool turn = g.converses() && phraseBar(clock) == style::kPhraseBars - 1;
    return marks(g, turn ? &KitVoice::loud : &KitVoice::line, clock);
}
// They stand out of a quieter row, with or without GROOVE. In percent.
inline int pluckOf(const GenSpec& g, int phase, GenClock clock) noexcept
{
    constexpr int kAccent = 118, kPlain = 82;
    if (g.role != model::kit::Techno || ! g.tonal() || ! g.kit.now.hits)
        return 100;
    const auto stroke = static_cast<unsigned>(phase - g.rotate) % unsigned{kKitCycle};
    return riffAccents(g, clock) >> stroke & 1 ? kAccent : kPlain;
}

inline Feel feelAt(const GenSpec& g, GenClock clock, int phase, int steps) noexcept
{
    const auto part = style::partOf(g.voice());
    const auto& lean = style::kLean[g.style][part][feelPlace(g, clock, phase, steps)];
    const auto rhythm = rhythmStep(g, phase);
    int accent = rhythm.stroke ? strokeAccent(rhythm) : lean.accent;
    if (g.kit.now.hits && part == style::SnarePart && style::softSnares(g.style) &&
        (marks(g, &KitVoice::loud, clock) >> (static_cast<unsigned>(phase - g.rotate) % unsigned{kKitCycle}) & 1))
        accent = style::backAccent(g.style);
    if (g.kit.now.hits && (part == style::HatPart || part == style::DrumPart))
    {
        // The hats sing a line over their even strokes, and the last two beats of the phrase lift into the next.
        constexpr int kLift = 6;
        const int tick = tickInBar(clock);
        if (const auto line = part == style::HatPart ? marks(g, &KitVoice::line, clock) : style::kNoSteps)
            accent += (line >> (tick / GenClock::kTicks) & 1) ? style::kSung : style::kUnsung;
        if (tick >= kBarTicks / 2 && g.converses() && phraseBar(clock) == style::kPhraseBars - 1)
            accent += kLift;
    }
    if (g.role == model::kit::Techno)
        accent /= 2; // its riff has accents of its own: pluckOf()
    else if (g.kit.now.hits && g.tonal() &&
             (marks(g, &KitVoice::line, clock) >> (static_cast<unsigned>(phase - g.rotate) % unsigned{kKitCycle}) & 1))
        accent += style::kSung;
    // Triplets swing by themselves: only a trace of the style's delay is left on them.
    const int most = threes(g, steps) ? lean.late / 4 : lean.late;
    // Late by a share of a sixteenth, counted in the track's own steps like POCKET.
    const int late = (most * style::swingIn(g.style, g.feel) + 50) / 100 * GenClock::kTicks / std::max(1, clock.stride);
    return {(accent * g.feel + (accent < 0 ? -50 : 50)) / 100, std::min(late, kGenFeelReach)};
}

namespace detail
{
// The bar of the phrase a stroke belongs to, and its place there.
struct LineStep
{
    lines::Pick line{};
    int bar = 0, next = 0, step = 0;
    const lines::Bar& written() const noexcept { return line.at(bar, step); }
};
inline LineStep lineStep(const GenSpec& g, int phase, GenClock clock) noexcept
{
    constexpr unsigned kLast = base::kStepsPerBar - 1;
    // A rhythm of the track's own takes the notes of the line at the same place in the bar.
    const int step = g.kit.now.hits ? static_cast<int>(static_cast<unsigned>(phase - g.rotate) & kLast)
                                    : tickInBar(clock) / GenClock::kTicks;
    const bool over = (crossedAt(g, g.role, clock) >> step & 1) != 0;
    const bool phrases = g.feel >= style::kPhrase && ! g.fixed;
    const int bar = phrases ? phraseBar(clock) : lineBar(g);
    return {lines::pick(g.role, lineStyle(g), lineBeat(g, over), g.line), bar, phrases ? bar + 1 : bar, step};
}
} // namespace detail

// A soft stroke GROOVE adds where the voice rests: from the style on a kit figure, or just before the next stroke of a
// named rhythm when its gap leaves room. ACTIVITY and BALANCE open and thin them too.
inline bool ghostAt(const GenSpec& g, int phase, int density, GenClock clock) noexcept
{
    constexpr int kThin = 25;
    if (! g.ghosted() || density < kThin)
        return false;
    const int depth = g.feel + density - 50;
    if (g.kit.now.hits)
    {
        constexpr unsigned kCycleMask = 16u - 1;
        unsigned open = (depth >= style::kSoft ? marks(g, &KitVoice::soft, clock) : 0u) |
                        (depth >= style::kBusy ? marks(g, &KitVoice::busy, clock) : 0u);
        if (g.tonal() && open) // the marks are of the whole phrase, and a ghost only has a note in its own bar
        {
            const auto at = detail::lineStep(g, phase, clock);
            open &= (unsigned{at.written().soft} | at.written().busy) & ~unsigned{contested(g, clock)};
        }
        if (g.role == model::kit::Closed) // one pair of cymbals
            open &= ~unsigned{figureStrokes(g, model::kit::Open, clock)};
        return ! g.part && (open >> (static_cast<unsigned>(phase - g.rotate) & kCycleMask) & 1u) != 0;
    }
    const auto part = style::partOf(g.voice());
    if (depth < style::kBusy || (part != style::HatPart && part != style::DrumPart))
        return false;
    const auto rhythm = rhythmStep(g, phase);
    return ! rhythm.stroke && rhythm.after == 1 && rhythm.before >= 2;
}

inline int barShape(const GenSpec& g, GenClock clock) noexcept
{
    if (g.turnaround || g.fillBar)
        return 3;
    if (! g.phrases())
        return 0;
    return (g.phrase >> (2 * phraseBar(clock))) & 3;
}

// A kit seed also draws the small things again: the extra strokes, the answers and how readily a roll comes. Under
// MORPH each step takes them from the beat it plays.
constexpr unsigned redrawn(const GenSpec& g, int phase, GenClock clock) noexcept
{
    if (! g.feel) // no beat of any style plays
        return 0;
    const auto over =
        crossedAt(g, g.role, clock) >> (static_cast<unsigned>(phase - g.rotate) % unsigned{kKitCycle}) & 1;
    const unsigned beat = over ? g.nextBeat : g.beat;
    return beat >= unsigned{style::kBeats} ? beat * 977u : 0u;
}
inline int stepRank(const GenSpec& g, int phase, GenClock clock, unsigned salt) noexcept
{
    unsigned v = (static_cast<unsigned>(phase) + g.seed * 131u + redrawn(g, phase, clock) + salt) * 0x9e3779b9u;
    v = (v ^ (v >> 16)) * 0x85ebca6bu;
    return static_cast<int>((v ^ (v >> 13)) % 100u);
}

// ACTIVITY opens the gaps in a fixed order. Give the two halves of the bar
// different answers even when the entire kit shares a seed. Ranks 45 and up
// stay silent at maximum density. Only called between beats.
inline int ornamentRank(const GenSpec& g, int phase, GenClock clock, int beat) noexcept
{
    using namespace model::kit;
    const int slot = beat == 3 ? phase % 3 : phase % 4;
    const int count = (beat == 3 ? phase / 3 : phase / 4) % 4;
    const bool pickup = slot == beat - 1;
    const bool backbeat = (count & 1) != 0;
    constexpr int kSilent = 45;
    const int rank = stepRank(g, phase, clock, 479u + 31u * g.role);
    switch (g.role)
    {
    case Kick: return pickup && backbeat ? rank / 3 : 33 + rank;
    case Snare: return (count == 1 && slot == 1) || (count == 2 && pickup) ? rank / 5 : 24 + rank;
    case Clap: return (count == 1 && slot == 2) || (count == 3 && slot == 1) ? rank / 5 : 24 + rank;
    case Closed:
        if (beat == 3)
            return pickup && backbeat ? rank / 6 : 25 + rank;
        return slot == 1 && ! backbeat ? rank / 4 : 19 + rank;
    // Let the short hat carry the inner strokes. Open into the backbeat,
    // leaving the skip after it to the ride on a twelve-pulse cell.
    case Open: return pickup && ! backbeat ? 8 + rank / 5 : 25 + rank;
    case Shaker: return pickup && ! backbeat ? rank / 4 : 21 + rank;
    case Perc:
    case Tom: return (count == 1 && pickup) || (count == 3 && slot == 1) ? rank / 4 : 18 + rank;
    // Notes only lead into the next beat. More of a chord would just be in the way.
    case Bass: return pickup ? rank / 3 : 40 + rank;
    case Lead: return pickup ? rank / 2 : 30 + rank;
    case Chords: return 45 + rank;
    // TECHNO fills what nobody else has first, and never lands on the beat.
    case Techno:
    {
        const unsigned here = stepBit(phase - g.rotate);
        return here & g.kit.beats ? kSilent : (here & g.kit.taken ? 24 : 6) + rank;
    }
    default:
        if (beat == 3)
            return pickup && backbeat ? rank / 5 : 18 + rank;
        return pickup ? rank / 2 : 10 + rank;
    }
}

// Share the last count between the kit voices. A single, unassigned track
// can play both strokes. Leave beat four itself for the backbeat.
struct LastCount
{
    bool in = false, first = false, last = false; // after beat four, right after it, and right before the bar line
};
constexpr LastCount lastCount(GenClock clock) noexcept
{
    const int tick = tickInBar(clock) - 3 * kBeatTicks;
    return {tick > 0, tick > 0 && tick <= clock.stride, tick + clock.stride >= kBeatTicks};
}
inline bool fillStroke(const GenSpec& g, GenClock clock) noexcept
{
    using namespace model::kit;
    const auto [in, first, last] = lastCount(clock);
    if (! in)
        return false;
    switch (g.role)
    {
    case Kick:
    case Tom:
    case Perc:
    case Bass: return last;
    case Lead:
    case Chords:
    case Techno: return false;
    case Snare:
    case Clap:
    case Shaker: return first;
    case Closed:
    case Open: return ! first && tickInBar(clock) - 3 * kBeatTicks <= 2 * clock.stride;
    default: return first || last;
    }
}

// FILL turns the second half of the bar into one build shared by the kit: the kick pushes, the snare runs into the next
// bar, toms and percussion fill between them, and the hats get out of the way. `owns` is false for the first half, for
// a voice without a role and on a track off the sixteenth grid, which keep their own part. TURNAROUND plays only the
// last three strokes, on the voice that runs.
struct FillStep
{
    bool owns = false, hit = false;
    int velocity = 100;
};
inline FillStep fillAt(const GenSpec& g, GenClock clock) noexcept
{
    using model::gencell::at;
    static constexpr std::uint32_t kStrokes[model::kit::Count] = {
        0,                        // no role
        0,                        // AUTO
        at({8, 11, 14}),          // KICK
        at({10, 12, 13, 14, 15}), // SNARE
        at({12, 15}),             // CLAP
        at({8, 10}),              // CLOSED HAT
        at({14}),                 // OPEN HAT
        at({8, 9, 10, 11}),       // SHAKER
        at({9, 11, 13}),          // PERC
        at({11, 13, 14, 15}),     // TOM
        at({8, 11, 14}),          // BASS
        at({8}),                  // LEAD
        at({8, 14}),              // CHORDS
        at({9}),                  // TECHNO, and then it gets out of the way
    };
    static constexpr std::uint32_t kHatRun = at({8, 10, 12, 13, 14, 15}), kPickup = at({13, 14, 15});
    const auto role = model::kit::checked(g.voice());
    const int tick = tickInBar(clock);
    if (! (g.fillBar || g.run) || role <= model::kit::Auto || ! g.activity || clock.stride != GenClock::kTicks ||
        tick < (g.fillBar ? 2 * kBeatTicks : 3 * kBeatTicks + GenClock::kTicks))
        return {};
    // One voice carries the run when the kit has no snare of its own to play it.
    const bool foundation = role == model::kit::Kick || role == model::kit::Bass;
    const auto strokes = g.run == 2                                                 ? 0u
                         : ! g.run                                                  ? kStrokes[role]
                         : ! g.fillBar                                              ? kPickup
                         : role == model::kit::Closed || role == model::kit::Shaker ? kHatRun
                                                                                    : kStrokes[model::kit::Snare];
    const int slot = tick / GenClock::kTicks;
    return {true, (strokes >> slot & 1u) != 0,
            foundation ? 100 : 64 + (127 - 64) * (slot - 8) / 7}; // a crescendo into the next bar
}

// TECHNO was placed around the kick and the backbeat. Where a phrase moves it, it rests on the ones that stay, and on
// the pickups of a turnaround.
inline bool stepsAside(const GenSpec& g, int phase, int shape, GenClock clock) noexcept
{
    if (g.role != model::kit::Techno)
        return false;
    if ((shape == 1 || g.fillBar) && (g.kit.still & stepBit(phase - g.rotate)) != 0)
        return true;
    const auto end = lastCount(clock);
    return shape == 3 && end.in && (end.first || end.last);
}

// MY PARTS: a step the player wrote here plays as it is, whatever the generator does around it.
inline bool keepsStep(const GenSpec& g, int phase, GenClock clock) noexcept
{
    return g.kit.keeps && ! (g.rests & stepBit(phase)) && ! fillAt(g, clock).owns &&
           ! (crossedAt(g, g.role, clock) >> (static_cast<unsigned>(phase - g.rotate) % unsigned{kKitCycle}) & 1);
}

inline bool responds(const GenSpec& g, int phase, GenClock clock) noexcept
{
    return g.reacts() && ! (g.holds && fillAt(g, clock).owns) && ! ((g.pins | g.rests) & stepBit(phase)) &&
           g.activity != 0 && (g.response >= 100 || stepRank(g, phase, clock, 619) < g.response);
}

inline bool listens(const GenSpec& g) noexcept
{
    return g.listen > 0 && g.listen <= base::kTracks && g.relation != 0;
}

inline bool mayReply(const GenSpec& g, int phase, int span, GenClock clock) noexcept
{
    if (g.route == 1 || ! responds(g, phase, clock))
        return false;
    return listens(g) ? g.relation <= 2 : kitOption(g, phase, span, clock) != KitOption::None;
}

inline int nextAdvance(const GenSpec& spec, int phase, int steps, GenClock clock, std::uint64_t seed,
                       std::uint64_t starts) noexcept;

// The room between a hit and the next step, in kSwingPerStep. Count both the note's own lateness and the next note
// leaning forward. Without a resolved row the static cell can miss moving or added hits.
inline int rollSpace(const GenDecision& d, const GenSpec& spec, int phase, int span, GenClock clock, std::uint64_t seed,
                     std::uint64_t starts, const RollContext& parts) noexcept
{
    constexpr int unit = model::musictime::kSwingPerStep;
    const int point = detail::wrap(phase, std::max(1, span));
    const int advance = (parts.after || ! parts.selfIncluded) && timesOffGrid(spec)
                            ? nextAdvance(spec, point + 1 == span ? 0 : point + 1, cellSteps(spec, span),
                                          clock.advance(1), seed, starts)
                            : 0;
    // Measure the lost space between onsets. If POCKET pulls both notes
    // forward equally, their separation and the roll stay unchanged.
    const int late = std::max(0, d.drift + advance);
    return unit - parts.swing - (late * unit + kGenDriftUnits - 1) / kGenDriftUnits;
}

// GROOVE keeps the kick and the open hat to single hits, and a note is never rolled.
inline bool staysSingle(const GenSpec& g) noexcept
{
    const auto part = style::partOf(g.voice());
    return g.tonal() || (g.feel && (part == style::KickPart || part == style::OpenPart));
}

// Where FUNKY ROLL belongs while GROOVE plays. The hats lead: they roll into the backbeat and out of the phrase.
// Percussion answers them. Snares only roll their ghost strokes, claps only in a fill. A named rhythm rolls out of its
// last stroke and into its longer gaps. `margin` is how far the knob is past what this place asks, negative where the
// voice stays plain.
struct RollPlace
{
    int margin = -1;
    bool into = false; // builds to the next beat, instead of dying away after this hit
};
inline RollPlace rollPlace(const GenSpec& g, int phase, GenClock clock, std::uint64_t seed,
                           std::uint64_t starts) noexcept
{
    const auto part = style::partOf(g.voice());
    if (staysSingle(g) || (g.pins & stepBit(phase)))
        return {};
    const auto beat = beatOf(clock);
    const auto bar = static_cast<std::size_t>((beat >> 2) & 3);
    const int tick = tickInBar(clock);
    int need = style::kNoRoll;
    bool into = false;
    if (const auto rhythm = rhythmStep(g, phase); rhythm.steps)
    {
        constexpr std::array<int, 4> kLast{70, 40, 74, 14}, kGap{56, 34, 64, 46};
        if (rhythm.at + rhythm.after >= rhythm.steps)
        {
            need = kLast[bar];
            into = rhythm.after == 1;
        }
        else if (rhythm.after >= 2 && part != style::SnarePart)
            need = kGap[bar] + stepRank(g, rhythm.at, clock, 733) / 3;
    }
    else
    {
        constexpr int kCycleMask = 16 - 1;
        const int slot = clock.stride == GenClock::kTicks ? tick / GenClock::kTicks : phase & kCycleMask;
        // Every kit rolls in bars of its own, and so does each of its beats. Only the last beat of the bar keeps its
        // place, to turn the phrase around. The strokes that carry the beat stay whole, wherever ROTATE takes them.
        constexpr int kLastBeat = 3 * 4;
        const auto stroke = static_cast<unsigned>(phase - g.rotate) & unsigned{kCycleMask};
        if (marks(g, &KitVoice::loud, clock) >> stroke & 1)
            return {};
        const auto over = crossedAt(g, g.role, clock) >> stroke & 1;
        const auto first = static_cast<std::size_t>(style::kRollTurn[g.style] + (over ? g.nextBeat : g.beat));
        const auto turn = slot >= kLastBeat ? bar : (bar + first) % static_cast<std::size_t>(style::kPhraseBars);
        const auto look = [&](const auto& spots)
        {
            for (const auto& spot : spots)
                if (spot.step == slot)
                {
                    need = spot.need[turn];
                    into = spot.into;
                }
        };
        if (part == style::HatPart)
            look(style::kHatRolls);
        else if (g.voice() == model::kit::Snare)
        {
            const bool second = ((beat >> 4) & 1) != 0; // of a pair of phrases
            if (second && bar == style::kPhraseBars - 1 && style::tradesTurn(g.style))
                return {};
            look(style::kSnareRolls);
        }
        else if (part == style::DrumPart)
            look(style::kDrumRolls);
    }
    // FILL and TURNAROUND bring their own amount to the end of the bar. The voice that carries them opens up stroke by
    // stroke: plain, then a double, then the longest run right before the next bar.
    int amount = (g.roll * (150 + g.balance) + 100) / 200;
    if (tick > 3 * kBeatTicks && barShape(g, clock) == 3)
    {
        const bool carries = g.run == 1 || (g.fillBar && g.voice() == model::kit::Snare);
        if (carries && clock.stride == GenClock::kTicks)
        {
            const int left = (kBarTicks - tick) / GenClock::kTicks; // 3, 2, 1
            need = left == 3 ? 76 : left == 2 ? 62 : 30;
            into = true;
        }
        if (carries || ! g.fillBar)
            amount += g.turnaround || g.fillBar ? 62 : 25;
    }
    if (need >= style::kNoRoll)
        return {};
    // ±8, so no two phrases match
    const int draw = detail::woggleSample(g, beat, 0x524F4C4C + redrawn(g, phase, clock), seed, starts) / 125;
    const int ease = part == style::DrumPart ? std::min<int>(0, style::kRollEase[g.style]) : style::kRollEase[g.style];
    return {std::min(amount, 100) - std::max(4, need + draw - ease), into};
}

// The strokes of a roll, best first. The fourth bar drags into the top of the phrase, the straight kits gallop on the
// others. A roll that dies away bounces in every second bar. A plain kit only swells and dies away.
constexpr std::array<int, 2> rollShapes(int strokes, bool into, bool swung, bool plain, int bar) noexcept
{
    namespace rt = base::retrig;
    if (plain && strokes == 3)
        return {into ? rt::Rise3 : rt::Fall3, 0};
    if (strokes == 2)
        return {into ? rt::Rise2 : rt::Fall2, 0};
    if (strokes == 4)
        return {into ? rt::Rise4 : 0, 0};
    if (! into)
        return {(bar & 1) != 0 ? rt::Bounce3 : rt::Fall3, 0};
    return {bar == style::kPhraseBars - 1 ? rt::Drag3 : ! swung && (bar & 1) == 0 ? rt::Gallop3 : rt::Rise3, rt::Rise3};
}

struct GenLanding
{
    bool hit = false;
    GenChaos chaos{}; // the chaos at this step (the hit's velocity and burst)
};
template <bool PresenceOnly = false>
inline GenLanding landAt(const GenSpec& g, int part, int phase, int span, GenClock clock, std::uint64_t seed,
                         std::uint64_t starts, RandomHalf* half = nullptr) noexcept;

// In a swung kit: the voice rests on the second half of the pair this step opens.
inline bool restsAfter(const GenSpec& g, int phase, int span, GenClock clock, std::uint64_t seed,
                       std::uint64_t starts) noexcept
{
    if (! g.kit.now.hits || g.part || (tickInBar(clock) / GenClock::kTicks & 1) != 0)
        return false;
    const int next = phase + 1 >= span ? 0 : phase + 1;
    const auto then = clock.advance(1);
    return ! ((g.pins | g.rests) & stepBit(next)) && ! keepsStep(g, next, then) &&
           ! landAt<true>(g, g.part, next, span, then, seed, starts).hit;
}

inline int rollStrokes(const GenSpec& spec, RollPlace place) noexcept
{
    int strokes = place.margin < 14 ? 2 : place.margin < 44 || ! place.into ? 3 : 4;
    constexpr int kLonger = 6; // HALF TIME is known for long rolls on the hats and the snare
    if (spec.style == style::HalfTime && place.margin >= kLonger && place.into &&
        style::partOf(spec.voice()) != style::DrumPart)
        strokes = std::min(4, strokes + 1);
    return std::min<int>(strokes, spec.maxCount);
}

// Where in its step a roll starts, in 1/960 sixteenth, whatever the lean of the step: a roll keeps strict time, so its
// strokes are even and the last gap leads right onto the next step. A straight kit starts it on the grid. In a swung
// kit a weak step starts it on the triplet, or a quarter in when three strokes run up to the beat. -1 = no roll here.
inline int rollStart(const GenSpec& spec, RollPlace place, int phase, int steps, GenClock clock) noexcept
{
    if (place.margin < 0 || spec.maxCount < 2)
        return -1;
    constexpr int kSwings = kGenDriftUnits / 6; // nearer to the triplet than to the grid
    if (! style::swung(spec.style) || clock.stride != GenClock::kTicks ||
        feelAt(spec, clock, phase, steps).timing < kSwings)
        return 0;
    return place.into && rollStrokes(spec, place) > 2 ? kGenDriftUnits / 4 : kGenDriftUnits / 3;
}

inline void grooveRoll(GenDecision& d, const GenSpec& spec, int phase, int span, GenClock clock, std::uint64_t seed,
                       std::uint64_t starts, const RollContext& parts) noexcept
{
    namespace rt = base::retrig;
    const auto place = rollPlace(spec, phase, clock, seed, starts);
    if (place.margin < 0)
        return;
    int strokes = rollStrokes(spec, place);
    // Fill the time to the next step, or in a swung kit the whole pair when the voice rests on its second half: then
    // three strokes make the triplet itself. Keep the last one clear of what follows, and drop a stroke before they
    // blur into a buzz.
    constexpr int kClear = 4;
    const int stride = std::clamp(clock.stride, 1, GenClock::kTicks);
    const bool swung = style::swung(spec.style) && stride == GenClock::kTicks;
    const int bar = phraseBar(clock);
    int room = stride * rollSpace(d, spec, phase, span, clock, seed, starts, parts) / model::musictime::kSwingPerStep;
    // A roll that builds has to arrive: its strokes and one more gap fill the time from its start to the next step.
    const int start = d.bare ? rollStart(spec, place, phase, cellSteps(spec, span), clock) : 0;
    int arrives =
        stride - start * GenClock::kTicks / kGenDriftUnits - stride * parts.swing / model::musictime::kSwingPerStep;
    if (swung && restsAfter(spec, phase, span, clock, seed, starts))
    {
        constexpr int kTriplet = 3; // two strokes would leave it hanging
        room += stride;
        arrives += stride;
        strokes = std::min<int>(std::max(strokes, kTriplet), spec.maxCount);
    }
    for (; strokes >= 2; --strokes)
        for (const int shape : rollShapes(strokes, place.into, swung, style::plainRolls(spec.style), bar))
        {
            // From the first stroke to the last, and with one more gap to what follows, in percent of the roll's rate.
            const int tail = shape ? rt::stroke(shape, strokes - 1).time : 0;
            int speed = -1, best = 0;
            // 2/3 and 1/3 of a step in a swung kit, and 1/4 for the strokes that run up from a weak step (rollStart).
            // Elsewhere 1/4, 1/3 or 1/2, a gallop on the fourths only.
            constexpr std::array<int, 3> kTriplets{8, 3, 2}, kEven{2, 3, 4};
            const auto rates = swung ? std::span<const int>{kTriplets}.first(place.into && start > 0 ? 3 : 2)
                                     : std::span<const int>{kEven}.first(shape == rt::Gallop3 ? 1 : kEven.size());
            for (const int candidate : rates)
            {
                const auto rate = rt::rate(candidate);
                const int gap = GenClock::kTicks * rate.numerator / rate.denominator;
                const int error = std::abs(gap * (tail + 100) / 100 - (place.into ? arrives : room));
                const bool lands = ! place.into || error <= 1 || parts.swing != 0; // SWING has no even answer
                if (shape && lands && gap * tail / 100 + kClear <= room && (speed < 0 || error < best))
                {
                    speed = candidate;
                    best = error;
                }
            }
            if (speed < 0)
                continue;
            d.burst = strokes;
            d.rollSpeed = speed;
            d.rollShape = static_cast<std::uint8_t>(shape);
            constexpr int kQuiet = 80, kFalling = 88;
            const bool drum = style::partOf(spec.voice()) == style::DrumPart;
            if (place.into)
                d.rollVelocity = (strokes == 2 ? 74 : strokes == 3 ? 64 : 58) + (drum ? 8 : 0);
            else if (d.velocity < kQuiet)
                d.rollVelocity = kFalling;
            return;
        }
}

// Play a pickup into the next count, answer on the "and" of two, and leave
// the strongest pulses for the kit. The same threshold opens up as the knob
// rises. A second pass answers the first, with longer runs at the turnaround.
inline void funkyRoll(GenDecision& d, const GenSpec& spec, int phase, int span,
                      GenClock clock, std::uint64_t seed, std::uint64_t starts, RollContext parts) noexcept
{
    namespace rt = base::retrig;
    const int n = cellSteps(spec, span);
    const int at = detail::wrap(phase, n);
    if ((at == 0 && n > 1) || parts.otherRoll || spec.maxCount < 2 || (spec.pins & stepBit(phase)))
        return;
    if (spec.feel)
    {
        grooveRoll(d, spec, phase, span, clock, seed, starts, parts);
        return;
    }
    if (! parts.selfIncluded && (spec.kit.now.hits || spec.cell != model::kGenCellRandom))
    {
        const auto own = [&](int offset) {
            return cellHit(spec, spec.hits, n, spec.rotate, spec.part, detail::wrap(phase + offset, span), {}, 0, 0);
        };
        parts.before += own(-1);
        parts.after += own(1);
    }
    const int stride = std::clamp(clock.stride, 1, 4 * GenClock::kTicks);
    const int beat = threes(spec, n) ? 3 : std::max(2, kBeatTicks / stride);
    const int point = detail::wrap(phase, std::max(1, span));
    const int slot = point % beat;
    const auto beatIndex = beatOf(clock);
    const int count = static_cast<int>(beatIndex & 3);
    const bool last = point + 1 == span || (n > 1 && at + 1 == n);
    const bool pickup = slot + 1 == beat || last;
    const bool middle = slot == beat / 2;
    const int bar = static_cast<int>((beatIndex >> 2) & 3);
    const bool reply = bar == 1 || bar == 3;
    // Keep the response on the lane's own offbeat across odd-length loops.
    const int local = (point / beat) % 4;
    const bool answer = (local == 1 || (local == 2 && reply)) && beat >= 3 && ! last;
    const bool ending = count == 3;
    const bool anchor = slot == 0;
    if (anchor && (parts.before || parts.here || parts.after || count == 0))
        return;
    // In a busy sixteenth pattern choose one voice for the subdivision.
    // Leave the "a" open after an answer, and avoid two rolls in succession.
    if ((pickup && answer && parts.before) || (! pickup && ! answer && parts.after) ||
        (! pickup && ! middle && ! anchor && parts.after))
        return;
    // Four counts per row. Reprise the opening on bar three, then answer it
    // on bar four. A louder subdivision next door invites a pickup into it.
    constexpr int opening[4][4] = {{28, 66, 92, 48}, {76, 42, 62, 19}, {31, 92, 55, 72}, {96, 61, 40, 9}};
    const int draw = detail::woggleSample(spec, beatIndex, 0x524F4C4C, seed, starts);
    const int push = draw / 115 + d.rollSample / 220;
    const int target = anchor ? 80 : pickup || middle ? opening[bar][count] : 87;
    // Leave a beat of space in a running line. Trade the gap from the
    // back half to the front for the reply. The top of the knob opens it up.
    const bool busy = parts.before && parts.after;
    const bool breath = busy && (reply ? count == 0 : count == 2);
    const int threshold = std::clamp(target + push + (parts.here ? 24 : 0) - std::min(2, parts.after) * 4,
                                     breath ? 94 : 4, 100);
    // TURNAROUND rolls in the last count only, so it brings its own amount instead of raising the knob for the bar.
    const int fill = ending && barShape(spec, clock) == 3 ? (spec.turnaround ? 62 : 25) : 0;
    const int amount = std::clamp((spec.roll * (150 + spec.balance) + 100) / 200 + fill, 0, 100);
    if (amount < threshold)
        return;

    // Change articulation before adding strokes. A quiet grace note answers
    // the main hit, then a soft middle stroke leads into a stronger response.
    int shape = amount < threshold + 18 || parts.here || anchor ? rt::Ghost : rt::Lift;
    if (! parts.here && ! anchor && amount >= std::max(40, threshold + (reply ? 26 : 39)))
        shape = pickup && (ending || ! reply) ? rt::Pickup : rt::Answer;
    if (pickup && ending && reply && ! parts.here && tickInBar(clock) + stride >= kBarTicks &&
        amount >= std::max(bar == 3 ? 75 : 92, threshold + 36))
        shape = rt::Turn;

    constexpr int unit = model::musictime::kSwingPerStep;
    const int space = rollSpace(d, spec, phase, span, clock, seed, starts, parts);
    if (space <= 0)
        return;
    const int room = stride * space * (parts.after > 1 ? 61 : parts.after ? 76 : 88) / unit;
    for (;;)
    {
        const int strokes = rt::strokes(shape);
        if (strokes > spec.maxCount)
        {
            if (strokes == 2)
                return;
            shape = strokes == 4 ? rt::Pickup : rt::Lift;
            continue;
        }
        // Answer long, then short. A skip takes the 2/3 interval. Tuck
        // a grace tap up against its parent when another voice is playing.
        const bool shortTap = parts.here || parts.after > 1;
        const bool longTap = ! shortTap && (middle || pickup) && (reply || beat == 3);
        const int doubleSpeed = shortTap ? (reply ? 2 : 3) : longTap ? 8 : 4;
        const int targetSpeed = strokes == 2 ? doubleSpeed : strokes == 3 ? 3 : 2;
        const int tail = rt::stroke(shape, strokes - 1).time * GenClock::kTicks;
        for (int i = rt::kPosition[targetSpeed]; i >= 0; --i)
        {
            const int speed = rt::kByDuration[i];
            const auto rate = rt::rate(speed);
            if (tail * rate.numerator <= room * rate.denominator)
            {
                d.burst = strokes;
                d.rollSpeed = speed;
                d.rollShape = static_cast<std::uint8_t>(shape);
                return;
            }
        }
        if (strokes == 2)
            return;
        shape = strokes == 4 ? rt::Pickup : rt::Lift;
    }
}

// The cell's `part` at `phase` of a track loop of `span` steps once WOGGLE has moved it (HITS and ROTATE).
template <bool PresenceOnly>
inline GenLanding rawLanding(const GenSpec& spec, int part, int phase, int span, GenClock clock, std::uint64_t seed,
                             std::uint64_t starts, RandomHalf* half) noexcept
{
    const int n = cellSteps(spec, span);
    GenLanding l;
    // Peer prediction only needs structural modulation. Accent, timing and roll
    // draws are evaluated once on the lane that will actually play the hit.
    const bool movesHits = (spec.dest & kGenToHits) && ! spec.kit.now.hits && ! model::genRhythm(spec.cell);
    if (PresenceOnly ? movesCell(spec) && ((spec.dest & kGenToRotate) || movesHits)
                     : spec.woggle != 0 || spec.burst != 0 || spec.roll != 0)
        l.chaos = woggleAt(spec, n, clock.sixteenth(), seed, starts);
    l.hit = cellHit(spec, std::clamp(static_cast<int>(spec.hits) + l.chaos.hitDelta, 0, n), n,
                    static_cast<int>(spec.rotate) + l.chaos.rotDelta, part, phase, clock, seed, starts, half);
    return l;
}

template <bool PresenceOnly>
inline GenLanding landAt(const GenSpec& g, int part, int phase, int span, GenClock clock, std::uint64_t seed,
                         std::uint64_t starts, RandomHalf* half) noexcept
{
    const auto point = g.fixed && ! g.kit.now.hits && g.cell == model::kGenCellRandom
                           ? GenClock{static_cast<long long>(phase) * clock.stride, clock.stride}
                           : clock;
    if (! g.shaped())
        return rawLanding<PresenceOnly>(g, part, phase, span, point, seed, starts, half);
    const auto bit = stepBit(phase);
    if ((g.pins | g.rests) & bit)
        return {.hit = (g.pins & bit) != 0};
    const int shape = barShape(g, clock);
    // Preserve the downbeat. Answer by rotating only the weak pulses of each count.
    const int beat = threes(g, cellSteps(g, span)) ? 3 : 4;
    const int slotInBeat = phase % beat;
    // Rotate only the available weak pulses of a partial final count. RANDOM
    // and moving patches must read the matching source clock as well.
    const int source = shape != 1 || ! slotInBeat ? phase
                       : slotInBeat == 1 ? std::min(phase + beat - 2, span - 1) : phase - 1;
    if (shape == 2)
    {
        const int tick = tickInBar(clock);
        if (tick >= 2 * kBeatTicks && tick < kBarTicks - 2 * clock.stride)
            return {};
    }
    auto result = rawLanding<PresenceOnly>(g, part, source, span, point.advance(source - phase), seed, starts, half);
    if (const auto fill = fillAt(g, clock); fill.owns)
    {
        result.hit = fill.hit && ! stepsAside(g, phase, shape, clock);
        result.chaos.velocity = fill.velocity;
        return result;
    }
    const bool lift = shape == 3 && (! g.turnaround || tickInBar(clock) >= 3 * kBeatTicks);
    const int density = std::clamp(g.activity + (g.balance - 50) * 2 / 3 + (lift ? 12 : shape == 2 ? -25 : 0), 0, 100);
    if (! result.hit && ghostAt(g, source, density, clock))
    {
        result.hit = true;
        result.chaos.velocity = style::ghostLevel(g.style, source, phraseBar(clock));
    }
    else if (result.hit && density < 50)
    {
        // Thin the syncopations before losing the kick or the backbeat.
        const int rank = stepRank(g, phase, clock, 307u + 31u * g.role);
        const bool foundation = g.role == model::kit::Kick || g.role == model::kit::Snare ||
                                g.role == model::kit::Clap || g.role == model::kit::Bass;
        result.hit = (foundation && ! slotInBeat ? rank / 4 : rank) < density * 2;
    }
    else if (! result.hit && ((slotInBeat && density > 55 &&
                               ornamentRank(g, g.role == model::kit::Techno ? source : phase, clock, beat) <
                                   density - 55) ||
                              (shape == 3 && fillStroke(g, clock))))
    {
        result.hit = true;
        result.chaos.velocity = g.role == model::kit::Snare || g.role == model::kit::Clap ? 48
                              : g.role == model::kit::Kick || (beat == 3 && slotInBeat == 2) ? 78
                              : g.role == model::kit::Bass                                   ? 70 : 60;
    }
    result.hit = result.hit && ! stepsAside(g, phase, shape, clock);
    return result;
}

// Reserve only early timing. A late pocket on a generated hit is not guaranteed
// on a programmed neighbour. GROOVE has a cheap pulse-specific bound.
inline int nextAdvance(const GenSpec& spec, int phase, int steps, GenClock clock, std::uint64_t seed,
                       std::uint64_t starts) noexcept
{
    if (spec.pins & stepBit(phase))
        return 0;
    const int pocket = std::min(0, static_cast<int>(spec.pocketUnits)) * GenClock::kTicks / std::max(1, clock.stride);
    int advance = std::clamp(-driftAt(spec, clock, seed, starts) - pocket, 0, kGenDriftReach);
    if (grooves(spec))
        advance += (grooveReach(detail::wrap(phase, steps), threes(spec, steps)) * spec.woggle + 99) / 100;
    return advance;
}

// One three-step window per matching grid. Only the strongest eligible generated voice
// takes a simultaneous roll. Predict peers without advancing a random stream or asking
// them to generate rolls of their own.
struct RollRow
{
    int before = 0, after = 0;
    unsigned here = 0;
    int leader = -1, depth = 0;
    unsigned rest = 0, soften = 0, fill = 0;

    template<class Step>
    void observe(int track, const GenSpec& g, int phase, int span, GenClock clock, std::uint64_t seed,
                 std::uint64_t starts, Step step, RandomHalf* half = nullptr) noexcept
    {
        if (g.tonal())
            return;
        for (int delta = -1; delta <= 1; ++delta)
        {
            const int at = detail::wrap(phase + delta, span);
            bool hit = false;
            if (g.enabled)
            {
                const auto point = clock.advance(delta);
                if (g.shaped() || (! g.kit.now.hits && g.cell == model::kGenCellRandom) || movesCell(g))
                    hit = landAt<true>(g, g.part, at, span, point, seed, starts, half).hit;
                else
                    hit = cellHit(g, g.hits, cellSteps(g, span), g.rotate, g.part, at, point, seed, starts);
                if (! hit && g.route != 2 && ! keepsStep(g, at, clock.advance(delta)))
                    continue;
            }
            bool stored = false, manual = false;
            if (! step(delta, stored, manual) || (! stored && (! hit || g.route == 1)))
                continue;
            if (delta < 0)
                ++before;
            else if (delta > 0)
                ++after;
            else
            {
                here |= 1u << track;
                if (hit && ! stored && ! manual && g.maxCount >= 2 && ! (g.pins & stepBit(at)) && g.roll > depth)
                {
                    const int n = cellSteps(g, span);
                    if (n > 1 && at % n == 0)
                        continue; // a protected first pulse cannot claim the roll
                    if (g.feel && rollPlace(g, at, clock, seed, starts).margin < 0)
                        continue; // nor a voice that would not roll here
                    leader = track;
                    depth = g.roll;
                }
            }
        }
    }

    RollContext forTrack(int track, int swing) const noexcept
    {
        const unsigned bit = 1u << track;
        const auto action = (rest & bit) ? KitAction::Rest : (fill & bit) ? KitAction::Fill :
                            (soften & bit) ? KitAction::Soften : KitAction::Keep;
        return {before, std::popcount(here & ~bit), after, leader >= 0 && leader != track, true, swing, false, action};
    }
};

inline void applyKit(GenDecision& d, KitAction action, bool stored) noexcept
{
    if (d.option && action == KitAction::Fill)
    {
        d.play = d.hit = true;
        d.bare = ! stored; // PLAY borrows a written reply's locks and velocity
        d.velocity = std::max(1, (d.velocity * 74 + 50) / 100);
    }
    else if (d.bare && action == KitAction::Rest)
    {
        d.play = d.hit = d.bare = false;
        d.burst = d.ratchet = d.rollShape = 0;
        d.rollSpeed = -1;
        d.drift = d.rollVelocity = 0;
    }
    else if (d.bare && action == KitAction::Soften)
        d.velocity = std::max(1, (d.velocity * 80 + 50) / 100);
}
// A roll that builds sets its own first level, whichever order the roll and the kit were worked out in.
inline void rollLevel(GenDecision& d, KitAction action) noexcept
{
    if (d.rollVelocity && d.bare)
        d.velocity = action == KitAction::Soften ? (d.rollVelocity * 80 + 50) / 100 : d.rollVelocity;
}

inline GenDecision decide(const GenSpec& spec, bool stored, int phase, int span, GenClock clock, std::uint64_t seed,
                          std::uint64_t starts, RandomHalf* half = nullptr, RollContext parts = {}) noexcept
{
    GenDecision d;
    if (! spec.enabled)
    {
        d.play = stored;
        return d;
    }
    if (spec.drums)
    {
        // DRUM MACHINE: the written notes alone, which DRIFT times as it does every step. DrumMachine.h has the drums.
        d.play = d.kept = stored;
        d.drift = stored ? driftAt(spec, clock, seed, starts) : 0;
        return d;
    }
    // GROOVE and unmodulated rolls only shade notes that can actually
    // sound. Keep the full source for legacy bursts, pins, fixed RANDOM
    // and phrase remapping, which can replace the voltage or its clock.
    const bool shadeLater = (spec.groove || (! spec.woggle && spec.roll && ! spec.phrase)) &&
                            ! spec.burst && ! spec.fixed && ! (spec.pins & stepBit(phase));
    auto l = shadeLater ? landAt<true>(spec, spec.part, phase, span, clock, seed, starts, half)
                        : landAt(spec, spec.part, phase, span, clock, seed, starts, half);
    auto& c = l.chaos;
    d.kept = stored && keepsStep(spec, phase, clock);
    const bool hit = l.hit || d.kept;
    d.hit = hit;
    d.velocity = c.velocity;
    switch (spec.route)
    {
    case 1: // GATE
        d.play = stored && hit;
        break;
    case 2: // ADD
        d.play = stored || hit;
        d.bare = hit && ! stored;
        break;
    default: // PLAY
        d.play = hit;
        d.bare = hit && ! stored;
        break;
    }
    // DRIFT times every step that plays, programmed or generated, by the woggle's voltage where it plays (driftWave),
    // apart from the rhythm.
    d.option = ! hit && (! stored || spec.route == 0) && mayReply(spec, phase, span, clock);
    const bool rolls = hit && ! d.kept && spec.rolls() && spec.route != 1;
    const bool addGroove = grooves(spec) && (hit || d.option);
    if (shadeLater && (rolls || addGroove))
    {
        const bool steppedOnly = ! addGroove || spec.input == static_cast<std::uint8_t>(model::GenInput::Stepped);
        const auto voltage = detail::voltageAt(spec, clock.sixteenth(), seed, starts, nullptr, steppedOnly);
        c.stepped = voltage.stepped;
        c.woggled = voltage.woggled;
    }
    // Where the roll of this step starts, if it has one. Its first stroke leaves before the other voices are known.
    const int n = cellSteps(spec, span);
    const bool mayRoll = rolls && spec.feel && d.bare && (n == 1 || detail::wrap(phase, n) != 0); // as funkyRoll()
    const int rollsAt = mayRoll ? rollStart(spec, rollPlace(spec, phase, clock, seed, starts), phase, n, clock) : -1;
    if (d.play || d.option)
    {
        d.drift = driftAt(spec, clock, seed, starts);
        if (spec.pocketUnits && (d.bare || d.option))
            d.drift = std::clamp(d.drift + spec.pocketUnits * GenClock::kTicks / std::max(1, clock.stride),
                                 -kGenDriftReach, kGenDriftReach);
        if (addGroove)
        {
            auto feel = grooveAt(spec, c, phase, cellSteps(spec, span));
            if (rollsAt >= 0)
                feel.timing = 0;
            // Shade an ACTIVITY ghost at its own level instead of promoting it to a full hit.
            d.velocity = std::clamp((c.velocity * feel.velocity + 50) / 100, 1, 127);
            if ((spec.route != 2 && ! d.kept) || d.bare || d.option) // ADD and MY PARTS leave programmed steps in time
                d.drift += feel.timing;
        }
        // A ghost is quiet already, and a fill's crescendo is its own accent.
        constexpr int kGhost = 90;
        if (hit && ! d.kept && c.velocity >= kGhost)
            d.velocity = std::min((d.velocity * pluckOf(spec, phase, clock) + 50) / 100, 127);
        if (spec.feel && (hit || d.option))
        {
            constexpr int kGhostAccent = -20, kGhostLift = 8;
            auto feel = feelAt(spec, clock, phase, cellSteps(spec, span));
            if (fillAt(spec, clock).owns)
                feel.accent = 0;
            else if (c.velocity < kGhost)
                feel.accent = std::clamp(feel.accent, kGhostAccent, kGhostLift);
            d.velocity = std::clamp((d.velocity * (100 + feel.accent) + 50) / 100, 1, 127);
            // A programmed step keeps the time and level it was played or written with. A roll keeps strict time.
            if (d.bare || (d.option && ! stored))
                d.drift += rollsAt >= 0 ? rollsAt * GenClock::kTicks / std::max(1, clock.stride) : feel.timing;
        }
    }
    // The preview and WRITE STEPS need the same timing as the deferred live decision.
    if (rolls)
    {
        d.rollSample = static_cast<std::int16_t>(c.stepped);
        if (! parts.defer && ! (d.bare && parts.action == KitAction::Rest))
            funkyRoll(d, spec, phase, span, clock, seed, starts, parts);
    }
    else if (hit && ! d.kept && c.burstRatchet >= 2 && ! spec.tonal())
        d.burst = c.burstRatchet;
    if (d.bare)
        d.ratchet = d.burst;
    if (d.bare && (spec.pins & stepBit(phase)))
    {
        d.drift = d.burst = d.ratchet = d.rollVelocity = 0;
        d.velocity = 100;
    }
    if (parts.action != KitAction::Keep)
        applyKit(d, parts.action, stored);
    rollLevel(d, parts.action);
    if (d.option && ! parts.defer && ! d.play)
        d.drift = 0;
    return d;
}

// Straight sixteenths, including callers that evaluate a cell independently of the transport.
inline GenDecision decide(const GenSpec& spec, bool stored, int phase, int span, long long clock, std::uint64_t seed,
                          std::uint64_t starts) noexcept
{
    return decide(spec, stored, phase, span, GenClock {clock * GenClock::kTicks}, seed, starts);
}
} // namespace engine::seq
