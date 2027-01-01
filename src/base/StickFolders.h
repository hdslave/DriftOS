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
inline constexpr std::string_view kDataOldest = "hdslaveos-sp16-data";
inline constexpr std::string_view kPresets = "presets";

// How projects name samples in DriftOS's own folders on the stick (app/SampleHost.cpp has them all).
inline constexpr std::string_view kUsbOlder = "$Ext:DriftOSBootSamples/";
// 0.0.7 called the Samples folder of the place it was started from kUsbOlder, also on the internal storage.
inline constexpr std::string_view kInsideOlder = "$Ext:DriftOSInternalOlder/";
// Another stick can have a file by this name: DriftOS's own folders have the same name on each, and any other is named
// after the drive ("$Ext:sda1/Packs/kick.wav").
inline bool ofStick(std::string_view sample) noexcept
{
    return sample.starts_with("$Ext:") && ! sample.starts_with("$Ext:DriftOSInternal");
}

// `parent`/`name` as the stick lists it. FAT opens "Pioneer DJ Sampler" by any case, but a folder known by two names
// would be shown twice. The name as it is given when there is no such folder yet.
std::filesystem::path listed(const std::filesystem::path& parent, std::string_view name);

// One of the player's folders. Reads the stick, so who needs it often keeps it.
std::filesystem::path player(const std::filesystem::path& root, std::string_view folder);
} // namespace base::stick
