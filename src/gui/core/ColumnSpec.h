// What a knob-strip column shows of a parameter (v1 drew core::ParamSpec directly): caption, kind, range and the value
// formatter. The GUI does not depend on where a value lives — a catalogue parameter (params::ParamSpec), an effect knob
// (fx descriptors) or a setting all become a ColumnSpec (gui/core/Columns.h makes them).
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace gui
{
struct ColumnSpec
{
    enum class Kind : std::uint8_t
    {
        Continuous,
        Integer,
        Enum,
        Bool
    };
    std::string_view label;
    Kind kind = Kind::Continuous;
    float minValue = 0.0f, maxValue = 1.0f;
    bool lockable = false; // the mod dot before the caption (UID-014, UID-165)
    bool bipolar = false;  // the value track fills from the centre
    float coarseStep = 1.0f, fineStep = 1.0f; // per encoder detent, without / with SHIFT
    // Optional live coarse step (per detent of the range), sized by the CURRENT value: when set, step() asks it
    // instead of coarseStep, so a time knob's step can grow with its value (fx::coarseMultiplier evaluated live).
    // Null for every fixed-step column. Must still return a multiple of fineStep so the snap below lands exactly.
    float (*coarseFor)(const void* ctx, float v) noexcept = nullptr;
    // Writes the value as the screen shows it; returns the length (as snprintf). Null: "%g".
    int (*format)(const void* ctx, float v, char* buf, int size) noexcept = nullptr;
    const void* ctx = nullptr;

    // First turn of an untouched external control starts here. Negative means use its current value.
    float unsetOrigin = -1.0f;
    // Optional mapping for a control whose displayed steps and stored indices differ.
    float (*stepFor)(float v, int detents) noexcept = nullptr;
    std::optional<float> defaultValue {}; // absent for controls with no reset
    float clamp(float v) const noexcept { return v < minValue ? minValue : (v > maxValue ? maxValue : v); }
    float normalised(float v) const noexcept
    {
        return maxValue > minValue ? (clamp(v) - minValue) / (maxValue - minValue) : 0.0f;
    }
    int formatValue(float v, char* buf, int size) const noexcept;
    // `detents` encoder steps (coarse, or fine with SHIFT), clamped; integral kinds stay integral (v1 ParamSpec::step).
    float step(float v, int detents, bool fine) const noexcept;
};
} // namespace gui
