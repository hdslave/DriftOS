#pragma once

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cstdint>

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
    // Re-open only failed or replaced outputs. Retain the original gate for a simultaneous lift.
    std::uint32_t refresh = 0;
    bool dirty = false;
    float pendingX = 0, pendingY = 0;
    int wait = 0;

    template<class Send>
    void process(std::uint32_t enabled, bool down, float x, float y, int frames, int interval, Send send) noexcept
    {
        if (map != sent || ports != enabled || refresh)
        {
            // A port that stays connected keeps its gate through axis edits.
            const bool sameGate = down && map[0] == sent[0] && map[3] == sent[3];
            const auto leaving = sameGate ? ports & ~enabled : ports;
            if (held && sent[3] >= 0 && leaving)
                send(leaving, sent[0] - 1, sent[3], 0);
            held = held && sameGate && enabled;
            const auto joining = enabled & (~ports | refresh);
            if (held && joining && map[3] >= 0)
                send(joining, map[0] - 1, map[3], 127);
            refresh = 0;
            dirty = false;
            sent = map;
            ports = enabled;
            last.fill(-1);
            wait = 0;
        }
        if (!ports || !map[0])
            return;
        if (held != down)
        {
            // A quick drag can end before the next scheduled update. Finish it before lifting.
            if (!down && dirty)
                axes(pendingX, pendingY, 0, send);
            if (map[3] >= 0)
                send(ports, map[0] - 1, map[3], down ? 127 : 0);
            held = down;
            dirty = false;
            last.fill(-1);
            wait = 0;
        }
        if (!down)
            return;
        wait = std::max(0, wait - frames);
        if (wait)
        {
            pendingX = x;
            pendingY = y;
            dirty = true;
            return;
        }
        dirty = false;
        axes(x, y, interval, send);
    }

private:
    template<class Send>
    void axes(float x, float y, int interval, Send send) noexcept
    {
        for (unsigned axis = 0; axis < 2; ++axis)
        {
            const int cc = map[1 + axis];
            // One writer per CC. A touch switch wins, then X, then Y.
            if (cc < 0 || cc == map[3] || (axis == 1 && cc == map[1]))
                continue;
            const float position = std::clamp(axis == 0 ? x : y, 0.0f, 1.0f);
            int value = static_cast<int>(position * 127.0f + 0.5f);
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

    friend bool operator==(const TrackPad&, const TrackPad&) = default;

    template<class Send>
    void process(XyMidi& midi, std::uint32_t ports, int channel, int frames, int interval, Send send) const noexcept
    {
        const bool down = track > 0 && track <= base::kTracks && channel > 0 && channel <= base::kMidiChannels;
        if (down)
            midi.map = {channel, xCc, yCc, touchCc, reverse};
        constexpr float scale = 1.0f / 127.0f;
        midi.process(ports, down, x * scale, y * scale, frames, interval, send);
    }
};
} // namespace engine::midi_rt
