#pragma once

#include "base/FileOrder.h"

#include <filesystem>
#include <optional>
#include <string>

namespace app
{
// Read the timestamp once per listing, only for date order. Never stat a file inside a comparison.
struct FileOrderKey
{
    std::string name;
    bool folder = false;
    std::optional<std::filesystem::file_time_type> modified;

    void prepare(const std::filesystem::path& file, base::FileOrder order)
    {
        if (modified || order < base::FileOrder::Newest)
            return;
        std::error_code ec;
        modified = std::filesystem::last_write_time(file, ec);
        if (ec)
            modified = std::filesystem::file_time_type::min();
    }

    bool before(const FileOrderKey& other, base::FileOrder order) const
    {
        if (folder != other.folder)
            return folder;
        if (order >= base::FileOrder::Newest && modified != other.modified)
        {
            if (modified == std::filesystem::file_time_type::min())
                return false;
            if (other.modified == std::filesystem::file_time_type::min())
                return true;
            return order == base::FileOrder::Newest ? modified > other.modified : modified < other.modified;
        }
        const int c = base::compareNatural(name, other.name);
        return order == base::FileOrder::ZToA ? c > 0 : c < 0;
    }
};
} // namespace app
