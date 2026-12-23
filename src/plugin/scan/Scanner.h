// Finds and probes the CLAP plug-ins on the search path (plan §10.2). Each binary is checked as a file first
// (ElfCheck), then loaded in a probe process (Probe) with a timeout, so one that crashes or hangs is blocklisted with
// the reason instead of taking the app down. Results are cached by (path, size, modification time), blocklist
// included: a binary is probed again only once it changed (or after unblock()). Main / worker thread; not real-time.
#pragma once

#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace plugin::scan
{
struct ScannedFile
{
    std::string path;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    std::vector<ScannedPlugin> plugins;
    std::string blocked;        // why the binary is not used (empty = usable); user-facing
    std::string detail;         // log detail of `blocked`
    bool crashed = false;       // the probe crashed or hung (the blocklist proper)
    bool fromCache = false;
};

struct ScanOptions
{
    std::string probeExe;                                  // the executable that understands kProbeFlag
    std::vector<std::string> probeArgs {kProbeFlag};       // before <binary> <result file>
    std::int64_t timeoutNs = 30'000'000'000;               // per binary
    std::string cacheFile;                                 // empty = no cache
    std::string workDir;                                   // probe result / log files (default: the temp dir)
    AbiPolicy abi {};
    std::filesystem::path documentationFolder;             // the shared PluginDocs excluded from discovery
};

// Where a stick has plug-ins (the sp16plugins stick layout): <shared>/Plugins, the user's own, then the ones that came
// with each program, <shared>/<id>-system/Plugins, in byte order. Only folders that exist, besides the first.
std::vector<std::string> sharedPluginFolders(const std::filesystem::path& shared);

class Scanner
{
public:
    explicit Scanner(ScanOptions options);

    // $CLAP_PATH (':'-separated) first, then ~/.clap, /usr/lib/clap, /usr/local/lib/clap (the CLAP convention).
    static std::vector<std::string> defaultSearchPaths();
    // The *.clap files below `dirs`, in search-root order and then in byte order within each root. Files under a name
    // that a later release replaced come last in their root. Hidden files and folders are left out: macOS writes a
    // "._Name.clap" beside each file it copies to a FAT32 stick.
    static std::vector<std::string> findBinaries(const std::vector<std::string>& dirs,
                                                 const std::filesystem::path& excludedFolder = {});

    const ScannedFile& scan(const std::string& path);
    // Of a plug-in in more than one file the newest version is used, and of equal ones the first in search order.
    void scanAll(const std::vector<std::string>& dirs);
    void scanLv2(const std::vector<std::string>& dirs);
    void unblock(const std::string& path); // probe it again next time
    const std::vector<ScannedFile>& files() const noexcept { return files_; }
    const ScannedFile* find(const std::string& path) const;
    // The usable plug-in `pluginId` (any binary) or null.
    const ScannedPlugin* plugin(const std::string& pluginId, std::string* binary = nullptr) const;
    std::size_t probesRun() const noexcept { return probes_; }

    base::Result<void> loadCache();
    base::Result<void> saveCache() const;

private:
    ScannedFile probe(const std::string& path, std::uint64_t size, std::int64_t mtime);
    ScannedFile& slot(const std::string& path);

    ScanOptions opt_;
    std::vector<ScannedFile> files_;
    std::size_t probes_ = 0;
    std::uint64_t serial_ = 0;
};
} // namespace plugin::scan
