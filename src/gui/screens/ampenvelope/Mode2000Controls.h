// Sound Mode 2000 uses the existing track and step-lock keys. Column values stay in the
// catalogue's units, so a mode switch never rewrites the project or its automation.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens::amp2000
{
namespace controls = ::params::display::mode2000;

inline int number(float v) noexcept
{
    return controls::value(static_cast<int>(std::round(v)));
}

inline float stepNumber(float v, int detents) noexcept
{
    const int old = number(v);
    const int next = std::clamp(old + std::clamp(detents, -100, 100), 0, 100);
    return next == old ? v : static_cast<float>(controls::index(next));
}

inline int formatNumber(const void*, float v, char* buf, int size) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(size), "%d", number(v));
}

inline constexpr ColumnSpec numberColumn(std::string_view name, float top = 127)
{
    return {.label = name, .kind = ColumnSpec::Kind::Integer, .maxValue = top, .lockable = true,
            .format = formatNumber, .stepFor = stepNumber};
}

// Inactive lanes can still be present on an older project. Distinguish the extra
// decay from the 2000 DECAY which is stored under env.release.
inline constexpr ColumnSpec kDriftDecay {
    .label = "DRIFT DECAY", .kind = ColumnSpec::Kind::Integer, .maxValue = 127, .lockable = true};
inline constexpr auto kLevel = numberColumn("LEVEL");
inline constexpr auto kAttack = numberColumn("ATTACK");
inline constexpr auto kDecay = numberColumn("DECAY", 128);
inline constexpr ColumnSpec kDecayMode {
    .label = "DECAY MODE", .kind = ColumnSpec::Kind::Bool, .maxValue = 128, .lockable = true,
    .coarseStep = 128, .fineStep = 128,
    .format = [](const void*, float v, char* buf, int size) noexcept {
        return std::snprintf(buf, static_cast<std::size_t>(size), "%s", std::round(v) >= 128 ? "END" : "START");
    }};
inline constexpr ColumnSpec kTune {
    .label = "TUNE", .minValue = -12, .maxValue = 12, .lockable = true, .bipolar = true,
    .coarseStep = 0.1f, .fineStep = 0.1f,
    .format = [](const void*, float v, char* buf, int size) noexcept {
        const int tune = controls::tune(v * 100.0f);
        return std::snprintf(buf, static_cast<std::size_t>(size), tune > 0 ? "+%d" : "%d", tune);
    },
    .stepFor = [](float v, int detents) noexcept {
        constexpr int top = controls::kMaxTune;
        const int tune = controls::tune(v * 100.0f) + std::clamp(detents, -2 * top, 2 * top);
        return static_cast<float>(std::clamp(tune, -top, top)) / 10.0f;
    }};
inline constexpr ColumnSpec kVoice {
    .label = "VOICE", .kind = ColumnSpec::Kind::Enum, .maxValue = 2, .lockable = true,
    .format = [](const void*, float v, char* buf, int size) noexcept {
        return std::snprintf(buf, static_cast<std::size_t>(size), "%s",
                             v < 0.5f ? "MONO" : v < 1.5f ? "NOTE OFF" : "TOGGLE");
    }};

inline const ColumnSpec* column(std::string_view key, const ColumnSpec* original) noexcept
{
    if (key == "env.decay")
        return &kDriftDecay;
    if (key == "env.velocity")
        return &kLevel;
    if (key == "env.attack")
        return &kAttack;
    if (key == "env.hold")
        return &kDecayMode;
    if (key == "env.release")
        return &kDecay;
    if (key == "playback.pitch")
        return &kTune;
    if (key == "track.triggerMode")
        return &kVoice;
    return original;
}

// Drift's additional decay multiplier has no stage in the 2000 envelope.
inline bool inactive(std::string_view key) noexcept
{
    return key == "env.decay" || key == "env.sustain";
}
} // namespace gui::screens::amp2000
