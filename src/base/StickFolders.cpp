#include "base/StickFolders.h"

#include "base/Names.h"

#include <system_error>

namespace base::stick
{
namespace fs = std::filesystem;

fs::path listed(const fs::path& parent, std::string_view name)
{
    fs::path other;
    std::error_code ec;
    for (fs::directory_iterator it(parent, ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto entry = it->path().filename().string();
        if (entry == name)
            return it->path();
        if (sameName(entry, name))
            other = it->path();
    }
    return other.empty() ? parent / name : other;
}

fs::path player(const fs::path& root, std::string_view folder)
{
    return listed(listed(root, kPlayer), folder);
}
} // namespace base::stick
