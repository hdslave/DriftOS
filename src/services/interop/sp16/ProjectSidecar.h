// Native settings that the stock project format cannot store. A normalized stock
// project fingerprint binds the sidecar to its matching .prj across a re-save.
#pragma once

#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <span>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::string_view kProjectSidecarSuffix = ".sp16x";
inline constexpr std::size_t kMaxProjectSidecarBytes = 8u << 20; // up to 8 MiB of native settings

// Repacking an imported tree keeps even an empty set of extras: its defaults can override older foreign
// settings. A scene package maps sourceScene to the first scene of the stock tree and omits project-wide settings.
Result<std::vector<std::byte>> makeProjectSidecar(const model::Project& project, const Node& stock, int sourceScene = -1,
                                                  StockProjectLayout layout = {}, bool repacked = false);

// Restores native-only fields in an imported project. A mismatch or an invalid
// sidecar leaves the project untouched and is reported by the caller.
// Returns the layout the project's stock fields now follow, also needed when rebasing the sidecar onto unpacked sample
// paths (its mixer is always Stock: an earlier release's reading of slots 13 and 15 is only checked). `report`, when
// given, records EMBER16 import notes and native values defaulted or omitted by this build.
Result<StockProjectLayout> restoreProjectSidecar(std::span<const std::byte> bytes, const Node& stock,
                                                 model::Project& project, MigrationReport* report = nullptr);

// A package's DriftOS settings as they apply to the .prj stock firmware saves from it. Releases up to 0.0.7 wrote them
// without the values stock replaces in that save: those are worked out from the package's own project.
Result<std::vector<std::byte>> packageSidecar(std::span<const std::byte> bytes, const Node& package);

struct ProjectExtras
{
    StockProjectLayout layout;
    bool restored = false;
    bool keepSidecar = false; // never replace a foreign or unrecognized .sp16x with native settings
};

// Apply verified extras against the archived tree before sample paths change. The native sidecar takes
// precedence over its inline copy. Other apps' sidecars can coexist with the inline copy.
ProjectExtras restoreProjectExtras(const Node& stock, std::span<const std::byte> sidecar, model::Project& project,
                                   MigrationReport& report);
bool isDriftSidecar(std::span<const std::byte> bytes);
} // namespace services::interop::sp16
