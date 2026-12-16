// Parameter catalogue of the Freq Shifter (ours; engine side fx/effects/FreqShifter.cpp, descriptor "freqshift",
// knobs fx.freqshift.<key> in page order = internal index k). Every slot kind; no SYNC form, no options.
//   k0 SHIFT     −2000 … +2000 Hz, ±2000·(|i|/100)³    k3 SPREAD  0 … 100 %
//   k1 FEEDBACK  0 … 95 % (shown 0 … 100 %)             k4 RING    0 … 100 %
//   k2 DELAY     2 … 250 ms, 2·125^(i/100)             k5 MIX     0 … 100 %
// Defaults: +49 Hz up, no loop, 12 ms, half wet; on a send fully wet (the send's return is the effect).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kShift{-100, 101}, kPercent{0, 101};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtShift(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kShift);
    if (i == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "0 Hz"));
    const double a = (i < 0 ? -i : i) / 100.0;
    const double hz = 2000.0 * a * a * a;
    const char sign = i < 0 ? '-' : '+';
    if (hz < 1.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%.3f Hz", sign, hz));
    if (hz < 10.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%.2f Hz", sign, hz));
    if (hz < 100.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%.1f Hz", sign, hz));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%.0f Hz", sign, hz));
}
int fmtDelay(float v, char* b, int n) noexcept
{
    const double ms = 2.0 * std::pow(125.0, stepIndex(v, kPercent) / 100.0);
    if (ms < 10.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f ms", ms));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f ms", ms));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}

constexpr float kShiftDefault = 129.0f / 200.0f; // i = 29: +49 Hz
constexpr float kDelayDefault = 0.37f;           // 12 ms

constexpr EffectParamDef kParams[] = {
    {.key = "shift",
     .label = "SHIFT",
     .shortLabel = "SHIFT",
     .k = 0,
     .free = kShift,
     .defInsert = kShiftDefault,
     .defSend = kShiftDefault,
     .defMaster = kShiftDefault,
     .bipolar = true,
     .format = &fmtShift},
    {.key = "feedback", .label = "FEEDBACK", .shortLabel = "FEEDBACK", .k = 1, .free = kPercent, .format = &fmtPercent},
    {.key = "delay",
     .label = "DELAY",
     .shortLabel = "DELAY",
     .k = 2,
     .free = kPercent,
     .defInsert = kDelayDefault,
     .defSend = kDelayDefault,
     .defMaster = kDelayDefault,
     .format = &fmtDelay},
    {.key = "spread", .label = "SPREAD", .shortLabel = "SPREAD", .k = 3, .free = kPercent, .format = &fmtPercent},
    {.key = "ring", .label = "RING MOD", .shortLabel = "RING", .k = 4, .free = kPercent, .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 1.0f,
     .defMaster = 0.3f,
     .format = &fmtPercent},
};
} // namespace

const EffectParamSet kFreqShifterParamSet{
    "freqshift", kParams, {}, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
