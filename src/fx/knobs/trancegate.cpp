#include "fx/effects/TranceGate.h"

#include <cstdio>

namespace fx
{
namespace
{
using namespace trance;

template <Grid grid, std::int8_t k> int formatGate(float v, char* buf, int size) noexcept
{
    if (size <= 0)
        return 0;
    v = v > 0 ? std::min(v, 1.0f) : 0.0f;
    const int step = grid == kWord ? base::trance::word(v) : stepIndex(v, grid);
    const auto n = static_cast<std::size_t>(size);
    int len;
    if constexpr (k == 0) // DIVISION and ROTATE share a grid but display different units
        len = std::snprintf(buf, n, "%s", kDivisions[step].label);
    else if constexpr (grid == kWord)
    {
        const base::trance::Pattern p{step};
        using base::trance::level;
        len = std::snprintf(buf, n, "%d%d%d%d", level(p, 0), level(p, 1), level(p, 2), level(p, 3));
    }
    else if constexpr (grid == kAttack || grid == kRelease)
        len = std::snprintf(buf, n, "%d ms", step);
    else if constexpr (grid == kWidth || grid == kDepth || grid == kSwing)
        len = std::snprintf(buf, n, "%d %%", step);
    else
        len = std::snprintf(buf, n, "%d", step);
    return std::clamp(len, 0, size - 1);
}

template <Grid grid, std::int8_t k>
constexpr EffectParamDef knob(std::string_view key, std::string_view label, int initial)
{
    const float v = static_cast<float>(initial - grid.lo) / static_cast<float>(grid.span());
    return {.key = key,
            .label = label,
            .shortLabel = label,
            .k = k,
            .free = grid,
            .defInsert = v,
            .defSend = v,
            .defMaster = v,
            .format = &formatGate<grid, k>,
            .discrete = k == 0 || k == 1 || grid == kWord || k == 11};
}

constexpr EffectParamDef kParams[] = {
    knob<kDiv, 0>("division", "DIVISION", 10),   knob<kLength, 1>("length", "LENGTH", 16),
    knob<kWidth, 2>("width", "WIDTH", 60),       knob<kAttack, 3>("attack", "ATTACK", 3),
    knob<kRelease, 4>("release", "RELEASE", 12), knob<kDepth, 5>("mix", "DEPTH", 100),
    knob<kWord, 6>("a", "1-4", 0b11101110),      knob<kWord, 7>("b", "5-8", 0b11001110),
    knob<kWord, 8>("c", "9-12", 0b11101110),     knob<kWord, 9>("d", "13-16", 0b11001011),
    knob<kSwing, 10>("swing", "SWING", 50),      knob<kRotate, 11>("rotate", "ROTATE", 0),
};
constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "STEREO", .shortLabel = "STEREO", .enumLabels = kStereo},
    {.key = "type2", .label = "MODE", .shortLabel = "MODE", .enumLabels = kModes},
};
} // namespace

const EffectParamSet kTranceGateParamSet{"trancegate", kParams, kOptions, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
