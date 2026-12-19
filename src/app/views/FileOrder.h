#pragma once

#include "base/FileOrder.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace app
{
// Read sort metadata on the listing worker, outside the comparison.
struct FileOrderKey
{
    std::string name;
    bool folder = false;
    std::optional<std::filesystem::file_time_type> written;
    std::optional<std::uintmax_t> bytes;

    void prepare(const std::filesystem::path& file)
    {
        if (file.empty())
            return;
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(file, ec);
        if (! ec)
            written = when;
        if (! folder)
        {
            const auto size = std::filesystem::file_size(file, ec);
            if (! ec)
                bytes = size;
        }
    }

    int compare(const FileOrderKey& other, base::FileOrder order) const
    {
        if (folder != other.folder)
            return folder ? -1 : 1;
        if ((order == base::FileOrder::Smallest || order == base::FileOrder::Largest) && bytes != other.bytes)
        {
            if (! bytes || ! other.bytes)
                return bytes ? -1 : 1;
            return (*bytes < *other.bytes) == (order == base::FileOrder::Smallest) ? -1 : 1;
        }
        if (order == base::FileOrder::Sequence && written != other.written)
            return written > other.written ? -1 : 1;
        return order == base::FileOrder::ZToA ? base::compareNatural(other.name, name)
                                             : base::compareNatural(name, other.name);
    }
};
} // namespace app
