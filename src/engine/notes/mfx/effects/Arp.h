// MIDI FX ARP (ported from tristantinus's SP-16 APP, its own code): the notes held now (pads, MIDI in, the sequencer's
// chords and overlapping step notes: a step note counts as held for its length) play one at a time on a RATE grid
// (1/32 … 1/2, triplets and dotted; locked to the transport, free-running while stopped), MODE UP / DOWN / UP-DN /
// RANDOM / PLAYED, over OCTAVES 1–4, each note GATE % of the rate long. The held notes themselves do not sound.
// LATCH ON: released notes keep playing until a new note arrives after all were released (it starts a new set);
// turning LATCH OFF drops them at once.
//
// Grid edges: one tolerance (kEdge, in grid units) for both ends of a block, so a tick on a block boundary belongs to
// the later block only. A tick a hair before the boundary could otherwise pass this block's end test and the next
// block's start test too and play twice (heard as an arp one note off from pass to pass).
// PLAY forgets an empty tick of the stopped grid: the first tick after PLAY plays the notes once, not again for a
// tick missed a few samples before PLAY.
#pragma once

#include "engine/notes/mfx/Core.h"

#include <algorithm>
#include <climits>
#include <memory>

namespace engine::notes::mfx::arpfx
{
using namespace params::midifx::arp;
inline constexpr int kHeld = 16;
inline constexpr int kMaxOctaves = 4;
inline constexpr int kTol = 96;       // samples: a note this late after an empty grid tick still plays on it
inline constexpr double kEdge = 1e-7; // grid units

struct State
{
    struct H
    {
        Ev e;
        std::int64_t end = 0;
        std::uint32_t order = 0;
        bool released = false;
    } h[kHeld];
    int n = 0;
    std::uint32_t order = 0, step = 0;
    std::int64_t missedAt = -1;
};
static_assert(sizeof(State) <= kStateBytes);

inline void init(void* st) noexcept { std::construct_at(static_cast<State*>(st)); }

// The played order of the held notes: entry = held index | octave << 5.
inline int sequence(const State& s, int mode, int octaves, std::uint8_t* out, bool played = false) noexcept
{
    int idx[kHeld], m = 0;
    for (int i = 0; i < s.n; ++i)
        idx[m++] = i;
    for (int i = 1; i < m; ++i) // UP / DOWN / RANDOM: by key; PLAYED: by arrival
        for (int j = i; j > 0; --j)
        {
            const auto& a = s.h[idx[j - 1]];
            const auto& b = s.h[idx[j]];
            const bool swap = (played || mode == Played) ? b.order < a.order
                                             : (b.e.key < a.e.key || (b.e.key == a.e.key && b.order < a.order));
            if (! swap)
                break;
            std::swap(idx[j], idx[j - 1]);
        }
    int k = 0;
    for (int o = 0; o < octaves; ++o)
        for (int i = 0; i < m; ++i)
            if (s.h[idx[i]].e.key + 12 * o <= 127)
                out[k++] = static_cast<std::uint8_t>(idx[i] | o << 5);
    if (mode == Down)
        std::reverse(out, out + k);
    if (mode == Alternate && k > 1)
    {
        const int up = k;
        for (int i = up - 1; i >= 0; --i)
            out[k++] = out[i];
    }
    if (mode == UpDown && k > 2)
    {
        const int up = k;
        for (int i = up - 2; i >= 1; --i)
            out[k++] = out[i];
    }
    return k;
}

inline void process(void* sv, const int* p, const Ctx& c, Rng& rng, const Ev* in, int nin, Emit& em) noexcept
{
    auto& s = *static_cast<State*>(sv);
    if (c.started)
    {
        s.step = 0;
        s.missedAt = -1;
    }
    const double rate = params::midifx::syncSteps(p[Rate]);
    const int octaves = std::clamp(p[Octaves], 1, kMaxOctaves);
    const bool latch = p[Latch] != 0;
    const auto len = static_cast<std::int32_t>(std::max(32.0, rate * c.sps * std::clamp(p[Gate], 10, 200) / 100.0));
    if (! latch) // LATCH OFF: notes it kept after their release stop now, and do not join the next held set
    {
        int w = 0;
        for (int i = 0; i < s.n; ++i)
            if (! s.h[i].released)
                s.h[w++] = s.h[i];
        s.n = w;
    }
    auto release = [&](int i) {
        if (latch && ! s.h[i].e.audition)
            s.h[i].released = true;
        else
            s.h[i] = s.h[--s.n];
    };
    auto expire = [&](std::int64_t now) {
        for (int i = s.n - 1; i >= 0; --i)
            if (! s.h[i].released && s.h[i].end <= now)
                release(i);
    };
    auto fire = [&](int off) {
        const std::int64_t now = c.t0 + off;
        expire(now + 1);
        std::uint8_t seq[kHeld * kMaxOctaves * 2];
        const int k = sequence(s, p[Mode], octaves, seq, p[Order] != 0);
        if (k == 0)
        {
            s.missedAt = now;
            return;
        }
        s.missedAt = -1;
        const int pick = p[Mode] == Random ? rng.below(k) : static_cast<int>(s.step % static_cast<std::uint32_t>(k));
        ++s.step;
        const auto& src = s.h[seq[pick] & 31];
        Ev x = src.e;
        x.kind = On;
        x.key = static_cast<std::uint8_t>(src.e.key + 12 * (seq[pick] >> 5));
        x.len = len;
        x.id = c.newId();
        em.put(x, off);
    };
    auto take = [&](const Ev& e) {
        if (e.kind == On)
        {
            bool any = false; // LATCH: the first note after all were released starts a new set
            for (int i = 0; i < s.n; ++i)
                any = any || ! s.h[i].released;
            if (latch && ! any && ! e.audition)
                s.n = 0;
            int w = s.n;
            if (w >= kHeld)
            {
                w = 0;
                for (int i = 1; i < s.n; ++i)
                    if (s.h[i].order < s.h[w].order)
                        w = i;
            }
            else
                ++s.n;
            s.h[w].e = e;
            s.h[w].end = e.len > 0 ? c.t0 + e.off + e.len : INT64_MAX;
            s.h[w].order = ++s.order;
            s.h[w].released = false;
            return;
        }
        for (int i = 0; i < s.n; ++i)
            if (s.h[i].e.id == e.id && ! s.h[i].released)
            {
                release(i);
                return;
            }
        em.now(e); // not one of its notes (a key held before ARP took the slot): its release passes, as in every effect
    };
    int ii = 0;
    auto group = [&](int lim) {
        while (ii < nin && in[ii].off <= lim)
        {
            const int o = in[ii].off;
            while (ii < nin && in[ii].off == o)
                take(in[ii++]);
            if (s.missedAt >= 0 && c.t0 + o - s.missedAt <= kTol && s.n > 0)
                fire(o);
        }
    };
    const double first = std::ceil(c.pos / rate - kEdge) * rate;
    const double endG = c.pos / rate + c.n / c.sps / rate - kEdge;
    for (double g = first; g / rate < endG; g += rate)
    {
        int off = static_cast<int>((g - c.pos) * c.sps + 1e-6);
        off = std::clamp(off, 0, c.n - 1);
        group(off);
        fire(off);
    }
    group(c.n);
}
// STOP: the sequencer's notes leave; held pads and MIDI-in keys stay (a latched set stays too).
inline void stop(void* sv) noexcept
{
    auto& s = *static_cast<State*>(sv);
    int w = 0;
    for (int i = 0; i < s.n; ++i)
        if (s.h[i].e.src != FromSeq)
            s.h[w++] = s.h[i];
    s.n = w;
    s.missedAt = -1;
}
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Arp, init, process, stop};
    return k;
}
} // namespace engine::notes::mfx::arpfx
