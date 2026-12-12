#include "services/store/FreezeFiles.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <mutex>
#include <string_view>
#include <vector>

namespace services::store::freeze
{
namespace fs = std::filesystem;
namespace
{
bool valid(const std::string& id)
{
    return id.size() == 64 &&
           std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

constexpr std::string_view kRunPrefix = "sp16-freeze-";
constexpr int kAttempts = 1000;

// This process's working folder and the lock that marks it in use. Folders of earlier roots stay held while the
// process runs: recordings made there may still be alive.
struct Working
{
    std::mutex mutex;
    fs::path root; // empty: the system's temp folder
    fs::path run;  // this process's folder under root, once made
    base::os::FolderLock held;
    std::vector<base::os::FolderLock> retired;
    unsigned next = 0;
};

Working& state()
{
    static Working w;
    return w;
}

fs::path rootOf(const Working& w)
{
    return w.root.empty() ? fs::path(base::os::tempDirectory()) : w.root;
}

// The root can be the shared temporary directory. Only sweep the names runFolder generates.
bool runName(std::string_view name)
{
    if (! name.starts_with(kRunPrefix))
        return false;
    name.remove_prefix(kRunPrefix.size());
    const auto dash = name.find('-');
    const auto digits = [](std::string_view part)
    { return ! part.empty() && part.find_first_not_of("0123456789") == std::string_view::npos; };
    return dash != std::string_view::npos && digits(name.substr(0, dash)) && digits(name.substr(dash + 1));
}

// Removes the run folders under `root` that no process holds. Where the file system has no locks nothing is removed:
// a folder in use could not be told apart.
int sweep(const fs::path& root)
{
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::error_code kind;
        if (runName(it->path().filename().string()) && fs::is_directory(it->symlink_status(kind)))
            found.push_back(it->path());
    }
    int removed = 0;
    for (const auto& dir : found)
    {
        auto lock = base::os::FolderLock::acquire(dir.string());
        if (! lock || ! lock.value().held())
            continue;
        std::error_code ignored;
        if (fs::remove_all(dir, ignored) != static_cast<std::uintmax_t>(-1) && ! fs::exists(dir, ignored))
            ++removed;
    }
    return removed;
}

base::Result<fs::path> runFolder(Working& w)
{
    std::error_code ec;
    if (! w.run.empty() && fs::is_directory(fs::symlink_status(w.run, ec)))
        return w.run;
    w.run.clear(); // never made, or removed under us (a cleaned temp folder): a new one
    const auto root = rootOf(w);
    fs::create_directories(root, ec);
    if (ec)
        return base::Result<fs::path>::failure("Cannot create freeze recording", ec.message());
    for (int i = 0; i < kAttempts; ++i)
    {
        const auto dir =
            root / (std::string(kRunPrefix) + std::to_string(base::os::processId()) + "-" + std::to_string(w.next++));
        if (! fs::create_directory(dir, ec))
        {
            if (ec)
                return base::Result<fs::path>::failure("Cannot create freeze recording", ec.message());
            continue;
        }
        auto lock = base::os::FolderLock::acquire(dir.string());
        // Another process's sweep may hold it, or have removed it already, between our create and our lock: take
        // another. Any other failure is final.
        if (! lock && lock.error().message != "The folder is in use" && fs::is_directory(dir, ec))
        {
            std::error_code ignored;
            fs::remove(dir, ignored);
            return base::Result<fs::path>::failure("Cannot create freeze recording", lock.error().message);
        }
        if (! lock || ! fs::is_directory(dir, ec))
            continue;
        if (w.held.held())
            w.retired.push_back(std::move(w.held));
        w.held = std::move(lock.value());
        w.run = dir;
        return dir;
    }
    return base::Result<fs::path>::failure("Cannot create freeze recording", root.string());
}

base::Result<model::FreezeAudio> working(const std::string& id)
{
    auto& w = state();
    std::lock_guard<std::mutex> guard(w.mutex);
    auto run = runFolder(w);
    if (! run)
        return run.error();
    std::error_code ec;
    for (int i = 0; i < kAttempts; ++i)
    {
        const auto dir = run.value() / std::to_string(w.next++);
        if (! fs::create_directory(dir, ec))
        {
            if (ec)
                return base::Result<model::FreezeAudio>::failure("Cannot create freeze recording", ec.message());
            continue;
        }
        return model::FreezeAudio{
            id, std::shared_ptr<const std::string>(new std::string((dir / (id + ".wav")).string()),
                                                   [](const std::string* path)
                                                   {
                                                       std::error_code ignored;
                                                       fs::remove(*path, ignored);
                                                       fs::remove(fs::path(*path).parent_path(), ignored);
                                                       delete path;
                                                   })};
    }
    return base::Result<model::FreezeAudio>::failure("Cannot create freeze recording", run.value().string());
}
} // namespace

bool owned(const fs::path& relative)
{
    return relative.parent_path() == "frozen" && relative.extension() == ".wav" && valid(relative.stem().string());
}

int setWorkingRoot(const fs::path& root)
{
    auto& w = state();
    std::lock_guard<std::mutex> guard(w.mutex);
    if (root != w.root)
    {
        if (w.held.held())
            w.retired.push_back(std::move(w.held));
        w.held = {};
        w.run.clear();
        w.root = root;
    }
    return sweep(rootOf(w));
}

base::Result<model::FreezeAudio> create(std::span<const std::byte> wav)
{
    auto audio = working(base::Sha256::hex(base::Sha256::of(wav)));
    if (! audio)
        return audio.error();
    if (auto r = base::os::writeFileSynced(*audio.value().file, wav); ! r)
        return r.error();
    audio.value().bytes = wav.size();
    return audio;
}

base::Result<model::FreezeAudio> open(const fs::path& bundle, const std::string& id)
{
    if (! valid(id))
        return base::Result<model::FreezeAudio>::failure(std::string(kRecordingLost), "invalid id " + id);
    const auto source = bundle / "frozen" / (id + ".wav");
    const auto lost = [&]
    { return base::Result<model::FreezeAudio>::failure(std::string(kRecordingLost), source.string()); };
    // Lost: absent from a bundle that is there, or damaged. A bundle out of reach (its stick pulled) or a read error
    // is not: the recording may still be whole.
    const auto absent = [&]
    {
        std::error_code ec;
        return fs::is_directory(bundle, ec) && fs::status(source, ec).type() == fs::file_type::not_found;
    };
    // A link or a special file is not a recording the bundle holds: never followed (a save never follows one either),
    // and never read (a pipe or a device could block the reader for good).
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(source.parent_path(), ec)))
        return lost();
    if (const auto kind = fs::symlink_status(source, ec).type();
        kind != fs::file_type::regular && kind != fs::file_type::not_found && kind != fs::file_type::none)
        return lost();
    auto digest = library::contentIdOfFile(source);
    if (! digest)
        return absent() ? lost()
                        : base::Result<model::FreezeAudio>::failure("Cannot read freeze recording", source.string());
    if (digest.value() != "sha256:" + id)
        return lost();
    auto audio = working(id);
    if (! audio)
        return audio.error();
    if (auto r = linkOrCopyFile(source, *audio.value().file); ! r)
        return r.error();
    const auto size = fs::file_size(*audio.value().file, ec);
    audio.value().bytes = ec ? 0 : size;
    return audio;
}

base::Result<void> stage(const model::FreezeAudio& audio, const fs::path& staging)
{
    if (! valid(audio.id) || ! audio.file)
        return base::Result<void>::failure("Freeze recording unavailable");
    const auto folder = staging / "frozen";
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec)
        return base::Result<void>::failure("Cannot save freeze recording", ec.message());
    if (! fs::is_directory(fs::symlink_status(folder, ec)))
        return base::Result<void>::failure("Cannot save freeze recording", folder.string());
    const auto dest = folder / (audio.id + ".wav");
    const auto status = fs::symlink_status(dest, ec);
    if (fs::is_regular_file(status))
        return {}; // another track already staged this recording
    if (status.type() != fs::file_type::not_found)
        return base::Result<void>::failure("Cannot save freeze recording", dest.string());
    return linkOrCopyFile(*audio.file, dest);
}
} // namespace services::store::freeze
