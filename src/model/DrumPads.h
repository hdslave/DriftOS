// The DRUM MAP a track gets with an instrument whose keys are drums: Foundry's sixteen, on keys 36 to 51 in pad order
// (pad 1 bottom left), each pad with its drum's name.
#pragma once

#include "base/Limits.h"
#include "model/Track.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace model::drums
{
inline constexpr std::string_view kFoundryId = "com.hdslave.foundry";
inline constexpr int kFoundryPadRoot = 36;
inline constexpr std::array<std::string_view, base::kPads> kFoundryNames {
    "Bass Drum",   "Snare Drum", "Hand Clap", "Closed Hat", "Bass Drum 2", "Rim Shot", "Crash",   "Open Hat",
    "Low Tom",     "Mid Tom",    "High Tom",  "Cowbell",    "Ride",        "Claves",   "Maracas", "Conga"};

inline bool isFoundry(const Track& track) noexcept
{
    return track.type == TrackType::Plugin && track.plugin.id == kFoundryId;
}

// Put the map on a scale; its ROOT NOTE and AREA stay for the player's other scales.
inline void setFoundryPads(MidiScale& scale)
{
    scale.type = scales::kDrumMap;
    scale.drumMapName = "Foundry";
    for (std::size_t pad = 0; pad < scale.drumNotes.size(); ++pad)
    {
        scale.drumNotes[pad] = static_cast<std::uint8_t>(kFoundryPadRoot + pad);
        scale.drumNames[pad] = kFoundryNames[pad];
    }
}

// The scale a Foundry track starts with.
inline MidiScale foundryPadMap()
{
    MidiScale scale;
    scale.rootNote = kFoundryPadRoot;
    setFoundryPads(scale);
    return scale;
}

// The scale is still the one foundryPadMap gave (0.0.7 gave it without the names).
inline bool isFoundryPadMap(const MidiScale& scale)
{
    auto map = foundryPadMap();
    if (scale == map)
        return true;
    map.drumNames = {};
    return scale == map;
}
} // namespace model::drums
