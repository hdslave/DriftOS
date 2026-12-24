// The folders of a stick (docs/manual, "What is on the stick"). What the player makes goes to the stock unit's own
// folder, `PIONEER DJ SAMPLER`, where the stock program and the other programs of the stick find it; what the programs
// keep for themselves goes to `data`. No folder is made before something is saved in it.
#pragma once

#include <filesystem>
#include <string_view>

namespace base::stick
{
inline constexpr std::string_view kPlayer = "PIONEER DJ SAMPLER";
inline constexpr std::string_view kPlayerOld = "TORAIZ"; // the stock unit's older name for it
inline constexpr std::string_view kProjects = "Projects";
inline constexpr std::string_view kSamples = "Samples";
inline constexpr std::string_view kRenders = "RenderedAudio";
inline constexpr std::string_view kScenes = "Scenes";

inline constexpr std::string_view kData = "data";
inline constexpr std::string_view kDataOld = "driftos-data"; // before the programs shared one
inline constexpr std::string_view kPresets = "presets";

inline std::filesystem::path player(const std::filesystem::path& root, std::string_view folder)
{
    return root / kPlayer / folder;
}
} // namespace base::stick
