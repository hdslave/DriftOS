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
//            playhead) and SLIDE (each hit moves from its own step, by whole steps on GRID or by 1/48 step on FREE).
//            At WOGGLE 0 the original hits use velocity 100. ACTIVITY adds softer notes in the gaps.
//   roll     FUNKY ROLL adds two to four strokes to selected generated hits (empty or PARAM steps). Old
//            projects keep their clocked BURST (2–8 strokes) until the first roll edit.
//   groove   GROOVE bypasses the three patch jacks. WOGGLE now fades in accents and small timing changes together.
//            The start of each cell stays on the grid and weaker notes can move further. DRIFT and FUNKY ROLL are
//            still independent. The patch stays intact for switching back.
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
#include "model/Generative.h"
#include "model/MusicTime.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace engine::seq
{
// WOGGLE's destinations (GenSpec::dest), patched one by one. SLIDE remains an engine-internal destination for
// the low-level tests; the model no longer maps it: the app's three jacks are HITS, ROTATE and VEL.
inline constexpr std::uint8_t kGenToHits = 1, kGenToRotate = 2, kGenToSlide = 4, kGenToVel = 8;
// SLIDE counts in the sequencer's OFF SET unit, so a FREE slide is a step offset the engine already plays.
inline constexpr int kGenSlideUnits = model::musictime::kOffsetsPerStep;
// DRIFT counts 1/960 of a step (about 0.13 ms at 120 BPM on 1/16), so a step follows the woggled value with no audible
// grid. At DRIFT 100 a step moves up to half a step either way, so DRIFT alone never moves it past its neighbour.
inline constexpr int kGenDriftUnits = 960;
inline constexpr int kGenDriftReach = kGenDriftUnits / 2;
inline constexpr int kGenGrooveReach = kGenDriftUnits / 8;
inline constexpr int kGenDriftPerOffset = kGenDriftUnits / model::musictime::kOffsetsPerStep; // per OFF SET unit
static_assert(kGenDriftUnits % model::musictime::kOffsetsPerStep == 0);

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
    std::uint16_t kitHits = 0; // 16-pulse part, zero leaves the manual cell active
    std::uint8_t route = 0; // model::GenRoute
    std::uint8_t seed = 0;
    std::uint8_t cell = 0; // model::kGenCellEuclid, a rhythm, or model::kGenCellRandom
    std::uint8_t dest = kGenToHits | kGenToRotate | kGenToVel; // what WOGGLE moves (kGenTo… bits)
    std::uint8_t input = 0; // model::GenInput: 0 the woggled value, 1 the stepped sample
    std::uint8_t slide = 0; // internal slide destination: 0 whole steps (GRID), 1 1/48 step (FREE)
    std::uint8_t drift = 0; // 0–100: how far the woggle's voltage (driftWave) times each step (100 = half a step)
    std::uint8_t clock = 0; // model::GenClockMode: 0 RATE (SYNC), 1 FREE RATE (FREE)
    std::uint8_t freeRate = static_cast<std::uint8_t>(model::kGenFreeRateDefault); // index of model::kGenFreeHz
    bool groove = false; // bypass the patch without changing the connections
    bool kitCell = false;
    bool turnaround = false; // transient JAM or queued fill, independent of the patch
    bool fixed = false;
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
    std::uint8_t slideDepth = 100; // engine-internal slide destination (not mapped from the model)
    std::uint8_t velDepth = 100;   // VEL: velocity accents, scaled by WOGGLE
    std::int16_t pocketUnits = 0; // 1/960 sixteenth at the current tempo
    bool linked() const noexcept { return role > model::kit::Auto || kitHits != 0; }
    bool reacts() const noexcept { return ! fixed && response && (linked() || (listen && relation)); }
    bool shaped() const noexcept
    {
        return activity != 50 || balance != 50 || pins || rests || turnaround || (phrase && ! groove);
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

// Compose only when kit membership changes. Preserve the user's CELL, ROTATE, PART and clock.
// Open hats take the two offbeats left clear by the closed hat. A clap answers a snare.
// A second drum with the same role takes an alternate figure instead of doubling the first.
template <class Tracks>
inline void arrangeKit(Tracks& tracks) noexcept
{
    using namespace model::kit;
    using model::gencell::at;
    unsigned present = 0, occupied = 0;
    std::array<unsigned, Count> played{};
    for (const auto& g : tracks)
        if (g.enabled)
            present |= 1u << checked(g.role);
    for (auto& g : tracks)
    {
        const auto role = checked(g.role);
        const bool second = played[role] != 0;
        switch (role)
        {
        case Kick: g.kitHits = second ? at({3, 11}) : at({0, 6, 8, 10}); break;
        case Snare: g.kitHits = second ? at({3, 10, 15}) : at({4, 12}); break;
        case Clap: g.kitHits = second ? at({2, 9}) : (present & (1u << Snare)) ? at({7, 14}) : at({4, 12}); break;
        case Closed:
            g.kitHits = second ? at({1, 5, 9, 13}) : (present & (1u << Open)) ? at({0, 2, 4, 8, 10, 12})
                                                                              : at({0, 2, 4, 6, 8, 10, 12, 14});
            break;
        case Open: g.kitHits = second ? at({3, 11}) : at({6, 14}); break;
        case Shaker: g.kitHits = second ? at({3, 7, 11, 15}) : at({1, 5, 9, 13}); break;
        case Perc: g.kitHits = second ? at({2, 9, 15}) : at({3, 6, 11, 13}); break;
        case Tom: g.kitHits = second ? at({6, 13}) : at({7, 15}); break;
        default: g.kitHits = 0; break;
        }
        // With three or more drums in a role, give the extra voices one
        // answering stroke each. Prefer a gap in the kit, then in this role.
        if (second && (played[role] & g.kitHits))
        {
            unsigned gaps = ~occupied & 0xffffu;
            if (! gaps)
                gaps = ~played[role] & 0xffffu;
            for (const int slot : {15, 7, 11, 3, 13, 5, 9, 1, 14, 6, 10, 2, 12, 4, 8, 0})
                if (gaps & (1u << slot))
                {
                    g.kitHits = static_cast<std::uint16_t>(1u << slot);
                    break;
                }
        }
        if (g.kitCell)
            g.kitHits = 0;
        if (g.enabled)
        {
            occupied |= g.kitHits;
            played[role] |= g.kitHits;
        }
    }
}

struct GenDecision
{
    bool play = false;
    bool bare = false; // a hit the generator added on a step with no trigger of its own
    bool hit = false;  // the cell hits this step (whatever ROUTE does with it)
    bool option = false; // a timed rest the linked part can use, subject to live gates
    int velocity = 100;
    int ratchet = 0; // 0 = the track's retrigger; 2–8 = a burst on a bare hit
    int burst = 0;   // 2–8 when the chaos bursts this hit (bare or not); the caller decides who plays it
    int rollSpeed = -1; // native retrigger rate, -1 keeps the track speed
    std::int16_t rollSample = 0; // keep the source voltage while a note waits to sound
    std::uint8_t rollShape = 0; // timing and velocity of the individual strokes
    int offset = 0;  // FREE SLIDE: the note plays this far from its step, in 1/48 step (−24…23); added to OFF SET
    int drift = 0;   // DRIFT plus GROOVE, in kGenDriftUnits (negative = early)
    int from = 0;    // SLIDE: the step the hit started on, counted from this one (0 when it did not slide)
};

struct GenChaos
{
    int stepped = 0;      // −1000…1000 raw stepped sample
    int woggled = 0;      // −1000…1000 slewed + disturbed sample
    int hitDelta = 0;     // signed shift applied to hits
    int rotDelta = 0;     // signed shift applied to rotate
    int slide = 0;        // how far SLIDE moves a hit that starts here, in 1/48 step (whole steps on GRID)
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
    g.retimePocket(bpm);
    g.roll = static_cast<std::uint8_t>(std::clamp(s.roll, 0, 100));
    g.freeSteps = freePeriod(g.freeRate, bpm);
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

// How far SLIDE can move a hit at WOGGLE 100: a quarter of the cell, 1 to 8 steps.
constexpr int slideReach(int steps) noexcept
{
    return std::clamp(steps / 4, 1, 8);
}

constexpr bool grooves(const GenSpec& spec) noexcept
{
    return spec.groove && spec.woggle != 0;
}

// True when WOGGLE moves hits off their own steps, so a step's note can start from a neighbour.
constexpr bool slides(const GenSpec& spec) noexcept
{
    return ! spec.groove && spec.woggle != 0 && (spec.dest & kGenToSlide) != 0;
}

// True when FREE SLIDE times hits off the grid (GRID moves them by whole steps).
constexpr bool offGridSlide(const GenSpec& spec) noexcept
{
    return slides(spec) && spec.slide == 1;
}

// The playback scan and recording suppression must cover the same window in track steps.
// GROOVE and SLIDE are mutually exclusive. Either can stack with independent DRIFT.
constexpr double timingReach(const GenSpec& spec) noexcept
{
    return (grooves(spec)        ? static_cast<double>(kGenGrooveReach) / kGenDriftUnits
            : offGridSlide(spec) ? 0.5
                                 : 0.0) +
           (spec.drift != 0 || spec.pocket != 0 ? 0.5 : 0.0);
}

constexpr bool timesOffGrid(const GenSpec& spec) noexcept
{
    return spec.enabled && timingReach(spec) != 0.0;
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
    long long sixteenth() const noexcept { return (tick + (tick < 0 ? -kTicks / 2 : kTicks / 2)) / kTicks; }
};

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
    GenClock cycle(int length, model::trackloop::Loop loop, model::TrackRate rate, model::PhaseReset reset,
                   bool* oddStart = nullptr) const noexcept
    {
        namespace tl = model::trackloop;
        if (oddStart != nullptr)
            *oddStart = false;
        if (! tl::ownGrid(length, loop, rate))
            return GenClock::at(patternStart - runStart);
        const auto g = tl::gridOf(length, loop.start, loop.length, rate, reset);
        double origin = reset == model::PhaseReset::Pattern ? patternStart : phaseOrigin;
        if (g.period > 0 && reset != model::PhaseReset::Pattern)
            origin += std::floor(std::max(0.0, heard - origin) / g.period + 1e-9) * g.period;
        const auto k = static_cast<long long>(std::max(0.0, heard - origin) / g.step + 1e-6);
        const auto first = k - k % g.length;
        if (oddStart != nullptr)
            *oddStart = (first & 1) != 0;
        return GenClock::at(origin - runStart + static_cast<double>(first) * g.step, g.step);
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

// A SLIDE search needs the voltage at every possible origin, but only the
// sources landing in this step need their other destinations evaluated.
// A STEPPED-only pass never shares its draw cache with a full pass.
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

constexpr int slideAt(const GenSpec& spec, int n, int in) noexcept
{
    const int amount = (spec.slideDepth * spec.woggle + 50) / 100;
    const int reach = slideReach(n);
    return spec.slide == 1
               ? scaled(in, amount, reach * kGenSlideUnits)
               : scaled(in, amount, reach) * kGenSlideUnits;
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
    if (slides(spec))
        c.slide = detail::slideAt(spec, n, detail::inputOf(spec, c));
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
    if (spec.kitHits != 0)
        return 16;
    if (const auto* r = model::genRhythm(spec.cell))
        return r->steps;
    return spec.length == 0 ? std::clamp(span, 1, 128) : std::clamp(static_cast<int>(spec.length), 1, 32);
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
    if (spec.kitHits == 0 && spec.cell == model::kGenCellRandom)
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
        // Only HITS and ROTATE change the earlier draws: skip the woggle when neither is patched.
        const bool moves = ! spec.groove && spec.woggle != 0 && (spec.dest & (kGenToHits | kGenToRotate)) != 0;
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
    if (rhythm == nullptr && spec.kitHits == 0)
        return genHit(hits, steps, rotate, part, index);
    const auto mask = spec.kitHits != 0 ? static_cast<std::uint32_t>(spec.kitHits) : rhythm->hits;
    const int at = detail::wrap(index - rotate, steps);
    const auto bit = [](int i) { return i < 32 ? std::uint32_t{1} << i : 0u; };
    const auto point = bit(at);
    const bool body = (mask & point) != 0;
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
// start stay put. Group the 12-pulse bells in threes, the other cells in fours. Between pulses the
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
    const bool triple = steps == 12;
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
inline KitOption kitOption(const GenSpec& g, int phase, int span) noexcept
{
    using namespace model::kit;
    if (! g.kitHits || g.route == 1 || g.part || (! g.groove && g.woggle && g.dest))
        return KitOption::None;
    constexpr unsigned kCycleMask = 16u - 1; // one bit per pulse in kitHits
    const auto slot = static_cast<unsigned>(phase - g.rotate) & kCycleMask;
    const unsigned bit = 1u << slot;
    if (g.kitHits & bit)
        return KitOption::None;
    // The spare voice can cover beats one and three, the backbeat or an absent open hat.
    if ((g.role == Kick && (bit & model::gencell::at({0, 8}))) ||
        ((g.role == Snare || g.role == Clap) && (bit & model::gencell::at({4, 12}))) ||
        (g.role == Closed && (bit & model::gencell::at({6, 14}))))
        return KitOption::Cover;
    if ((phase & 3) == 0 || span < 2 || (g.role != Perc && g.role != Shaker && g.role != Tom && g.role != Clap))
        return KitOption::None;
    // Answer one subdivision later. A hit on the last sixteenth of a beat
    // answers early instead, so the next downbeat is always left alone.
    if (g.kitHits & (1u << ((slot - 1) & kCycleMask)))
        return KitOption::Answer;
    return (phase & 3) == 2 && phase + 1 < span && (g.kitHits & (1u << ((slot + 1) & kCycleMask)))
               ? KitOption::Pickup : KitOption::None;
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

// A phrase follows the transport even when the lane loops before beat four.
constexpr int kBeatTicks = 4 * GenClock::kTicks;
constexpr int kBarTicks = 4 * kBeatTicks;

constexpr int tickInBar(GenClock clock) noexcept
{
    const int tick = static_cast<int>(clock.tick % kBarTicks);
    return tick < 0 ? tick + kBarTicks : tick;
}

inline int barShape(const GenSpec& g, GenClock clock) noexcept
{
    if (g.turnaround)
        return 3;
    if (g.groove || ! g.phrase)
        return 0;
    const auto bar = base::floorDivNear(clock.tick, kBarTicks);
    return (g.phrase >> (2 * static_cast<int>(bar & 3))) & 3;
}

inline int stepRank(const GenSpec& g, int phase, unsigned salt) noexcept
{
    unsigned v = (static_cast<unsigned>(phase) + g.seed * 131u + salt) * 0x9e3779b9u;
    v = (v ^ (v >> 16)) * 0x85ebca6bu;
    return static_cast<int>((v ^ (v >> 13)) % 100u);
}

// ACTIVITY opens the gaps in a fixed order. Give the two halves of the bar
// different answers even when the entire kit shares a seed. Ranks 45 and up
// stay silent at maximum density. Only called between beats.
inline int ornamentRank(const GenSpec& g, int phase, int beat) noexcept
{
    using namespace model::kit;
    const int slot = beat == 3 ? phase % 3 : phase % 4;
    const int count = (beat == 3 ? phase / 3 : phase / 4) % 4;
    const bool pickup = slot == beat - 1;
    const bool backbeat = (count & 1) != 0;
    const int rank = stepRank(g, phase, 479u + 31u * g.role);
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
    default:
        if (beat == 3)
            return pickup && backbeat ? rank / 5 : 18 + rank;
        return pickup ? rank / 2 : 10 + rank;
    }
}

// Share the last count between the kit voices. A single, unassigned track
// can play both strokes. Leave beat four itself for the backbeat.
inline bool fillStroke(const GenSpec& g, GenClock clock) noexcept
{
    using namespace model::kit;
    const int tick = tickInBar(clock) - 3 * kBeatTicks;
    if (tick <= 0)
        return false;
    const bool first = tick <= clock.stride;
    const bool last = tick + clock.stride >= kBeatTicks;
    switch (g.role)
    {
    case Kick:
    case Tom:
    case Perc: return last;
    case Snare:
    case Clap:
    case Shaker: return first;
    case Closed:
    case Open: return ! first && tick <= 2 * clock.stride;
    default: return first || last;
    }
}

inline bool responds(const GenSpec& g, int phase) noexcept
{
    return g.reacts() && ! ((g.pins | g.rests) & stepBit(phase)) && g.activity != 0 &&
           (g.response >= 100 || stepRank(g, phase, 619) < g.response);
}

inline bool listens(const GenSpec& g) noexcept
{
    return g.listen > 0 && g.listen <= base::kTracks && g.relation != 0;
}

inline bool mayReply(const GenSpec& g, int phase, int span) noexcept
{
    if (g.route == 1 || ! responds(g, phase))
        return false;
    return listens(g) ? g.relation <= 2 : kitOption(g, phase, span) != KitOption::None;
}

inline int nextAdvance(const GenSpec& spec, int phase, int span, int steps, GenClock clock,
                       std::uint64_t seed, std::uint64_t starts, RandomHalf* half) noexcept;

// Play a pickup into the next count, answer on the "and" of two, and leave
// the strongest pulses for the kit. The same threshold opens up as the knob
// rises. A second pass answers the first, with longer runs at the turnaround.
inline void funkyRoll(GenDecision& d, const GenSpec& spec, int phase, int span,
                      GenClock clock, std::uint64_t seed, std::uint64_t starts, RollContext parts,
                      RandomHalf* half = nullptr) noexcept
{
    namespace rt = base::retrig;
    const int n = cellSteps(spec, span);
    const int at = detail::wrap(phase, n);
    if ((at == 0 && n > 1) || parts.otherRoll || spec.maxCount < 2 || (spec.pins & stepBit(phase)))
        return;
    if (! parts.selfIncluded && (spec.kitHits || spec.cell != model::kGenCellRandom))
    {
        const auto own = [&](int offset) {
            return cellHit(spec, spec.hits, n, spec.rotate, spec.part, detail::wrap(phase + offset, span), {}, 0, 0);
        };
        parts.before += own(-1);
        parts.after += own(1);
    }
    const int stride = std::clamp(clock.stride, 1, 4 * GenClock::kTicks);
    const int beat = n == 12 ? 3 : std::max(2, kBeatTicks / stride);
    const int point = detail::wrap(phase, std::max(1, span));
    const int slot = point % beat;
    const auto beatIndex = base::floorDivNear(clock.tick, kBeatTicks);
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
    const int fill = ending && barShape(spec, clock) == 3 ? 25 : 0;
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

    // Count both the note's own lateness and the next note leaning forward.
    // Without a resolved row the static cell can miss moving or added hits.
    constexpr int unit = model::musictime::kSwingPerStep;
    const int advance = (parts.after || ! parts.selfIncluded) && timesOffGrid(spec)
                            ? nextAdvance(spec, point + 1 == span ? 0 : point + 1, span, n,
                                          clock.advance(1), seed, starts, half)
                            : 0;
    // Measure the lost space between onsets. If POCKET pulls both notes
    // forward equally, their separation and the roll stay unchanged.
    const int late = std::max(0, d.drift + d.offset * kGenDriftPerOffset + advance);
    const int space = unit - parts.swing - (late * unit + kGenDriftUnits - 1) / kGenDriftUnits;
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

struct GenLanding
{
    bool hit = false;
    int offset = 0;   // FREE SLIDE: how far from this step the hit plays, in 1/48 step (−24…23)
    GenChaos chaos{}; // the chaos where the hit started (its velocity and burst), else at this step
    int from = 0;     // the step the hit started on, counted from this one
};

namespace detail
{
// Adjacent peer searches overlap by up to sixteen source steps. Share only
// their voltages within one lane's observe() call. A clock collision costs
// a fresh draw. The gate, chance, hit and landing are always re-evaluated.
struct SlideWindow
{
    struct Entry
    {
        long long clock;
        std::int16_t stepped, woggled, slide;
    };
    std::array<Entry, 16> entries;
    unsigned valid = 0;

    GenChaos at(const GenSpec& spec, int n, long long clock, std::uint64_t seed, std::uint64_t starts,
                WoggleDraws& draws, bool steppedOnly) noexcept
    {
        const auto i = static_cast<unsigned>(clock) & (entries.size() - 1);
        auto& e = entries[i];
        if ((valid & (1u << i)) && e.clock == clock)
            return {.stepped = e.stepped, .woggled = e.woggled, .slide = e.slide};
        auto c = voltageAt(spec, clock, seed, starts, &draws, steppedOnly);
        c.slide = slideAt(spec, n, inputOf(spec, c));
        e = {clock, static_cast<std::int16_t>(c.stepped), static_cast<std::int16_t>(c.woggled),
             static_cast<std::int16_t>(c.slide)};
        valid |= 1u << i;
        return c;
    }
};
} // namespace detail

// The cell's `part` at `phase` of a track loop of `span` steps once WOGGLE has moved it. HITS and ROTATE move the cell
// at each step. SLIDE then pushes every hit from its own step by the slide drawn there, so a hit keeps its velocity
// and burst wherever it lands, and only the patched INPUT decides how far. A FREE landing belongs to the nearest
// step. Hits that land on one step play once: the nearest, else the earliest. The sources are neighbours in time,
// so a hit from the end of the loop slides into its start.
template <bool PresenceOnly>
inline GenLanding rawLanding(const GenSpec& spec, int part, int phase, int span, GenClock clock, std::uint64_t seed,
                             std::uint64_t starts, RandomHalf* half, detail::SlideWindow* window) noexcept
{
    const int n = cellSteps(spec, span);
    const auto hitFrom = [&](const GenChaos& c, int at, GenClock from) noexcept {
        return cellHit(spec, std::clamp(static_cast<int>(spec.hits) + c.hitDelta, 0, n), n,
                       static_cast<int>(spec.rotate) + c.rotDelta, part, at, from, seed, starts, half);
    };
    GenLanding l;
    if (! slides(spec))
    {
        // Peer prediction only needs structural modulation. Accent, timing and roll
        // draws are evaluated once on the lane that will actually play the hit.
        const bool movesHits = (spec.dest & kGenToHits) && ! spec.kitHits && ! model::genRhythm(spec.cell);
        if (PresenceOnly ? ! spec.groove && spec.woggle && ((spec.dest & kGenToRotate) || movesHits)
                         : spec.woggle != 0 || spec.burst != 0 || spec.roll != 0)
            l.chaos = woggleAt(spec, n, clock.sixteenth(), seed, starts);
        l.hit = hitFrom(l.chaos, phase, clock);
        return l;
    }
    constexpr int nearest = kGenSlideUnits / 2;
    // Bound the search with the same rounding as the actual patch. At
    // exactly half a step the earlier source belongs here, the later one
    // belongs to the next step (the landing interval is [-24, 24)).
    const int limit = detail::slideAt(spec, n, 1000);
    const int before = (limit + nearest) / kGenSlideUnits;
    const int after = (limit + nearest - 1) / kGenSlideUnits;
    const int loop = std::max(1, span);
    GenChaos here;
    const bool steppedOnly = PresenceOnly && spec.input == static_cast<std::uint8_t>(model::GenInput::Stepped);
    detail::WoggleDraws draws;
    for (int o = -before; o <= after; ++o)
    {
        const auto from = clock.advance(o);
        GenChaos c;
        if (PresenceOnly && window)
            c = window->at(spec, n, from.sixteenth(), seed, starts, draws, steppedOnly);
        else
        {
            c = detail::voltageAt(spec, from.sixteenth(), seed, starts, &draws, steppedOnly);
            c.slide = detail::slideAt(spec, n, detail::inputOf(spec, c));
        }
        if (o == 0)
            here = c;
        const int land = o * kGenSlideUnits + c.slide; // where the hit from `o` steps away lands, from this step
        if (land < -nearest || land >= nearest || (l.hit && std::abs(land) >= std::abs(l.offset)))
            continue;
        detail::patchNote(c, spec, n);
        if (hitFrom(c, detail::wrap(phase + o, loop), from))
        {
            l.hit = true;
            l.offset = land;
            l.chaos = c;
            l.from = o; // a slid hit drifts with the step it plays on
            if (PresenceOnly || land == 0)
                return l; // existence is settled, or no closer source can win
        }
    }
    if (! PresenceOnly && ! l.hit)
    {
        detail::patchNote(here, spec, n);
        l.chaos = here;
    }
    return l;
}

template <bool PresenceOnly = false>
inline GenLanding landAt(const GenSpec& g, int part, int phase, int span, GenClock clock, std::uint64_t seed,
                         std::uint64_t starts, RandomHalf* half = nullptr, detail::SlideWindow* window = nullptr) noexcept
{
    const auto point = g.fixed && ! g.kitHits && g.cell == model::kGenCellRandom
                           ? GenClock{static_cast<long long>(phase) * clock.stride, clock.stride}
                           : clock;
    if (! g.shaped())
        return rawLanding<PresenceOnly>(g, part, phase, span, point, seed, starts, half, window);
    const auto bit = stepBit(phase);
    if ((g.pins | g.rests) & bit)
        return {.hit = (g.pins & bit) != 0};
    const int shape = barShape(g, clock);
    // Preserve the downbeat. Answer by rotating only the weak pulses of each count.
    const int beat = cellSteps(g, span) == 12 ? 3 : 4;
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
    auto result = rawLanding<PresenceOnly>(g, part, source, span, point.advance(source - phase), seed, starts, half, window);
    const int density = std::clamp(g.activity + (g.balance - 50) * 2 / 3 +
                                       (shape == 3   ? 12
                                        : shape == 2 ? -25
                                                     : 0),
                                   0, 100);
    if (result.hit && density < 50)
    {
        // Thin the syncopations before losing the kick or the backbeat.
        const int rank = stepRank(g, phase, 307u + 31u * g.role);
        const bool foundation = g.role == model::kit::Kick || g.role == model::kit::Snare || g.role == model::kit::Clap;
        result.hit = (foundation && ! slotInBeat ? rank / 4 : rank) < density * 2;
    }
    else if (! result.hit && ((slotInBeat && density > 55 && ornamentRank(g, phase, beat) < density - 55) ||
                              (shape == 3 && fillStroke(g, clock))))
    {
        result.hit = true;
        result.chaos.velocity = g.role == model::kit::Snare || g.role == model::kit::Clap ? 48
                              : g.role == model::kit::Kick || (beat == 3 && slotInBeat == 2) ? 78 : 60;
    }
    return result;
}

// Reserve only early timing. A late pocket on a generated hit is not guaranteed
// on a programmed neighbour. FREE SLIDE needs its actual landing, not a blanket
// half-step reservation. GROOVE has a cheap pulse-specific bound.
inline int nextAdvance(const GenSpec& spec, int phase, int span, int steps, GenClock clock,
                       std::uint64_t seed, std::uint64_t starts, RandomHalf* half) noexcept
{
    if (spec.pins & stepBit(phase))
        return 0;
    const int pocket = std::min(0, static_cast<int>(spec.pocketUnits)) * GenClock::kTicks / std::max(1, clock.stride);
    int advance = std::clamp(-driftAt(spec, clock, seed, starts) - pocket, 0, kGenDriftReach);
    if (grooves(spec))
        advance += (grooveReach(detail::wrap(phase, steps), steps == 12) * spec.woggle + 99) / 100;
    else if (offGridSlide(spec))
    {
        // Reuse the same keyed parity as the note. A cold HALF search
        // would redraw the entire RANDOM prefix for every roll candidate.
        const auto next = landAt(spec, spec.part, phase, span, clock, seed, starts, half);
        advance += std::max(0, -next.offset * kGenDriftPerOffset);
    }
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
        detail::SlideWindow window;
        for (int delta = -1; delta <= 1; ++delta)
        {
            const int at = detail::wrap(phase + delta, span);
            bool hit = false;
            if (g.enabled)
            {
                const auto point = clock.advance(delta);
                if (g.shaped() || (! g.kitHits && g.cell == model::kGenCellRandom) ||
                    (! g.groove && g.woggle && g.dest))
                    hit = landAt<true>(g, g.part, at, span, point, seed, starts, half, &window).hit;
                else
                    hit = cellHit(g, g.hits, cellSteps(g, span), g.rotate, g.part, at, point, seed, starts);
                if (! hit && g.route != 2)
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
        d.offset = d.drift = 0;
    }
    else if (d.bare && action == KitAction::Soften)
        d.velocity = std::max(1, (d.velocity * 80 + 50) / 100);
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
    // GROOVE and unmodulated rolls only shade notes that can actually
    // sound. Keep the full source for legacy bursts, pins, fixed RANDOM
    // and phrase remapping, which can replace the voltage or its clock.
    const bool shadeLater = (spec.groove || (! spec.woggle && spec.roll && ! spec.phrase)) &&
                            ! spec.burst && ! spec.fixed && ! (spec.pins & stepBit(phase));
    auto l = shadeLater ? landAt<true>(spec, spec.part, phase, span, clock, seed, starts, half)
                        : landAt(spec, spec.part, phase, span, clock, seed, starts, half);
    auto& c = l.chaos;
    const bool hit = l.hit;
    d.hit = hit;
    d.from = hit ? l.from : 0;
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
    // A FREE hit carries its timing to the note it plays. Under ADD a programmed step keeps its own.
    if (hit && d.play && (spec.route != 2 || d.bare))
        d.offset = l.offset;
    // DRIFT times every step that plays, programmed or generated, by the woggle's voltage where it plays (driftWave),
    // apart from the rhythm.
    d.option = ! hit && (! stored || spec.route == 0) && mayReply(spec, phase, span);
    const bool rolls = hit && spec.roll && spec.route != 1;
    const bool addGroove = grooves(spec) && (hit || d.option);
    if (shadeLater && (rolls || addGroove))
    {
        const bool steppedOnly = ! addGroove || spec.input == static_cast<std::uint8_t>(model::GenInput::Stepped);
        const auto voltage = detail::voltageAt(spec, clock.sixteenth(), seed, starts, nullptr, steppedOnly);
        c.stepped = voltage.stepped;
        c.woggled = voltage.woggled;
    }
    if (d.play || d.option)
    {
        d.drift = driftAt(spec, clock, seed, starts);
        if (spec.pocketUnits && (d.bare || d.option))
            d.drift = std::clamp(d.drift + spec.pocketUnits * GenClock::kTicks / std::max(1, clock.stride),
                                 -kGenDriftReach, kGenDriftReach);
        if (addGroove)
        {
            const auto feel = grooveAt(spec, c, phase, cellSteps(spec, span));
            // Shade an ACTIVITY ghost at its own level instead of promoting it to a full hit.
            d.velocity = (c.velocity * feel.velocity + 50) / 100;
            if (spec.route != 2 || d.bare || d.option) // ADD leaves the timing of programmed steps alone
                d.drift += feel.timing;
        }
    }
    // The preview and WRITE STEPS need the same timing as the deferred live decision.
    if (rolls)
    {
        d.rollSample = static_cast<std::int16_t>(c.stepped);
        if (! parts.defer && ! (d.bare && parts.action == KitAction::Rest))
            funkyRoll(d, spec, phase, span, clock, seed, starts, parts, half);
    }
    else if (hit && c.burstRatchet >= 2)
        d.burst = c.burstRatchet;
    if (d.bare)
        d.ratchet = d.burst;
    if (d.bare && (spec.pins & stepBit(phase)))
    {
        d.drift = d.offset = d.burst = d.ratchet = 0;
        d.velocity = 100;
    }
    if (parts.action != KitAction::Keep)
        applyKit(d, parts.action, stored);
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
