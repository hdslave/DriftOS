// SAVE AS PACKAGE for DriftOS: the whole project in one file, <name>.driftos, that another machine with DriftOS opens. It
// has the project with all its scenes, each sample they play, the recordings of frozen tracks, and the plug-ins they use
// with their settings, the files that those name (PluginFiles.h) and their licence texts.
// (services/interop/sp16/StockPackage.h is the stock SP-16's format: no plug-ins.)
//
// The file is a plain zip, so a computer can open it too:
//
//   project/…                    the project's bundle (services/store/Bundle.h), with its samples/ and plugin-files/
//   plugins/<File>.clap          a plug-in, with the folder of its name beside it; or its own folder, as it is installed
//   plugin-docs/<Folder>/…       its licence texts
//   package.txt                  what it is, last: one line for each plug-in, fields apart by tabs
//
// OPEN unpacks the project as a new one. It installs no plug-in: the player is asked (install()). A plug-in that is there
// already always stays as it is, in whatever version.
//
// All of it reads and writes files: on a worker, at the pace of its scope (services/store/Pace.h).
#pragma once

#include "base/Result.h"
#include "domain/PluginFiles.h"
#include "domain/ProjectSamples.h"
#include "model/Project.h"
#include "plugin/scan/ElfCheck.h"
#include "services/store/Bundle.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace domain::driftPackage
{
inline constexpr std::string_view kExtension = ".driftos";

struct Plugin
{
    std::string id, name, version {};
    std::filesystem::path binary {}; // where it is installed: the .clap file, or the .lv2 folder
};
// The plug-ins that the PLUGIN tracks and the effects of any scene use, each once.
std::vector<Plugin> used(const model::Project&); // id and name

struct Source
{
    std::filesystem::path bundle {};    // the open project's own, for the samples that are in it ({}: none)
    projectSamples::Sources samples {};
    pluginFiles::Sources pluginFiles {};
    std::vector<services::store::Folder> folders {};  // the plug-ins' settings (app/PluginHost::companions)
    std::vector<std::filesystem::path> recordings {}; // the bundles that may have the frozen tracks' recordings
    std::vector<Plugin> plugins {};     // to take along
    std::vector<std::string> absent {}; // the names of those that are not installed here
    std::string version {};             // DriftOS's
    bool anyway = false;                // the player knows that something is missing
};

struct Saved
{
    std::filesystem::path file;       // empty: nothing was written, because of `missing`
    std::vector<std::string> missing; // what the package does not have, by name
};
// Writes `file`, whole or not at all. The caller has asked before it replaces one, and holds the folder's lock.
// `cancel`, here and below: once true, it fails and nothing is there.
base::Result<Saved> save(const model::Project&, const std::filesystem::path& file, const Source&,
                         const std::atomic<bool>* cancel = nullptr);

struct Packed // a plug-in in a package
{
    std::string id, name, version;
    std::string sha256; // of the .clap file ("" for LV2)
    std::string file;   // its entry; LV2: its folder
    std::string docs;   // the folder of its licence texts ("" = with its own files, or none)
    bool sole = false;  // `sha256` is of all the program code that comes with it. From read() and unpack().
};
struct Contents
{
    std::string name;    // the project's
    std::string version; // of the DriftOS that wrote it
    std::vector<Packed> plugins;
};
base::Result<Contents> read(const std::filesystem::path& package);

// Makes the package's project the new bundle `bundle`.
base::Result<Contents> unpack(const std::filesystem::path& package, const std::filesystem::path& bundle,
                              const std::atomic<bool>* cancel = nullptr);

// Puts the plug-in into `folder` (a Plugins folder) and its licence texts into the PluginDocs beside it. Refused: a file of
// that name is there, it is not the file that `plugin` describes, another plug-in is hidden in its files, or this machine
// cannot run it.
base::Result<void> install(const std::filesystem::path& package, const Packed& plugin,
                           const std::filesystem::path& folder, const plugin::scan::AbiPolicy& abi,
                           const std::atomic<bool>* cancel = nullptr);
} // namespace domain::driftPackage
