// What /proc/self/smaps says of the mappings of one file (or of every file under a folder, for a prefix ending in
// '/'): how many there are, and their resident and locked kibibytes. Checks that a plug-in library's pages are locked
// while it is loaded. A count of zero mappings makes a zero sum meaningless: check the count first.
#pragma once

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace plugintest
{
struct LockedMappings
{
    int mappings = 0;
    long rssKiB = 0, lockedKiB = 0;
};

// Why this process cannot see a library's pages locked, or null. ASan and TSan replace mlock() with a call that does
// nothing and reports success; qemu-user's /proc/self/smaps does not report the host's locked pages. A refusal is not a
// reason: the lock tests fail on one.
inline const char* lockedMappingsUnavailable()
{
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    return "the sanitizer runtime makes mlock() do nothing";
#elif defined(__has_feature)
 #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    return "the sanitizer runtime makes mlock() do nothing";
 #endif
#endif
    if (const char* qemu = std::getenv("FREESP16_QEMU"); qemu != nullptr && *qemu != '\0')
        return "qemu-user does not report locked pages";
    return nullptr;
}

inline LockedMappings lockedMappings(const std::string& pathOrFolder)
{
    LockedMappings out;
    std::ifstream smaps("/proc/self/smaps");
    std::string line;
    bool mine = false;
    while (std::getline(smaps, line))
    {
        // A mapping's header: "start-end perms offset dev inode [path]"; its fields: "Name:   value kB".
        const auto colon = line.find(':');
        const auto space = line.find(' ');
        if (colon == std::string::npos || space < colon)
        {
            const auto slash = line.find('/');
            const std::string path = slash == std::string::npos ? std::string() : line.substr(slash);
            mine = pathOrFolder.ends_with('/') ? path.starts_with(pathOrFolder) : path == pathOrFolder;
            if (mine)
                ++out.mappings;
            continue;
        }
        if (! mine)
            continue;
        std::istringstream fields(line.substr(colon + 1));
        long kib = 0;
        fields >> kib;
        if (line.starts_with("Rss:"))
            out.rssKiB += kib;
        else if (line.starts_with("Locked:"))
            out.lockedKiB += kib;
    }
    return out;
}
} // namespace plugintest
