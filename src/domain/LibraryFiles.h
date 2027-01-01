#pragma once

#include "base/Result.h"
#include "base/os/File.h"
#include "services/library/Locations.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace model { struct SampleRef; struct Project; }

namespace domain::libraryFiles
{
namespace fs = std::filesystem;

enum class DriveKind
{
    Library,
    Usb,
    BootUsb // a start menu's: the names of its files and of its programs' folders are taken
};
enum class WriteLock { None, Item, Tree };
struct Protection
{
    WriteLock lock = WriteLock::None;
    std::string_view reason {};
};

// Classify a listed item or a proposed name. For a copy/rename, the source supplies the new file's format.
Protection driveProtection(const fs::path& root, DriveKind kind, const fs::path& path, const fs::path& source = {});
bool reachableDrivePath(const fs::path& root, const fs::path& path);

struct Catalog
{
    fs::path projects;
    services::library::SampleRoots roots;
    std::vector<fs::path> stockRoots, nativeRoots;
    // The stick with DriftOS's own folders. Takes are numbered on every stick, so a project elsewhere can meet another
    // recording by the name of its own: such a file is not the project's.
    fs::path stick {};
    // A stock project may address the other drive even when no native project uses its audio.
    fs::path internalVolume {};
    std::vector<fs::path> removableVolumes {};
};

struct Change
{
    fs::path source, target;
    friend bool operator==(const Change&, const Change&) = default;
};

struct FileStamp
{
    fs::path path;
    std::uintmax_t size = 0;
    fs::file_time_type writeTime {};
    friend bool operator==(const FileStamp&, const FileStamp&) = default;
};
struct FileSource
{
    base::os::OpenDirectory::Identity directory;
    FileStamp primary, companion;
    friend bool operator==(const FileSource&, const FileSource&) = default;
};
struct TrashSource
{
    fs::path root;
    FileSource files;
    friend bool operator==(const TrashSource&, const TrashSource&) = default;
};

struct References
{
    std::vector<FileSource> sources;
    std::vector<base::os::OpenDirectory::Identity> destinations;
    std::vector<fs::path> native, stock, recovery;
    std::vector<fs::path> others; // native projects with another recording by the name of a source: not changed
    // Values this build does not name (a newer version's) in the project.cbor of `native`: a move rewrites that chunk
    // with the defaults (the scenes are carried over), and the review says so.
    int replaced = 0;
    friend bool operator==(const References&, const References&) = default;
};

struct TrashItem
{
    fs::path entry, original;
    fs::path savedFile() const;
};

// Check a generated take name without enumerating the entire recordings folder.
base::Result<bool> recordingNameFree(const fs::path& file);
base::Result<FileSource> inspectRecording(const fs::path& file);
base::Result<References> references(const Catalog&, std::span<const Change>);
// For the open project. `other`: its samples that otherRecordings() gave. That reads the files.
std::vector<model::SampleRef> otherRecordings(const Catalog&, std::span<const model::SampleRef> open,
                                              std::span<const Change>);
using SampleTest = std::function<bool(const model::SampleRef&)>;
bool rebind(std::vector<model::SampleRef>&, const services::library::SampleRoots&, std::span<const Change>,
            const SampleTest& other = {});
bool uses(std::span<const model::SampleRef>, const services::library::SampleRoots&, std::span<const Change>,
          const SampleTest& other = {});

// PRJ-040/041: the samples a SAMPLE track plays (any scene) whose file is gone: the names OPEN shows under MISSING
// SAMPLES, each once, in pool order. A pool entry no track plays is never listed (the pool keeps every sample the
// project ever loaded), nor is one a THRU, MIDI, AS-1 or PLUGIN track still names: they load no sample. A file is
// missing only when it cannot be found where the track loads it from (the same roots, the same resolution).
std::vector<std::string> missingSamples(const model::Project&, const services::library::SampleRoots&);

// Report the open bundle's actual project.cbor rewrite even when a later bundle or cleanup fails.
struct RelinkedProject
{
    std::string before, after; // manifest ids, empty if the open project was not rewritten
    std::size_t removed = 0; // originals actually removed in order, including a partial cleanup
};

// Copy first, commit each referenced bundle, then remove originals. A failed bundle write leaves both copies.
base::Result<void> relocate(const Catalog&, std::span<const Change>, const References& confirmed,
                            RelinkedProject* relinked = nullptr);
base::Result<void> copy(const Change&);
base::Result<TrashSource> inspectTrashSource(const fs::path& root, const fs::path& file);
base::Result<void> trash(const TrashSource&);
// Inspect and move in a single operation when the caller has no separate confirmation step.
base::Result<void> trash(const fs::path& root, const fs::path& file);
// DELETE of the project `bundle` below `root`: the whole folder moves into root's Trash, on the same disk.
base::Result<void> trashProject(const fs::path& root, const fs::path& bundle);
base::Result<std::vector<TrashItem>> trashed(const fs::path& root);
base::Result<void> restore(const fs::path& root, const TrashItem&);

// TRASH AUTO-EMPTY (ported from tristantinus's SP-16 APP, its own rule): removes for good the entries of root's Trash
// that were moved there more than `days` days before `now` (the time an entry's original-path record was written).
// Nothing goes while `now` is before 2026 (a clock that was never set), and no entry stamped before 2026 or after `now`
// goes (a clock that was unset or wrong when it was trashed). Only the entries trashed() lists, real folders directly
// inside root's own Trash folder, are removed; a link is never followed. The caller passes writable roots only.
struct EmptiedTrash
{
    std::vector<fs::path> removed; // the original paths of the entries removed
    int failed = 0;                // due entries that could not be removed (kept)
};
base::Result<EmptiedTrash> emptyTrashOlderThan(const fs::path& root, int days, std::chrono::system_clock::time_point now);
base::Result<std::vector<fs::path>> unused(const Catalog&, const fs::path& folder, std::span<const model::SampleRef> open);
} // namespace domain::libraryFiles
