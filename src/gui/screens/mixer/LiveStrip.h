// The heard VOLUME, PAN and SEND of a MIXER / OUTPUT SETTING strip (ParamSource::liveOf: a modulation, a step lock, a
// motion lane) for the accent marks of gui/widgets/LiveMarks.h, beside the set values the strip already carries.
// True when the host reports any of them. A MIDI strip shows its midi.mix values, which nothing modulates: none.
#pragma once

#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/widgets/ChannelStrip.h"

namespace gui::screens
{
inline bool liveStrip(ScreenHost& h, int t, ChannelStripModel& m) noexcept
{
    m.liveFaderDb = m.faderDb;
    m.liveVolume01 = m.volume01;
    m.livePan = m.pan;
    m.liveSend01 = m.send01;
    m.hasLive = false;
    if (m.midi)
        return false;
    const auto scope = h.state().trackScope(t);
    const auto& values = h.values();
    float v = 0;
    if (values.liveOf("track.volume", scope, v))
    {
        m.liveFaderDb = volumeDb(v);
        m.liveVolume01 = v / 127.0f;
        m.hasLive = true;
    }
    if (values.liveOf("track.pan", scope, v))
    {
        m.livePan = v / 64.0f;
        m.hasLive = true;
    }
    if (values.liveOf("send.amount", scope, v))
    {
        m.liveSend01 = v / 127.0f;
        m.hasLive = true;
    }
    return m.hasLive;
}

// What changes when a live value liveStrip reads may have changed (the strips redraw for those, not an FX knob's).
inline std::uint32_t liveStripSerial(const ParamSource& values) noexcept
{
    return values.liveSerialOf("track.volume") + values.liveSerialOf("track.pan") + values.liveSerialOf("send.amount");
}
} // namespace gui::screens
