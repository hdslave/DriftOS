#pragma once

#include <algorithm>
#include <filesystem>

namespace plugin::scan
{
// Compare path components so PluginDocs and PluginDocsBackup stay distinct.
inline bool containsPath(const std::filesystem::path& folder, const std::filesystem::path& path)
{
    return ! folder.empty() && std::mismatch(folder.begin(), folder.end(), path.begin(), path.end()).first == folder.end();
}
} // namespace plugin::scan
