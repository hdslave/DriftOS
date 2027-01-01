#pragma once

#include "base/Limits.h"

#include <algorithm>
#include <array>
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
    std::array<int, base::kTracks> thru {}, capture {};
    int route(int source) const noexcept
    {
        int node = source;
        unsigned visited = 0;
        while (node >= 0 && node < base::kTracks)
        {
            if (visited & (1u << node))
                return 0; // no feedback, including longer cycles
            visited |= 1u << node;
            node = thru[static_cast<unsigned>(node)] - 1;
        }
        return thru[static_cast<unsigned>(source)];
    }
    int destination(int source, int channel) const noexcept
    {
        const int target = capture[static_cast<unsigned>(source)];
        return target == base::kTracks + 1 ? channel : target - 1;
    }
};
} // namespace engine::midi_rt
