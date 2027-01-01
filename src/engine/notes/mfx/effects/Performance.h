// Note processors. Timed events use the slot queue. Live harmony children remember the parent's ID
// independently of the current knob values, including when their slot is bypassed before release.
#pragma once
#include "base/Limits.h"
#include "engine/notes/mfx/Core.h"
#include <algorithm>
#include <memory>

namespace engine::notes::mfx::performance
{
using Type = fxp::Type;
struct State
{
    unsigned index = 0;
    std::int64_t chord = -1;
    int string = 0;
};
inline void init(void* state) noexcept { std::construct_at(static_cast<State*>(state)); }
inline int length(double x) noexcept { return static_cast<int>(std::clamp(x, 1.0, 2147483647.0)); }
inline std::uint8_t velocity(int v) noexcept { return static_cast<std::uint8_t>(std::clamp(v, 1, 127)); }
inline int snap(int key, const int* p, const Ctx& c) noexcept
{
    constexpr unsigned masks[] = {0, 0xab5, 0x5ad, 0x6ad, 0x6b5, 0x295, 0x4a9, 0x4e9, 0x9ad};
    const int root = p[1] == 0 ? c.keyRoot : p[1] - 1;
    if (p[0] == 0 && c.keyRoot < 0)
        return key;
    const unsigned mask = masks[p[0] == 0 ? (c.keyMinor ? 2 : 1) : p[0]];
    for (int i = 0; i < 12; ++i)
        for (int dir : {-1, 1})
        {
            if ((dir < 0 && p[2] == 1) || (dir > 0 && p[2] == 2))
                continue;
            const int k = key + i * dir;
            if (k >= 0 && k < 128 && ((mask >> ((k + 12 - std::max(0, root)) % 12)) & 1u))
                return k;
        }
    return -1;
}
inline void strum(State& s, const int* p, const Ctx& c, Rng& random, const Ev* in, int count, Emit& out) noexcept
{
    for (int i = 0; i < count;)
    {
        if (in[i].kind == Off)
        {
            out.now(in[i++]);
            continue;
        }
        const auto now = c.t0 + in[i].off;
        if (s.chord < 0 || now - s.chord > 25 * c.samplesPerMs())
        {
            s.chord = now;
            s.string = 0;
            ++s.index;
        }
        int order[kBlockMax];
        int n = 0;
        const bool down = p[1] == 1 || (p[1] == 2 && s.index % 2 == 0);
        while (i < count && in[i].kind == On && c.t0 + in[i].off - s.chord <= 25 * c.samplesPerMs())
        {
            order[n] = i++;
            for (int j = n; j > 0 && (down ? in[order[j]].key > in[order[j-1]].key
                                          : in[order[j]].key < in[order[j-1]].key); --j)
                std::swap(order[j], order[j-1]);
            ++n;
        }
        if (p[1] == 3)
            for (int j = n - 1; j > 0; --j)
                std::swap(order[j], order[random.below(j+1)]);
        for (int j = 0; j < n; ++j)
        {
            auto e = in[order[j]];
            e.vel = velocity(e.vel * (100 + p[2] * s.string) / 100);
            out.at(e, e.off + s.string * p[0] * c.samplesPerMs());
            s.string = std::min(kBlockMax, s.string + 1);
        }
    }
}
template<Type T>
inline void process(void* state, const int* p, const Ctx& c, Rng& random, const Ev* in, int count, Emit& out) noexcept
{
    auto& s = *static_cast<State*>(state);
    if constexpr (T == Type::Strum)
        return strum(s, p, c, random, in, count, out);
    for (int i = 0; i < count; ++i)
    {
        auto e = in[i];
        if (e.kind == Off)
        {
            out.now(e);
            continue;
        }
        if constexpr (T == Type::Harmonize || T == Type::Stack)
        {
            const auto add = [&](int k, int level) {
                if (k < 0 || k > 127)
                    return;
                auto voice = e;
                voice.key = static_cast<std::uint8_t>(k);
                voice.vel = velocity((e.vel * level + 50) / 100);
                voice.id = c.newId();
                out.child(voice, e.id);
            };
            if constexpr (T == Type::Harmonize)
            {
                if (p[5])
                    out.now(e);
                for (int j = 0; j < 3; ++j)
                    if (p[j])
                        add(stepPitch(e.key, p[j], p[3] ? c.keyRoot : -1, c.keyMinor), p[4]);
            }
            else
            {
                out.now(e);
                for (int j = 1; j < p[0]; ++j)
                    add(e.key, 100);
                for (int j = 1; j <= 3; ++j)
                    if (p[j])
                        add(e.key + p[j] * (j == 1 ? 12 : 1), 100);
            }
            continue;
        }
        if constexpr (T == Type::Quantize)
        {
            const int key = snap(e.key, p, c);
            if (key < 0)
                continue;
            e.key = static_cast<std::uint8_t>(key);
        }
        if constexpr (T == Type::Humanize)
        {
            e.vel = velocity(e.vel + random.below(2 * p[1] + 1) - p[1]);
            if (e.len > 0)
                e.len = length(e.len * (100.0 + random.below(2 * p[2] + 1) - p[2]) / 100);
            out.at(e, e.off + random.below(p[0] + 1) * c.samplesPerMs());
            continue;
        }
        if constexpr (T == Type::Chance)
        {
            const bool pass = random.below(100) < p[0];
            if (s.index++ % static_cast<unsigned>(std::max(1, p[1])) || ! pass)
                continue;
        }
        if constexpr (T == Type::Delay)
        {
            out.now(e);
            constexpr int feedbackClock = 6;
            double time = e.off / c.sps;
            double gate = e.len > 0 ? e.len : p[0] * c.sps / 120.0;
            int key = e.key;
            for (int j = 0; j < p[2]; ++j)
            {
                time += std::max(1, p[0] + j * p[feedbackClock]) / 120.0;
                key += p[4] == 25 ? random.below(49) - 24 : p[4];
                const int v = e.vel * p[1] / 127 + j * p[3];
                if (v <= 0 || key < 0 || key > 127)
                    break;
                auto x = e;
                x.key = static_cast<std::uint8_t>(key);
                x.vel = velocity(v);
                x.id = c.newId();
                x.len = length(gate);
                gate *= (100 + p[5]) / 100.0;
                out.atSteps(x, time);
            }
            continue;
        }
        if constexpr (T == Type::Play)
        {
            if (e.len > 0)
                e.len = length(e.len * (p[2] / 100.0) * fxp::stretchRatios[static_cast<std::size_t>(p[0])]);
            e.vel = velocity(e.vel + p[3]);
            out.atSteps(e, e.off / c.sps + std::max(0, p[1]) / 120.0);
            continue;
        }
        if constexpr (T == Type::Grid)
        {
            // Negative clock values borrow the earliest shift from the sequencer. Restore
            // that lead on all other cells, so a zero offset still plays on the grid.
            const int lead = e.src == FromSeq ? c.gridLead : 0;
            const int cell = static_cast<int>(std::floor(c.pass + e.off / c.sps + lead / 120.0 + 0.5)) & (base::kStepsPerBar - 1);
            const auto* row = c.groove + cell * 4;
            const int key = e.key + row[0];
            if (key < 0 || key > 127)
                continue;
            e.key = static_cast<std::uint8_t>(key);
            e.vel = velocity(e.vel + row[3]);
            if (e.len > 0)
                e.len = length(e.len + row[2] * c.sps / 120.0);
            out.atSteps(e, e.off / c.sps + std::max(0, row[1] + lead) / 120.0);
            continue;
        }
        out.now(e);
    }
}
template<Type T>
inline const Kernel& effect() noexcept
{
    static constexpr Kernel k {T, init, process<T>, init};
    return k;
}
} // namespace engine::notes::mfx::performance
