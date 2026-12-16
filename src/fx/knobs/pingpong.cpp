// Parameter catalogue of the Ping Pong Delay (ours; engine side fx/effects/PingPong.cpp, descriptor "pingpong", knobs
// fx.pingpong.<key> in page order = internal index k). Every slot kind.
//   k0 TIME      the Insert Delay's family: free 10 … 1000 ms, SYNC 1/8 … 2 beats (the `.div` form)
//   k1 FEEDBACK  0 … 100 %
//   k2 HI CUT    1 kHz … 20 kHz (in the loop)
//   k3 LO CUT    20 Hz … 1 kHz (in the loop)
//   k4 WIDTH     0 … 100 % (0 = mono repeats, 100 % = hard left / right)
//   k5 MIX       the delays' piecewise law
// Options: SYNC (Bool), MODE (PING PONG: mono in, the first repeat left; CROSS: stereo in, the sides swap each repeat).
// Defaults: 500 ms, 45 % feedback, a little darker and thinner each repeat, full width, audible on first selection.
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
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}
int fmtHz(double hz, char* b, int n) noexcept
{
    if (hz >= 1000.0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.1f kHz", hz / 1000.0));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f Hz", hz));
}
float fraction(float v) noexcept // the stored step fraction of the percent grid (what the engine reads)
{
    return valueOfStep(stepIndex(v, kPercent), kPercent);
}
int fmtHiCut(float v, char* b, int n) noexcept // PingPong::hiCutHz
{
    return fmtHz(1000.0 * std::pow(20.0, static_cast<double>(fraction(v))), b, n);
}
int fmtLoCut(float v, char* b, int n) noexcept // PingPong::loCutHz
{
    return fmtHz(20.0 * std::pow(50.0, static_cast<double>(fraction(v))), b, n);
}

constexpr float kTimeDefault = 49.0f / 99.0f; // 500 ms

constexpr EffectParamDef kParams[] = {
    {.key = "time",
     .label = "TIME",
     .shortLabel = "TIME",
     .k = 0,
     .free = {10, 1001},
     .sync = {0, 6},
     .family = Family::InsertDelay,
     .defInsert = kTimeDefault,
     .defSend = kTimeDefault,
     .defMaster = kTimeDefault},
    {.key = "feedback",
     .label = "FEEDBACK",
     .shortLabel = "FEEDBACK",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.45f,
     .defSend = 0.45f,
     .defMaster = 0.45f,
     .format = &fmtPercent},
    {.key = "hiCut",
     .label = "HI CUT",
     .shortLabel = "HI CUT",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.75f,
     .defSend = 0.75f,
     .defMaster = 0.75f,
     .format = &fmtHiCut},
    {.key = "loCut",
     .label = "LO CUT",
     .shortLabel = "LO CUT",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.25f,
     .defSend = 0.25f,
     .defMaster = 0.25f,
     .format = &fmtLoCut},
    {.key = "width",
     .label = "WIDTH",
     .shortLabel = "WIDTH",
     .k = 4,
     .free = kPercent,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.45f,
     .defSend = 1.0f,
     .defMaster = 0.45f,
     .format = &fmtPercent},
};
constexpr std::string_view kModes[] = {"PING PONG", "CROSS"};
constexpr EffectOptionDef kOptions[] = {
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC"},
    {.key = "type1", .label = "MODE", .shortLabel = "MODE", .enumLabels = kModes},
};
} // namespace

const EffectParamSet kPingpongParamSet{
    "pingpong", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
