#pragma once

#include "base/Result.h"
#include "services/library/Locations.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace model { struct SampleRef; }

namespace domain::libraryFiles
{
namespace fs = std::filesystem;

struct Catalog
{
    fs::path projects;
    services::library::SampleRoots roots;
    std::vector<fs::path> stockRoots, nativeRoots;
};

struct Change
{
    fs::path source, target;
    friend bool operator==(const Change&, const Change&) = default;
};

struct References
{
    std::vector<fs::path> native, stock, recovery;
    friend bool operator==(const References&, const References&) = default;
};

struct TrashItem { fs::path entry, original; };
struct TrashSource
{
    fs::path root, file;
    std::uintmax_t size = 0;
    fs::file_time_type writeTime {};
    friend bool operator==(const TrashSource&, const TrashSource&) = default;
};

base::Result<References> references(const Catalog&, std::span<const Change>);
bool rebind(std::vector<model::SampleRef>&, const services::library::SampleRoots&, std::span<const Change>);
bool uses(std::span<const model::SampleRef>, const services::library::SampleRoots&, std::span<const Change>);

// Copy first, commit each referenced bundle, then remove originals. A failed bundle write leaves both copies.
base::Result<void> relocate(const Catalog&, std::span<const Change>, const References& confirmed);
base::Result<void> copy(const Change&);
base::Result<TrashSource> inspectTrashSource(const fs::path& root, const fs::path& file);
base::Result<void> trash(const TrashSource&);
// Inspect and move in a single operation when the caller has no separate confirmation step.
base::Result<void> trash(const fs::path& root, const fs::path& file);
base::Result<std::vector<TrashItem>> trashed(const fs::path& root);
base::Result<void> restore(const fs::path& root, const TrashItem&);
base::Result<std::vector<fs::path>> unused(const Catalog&, const fs::path& folder, std::span<const model::SampleRef> open);
} // namespace domain::libraryFiles
