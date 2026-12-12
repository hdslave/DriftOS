// GENERATE (model/Generative.h): the Euclidean cell and the clocked chaos that moves it. Pure, so the audio thread,
// the sequence grid and TO STEPS all hear the same rhythm. No allocation, no hidden state: a step's result is a
// function of the settings, the session seed, how many times the transport has started, and the step's clock.
//
//   cell     CELL EUCLID: hits placed by (i * hits) % length < hits, so a hit lands on step 0 and the rest are as
//            even as the pair allows. LENGTH 0 uses the span the track is looping (the pattern, or its own loop).
//            A rhythm (model::kGenRhythms) is its own steps; HITS and LENGTH leave it alone and the chaos only turns
//            it. RANDOM: each step hits with a chance of HITS / LENGTH, drawn again on every pass.
//   parts    BODY is that cell turned by ROTATE. ECHO is the same cell half a cycle later. GHOST is BODY's rests
//            (silent when the body is empty or full). HALF keeps BODY's downbeat with half the hits: for EUCLID the
//            Euclidean cell of half the hits, for a rhythm or RANDOM every other hit of BODY.
//   chaos    every RATE steps a new sample is drawn. SMOOTH glides from the previous sample to it (0 = hold the new
//            sample). DISTURB mixes in a second sample, the kick. WOGGLE scales how far that value moves HITS and
//            ROTATE. At WOGGLE 0 the cell is still and bare hits use velocity 100. BURST retriggers (2–8) the hits
//            the generator sounds itself (on an empty or PARAM step), when the stepped sample is hot.
//   clock    `clock` is the 16th-note index since the run began (the transport's grid, shared by every track). The
//            cell's own phase is `phase` within `span`, so a short cell tiles across the loop.
#pragma once

#include "base/IntMath.h"
#include "model/Generative.h"
#include "model/MusicTime.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace engine::seq
{
struct GenSpec
{
    bool enabled = false;
    std::uint8_t hits = 4;
    std::uint8_t length = 16;
    std::uint8_t rotate = 0;
    std::uint8_t part = 0;
    std::uint8_t woggle = 40;
    std::uint8_t rate = 3;
    std::uint8_t smooth = 35;
    std::uint8_t disturb = 30;
    std::uint8_t burst = 0;
    std::uint8_t route = 0; // model::GenRoute
    std::uint8_t seed = 0;
    std::uint8_t cell = 0; // model::kGenCellEuclid, a rhythm, or model::kGenCellRandom
    friend bool operator==(const GenSpec&, const GenSpec&) = default;
};

struct GenDecision
{
    bool play = false;
    bool bare = false; // a hit the generator added on a step with no trigger of its own
    bool hit = false;  // the cell hits this step (whatever ROUTE does with it)
    int velocity = 100;
    int ratchet = 0; // 0 = the track's retrigger; 2–8 = a burst on a bare hit
    int burst = 0;   // 2–8 when the chaos bursts this hit (bare or not); the caller decides who plays it
};

struct GenChaos
{
    int stepped = 0;      // −1000…1000 raw stepped sample
    int woggled = 0;      // −1000…1000 slewed + disturbed sample
    int hitDelta = 0;     // signed shift applied to hits
    int rotDelta = 0;     // signed shift applied to rotate
    int velocity = 100;   // 1…127 velocity driven by woggled
    int burstRatchet = 0; // 0 = no burst; 2–8 = burst count when stepped is hot
    bool clockEdge = false;
};

inline constexpr int kGenRates = 6;
inline constexpr int kGenRateSteps[kGenRates] = {1, 2, 4, 16, 32, 64};

inline GenSpec specFrom(const model::GenerativeSettings& s) noexcept
{
    GenSpec g;
    g.enabled = s.enabled;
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
    return g;
}

// The 16th sounding at `heardPpq` since the run began at `runStartPpq`.
inline long long masterStep(double heardPpq, double runStartPpq) noexcept
{
    const double steps = (heardPpq - runStartPpq) / model::musictime::kQuartersPerStep;
    return static_cast<long long>(std::floor(steps + 1e-9));
}

// Clock of loop step `phase` in the pass that contains `now` (the pass restarts every `span` 16ths).
inline long long stepClock(long long now, int phase, int span) noexcept
{
    if (span < 1)
        span = 1;
    long long within = now % span;
    if (within < 0)
        within += span;
    return now - within + phase;
}

// The transport 16th at which an own-grid loop step sounds, in the cycle that contains `now`. `stepQuarters` is the
// track's RATE. RESET PATTERN and N BARS start a new cycle on that boundary; FREE counts from the run. A 1/16 track
// agrees with stepClock.
inline long long phaseClock(long long now, int phase, int length, double stepQuarters, model::PhaseReset reset,
                            int patternSteps) noexcept
{
    if (length < 1)
        length = 1;
    if (phase < 0)
        phase = 0;
    else if (phase >= length)
        phase %= length;
    constexpr double sixteenth = model::musictime::kQuartersPerStep;
    if (! (stepQuarters > 0.0))
        stepQuarters = sixteenth;
    long long period = 0;
    if (reset == model::PhaseReset::Pattern)
        period = patternSteps > 0 ? patternSteps : 1;
    else if (reset != model::PhaseReset::Free)
        period = std::llround(model::trackloop::resetQuarters(reset, patternSteps) / sixteenth);
    long long origin = 0;
    long long local = now;
    if (period > 0)
    {
        origin = base::floorDivNear(now, period) * period;
        local = now - origin;
    }
    if (local < 0)
        local = 0;
    const double localQuarters = static_cast<double>(local) * sixteenth;
    long long kNow = static_cast<long long>(std::floor(localQuarters / stepQuarters + 1e-9));
    if (kNow < 0)
        kNow = 0;
    long long within = kNow % length;
    if (within < 0)
        within += length;
    const long long k = kNow - within + phase;
    return origin + std::llround(static_cast<double>(k) * (stepQuarters / sixteenth));
}

namespace detail
{
struct Rhythm
{
    std::uint64_t lo = 0, hi = 0;
    constexpr bool test(int i) const noexcept
    {
        if (i < 0 || i >= 128)
            return false;
        return i < 64 ? ((lo >> i) & 1ull) != 0 : ((hi >> (i - 64)) & 1ull) != 0;
    }
    constexpr void set(int i) noexcept
    {
        if (i < 0 || i >= 128)
            return;
        if (i < 64)
            lo |= std::uint64_t {1} << i;
        else
            hi |= std::uint64_t {1} << (i - 64);
    }
};

constexpr int wrap(int value, int length) noexcept
{
    if (length <= 1)
        return 0;
    int m = value % length;
    return m < 0 ? m + length : m;
}

constexpr Rhythm euclid(int hits, int steps) noexcept
{
    Rhythm r;
    if (steps < 1 || hits < 1)
        return r;
    if (hits > steps)
        hits = steps;
    for (int i = 0; i < steps; ++i)
        if ((i * hits) % steps < hits)
            r.set(i);
    return r;
}

inline std::uint64_t mix64(std::uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

inline int bipolar(std::uint64_t h) noexcept
{
    return static_cast<int>(h % 2001ull) - 1000; // −1000…1000
}
} // namespace detail

// True when step `index` of a cell of `steps` is a hit of `part` (0 body, 1 echo, 2 ghost, 3 half).
inline bool genHit(int hits, int steps, int rotate, int part, int index) noexcept
{
    if (steps < 1)
        return false;
    const int k = std::clamp(hits, 0, steps);
    const int i = detail::wrap(index, steps);
    const auto body = detail::euclid(k, steps);
    const int at = detail::wrap(i - rotate, steps);
    switch (part & 3)
    {
    case 1: return body.test(detail::wrap(at - steps / 2, steps));
    case 2: return k > 0 && k < steps && ! body.test(at);
    case 3: return detail::euclid(k / 2, steps).test(at);
    default: return body.test(at);
    }
}

// Clocked Wogglebug sample at transport 16th `clock` for a cell of `steps` steps.
inline GenChaos woggleAt(const GenSpec& spec, int steps, long long clock, std::uint64_t seed,
                         std::uint64_t starts) noexcept
{
    GenChaos c;
    const int n = std::clamp(steps, 1, 128);
    const int period = kGenRateSteps[spec.rate < kGenRates ? spec.rate : kGenRates - 1];
    const long long bucket = base::floorDivNear(clock, static_cast<std::int64_t>(period));
    const int pos = static_cast<int>(clock - bucket * period);
    const auto sample = [&](long long index, std::uint64_t salt) noexcept {
        const auto key = static_cast<std::uint64_t>(index) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ salt;
        return detail::bipolar(detail::mix64(seed ^ detail::mix64(starts ^ detail::mix64(key))));
    };
    const int prev = sample(bucket, 0);
    const int next = sample(bucket + 1, 0);
    const int slewed = period <= 1 ? next : prev + (next - prev) * pos / period;
    const int held = slewed + (next - slewed) * (100 - spec.smooth) / 100;
    const int kick = sample(bucket, 0xD15B0B);
    const int w = held + (kick - held) * static_cast<int>(spec.disturb) / 100;
    const int depth = spec.woggle;
    const int hitSwing = std::max(1, n / 4);
    const int rotSwing = std::max(1, n / 2);
    // Rounded, so a moderate WOGGLE still reaches the cell. The divisor is the full-scale product 1000 × 100.
    const auto scaled = [](int value, int amount, int swing) noexcept {
        const long long num = static_cast<long long>(value) * amount * swing;
        constexpr long long den = 100000;
        const long long half = den / 2;
        return static_cast<int>(num >= 0 ? (num + half) / den : (num - half) / den);
    };
    c.stepped = next;
    c.woggled = w;
    c.hitDelta = scaled(w, depth, hitSwing);
    c.rotDelta = scaled(w, depth, rotSwing);
    c.clockEdge = pos == 0;
    if (depth > 0)
    {
        const int unit = (w + 1000) / 2; // 0…1000
        c.velocity = std::clamp(40 + unit * 87 / 1000, 1, 127);
    }
    if (spec.burst > 0)
    {
        const int hot = (next + 1000) / 2;
        if (hot * 100 > (100 - static_cast<int>(spec.burst)) * 1000)
            c.burstRatchet = std::clamp(2 + (spec.burst * hot * 6 + 50000) / 100000, 2, 8); // 2 … 8 at BURST 100
    }
    return c;
}

// Steps in the cell: a rhythm's own; else LENGTH, or the span (LENGTH 0).
inline int cellSteps(const GenSpec& spec, int span) noexcept
{
    if (const auto* r = model::genRhythm(spec.cell))
        return r->steps;
    return spec.length == 0 ? std::clamp(span, 1, 128) : std::clamp(static_cast<int>(spec.length), 1, 32);
}

namespace detail
{
// RANDOM: does the step at transport 16th `clock` hit, at a chance of `hits` in `steps`? `salt` splits the stream.
inline bool chance(const GenSpec& spec, int hits, int steps, long long clock, std::uint64_t seed, std::uint64_t starts,
                   std::uint64_t salt) noexcept
{
    if (steps < 1 || hits < 1)
        return false;
    if (hits >= steps)
        return true;
    const auto key = static_cast<std::uint64_t>(clock) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ salt;
    const auto h = mix64(seed ^ mix64(starts ^ mix64(key ^ 0x52A9D0Full)));
    return static_cast<int>(h % static_cast<std::uint64_t>(steps)) < hits;
}

// Every other hit of `body` (the first, the third…), counted from the cell's step 0.
inline bool everyOther(const Rhythm& body, int at) noexcept
{
    if (! body.test(at))
        return false;
    int rank = 0;
    for (int i = 0; i < at; ++i)
        rank += body.test(i) ? 1 : 0;
    return (rank & 1) == 0;
}
} // namespace detail

// True when step `index` of the cell is a hit of `part`, with `hits` (EUCLID, RANDOM) and `rotate` already moved by
// the chaos. `clock` is that step's transport 16th (RANDOM draws on it); EUCLID and the rhythms ignore it. Under
// SEED LINK every RANDOM track draws from one stream: give tracks their own SEED for independent chances.
inline bool cellHit(const GenSpec& spec, int hits, int steps, int rotate, int part, int index, long long clock,
                    std::uint64_t seed, std::uint64_t starts) noexcept
{
    if (steps < 1)
        return false;
    if (spec.cell == model::kGenCellRandom)
    {
        const int k = std::clamp(hits, 0, steps);
        // ROTATE delays the draw, so a turned RANDOM track repeats another's hits `rotate` steps later.
        const auto body = [&](long long c) { return detail::chance(spec, k, steps, c - rotate, seed, starts, 0); };
        switch (part & 3)
        {
        case 1: return body(clock - steps / 2);
        case 2: return k > 0 && k < steps && ! body(clock);
        case 3: return body(clock) && detail::chance(spec, 1, 2, clock - rotate, seed, starts, 0x4A1F);
        default: return body(clock);
        }
    }
    const auto* rhythm = model::genRhythm(spec.cell);
    if (rhythm == nullptr)
        return genHit(hits, steps, rotate, part, index);
    detail::Rhythm body;
    body.lo = rhythm->hits;
    const int i = detail::wrap(index, steps);
    const int at = detail::wrap(i - rotate, steps);
    switch (part & 3)
    {
    case 1: return body.test(detail::wrap(at - steps / 2, steps));
    case 2: return ! body.test(at);
    case 3: return detail::everyOther(body, at);
    default: return body.test(at);
    }
}


inline GenDecision decide(const GenSpec& spec, bool stored, int phase, int span, long long clock, std::uint64_t seed,
                          std::uint64_t starts) noexcept
{
    GenDecision d;
    if (! spec.enabled)
    {
        d.play = stored;
        return d;
    }
    const int n = cellSteps(spec, span);
    const auto c = woggleAt(spec, n, clock, seed, starts);
    const int hits = std::clamp(static_cast<int>(spec.hits) + c.hitDelta, 0, n);
    const int rotate = static_cast<int>(spec.rotate) + c.rotDelta;
    const bool hit = cellHit(spec, hits, n, rotate, spec.part, phase, clock, seed, starts);
    d.hit = hit;
    d.velocity = c.velocity;
    if (hit && c.burstRatchet >= 2)
        d.burst = c.burstRatchet;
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
    if (d.bare && c.burstRatchet >= 2)
        d.ratchet = c.burstRatchet;
    return d;
}
} // namespace engine::seq
