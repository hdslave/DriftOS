#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kTime{80, 1201}, kPercent{0, 101};

int fmtTime(float v, char* b, int n) noexcept
{
    const int len = std::snprintf(b, static_cast<std::size_t>(n), "%d ms", stepIndex(v, kTime));
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtPercent(float v, char* b, int n) noexcept
{
    const int len = std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent));
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

constexpr EffectParamDef kParams[] = {
    {.key = "time",
     .label = "TIME",
     .shortLabel = "TIME",
     .k = 0,
     .free = kTime,
     .defInsert = 0.375f,
     .defSend = 0.375f,
     .defMaster = 0.375f,
     .format = &fmtTime},
    {.key = "shape",
     .label = "SHAPE",
     .shortLabel = "SHAPE",
     .k = 1,
     .defInsert = 0.65f,
     .defSend = 0.65f,
     .defMaster = 0.65f,
     .format = &fmtPercent},
    {.key = "tone",
     .label = "TONE",
     .shortLabel = "TONE",
     .k = 2,
     .defInsert = 0.64f,
     .defSend = 0.64f,
     .defMaster = 0.64f,
     .format = &fmtPercent},
    {.key = "width",
     .label = "WIDTH",
     .shortLabel = "WIDTH",
     .k = 4,
     .defInsert = 0.85f,
     .defSend = 0.85f,
     .defMaster = 0.85f,
     .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .defInsert = 0.40f,
     .defSend = 1.0f,
     .defMaster = 0.40f,
     .format = &fmtPercent},
};
} // namespace

const EffectParamSet kReverseReverbParamSet{"reversereverb", kParams, {}, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
