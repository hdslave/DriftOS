// The volumes the platform reports, as BROWSE's sample locations (v1 services/library InternalDisk,
// ProcMountsProvider and samplerFolders; here in the composition root, since mount points never reach services/). As
// the stock firmware shows them:
//   - the unit's internal disk (hal::Volume id "internal") is "$Ext:INTERNAL", rooted at its stock folder's Samples/
//     (else the stock folder, else the disk), named "Samples";
//   - a removable volume is "$Ext:<label>", rooted at its PIONEER DJ SAMPLER/Samples/ (firmware 1.6 and later), else
//     its TORAIZ/Samples/ (before 1.6), else the whole volume. It is named "Samples" ("Samples (<label>)" when two or
//     more volumes have such a folder), or the label when it has none.
// The stick DriftOS runs from is shown whole, under its label: its own Samples folders are locations beside it
// (app/SampleHost). The folders a volume's alias could have stood for before are its olderRoots.
// Every one is read-only (the app writes only to $Lib and the boot stick's own locations). The data volume, and a
// location whose root holds the data directory, are left out: those files are $Lib already. Stats a few folders;
// message thread.
#pragma once

#include "hal/System.h"
#include "services/library/SampleLibrary.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace app
{
inline constexpr const char* kInternalAlias = "$Ext:INTERNAL";

// A friendly name for the screen only. Stored aliases and mount identities use the original label.
std::string volumeDisplayLabel(const hal::Volume&);

// FILES offers the whole USB stick and only the sampler folder on internal storage.
std::filesystem::path filesDriveRoot(const hal::Volume&);

std::vector<services::library::Location> sampleLocations(std::span<const hal::Volume> volumes,
                                                         const std::filesystem::path& dataDir,
                                                         const std::filesystem::path& bootUsbRoot = {});
} // namespace app
