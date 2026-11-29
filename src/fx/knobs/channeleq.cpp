// Parameter catalogue of CHANNEL EQ (tristantinus's SP-16 APP; engine side fx/effects/ChannelEq.cpp, descriptor
// "channeleq", knobs fx.channeleq.<key>). The track inserts only, as in the SP-16 APP. Defaults (flat: every gain
// 0 dB, LO CUT OFF, MID FREQ 1 kHz).
//   k0 LO CUT       OFF, 20 … 600 Hz (12 dB/oct)
//   k1 LOW GAIN     ±15.0 dB, shelf at 100 Hz
//   k2 MID FREQ     100 Hz … 10 kHz
//   k3 MID GAIN     ±15.0 dB, bell, Q 1.0
//   k4 HI GAIN      ±15.0 dB, shelf at 8 kHz
//   k5 OUTPUT GAIN  ±15.0 dB
// SHIFT adds HI CUT, LO FREQ, MID Q and HI FREQ. Gains in 0.1 dB steps. No MIX (WetOnly), no options.
#include "fx/Knobs.h"
#include "fx/effects/ChannelEq.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kStep{0, 101}, kGain{-150, 151};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtHz(double hz, char* b, int n) noexcept
{
    if (hz >= 1000.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f kHz", hz / 1000.0));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f Hz", hz));
}
int fmtLoCut(float v, char* b, int n) noexcept // step 0 = OFF; 1 … 100 → 20·30^((s − 1)/99) Hz
{
    const int s = stepIndex(v, kStep);
    if (s <= 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "OFF"));
    return fmtHz(20.0 * std::pow(30.0, (s - 1) / 99.0), b, n);
}
int fmtMid(float v, char* b, int n) noexcept
{
    return fmtHz(100.0 * std::pow(100.0, stepIndex(v, kStep) / 100.0), b, n);
}
int fmtHiCut(float v, char* b, int n) noexcept
{
    const double hz = ChannelEq::hiCutHz(v);
    return hz > 0 ? fmtHz(hz, b, n) : put(n, std::snprintf(b, static_cast<std::size_t>(n), "OFF"));
}
int fmtLoFreq(float v, char* b, int n) noexcept { return fmtHz(ChannelEq::lowShelfHz(v), b, n); }
int fmtHiFreq(float v, char* b, int n) noexcept { return fmtHz(ChannelEq::highShelfHz(v), b, n); }
int fmtMidQ(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.2f", ChannelEq::midQ(v)));
}
int fmtGain(float v, char* b, int n) noexcept // tenths of a dB
{
    const int t = stepIndex(v, kGain);
    if (t == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "0.0 dB"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%d.%d dB", t > 0 ? '+' : '-', (t > 0 ? t : -t) / 10,
                                (t > 0 ? t : -t) % 10));
}

constexpr EffectParamDef gain(std::string_view key, std::string_view label, std::string_view shortLabel, int k)
{
    return {.key = key,
            .label = label,
            .shortLabel = shortLabel,
            .k = static_cast<std::int8_t>(k),
            .free = kGain,
            .defInsert = 0.5f,
            .defSend = 0.5f,
            .defMaster = 0.5f,
            .bipolar = true,
            .format = &fmtGain};
}

constexpr EffectParamDef kParams[] = {
    {.key = "locut", .label = "LO CUT", .shortLabel = "LO CUT", .k = 0, .free = kStep, .format = &fmtLoCut},
    gain("low", "LOW GAIN", "LOW", 1),
    {.key = "midfreq",
     .label = "MID FREQ",
     .shortLabel = "MID FRQ",
     .k = 2,
     .free = kStep,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtMid},
    gain("mid", "MID GAIN", "MID", 3),
    gain("high", "HI GAIN", "HIGH", 4),
    gain("output", "OUTPUT GAIN", "OUTPUT", 5),
    {.key = "hicut", .label = "HI CUT", .shortLabel = "HI CUT", .k = 6, .free = kStep,
     .defInsert = 1.0f, .defSend = 1.0f, .defMaster = 1.0f, .format = &fmtHiCut},
    {.key = "lofreq", .label = "LO FREQ", .shortLabel = "LO FREQ", .k = 7, .free = kStep,
     .defInsert = 0.5f, .defSend = 0.5f, .defMaster = 0.5f, .format = &fmtLoFreq},
    {.key = "midq", .label = "MID Q", .shortLabel = "MID Q", .k = 8, .free = kStep,
     .defInsert = 0.5f, .defSend = 0.5f, .defMaster = 0.5f, .format = &fmtMidQ},
    {.key = "hifreq", .label = "HI FREQ", .shortLabel = "HI FREQ", .k = 9, .free = kStep,
     .defInsert = 0.75f, .defSend = 0.75f, .defMaster = 0.75f, .format = &fmtHiFreq},
};
} // namespace

const EffectParamSet kChannelEqParamSet{"channeleq", kParams, {}, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
