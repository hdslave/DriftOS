#include "platform/shared/system/OlderData.h"

#include "base/StickFolders.h"
#include "base/os/File.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <system_error>

namespace platform::shared
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr const char* kFirstName = "hdslaveos-sp16"; // DriftOS's
constexpr std::uintmax_t kPiece = 64 * 1024;         // the most that a file on FAT32 takes beside its own size
constexpr std::uintmax_t kRoomLeft = 8 * 1024 * 1024;

// The visible files in data/folder and below, relative to `data`, until `visit` returns false. Without DriftOS's cache
// and logs: they can hold thousands of files.
template<class Visit>
std::error_code eachFile(const fs::path& data, const fs::path& folder, Visit visit)
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(data / folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::error_code type;
        const auto file = it->path().lexically_relative(data);
        if (file.filename().string().starts_with('.') || file == "cache" || file == "logs") // the first are a Mac's
            it.disable_recursion_pending();
        else if (it->is_regular_file(type) && ! visit(file))
            break;
    }
    return ec == std::errc::no_such_file_or_directory ? std::error_code {} : ec;
}

// Whether something was saved in `data`: anything but what a start makes by itself and the tables that came with an
// earlier ZIP (app/PackagedFile.h). A folder that cannot be read counts as one with the user's files.
bool inUse(const fs::path& data)
{
    bool used = false;
    const auto error = eachFile(data, {}, [&](const fs::path& file) {
        const auto name = file.generic_string();
        used = name != "System/plugin-scan.cache" && name != "MIDI/presets.tsv" && name != "Chords/MIDI.tsv";
        return ! used;
    });
    return used || error;
}

using Files = std::vector<fs::path>; // relative to the data folder

Result<Files> filesIn(const fs::path& data, std::initializer_list<const char*> folders)
{
    Files out;
    for (const auto* folder : folders)
        if (const auto error = eachFile(data, folder, [&](const fs::path& file) { out.push_back(file); return true; }))
            return Result<Files>::failure("Could not read " + (data / folder).string(), error.message());
    return out;
}

Result<void> copyFiles(const fs::path& from, const fs::path& to, const Files& files)
{
    std::uintmax_t bytes = kRoomLeft;
    std::error_code ec;
    for (const auto& file : files)
        if (const auto size = fs::file_size(from / file, ec); ! ec)
            bytes += size + kPiece;
    const auto room = base::os::freeBytes(to.string());
    if (! room || room.value() < bytes)
        return Result<void>::failure("The stick is full");
    for (const auto& file : files)
    {
        fs::create_directories((to / file).parent_path(), ec);
        if (auto copied = base::os::copyFile((from / file).string(), (to / file).string()); ! copied)
            return copied;
        if (auto synced = base::os::syncFile((to / file).string()); ! synced)
            return synced;
    }
    return {};
}

// Removes the folders in `folder` that hold nothing, and `folder` itself when nothing is left.
void removeEmpty(const fs::path& folder)
{
    std::error_code ec;
    std::vector<fs::path> folders {folder};
    for (fs::recursive_directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        if (std::error_code type; it->is_directory(type))
            folders.push_back(it->path());
    for (auto it = folders.rbegin(); it != folders.rend(); ++it)
        fs::remove(*it, ec); // refuses one with a file in it
}
} // namespace

std::vector<std::string> olderDataFolders(const std::string& stick, const std::string& id, const std::string& data)
{
    std::vector<std::string> out;
    if (stick.empty())
        return out;
    std::vector<std::string> names {id};
    if (id == "driftos" || id == kFirstName)
        names = {"driftos", kFirstName};
    for (const auto& name : names)
        for (const auto& folder : {std::string(base::stick::kData), name + "-data"})
        {
            const auto path = fs::path(stick) / folder / name;
            std::error_code ec;
            if (fs::is_directory(path, ec) && path != data && ! fs::equivalent(path, data, ec))
                out.push_back(path.string());
        }
    return out;
}

Result<std::string> takeOverData(const std::string& data, const std::vector<std::string>& older)
{
    using R = Result<std::string>;
    if (inUse(data))
        return std::string {};
    const auto source = std::ranges::find_if(older, inUse);
    if (source == older.end())
        return std::string {};

    // Beside `data`, for the rename: on the unit the older folder is on another mount.
    const fs::path from(*source), target(data);
    const auto fresh = target.parent_path() / ("." + target.filename().string() + ".new");
    std::error_code ec;
    const auto start = [&] {
        fs::remove_all(fresh, ec); // of a start that was cut short, or that had no room
        fs::create_directories(fresh, ec);
        return ! ec;
    };

    auto files = filesIn(from, {"config", "Chords", "MIDI"});
    if (! files)
        return files.error();
    for (fs::directory_iterator it(from / "System", ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        if (std::error_code type; it->is_regular_file(type) && ! name.starts_with('.') && name != "plugin-scan.cache" &&
                                  name != "resume.cbor" && name != "resumed")
            files.value().push_back(fs::path("System") / name);
    }
    // The project that was open, with its unsaved changes: whole or not at all.
    auto all = files.value();
    if (const auto recovery = filesIn(from, {"System/resume.sixteen", "System/autosave", "System/plugin-session"}))
    {
        all.insert(all.end(), recovery.value().begin(), recovery.value().end());
        if (fs::is_regular_file(from / "System" / "resume.cbor", ec))
            all.push_back(fs::path("System") / "resume.cbor");
    }

    if (! start())
        return R::failure("Could not create " + fresh.string(), ec.message());
    auto copied = copyFiles(from, fresh, all);
    if (! copied && start())
        copied = copyFiles(from, fresh, files.value());
    if (! copied)
    {
        fs::remove_all(fresh, ec);
        return copied.error();
    }
    for (fs::recursive_directory_iterator it(fresh, ec), end; ! ec && it != end; it.increment(ec))
        if (std::error_code type; it->is_directory(type))
            (void) base::os::syncDirectory(it->path().string());
    (void) base::os::syncDirectory(fresh.string());

    removeEmpty(target);
    for (int n = 1; fs::exists(target, ec); ++n) // a log, or a table of an earlier ZIP: kept beside it
        if (const auto aside = target.string() + "-before-" + std::to_string(n); ! fs::exists(aside, ec))
            if (fs::rename(target, aside, ec); ec)
                return R::failure("Could not move " + target.string(), ec.message());
    fs::rename(fresh, target, ec);
    if (ec)
        return R::failure("Could not create " + target.string(), ec.message());
    (void) base::os::syncDirectory(target.parent_path().string());
    return *source;
}
} // namespace platform::shared
