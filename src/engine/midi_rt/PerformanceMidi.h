#pragma once

#include "base/NoteRouting.h"
#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace engine
{
struct BlockContext;
namespace notes { class NoteRouter; struct PluginNotes; }
namespace seq { class Sequencer; }
} // namespace engine

namespace engine::midi_rt
{
// UI controls arrive independently. Process the complete mapping once per audio block.
// On reassignment, send the gate release to its original channel and controller first.
struct XyMidi
{
    std::array<int, 5> map {0, 85, 86, -1, 0};
    std::array<int, 5> sent {};
    std::array<int, 2> last {-1, -1};
    std::uint32_t ports = 0;
    bool held = false;
    int wait = 0;

    template<class Send>
    void process(std::uint32_t enabled, bool down, float x, float y, int frames, int interval, Send send) noexcept
    {
        if (map != sent || ports != enabled)
        {
            if (held && sent[3] >= 0)
                send(ports, sent[0] - 1, sent[3], 0);
            sent = map;
            ports = enabled;
            held = false;
            last.fill(-1);
            wait = 0;
        }
        if (!ports || !map[0])
            return;
        if (held != down)
        {
            if (map[3] >= 0)
                send(ports, map[0] - 1, map[3], down ? 127 : 0);
            held = down;
            last.fill(-1);
            wait = 0;
        }
        wait = std::max(0, wait - frames);
        if (!down || wait)
            return;
        for (unsigned axis = 0; axis < 2; ++axis)
        {
            const int cc = map[1 + axis];
            if (cc < 0)
                continue;
            int value = static_cast<int>(std::lround(std::clamp(axis == 0 ? x : y, 0.0f, 1.0f) * 127.0f));
            if (map[4] & (1 << axis))
                value = 127 - value;
            if (last[axis] != value)
            {
                send(ports, map[0] - 1, cc, value);
                last[axis] = value;
                wait = interval;
            }
        }
    }
};

// One finger controls the selected external instrument. Its track and controller numbers travel
// with the coordinates, so a busy UI cannot queue stale moves after a release or a change of track.
struct TrackPad
{
    std::uint8_t track = 0, x = 0, y = 0; // 1-based track, zero on release
    std::int8_t xCc = -1, yCc = -1, touchCc = -1;
    std::uint8_t reverse = 0, scene = 0;

    template<class Send>
    void process(XyMidi& midi, std::uint32_t ports, int channel, int frames, int interval, Send send) const noexcept
    {
        const bool down = track > 0 && track <= base::kTracks && channel > 0 && channel <= base::kMidiChannels;
        if (down)
            midi.map = {channel, xCc, yCc, touchCc, reverse};
        midi.process(ports, down, x / 127.0f, y / 127.0f, frames, interval, send);
    }
};

// A routed part has its own voice IDs and gates. Ending a part must not send All Notes Off to
// the whole instrument, since other tracks can still be playing it on other channels.
struct PartNotes
{
    struct Voice
    {
        const void* instrument;
        std::int64_t end;
        std::uint32_t owner;
        std::int32_t audition, id;
        int scene, part;
        std::uint8_t source, key;
        bool strip, fx;
    };
    std::array<Voice, 256> voices {};
    std::size_t count = 0;
    std::array<std::int32_t, base::kTracks> previews {};
    template<class Match, class Send>
    void finish(int frame, Match match, Send send) noexcept
    {
        for (std::size_t i = 0; i < count;)
        {
            if (!match(voices[i]))
            {
                ++i;
                continue;
            }
            const auto v = voices[i];
            voices[i] = voices[--count];
            send(v, frame, 0);
        }
    }
    template<class Send>
    void due(std::int64_t start, int frame, Send send) noexcept
    {
        finish(frame, [&](const Voice& v) { return v.end <= start + frame; },
               [&](const Voice& v, int, int) { send(v, static_cast<int>(std::max<std::int64_t>(0, v.end - start)), 0); });
    }
};

// Live state never enters a project. The first recordable On selects the first bar, and the
// end is a transport position, so a tempo change or a short looping pattern cannot extend a take.
struct CaptureWindow
{
    int scene = -1, mode = 0;
    double end = -1.0;
    bool running = false;
    void arm(int s, int m) noexcept { *this = {s, std::clamp(m, 0, 4)}; }
    void begin(double ppq) noexcept
    {
        if (running || !mode)
            return;
        running = true;
        if (mode > 1)
            end = (std::floor(ppq / 4.0) + (1 << (mode - 2))) * 4.0;
    }
};

struct PluginRouting
{
    struct Generated
    {
        const void* instrument = nullptr;
        int route = 0, capture = 0, scene = -1;
        bool release = false;
    };
    std::array<Generated, base::kTracks> generated_ {};
    struct Recorded
    {
        int source = -1, key = 0, channel = 0;
        std::int32_t id = -1, note = 0;
    };
    std::array<Recorded, 128> recorded_ {};

    void collect(int source, const void* instrument, const notes::PluginNotes* list, const BlockContext& ctx,
                 notes::NoteRouter& router, seq::Sequencer& sequencer) noexcept;
    std::array<CaptureWindow, base::kTracks> windows {};
    std::array<int, base::kTracks> legacyThru {}, legacyCapture {}, thru {}, capture {}, parts {};
    unsigned pluginMask = (1u << base::kTracks) - 1, partMask = 0, loaded = 0;
    int route(int source) const noexcept
    {
        const int dest = thru[static_cast<unsigned>(source)];
        return base::noteRouteLoops(thru, pluginMask | partMask, source, dest) ? 0 : dest;
    }
    int partDestination(int source) const noexcept
    {
        if (!(partMask & (1u << source)))
            return -1;
        const int dest = route(source);
        return dest > 0 && dest <= base::kTracks && (loaded & (1u << (dest - 1))) ? dest - 1 : -1;
    }
    int destination(int source, int channel) const noexcept
    {
        const int target = capture[static_cast<unsigned>(source)];
        if (target == base::kSplitParts)
        {
            for (unsigned mask = partMask; mask; mask &= mask - 1)
            {
                const int t = std::countr_zero(mask);
                if (parts[static_cast<unsigned>(t)] == base::part(source + 1, channel + 1) && partDestination(t) == source)
                    return t;
            }
            return source;
        }
        return target == base::kByChannel ? channel : target - 1;
    }
};
} // namespace engine::midi_rt
