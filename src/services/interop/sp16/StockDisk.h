// Pass 3 of the stock importer (plan §11.4): a stock disk's samples. A project names its samples by URL —
// "$Int0/%Smp/Kicks/k1.wav": a volume ($Int0 the internal disk, $Ext0 a USB disk), a path alias (%Smp = Samples/,
// %Tmp = not documented) and the path below it — and keeps a sidecar "<sample>.wav.dat" (SampleAdjunctData: the
// sample's bar length and BPM). StockDisk finds each URL's file on the disk the project came from (plus any volume
// the caller maps), refuses paths that leave the disk, falls back to a bounded search by file name, and reads the
// sidecars. Everything it guessed is in the MigrationReport. Worker threads only (file access).
//
// The samples are used where they are (pool id "sp16:<url>"); copying them into the library is the library's job.
#pragma once

#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace services::interop::sp16
{
namespace fs = std::filesystem;

// A copied FAT folder on a case-sensitive host. Prefer exact names, otherwise require a unique match.
// Returns an empty path for missing or ambiguous names. Callers enforce their own link policy.
fs::path stockChild(const fs::path& path);
fs::path sampleSidecar(const fs::path& audio);

// SampleAdjunctData (.wav.dat): an uncompressed tree, at most 64 KB.
struct WavDat
{
    double bar = 0.0, bpm = 0.0; // the sample's length in bars and its tempo (0 = not set)
    std::int64_t sampleNum = 0;
    friend bool operator== (const WavDat&, const WavDat&) = default;
};
inline constexpr std::size_t kMaxWavDatBytes = 64 * 1024;
Result<WavDat> parseWavDat(std::span<const std::byte>);
std::vector<std::byte> encodeWavDat(const WavDat&);

// "…/PIONEER DJ SAMPLER/Projects/x.prj" → "…/PIONEER DJ SAMPLER" (a TORAIZ folder likewise); else the parent of a
// containing Projects/ or System/ folder; else the file's folder.
fs::path inferDiskRoot(const fs::path& projectFile);
// Where stock firmware's SAVE TO USB puts projects and packages, and where its OPEN lists them.
inline constexpr std::string_view kStockProjectsFolder = "PIONEER DJ SAMPLER/Projects";
// The volume itself and any standard stock disk directories directly inside it.
std::vector<fs::path> stockDiskRoots(const fs::path& volume);

// The stock projects on a disk: every *.prj in its Projects/ folders (their subfolders included, but for DriftOS's
// *.sixteen bundles, which can hold a copy of a stock project), the resume file
// System/data.rsm, and *.prj files at the disk's root, sorted by path. `root` is a volume, its "PIONEER DJ SAMPLER"
// or "TORAIZ" folder (whatever their case), or any folder kept like a disk (a backup with Projects/ + System/).
// Only those folders are entered: the firmware saves its projects there, and walking a whole volume (its samples
// included) stalls the project list on the unit. A .prj nested anywhere else is not listed. Hidden ones
// (".name.prj", the firmware's staging copies) are listed apart, for recovery; "._name" (macOS metadata), hidden
// folders and links are skipped. At most kMaxListedProjects files, in folders at most kMaxProjectDepth levels
// below a Projects folder (`truncated` when the walk stopped there).
//
// StockScan::References walks the whole of `root` instead (folders at most kMaxProjectDepth levels deep): FILES uses
// it to find every stock project that may use a sample before a move, a rename or FIND UNUSED SAMPLES, so a project
// kept in a backup folder still protects its samples. It runs on a worker, never for the project list.
inline constexpr std::size_t kMaxListedProjects = 2000;
inline constexpr int kMaxProjectDepth = 6;
struct StockProjects
{
    std::vector<fs::path> projects, hidden;
    bool truncated = false;
};
enum class StockScan : std::uint8_t
{
    ProjectList, // the disk's Projects/ and System/ folders only (fast: the project list on the unit)
    ProjectBrowser, // same walk, also include visible .tpkg files for OPEN
    References   // every folder below root, kMaxProjectDepth deep (sample reference checks)
};
Result<StockProjects> findStockProjects(const fs::path& root, StockScan scan = StockScan::ProjectList);

struct StockVolume
{
    std::string name; // "$Ext0"
    fs::path root;    // where that disk is mounted (its "PIONEER DJ SAMPLER" folder or its root)
};

struct StockDiskOptions
{
    fs::path diskRoot;                // the project's disk (inferDiskRoot) for unmapped URLs
    std::vector<StockVolume> volumes; // an explicit mapping confines that volume to these roots
    bool searchByName = true;         // a URL not found where it points: only a unique name on the disks
    int indexMaxFiles = 20000, indexMaxDepth = 8;
};

struct StockSample
{
    fs::path file;
    bool byName = false;           // found by the name search, not where the URL points
    std::optional<WavDat> sidecar; // nullopt: none, or unreadable (reported)
};

class StockDisk
{
public:
    explicit StockDisk(StockDiskOptions options);

    // The file `url` names, or nullopt (not found, or refused: reported under "Samples › <url>").
    std::optional<StockSample> locate(const std::string& url, MigrationReport& report);

    // For ImportOptions::samples: a found file → {"sp16:<url>", its absolute path, its file name}; two URLs that
    // reach the same file share the first one's entry. The StockDisk must outlive the import.
    SampleResolver resolver();

    // What resolver() found, by pool id (the sidecars for the library, the files for the bundle import).
    const std::map<std::string, StockSample>& found() const noexcept { return found_; }

private:
    void buildIndex();

    StockDiskOptions options_;
    std::map<std::string, StockSample> found_;
    std::map<std::string, std::string> idOfFile_; // canonical path → pool id
    std::map<std::string, fs::path> index_;       // lower-case file name → unique match or empty
    bool indexed_ = false;
};
} // namespace services::interop::sp16
