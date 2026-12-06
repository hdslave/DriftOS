// Parameter catalogue of the Stereo Imager (ours; engine side fx/effects/StereoImager.cpp, descriptor "imager",
// knobs fx.imager.<key> in page order = internal index k). Every slot kind; no SYNC form, no options.
//   k0 WIDTH     0 … 200 %                       k3 AIR      0 … +12 dB (0.5 dB steps)
//   k1 SPACE     0 … 100 %                       k4 BALANCE  −100 … +100 (L … R)
//   k2 MONO BASS OFF, 20·20^((i − 1)/99) Hz       k5 MIX      0 … 100 %
// Defaults: neutral (100 %, nothing added, centred), fully wet; on the Master the bass in mono below 120 Hz.
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kWidth{0, 201}, kPercent{0, 101}, kMono{0, 101}, kAir{0, 25}, kBalance{-100, 101};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtWidth(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kWidth);
    if (i == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "MONO"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", i));
}
int fmtPercent(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)));
}
int fmtMono(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kMono);
    if (i == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "OFF"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%.0f Hz", 20.0 * std::pow(20.0, (i - 1) / 99.0)));
}
int fmtAir(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kAir);
    if (i == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "0.0 dB"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", 0.5 * i));
}
int fmtBalance(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kBalance);
    if (i == 0)
        return put(n, std::snprintf(b, static_cast<std::size_t>(n), "C"));
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), i < 0 ? "L%d" : "R%d", i < 0 ? -i : i));
}

constexpr float kMono120 = 61.0f / 100.0f; // 20·20^(60/99) ≈ 122 Hz

constexpr EffectParamDef kParams[] = {
    {.key = "width",
     .label = "WIDTH",
     .shortLabel = "WIDTH",
     .k = 0,
     .free = kWidth,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtWidth},
    {.key = "space", .label = "SPACE", .shortLabel = "SPACE", .k = 1, .free = kPercent, .format = &fmtPercent},
    {.key = "monoBass",
     .label = "MONO BASS",
     .shortLabel = "MONO LO",
     .k = 2,
     .free = kMono,
     .defMaster = kMono120,
     .format = &fmtMono},
    {.key = "air", .label = "AIR", .shortLabel = "AIR", .k = 3, .free = kAir, .format = &fmtAir},
    {.key = "balance",
     .label = "BALANCE",
     .shortLabel = "BALANCE",
     .k = 4,
     .free = kBalance,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtBalance},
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

const EffectParamSet kImagerParamSet{
    "imager", kParams, {}, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
