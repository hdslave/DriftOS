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

// An empty result means the source has no extra settings. A scene package maps
// sourceScene to the first scene of the stock tree and omits project-wide settings.
Result<std::vector<std::byte>> makeProjectSidecar(const model::Project& project, const Node& stock, int sourceScene = -1,
                                                  StockLfoLayout layout = StockLfoLayout::Stock);

// Restores native-only fields in an imported project. A mismatch or an invalid
// sidecar leaves the project untouched and is reported by the caller.
// Returns the layout used to read the stock fields, also needed when rebasing the sidecar onto unpacked sample paths.
Result<StockLfoLayout> restoreProjectSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project& project);
} // namespace services::interop::sp16
