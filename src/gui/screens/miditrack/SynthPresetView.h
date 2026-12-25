#pragma once

#include "base/Limits.h"
#include "gui/screens/TrackInfo.h"

#include <array>
#include <string_view>

namespace gui
{
namespace screens
{
inline constexpr auto kSynthPresetView = "midi.synthPreset";
inline constexpr auto kSynthCcNamesView = "midi.synthCcNames";
inline constexpr auto kSynthParameterCommand = "midi.selectSynthParameter";
inline constexpr auto kSynthPresetCommand = "midi.selectSynthPreset";

struct SynthPresetView
{
    std::string_view name;
    bool as1 = true;
};

using SynthCcNames = std::array<std::array<std::string_view, base::kKnobs>, 4>;

// The selected track is an EXTERNAL MIDI track on the TORAIZ AS-1 preset. Without an app view (e.g. the renderer
// harness) the stored type says it: 3 is AS-1.
inline bool usesAs1(ScreenHost& host)
{
    const int track = host.state().selectedTrack;
    if (trackMode(host, track) != kExternalMidi)
        return false;
    const auto* preset = host.viewAs<SynthPresetView>(kSynthPresetView);
    return preset != nullptr ? preset->as1 : std::lround(trackParam(host, "track.type", track)) == 3;
}
} // namespace screens
} // namespace gui
