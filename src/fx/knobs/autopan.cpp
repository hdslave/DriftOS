// Parameter catalogue of AUTO PAN (tristantinus's SP-16 APP; engine side fx/effects/LfoGain.*, descriptor "autopan"
// in AutoPan.cpp, knobs fx.autopan.<key>). The track inserts only, as in the SP-16 APP. Defaults (the original's:
// 1 Hz, full depth, sine).
//   k0 RATE   Family::Tremolo (0.05 … 20 Hz, SYNC 8 BAR … 1/16: `<id>.div`)
//   k1 DEPTH  0 … 100 %
//   k2 SHAPE  0 … 100 % (sine → square)
// Option SYNC (the model's `sync` field). No MIX (WetOnly: DEPTH is the amount).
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

constexpr EffectParamDef kParams[] = {
    {.key = "rate",
     .label = "RATE",
     .shortLabel = "RATE",
     .k = 0,
     .free = {0, 101},
     .sync = {0, 8},
     .family = Family::Tremolo,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f},
    {.key = "depth",
     .label = "DEPTH",
     .shortLabel = "DEPTH",
     .k = 1,
     .free = kPercent,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtPercent},
    {.key = "shape", .label = "SHAPE", .shortLabel = "SHAPE", .k = 2, .free = kPercent, .format = &fmtPercent},
};
constexpr EffectOptionDef kOptions[] = {
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC"},
};
} // namespace

const EffectParamSet kAutoPanParamSet{"autopan", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
