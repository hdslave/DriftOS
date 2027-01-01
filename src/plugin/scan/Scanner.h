// Finds and probes the CLAP plug-ins on the search path (plan §10.2). Each binary is checked as a file first
// (ElfCheck), then loaded in a probe process (Probe) with a timeout, so one that crashes or hangs is blocklisted with
// the reason instead of taking the app down. Several can be checked side by side; the files keep their order. Results
// are cached by (path, size, modification time), blocklist included: a binary is probed again only once it changed
// (or after unblock()). A check that did not finish (a crash, no answer, a file that could not be read) may have been
// bad luck, a slow stick or no memory left, so the next start repeats it once before the blocklist keeps it. Main /
// worker thread; not real-time.
#pragma once

#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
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
    int failures = 0;           // starts in a row whose check did not finish; at kFailures it is not repeated
    bool fromCache = false;
};

inline constexpr int kFailures = 2;

struct ScanOptions
{
    std::string probeExe;                                  // the executable that understands kProbeFlag
    std::vector<std::string> probeArgs {kProbeFlag};       // before <binary> <result file>
    std::int64_t timeoutNs = 30'000'000'000;               // per binary
    int atOnce = 1;                                        // how many binaries scanAll() checks side by side
    std::string cacheFile;                                 // empty = no cache
    std::string workDir;                                   // probe result / log files (default: the temp dir)
    AbiPolicy abi {};
    std::filesystem::path documentationFolder;             // the shared PluginDocs excluded from discovery
};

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
    struct Check; // one binary in its probe process
    std::optional<Check> begin(ScannedFile& file);
    void finish(ScannedFile& file, Check& check, std::optional<int> status);
    void check(std::span<ScannedFile> files); // every one of them that the cache does not answer for
    ScannedFile& slot(const std::string& path);

    ScanOptions opt_;
    std::vector<ScannedFile> files_;
    std::size_t probes_ = 0;
    std::uint64_t serial_ = 0;
};
} // namespace plugin::scan
