#include "app/views/FolderCounts.h"

#include "domain/Projects.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/library/AudioFile.h"
#include "services/library/SampleLibrary.h"
#include "services/library/Workers.h"

#include <optional>
#include <utility>

namespace app
{
namespace fs = std::filesystem;
namespace lib = services::library;

bool visibleFilesEntry(const fs::directory_entry& entry)
{
    const auto& path = entry.path();
    const auto name = path.filename().string();
    if (name.empty() || name.front() == '.' ||
        domain::projects::extensionIs(path, services::interop::sp16::kProjectSidecarSuffix) ||
        (domain::projects::extensionIs(path, ".dat") && lib::isAudioFileName(path.stem().string())))
        return false;
    std::error_code ec;
    const auto status = entry.symlink_status(ec);
    return ! ec && (fs::is_regular_file(status) ||
                    (fs::is_directory(status) && ! domain::projects::extensionIs(path, domain::projects::kExtension)));
}

namespace
{
std::optional<std::size_t> countFiles(const fs::path& path)
{
    std::error_code ec;
    std::size_t count = 0;
    for (fs::directory_iterator it(path, ec), end; ! ec && it != end; it.increment(ec))
        if (visibleFilesEntry(*it))
            ++count;
    if (ec)
        return {};
    return count;
}
} // namespace

std::string_view FolderCounts::label(Cell& cell, const fs::path& path, View view, lib::Workers& workers,
                                     std::function<void()> redraw, std::string_view prefix,
                                     std::span<const fs::path> older, lib::BrowseFiles files)
{
    if (cell)
        return *cell;
    if (*busy_)
        return prefix;
    *busy_ = true;
    cell = std::make_shared<std::string>(prefix);
    auto result = std::make_shared<std::optional<std::size_t>>();
    std::weak_ptr<std::string> row = cell;
    workers.run([result, path, view, row, files, older = std::vector(older.begin(), older.end())] {
        if (! row.expired())
            *result = view == View::Files ? countFiles(path)
                                          : lib::SampleLibrary::countChildren(path, view == View::LibraryRoot, older, files);
    }, [result, row, redraw = std::move(redraw), busy = busy_] {
        *busy = false;
        if (const auto value = row.lock(); value && *result)
        {
            if (! value->empty())
                *value += "  ";
            *value += std::to_string(**result);
        }
        redraw(); // also admits the next visible row if this one was removed
    });
    return *cell;
}
} // namespace app
