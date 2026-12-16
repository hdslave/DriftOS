// Parameter catalogue of PLATE REVERB (ported from tristantinus's SP-16 APP, its own code; engine side
// fx/effects/PlateReverb.*, descriptor "platereverb", knobs fx.platereverb.<key>). The original's six knobs, each
// 0 … 100:
//   k0 PRE DELAY  0 … 80 ms (shown in ms here)       k1 ROOM SIZE  0 … 100 (glides)
//   k2 DECAY      0 … 100 (tank feedback 0.25 … 0.95) k3 DAMPING    0 … 100
//   k4 TONE       0 … 100                            k5 MIX        0 … 100 % (the shell's crossfade, the original's law)
// No options, no SYNC. Defaults are the original's (PRE DELAY 0, ROOM SIZE 50, DECAY 50, DAMPING 30, TONE 80); MIX is
// ours, REVERB's: 30 % on a track insert, 100 % on SEND (a return), 50 % on MASTER.
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kPercent{0, 101};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}
int fmtAmount(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d", stepIndex(v, kPercent)));
}
int fmtPreDelay(float v, char* b, int n) noexcept // 0.8 ms a step (fx::PlateReverb::preDelayMs)
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f ms",
                                0.8 * static_cast<double>(stepIndex(v, kPercent))));
}

constexpr EffectParamDef kParams[] = {
    {.key = "preDelay",
     .label = "PRE DELAY",
     .shortLabel = "PRE DLY",
     .k = 0,
     .free = kPercent,
     .defInsert = 0.0f,
     .defSend = 0.0f,
     .defMaster = 0.0f,
     .format = &fmtPreDelay},
    {.key = "size",
     .label = "ROOM SIZE",
     .shortLabel = "SIZE",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtAmount},
    {.key = "decay",
     .label = "DECAY",
     .shortLabel = "DECAY",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtAmount},
    {.key = "damping",
     .label = "DAMPING",
     .shortLabel = "DAMPING",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 0.3f,
     .defMaster = 0.3f,
     .format = &fmtAmount},
    {.key = "tone",
     .label = "TONE",
     .shortLabel = "TONE",
     .k = 4,
     .free = kPercent,
     .defInsert = 0.8f,
     .defSend = 0.8f,
     .defMaster = 0.8f,
     .format = &fmtAmount},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 1.0f,
     .defMaster = 0.5f,
     .format = &fmtPercent},
};
} // namespace

const EffectParamSet kPlateReverbParamSet{"platereverb", kParams, {}, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
