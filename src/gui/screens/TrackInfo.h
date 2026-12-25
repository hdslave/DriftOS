// Shared reads of the screens (v1 ui/screens/home/TrackInfo.h): parameter values of one track through the host's
// ParamSource (never the model or the engine directly), the pad colour and the track's mode. Header-only, message
// thread, no allocation.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/theme/Theme.h"

#include <cmath>
#include <initializer_list>
#include <iterator>
#include <string_view>

namespace gui::screens
{
// The value of `key` for track t (1–16) in the current scene, or `fallback` when the key is unknown.
inline float trackParam(ScreenHost& host, std::string_view key, int track, float fallback = 0) noexcept
{
    if (host.values().spec(key) == nullptr)
        return fallback;
    return host.values().get(key, host.state().trackScope(track));
}

inline bool trackFlag(ScreenHost& host, std::string_view key, int track, bool fallback = false) noexcept
{
    return trackParam(host, key, track, fallback ? 1.0f : 0.0f) >= 0.5f;
}

inline void setTrackParam(ScreenHost& host, std::string_view key, int track, float v) noexcept
{
    if (const auto* spec = host.values().spec(key))
        host.values().set(key, host.state().trackScope(track), spec->clamp(v));
}

// The enum label of `key` for track t ("" when unknown), written into buf.
inline std::string_view trackLabel(ScreenHost& host, std::string_view key, int track, char* buf, int size) noexcept
{
    return host.values().label(key, host.state().trackScope(track), buf, size);
}

// Pad colour 1–16 of track t (track.colour = palette index 0–15, UI-228 / TRK-031; the model's default for track t
// is its own index, so HOME and MIXER show the default palette).
inline int padColour(ScreenHost& host, int track) noexcept
{
    if (host.values().spec("track.colour") == nullptr)
        return track;
    const int v = static_cast<int>(std::lround(trackParam(host, "track.colour", track)));
    return (v & (base::kTracks - 1)) + 1;
}

// Track t's pad colour as the current skin draws it (theme::trackColour of the THEME's palette): the track's ink on
// its screens (waveforms, envelopes, frames), so DRIFTOS shows its own inks.
inline std::uint32_t padInk(ScreenHost& host, int track, bool dim = false) noexcept
{
    return theme::trackColour(theme::palette(host.state().skin), padColour(host, track), dim);
}

// Track mode in v1's order (Sample 0, Midi 1, Thru 2, Instrument 3; Plugin 4, Deck 5) — the screens' branches were written against it —
// from the catalogue's track.type (SAMPLE, THRU, MIDI, AS-1, PLUGIN, DECK) when not SAMPLE, else from the HOME summary's
// type badge (v1: a track.mode of 0 fell back to the badge).
inline int trackMode(ScreenHost& host, int track) noexcept
{
    if (host.values().spec("track.type") != nullptr)
    {
        static constexpr int kFromType[] = {0, 2, 1, 3, 4, 5}; // PLUGIN: mode 4 (PR #16's TrackMode::Plugin)
        const int t = static_cast<int>(std::lround(trackParam(host, "track.type", track)));
        if (t > 0) // SAMPLE (0) falls through to the badge, as v1's m1::trackMode did
            return t < static_cast<int>(std::size(kFromType)) ? kFromType[t] : 0;
    }
    const auto badge = host.state().tracks[static_cast<std::size_t>((track - 1) & (base::kTracks - 1))].typeBadge;
    return badge == "MIDI"                         ? 1
           : badge == "THRU"                       ? 2
           : badge == "SYNTH" || badge == "AS-1"   ? 3
           : badge == "PLUG"                       ? 4
           : badge == "DECK"                       ? 5
                                                   : 0;
}

// The MIDI mixer (midi.mix.*) rather than the track's own audio mixer: a MIDI track, and an External Synth while its
// AUDIO IN is OFF (with an input on, the synth's audio plays through the track: its level and meters are the mixer).
inline bool midiMixed(ScreenHost& host, int track) noexcept
{
    const int mode = trackMode(host, track);
    return mode == 1 || (mode == 3 && std::lround(trackParam(host, "track.synthInput", track)) == 0);
}

// MOTION RECORD's M badge over several of a track's parameters (a mixer strip's VOLUME / PAN / SEND): the first
// recorded lane among `keys` in the current pattern (-1 = none) and the mark of them all (MotionMark: recording beats
// taken over beats ON beats OFF).
inline int motionMark(ScreenHost& host, int track, std::initializer_list<std::string_view> keys, std::uint8_t& mark)
{
    int first = -1;
    mark = 0;
    for (const auto key : keys)
    {
        int m = 0;
        const int lane = host.values().motionLane(key, host.state().trackScope(track), m);
        if (lane < 0)
            continue;
        if (first < 0)
            first = lane;
        const auto rank = [](int v) { return v == 3 ? 4 : v == 4 ? 3 : v == 1 ? 2 : v == 2 ? 1 : 0; };
        if (rank(m) > rank(mark))
            mark = static_cast<std::uint8_t>(m);
    }
    return first;
}
} // namespace gui::screens
