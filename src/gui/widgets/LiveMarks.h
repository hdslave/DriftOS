// The live marks: where a parameter is heard now when a modulation (LFO, ENV, AT, the touch strip), a step lock or a
// motion lane moves it off its set value (ParamSource::liveOf). One style in the theme's accent, beside the set value
// (which stays the readout): on a value track a soft span from the set value to the heard one and a tick at the
// heard one; on a knob or ring arc a dot with a halo; on a fader a cap across the meter and a thin span from the set
// marker. Nothing is drawn while the heard value sits within a pixel of the set one.
#pragma once

#include "gui/core/Widget.h"

#include <cstdint>

namespace gui
{
struct ChannelStripModel;

namespace live
{
std::uint32_t ink(const tokens::Palette&, bool grey = false) noexcept;
// A horizontal value track tx … tx + tw at ty; `t` and `heard` normalised 0–1.
void trackMark(DrawList&, const tokens::Palette&, float tx, float tw, float ty, float t, float heard, bool grey = false);
// A dot of `size` lpx centred at (x, y), in a halo.
void dot(DrawList&, const tokens::Palette&, float x, float y, float size = 8);
// On an arc of radius r round (cx, cy) from 135° over 270° (a knob, a MiniRing): the dot at `heard` (0–1), none within
// 1.5 lpx of `set`.
void arcDot(DrawList&, const tokens::Palette&, float cx, float cy, float r, float set, float heard, float size = 8);
// A vertical fader on a meter x … x + w: the cap at yHeard and a span from ySet.
void faderMark(DrawList&, const tokens::Palette&, float x, float w, float ySet, float yHeard);
// A MIXER / OUTPUT SETTING strip's marks (ChannelStripModel::hasLive): fader, SEND ring and PAN position.
void channelStrip(DrawList&, const UiContext&, const ChannelStripModel&, bool classic);
} // namespace live
} // namespace gui
