#pragma once

#include "services/interop/sp16/ProjectSidecar.h"

namespace services::interop::sp16
{
inline constexpr std::size_t kTristanSidecarMaxChildren = 16384;

// Returns the count of supported extensions restored to the native project.
Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project&);
int restoreTristanInline(const Node& stock, model::Project&);
}
