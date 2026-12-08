#pragma once

#include "base/Limits.h"
#include "gui/core/ScreenHost.h"

#include <array>
#include <string_view>

namespace gui
{
namespace screens
{
inline constexpr auto kSynthPresetView = "midi.synthPreset";
inline constexpr auto kSynthCcNamesView = "midi.synthCcNames";
inline constexpr auto kSynthParameterCommand = "midi.selectSynthParameter";
inline constexpr auto kSynthPresetCommand = "midi.selectSynthPreset";

struct SynthPresetView
{
    std::string_view name;
    bool as1 = true;
};

using SynthCcNames = std::array<std::array<std::string_view, base::kKnobs>, 4>;

// Without an app view (e.g. the renderer harness), track mode 3 has its original AS-1 layout.
inline bool usesAs1(const ScreenHost& host)
{
    const auto* preset = host.viewAs<SynthPresetView>(kSynthPresetView);
    return preset == nullptr || preset->as1;
}
} // namespace screens
} // namespace gui
