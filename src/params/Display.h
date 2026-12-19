// The value laws the GUI draws parameter values with (plan §12: gui may include params, not model): the amp-envelope
// time map (model/EnvTime.h), 2000 MODE's amp envelope (model/Mode2000Envelope.h), the playback region's rules
// (model/PlaybackGrid.h), the LFO laws (model/LfoLaw.h) and the pad scales (model/Scales.h), re-exported so a screen
// shows the very numbers the engine plays. One source of truth: these are aliases, not copies.
#pragma once

#include "model/AftertouchLaw.h"
#include "model/EnvTime.h"
#include "model/Mode2000.h"
#include "model/LfoLaw.h"
#include "model/Mode2000Envelope.h"
#include "model/PlaybackGrid.h"
#include "model/RibbonLaw.h"
#include "model/Scales.h"
#include "model/TouchArp.h"

namespace params::display
{
namespace aftertouch = ::model::aftertouch;
namespace ampenv = ::model::ampenv;
namespace mode2000 = ::model::mode2000;
namespace ampenv2000 = ::model::ampenv2000;
namespace lfo = ::model::lfo;
namespace playback = ::model::playback;
namespace touch = ::model::touch;
namespace ribbon = ::model::ribbon;
namespace scales = ::model::scales;
} // namespace params::display
