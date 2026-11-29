#include "fx/Knobs.h"
#include "fx/effects/ParamEq.h"

#include <algorithm>
#include <cstdio>

namespace fx
{
namespace
{
int fmtFrequency(float value, char* text, int size) noexcept
{
    const double hz = ParamEq::frequency(value);
    const int n = hz < 1000 ? std::snprintf(text, static_cast<std::size_t>(size), "%.0f Hz", hz)
                            : std::snprintf(text, static_cast<std::size_t>(size), "%.1f kHz", hz / 1000);
    return std::clamp(n, 0, size - 1);
}

int fmtGain(float value, char* text, int size) noexcept
{
    const double db = static_cast<double>(ParamEq::gainDb(value));
    const int n = db == 0 ? std::snprintf(text, static_cast<std::size_t>(size), "0.0 dB")
                          : std::snprintf(text, static_cast<std::size_t>(size), "%+.1f dB", db);
    return std::clamp(n, 0, size - 1);
}

int fmtQ(float value, char* text, int size) noexcept
{
    return std::clamp(std::snprintf(text, static_cast<std::size_t>(size), "%.1f", static_cast<double>(ParamEq::q(value))),
                      0, size - 1);
}

constexpr EffectParamDef frequency(std::string_view key, std::string_view label, int k)
{
    return {.key = key, .label = label, .shortLabel = label, .k = static_cast<std::int8_t>(k),
            .free = {0, 1001}, .defInsert = ParamEq::kFrequencyDefaults[static_cast<std::size_t>(k / 3)],
            .defSend = ParamEq::kFrequencyDefaults[static_cast<std::size_t>(k / 3)],
            .defMaster = ParamEq::kFrequencyDefaults[static_cast<std::size_t>(k / 3)],
            .format = &fmtFrequency};
}

constexpr EffectParamDef gain(std::string_view key, std::string_view label, int k)
{
    return {.key = key, .label = label, .shortLabel = label, .k = static_cast<std::int8_t>(k),
            .free = {-150, 151}, .defInsert = 0.5f, .defSend = 0.5f, .defMaster = 0.5f, .bipolar = true, .format = &fmtGain};
}

constexpr EffectParamDef q(std::string_view key, std::string_view label, int k)
{
    return {.key = key, .label = label, .shortLabel = label, .k = static_cast<std::int8_t>(k),
            .free = {1, 101}, .defInsert = ParamEq::kQDefaults[static_cast<std::size_t>(k / 3)], .defSend = ParamEq::kQDefaults[static_cast<std::size_t>(k / 3)], .defMaster = ParamEq::kQDefaults[static_cast<std::size_t>(k / 3)], .format = &fmtQ};
}

constexpr EffectParamDef kParams[] = {
    frequency("b1freq", "B1 FREQ", 0), gain("b1gain", "B1 GAIN", 1), q("b1q", "B1 Q", 2),
    frequency("b2freq", "B2 FREQ", 3), gain("b2gain", "B2 GAIN", 4), q("b2q", "B2 Q", 5),
    frequency("b3freq", "B3 FREQ", 6), gain("b3gain", "B3 GAIN", 7), q("b3q", "B3 Q", 8),
    frequency("b4freq", "B4 FREQ", 9), gain("b4gain", "B4 GAIN", 10), q("b4q", "B4 Q", 11),
};
} // namespace

const EffectParamSet kParamEqParamSet{"parameq", kParams, {}, kSlotInsert | kSlotSend | kSlotMaster, {}};
} // namespace fx
