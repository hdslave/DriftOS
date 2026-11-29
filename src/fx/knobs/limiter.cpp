// Parameter catalogue of LIMITER (tristantinus's SP-16 APP; engine side fx/effects/Limiter.cpp, descriptor
// "limiter", knobs fx.limiter.<key>). The track inserts only, as in the SP-16 APP. Defaults (the original's: no
// drive, −0.3 dB, 100 ms).
//   k0 GAIN      0 … +24 dB input drive, 1 dB steps
//   k1 CEILING   −12.0 … 0.0 dB, 0.1 dB steps (the output never exceeds it)
//   k2 RELEASE   5 … 1000 ms
// No MIX (WetOnly), no options.
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kGain{0, 25}, kCeiling{0, 121}, kRelease{5, 1001};

int put(int n, int len) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}
int fmtGain(float v, char* b, int n) noexcept
{
    const int db = stepIndex(v, kGain);
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), db != 0 ? "+%d dB" : "%d dB", db));
}
int fmtCeiling(float v, char* b, int n) noexcept // step i = 120 + 10·dB
{
    const int t = stepIndex(v, kCeiling) - 120;
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), t != 0 ? "-%d.%d dB" : "0.0 dB", -t / 10, -t % 10));
}
int fmtRelease(float v, char* b, int n) noexcept
{
    return put(n, std::snprintf(b, static_cast<std::size_t>(n), "%d ms", stepIndex(v, kRelease)));
}

constexpr float kCeilingDefault = 117.0f / 120.0f; // −0.3 dB
constexpr float kReleaseDefault = 95.0f / 995.0f;  // 100 ms

constexpr EffectParamDef kParams[] = {
    {.key = "gain", .label = "GAIN", .shortLabel = "GAIN", .k = 0, .free = kGain, .format = &fmtGain},
    {.key = "ceiling",
     .label = "CEILING",
     .shortLabel = "CEILING",
     .k = 1,
     .free = kCeiling,
     .defInsert = kCeilingDefault,
     .defSend = kCeilingDefault,
     .defMaster = kCeilingDefault,
     .format = &fmtCeiling},
    {.key = "release",
     .label = "RELEASE",
     .shortLabel = "RELEASE",
     .k = 2,
     .free = kRelease,
     .defInsert = kReleaseDefault,
     .defSend = kReleaseDefault,
     .defMaster = kReleaseDefault,
     .format = &fmtRelease},
};
} // namespace

const EffectParamSet kLimiterParamSet{"limiter", kParams, {}, static_cast<std::uint8_t>(kSlotInsert), {}};
} // namespace fx
