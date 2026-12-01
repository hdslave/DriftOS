#include "fx/Knobs.h"

#include <algorithm>
#include <cstdio>

namespace fx
{
namespace
{
int formatPot(float v, char* buf, int n) noexcept
{
    if (! buf || n <= 0)
        return 0;
    return std::clamp(std::snprintf(buf, static_cast<std::size_t>(n), "%d", static_cast<int>(v * 1023.0f + 0.5f)), 0, n - 1);
}

int formatActive(float v, char* buf, int n) noexcept
{
    if (! buf || n <= 0)
        return 0;
    return std::clamp(std::snprintf(buf, static_cast<std::size_t>(n), "%s", v >= 0.5f ? "ON" : "OFF"), 0, n - 1);
}

constexpr EffectParamDef kParams[] = {
    {.key = "hpCutoff", .label = "HP CUTOFF", .shortLabel = "HP CUTOFF", .k = 0, .free = {0, 1024}, .format = &formatPot},
    {.key = "drive", .label = "DRIVE", .shortLabel = "DRIVE", .k = 1, .free = {0, 1024}, .format = &formatPot},
    {.key = "active", .label = "ACTIVE", .shortLabel = "ACTIVE", .k = 2, .free = {0, 2}, .defInsert = 1.0f, .format = &formatActive},
};
} // namespace

const EffectParamSet kAnalogFilterControlParamSet {"afsControl", kParams, {}, kSlotInsert, {}};
} // namespace fx
