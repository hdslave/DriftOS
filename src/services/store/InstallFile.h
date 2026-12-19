#pragma once

#include "base/Result.h"

#include <filesystem>

namespace services::store
{
// Publish a complete file on the same volume without replacing a user file.
// The caller owns cleanup of the staged path and the timing of disk syncs.
base::Result<void> installNewFile(const std::filesystem::path& staged, const std::filesystem::path& target);
} // namespace services::store
