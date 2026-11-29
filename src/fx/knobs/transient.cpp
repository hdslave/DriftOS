// Parameter catalogue of TRANSIENT (tristantinus's SP-16 APP; engine side fx/effects/Transient.cpp, descriptor
// "transient", knobs fx.transient.<key>). The track inserts only, as in the SP-16 APP. Defaults (the original's:
// neutral, fully wet, CLIP off).
//   k0 ATTACK       −100 … +100 (the onset: cut or boost)
//   k1 SUSTAIN      −100 … +100 (the body / tail)
//   k2 SPEED        0 … 100 (the detector's slow attack 30 … 3 ms)
//   k3 OUTPUT GAIN  −15.0 … +15.0 dB, 0.1 dB steps
//   k5 MIX          0 … 100 % (the shell's CrossfadeK5)
// Option CLIP (Bool: soft clip after the output gain), kept in the model's type1 field (the model stores no other
// option of an effect's own).
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kAmount{-100, 101}, kPercent{0, 101}, kOutput{-150, 151};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtAmount(float v, char* b, int n) noexcept
{
    const int a = stepIndex(v, kAmount);
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), a > 0 ? "+%d" : "%d", a));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}
int fmtSpeed(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d", stepIndex(v, kPercent)));
}
int fmtOutput(float v, char* b, int n) noexcept // tenths of a dB
{
    const int t = stepIndex(v, kOutput);
    if (t == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "0.0 dB"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%c%d.%d dB", t > 0 ? '+' : '-', (t > 0 ? t : -t) / 10,
                                (t > 0 ? t : -t) % 10));
}

constexpr EffectParamDef kParams[] = {
    {.key = "attack",
     .label = "ATTACK",
     .shortLabel = "ATTACK",
     .k = 0,
     .free = kAmount,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtAmount},
    {.key = "sustain",
     .label = "SUSTAIN",
     .shortLabel = "SUSTAIN",
     .k = 1,
     .free = kAmount,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtAmount},
    {.key = "speed",
     .label = "SPEED",
     .shortLabel = "SPEED",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtSpeed},
    {.key = "output",
     .label = "OUTPUT GAIN",
     .shortLabel = "OUTPUT",
     .k = 3,
     .free = kOutput,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtOutput},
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
    {.key = "type1", .label = "CLIP", .shortLabel = "CLIP"},
};
} // namespace

const EffectParamSet kTransientParamSet{"transient", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
