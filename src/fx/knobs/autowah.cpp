// Parameter catalogue of AUTO WAH (tristantinus's SP-16 APP; engine side fx/effects/AutoWah.cpp, descriptor
// "autowah", knobs fx.autowah.<key>). The track inserts only, as in the SP-16 APP. Defaults (the original's).
//   k0 SENS       0 … +36 dB into the envelope follower
//   k1 FREQUENCY  the sweep's bottom, 100·10^v Hz (100 Hz … 1 kHz)
//   k2 RANGE      0 … 5 octaves of sweep
//   k3 RESONANCE  the band-pass Q, 0.7 … 10
//   k5 MIX        0 … 100 % (the shell's CrossfadeK5)
// No options.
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
double step01(float v) noexcept
{
    return stepIndex(v, kPercent) / 100.0;
}
int fmtSens(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "+%.0f dB", 36.0 * step01(v)));
}
int fmtFreq(float v, char* b, int n) noexcept
{
    const double hz = 100.0 * std::pow(10.0, step01(v));
    if (hz >= 1000.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f kHz", hz / 1000.0));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f Hz", hz));
}
int fmtRange(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f oct", 5.0 * step01(v)));
}
int fmtQ(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "Q %.1f", 0.7 + 9.3 * step01(v)));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}

constexpr EffectParamDef kParams[] = {
    {.key = "sens",
     .label = "SENS",
     .shortLabel = "SENS",
     .k = 0,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtSens},
    {.key = "freq",
     .label = "FREQUENCY",
     .shortLabel = "FREQ",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.3f,
     .defSend = 0.3f,
     .defMaster = 0.3f,
     .format = &fmtFreq},
    {.key = "range",
     .label = "RANGE",
     .shortLabel = "RANGE",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.7f,
     .defSend = 0.7f,
     .defMaster = 0.7f,
     .format = &fmtRange},
    {.key = "resonance",
     .label = "RESONANCE",
     .shortLabel = "RESO",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtQ},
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
} // namespace

const EffectParamSet kAutoWahParamSet{"autowah", kParams, {}, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
