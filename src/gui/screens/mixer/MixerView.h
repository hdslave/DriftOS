// What MIXER shows that is not a parameter value (v1 read fx::environment()): the SEND and MASTER device chains of the
// current scene for the FX SETTING card (each by its first device and its number of devices), and the bus MIXER last
// opened DEVICE CHAIN on (the last "mixer.busPage"). View name "mixer"; null = both NONE.
#pragma once

#include "base/CueSelection.h"

#include <string_view>

namespace gui::screens
{
struct MixerView
{
    std::string_view sendFx = "NONE", masterFx = "NONE"; // the chain's first device, wherever it sits
    int sendDevices = 0, masterDevices = 0;              // devices on SEND 1–4, MASTER 1–6
    int busPage = 0;                                     // 0 SEND, 1 MASTER
    base::CueSelection cue {}; // empty follows HP CUE
};
} // namespace gui::screens
