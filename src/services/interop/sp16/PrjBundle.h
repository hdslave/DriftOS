// A stock project as a native bundle (plan §11.1 / §11.4). Importing a .prj writes the bundle with, beside the
// chunks:
//
//   source/original.prj        the file's bytes as read (the exporter writes over it; a later importer reads it)
//   source/original.prj.sp16x  DriftOS settings rebased onto the stored project for a later import
//   source/foreign.prj.sp16x   a different app's sidecar, preserved verbatim for package export
//   source/import-report.json  the MigrationReport
//   source/import-state        "sha256:<hex>" of the project as imported (its canonical CBOR)
//
// ProjectOrigin gets the file's name, its content id and the importer's version. A later build finds in
// source/original.prj what an older importer read wrongly: EarlierRetrigs.h corrects it when a project opens. refreshImport
// imports a project again that is still as imported (its state matches); the app does not use it. Worker threads only.
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/store/Bundle.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::string_view kOriginalPrjFile = "source/original.prj";
inline constexpr std::string_view kOriginalSidecarFile = "source/original.prj.sp16x"; // its DriftOS settings, empty without any
inline constexpr std::string_view kImportReportFile = "source/import-report.json";
inline constexpr std::string_view kImportStateFile = "source/import-state";
inline constexpr std::size_t kMaxPrjBytes = 64u << 20; // real projects are a few MB

struct PrjBundleOptions
{
    StockDiskOptions disk;  // diskRoot empty: the .prj's disk (inferDiskRoot); for a re-import, only the pool's files
    std::string appVersion = "2";
    std::string settingsNote {}; // for the report: where the sidecar's settings come from (importPrjFile sets it)
    bool otherProject = false;   // … a package too different from the .prj: its settings apply whole or not at all
};

struct PrjBundleImport
{
    std::unique_ptr<model::Project> project;
    MigrationReport report;
};

struct ExportSource
{
    std::optional<Node> tree; // absent for a native project
    std::vector<std::byte> foreignSidecar;
};

// Only use the source files of the actual import. A different bundle must never supply its extensions.
Result<ExportSource> readExportSource(const model::Project& project, const fs::path& bundle);

// Reads `prj`, imports it (samples through the stock disk) and writes `bundle` (created or replaced).
Result<PrjBundleImport> importPrjFile(const fs::path& prj, const fs::path& bundle, const PrjBundleOptions& options = {});
// The same for a project's bytes already in memory (a package's tree): `file` is the name its origin records;
// options.disk.diskRoot must name the disk its samples are on.
Result<PrjBundleImport> importPrjBytes(std::span<const std::byte> bytes, const std::string& file, const fs::path& bundle,
                                       const PrjBundleOptions& options, std::span<const std::byte> sidecar = {},
                                       const Node* sidecarTree = nullptr);

// "sha256:<hex>" of the project's canonical CBOR: equal states, equal projects.
std::string projectState(const model::Project& project);

enum class Refresh : std::uint8_t
{
    NotImported, // made in DriftOS
    Current,     // imported by this importer (or a newer one)
    ReadOnly,    // opened read-only: not touched
    Edited,      // changed since the import: kept as it is
    NoOriginal,  // source missing, unreadable or different from the original import: kept as it is
    Reimported,  // imported again and saved; `report` is the new import's
};

struct Refreshed
{
    Refresh what = Refresh::NotImported;
    MigrationReport report;
};

// After store::openBundle: re-import an unedited project imported by an older importer (`opened.project` is
// replaced and the bundle saved). Samples keep the pool entries the first import found ("sp16:<url>" ids); the stock
// disk is searched only for the others. A failed re-import or save leaves the project and the bundle as they were.
// A project whose scenes openBundle converted (to the unit's VOLUME and SEND AMOUNT, or OFF SET in 1/48 step) no
// longer matches its import state: it counts as edited.
Result<Refreshed> refreshImport(store::OpenedProject& opened, const fs::path& bundle,
                                const PrjBundleOptions& options = {});
} // namespace services::interop::sp16
