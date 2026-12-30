// The categories SELECT PLUGIN sorts the instruments into. A plug-in's own CLAP feature tags tell a drum instrument and
// one that is an effect as well. No tag tells a mono synth from a poly one ("mono" and "stereo" are its outputs), so
// the synths DriftOS brings are listed here. Any other instrument is OTHER.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace gui
{
enum class PluginCategory : std::uint8_t // in the order the picker shows them
{
    Mono,
    Poly,
    Drum,
    SynthFx, // an instrument and an effect in one
    Other
};
inline constexpr int kPluginCategories = 5;

inline constexpr std::array<std::pair<std::string_view, PluginCategory>, 10> kSynthVoices {{
    {"com.hdslave.echelon", PluginCategory::Poly},
    {"com.hdslave.kerf", PluginCategory::Mono},
    {"com.hdslave.latenightfm", PluginCategory::Poly},
    {"com.hdslave.mist", PluginCategory::Poly},
    {"com.hdslave.necronomicon", PluginCategory::Mono},
    {"com.hdslave.nexus", PluginCategory::Poly},
    {"com.hdslave.pro1", PluginCategory::Mono},
    {"com.hdslave.psychic", PluginCategory::Mono},
    {"com.hdslave.reverie", PluginCategory::Poly},
    {"com.hdslave.slink", PluginCategory::Mono},
}};

inline PluginCategory pluginCategory(std::string_view id, std::span<const std::string> features) noexcept
{
    for (const auto& [plugin, category] : kSynthVoices)
        if (id == plugin)
            return category;
    const auto has = [&](std::string_view feature) {
        return std::any_of(features.begin(), features.end(), [&](const std::string& f) { return f == feature; });
    };
    if (has("drum") || has("drum-machine"))
        return PluginCategory::Drum;
    return has("audio-effect") ? PluginCategory::SynthFx : PluginCategory::Other;
}
} // namespace gui
