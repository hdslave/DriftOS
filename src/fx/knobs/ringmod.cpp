// Parameter catalogue of RING MOD (tristantinus's SP-16 APP; engine side fx/effects/RingMod.cpp, descriptor
// "ringmod", knobs fx.ringmod.<key>). The track inserts only, as in the SP-16 APP. Defaults (the original's: 316 Hz,
// no wobble, fully wet).
//   k0 FREQUENCY  carrier 20·250^v Hz (20 Hz … 5 kHz), 101 steps
//   k1 DEPTH      0 … 100 % carrier wobble (±2 octaves at 100)
//   k2 RATE       the wobble LFO, Family::Tremolo (0.05 … 20 Hz, SYNC 8 BAR … 1/16: `<id>.div`)
//   k5 MIX        0 … 100 % (the shell's CrossfadeK5)
// Option SYNC (the model's `sync` field).
#include "fx/Knobs.h"

#include <cmath>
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
int fmtFreq(float v, char* b, int n) noexcept
{
    const double hz = 20.0 * std::pow(250.0, stepIndex(v, kPercent) / 100.0);
    if (hz >= 1000.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f kHz", hz / 1000.0));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), hz >= 100.0 ? "%.0f Hz" : "%.1f Hz", hz));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}

constexpr EffectParamDef kParams[] = {
    {.key = "freq",
     .label = "FREQUENCY",
     .shortLabel = "FREQ",
     .k = 0,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtFreq},
    {.key = "depth", .label = "DEPTH", .shortLabel = "DEPTH", .k = 1, .free = kPercent, .format = &fmtPercent},
    {.key = "rate",
     .label = "RATE",
     .shortLabel = "RATE",
     .k = 2,
     .free = {0, 101},
     .sync = {0, 8},
     .family = Family::Tremolo,
     .defInsert = 0.4f,
     .defSend = 0.4f,
     .defMaster = 0.4f},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtPercent},
};
constexpr EffectOptionDef kOptions[] = {
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC"},
};
} // namespace

const EffectParamSet kRingModParamSet{"ringmod", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
