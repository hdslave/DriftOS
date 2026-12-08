#include "platform/shared/system/BasicStorage.h"

#include "base/os/File.h"
#include "base/os/Paths.h"

#include <filesystem>
#include <system_error>

namespace platform::shared
{
BasicStorage::BasicStorage(hal::StoragePaths paths) : paths_(std::move(paths))
{
    std::error_code ec;
    for (const auto* d : {&paths_.data, &paths_.config, &paths_.cache, &paths_.logs, &paths_.temp})
        if (! d->empty())
            std::filesystem::create_directories(*d, ec);
}

std::vector<hal::Volume> BasicStorage::volumes()
{
    hal::Volume v;
    v.id = "data";
    v.label = "DATA";
    v.mountPoint = paths_.data;
    v.fileSystem = base::os::fileSystemType(paths_.data);
    return {v};
}

hal::StoragePaths xdgPaths(const std::string& dataOverride)
{
    const auto homeWithLegacy = [](const std::string& home) {
        auto current = home + "/driftos";
        auto previous = home + "/hdslaveos-sp16";
        std::error_code ec;
        if (! std::filesystem::exists(current, ec) && ! ec && std::filesystem::is_directory(previous, ec))
            return previous;
        return current;
    };
    hal::StoragePaths p;
    p.data = dataOverride.empty() ? homeWithLegacy(base::os::dataDirectory()) : dataOverride;
    p.config = homeWithLegacy(base::os::configDirectory());
    p.cache = base::os::cacheDirectory() + "/driftos";
    p.logs = p.cache + "/logs";
    p.temp = base::os::tempDirectory() + "/driftos";
    p.shared = p.data; // the desktop has no other app to share plug-ins with
    return p;
}

hal::StoragePaths rootedPaths(const std::string& root)
{
    return {root + "/data", root + "/config", root + "/cache", root + "/logs", root + "/temp", root + "/data"};
}
} // namespace platform::shared
