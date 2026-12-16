#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/ParamColumn.h"

namespace gui::screens
{
inline constexpr StripSpec kMidiMixStrip {
    "MIDI MIXER", {"midi.mix.volume", "midi.mix.pan", "midi.mix.send", "", "track.solo", "track.mute"},
    0, {"midi.mixCc.volume", "midi.mixCc.pan", "midi.mixCc.send", "", "track.solo", "track.mute"},
    "MIDI MIXER CC"};

inline void midiMixReadout(ScreenHost& host, int column, ParamColumnModel& model, std::array<FixedText<12>, 3>& text)
{
    if (host.state().shift || column < 0 || column >= static_cast<int>(text.size()))
        return;
    const auto i = static_cast<std::size_t>(column);
    constexpr std::array<int, 3> defaults {7, 10, 91};
    const int cc = static_cast<int>(trackParam(host, kMidiMixStrip.shiftColumns[i], host.state().selectedTrack,
                                               static_cast<float>(defaults[i])));
    if (cc < 0)
    {
        model.valueText = "OFF";
        model.inactive = true;
    }
    else if (cc != defaults[i])
    {
        text[i].format("CC %d", cc);
        model.subReadout = text[i].view();
    }
}
} // namespace gui::screens
