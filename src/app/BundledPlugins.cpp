#include "app/BundledPlugins.h"

#include "base/Log.h"
#include "base/PackageFolder.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <cerrno>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

namespace app
{
namespace fs = std::filesystem;

namespace
{
constexpr const char* kTag = "plugins";
constexpr const char* kWaiting = "plug-ins-to-install";
constexpr const char* kList = "list.tsv"; // tools/stick-package.py writes it

struct Bundled
{
    std::string file, sha256;
    std::vector<std::string> names;   // the file names it has had, its own included, in lower case
    std::vector<std::string> shipped; // SHA-256 of the versions that ZIPs have brought
};

std::string lower(std::string s) // FAT32 file names are compared without ASCII case
{
    std::ranges::transform(s, s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return s;
}

bool fileName(std::string_view name)
{
    return name.size() > 5 && name.front() != '.' && name.find('/') == std::string_view::npos &&
           lower(std::string(name.substr(name.size() - 5))) == ".clap";
}

// Lines of "plug-in <file> <sha256>", then for that plug-in "name <old file name>" and "shipped <sha256>", with tabs
// between the fields, and "end" last: a list without it was not copied completely.
std::optional<std::vector<Bundled>> readList(const fs::path& path)
{
    const auto bytes = base::os::readFile(path.string(), 1 << 20);
    if (! bytes)
        return std::nullopt;
    std::vector<Bundled> out;
    std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    while (! text.empty())
    {
        const auto end = text.find('\n');
        if (end == std::string_view::npos)
            return std::nullopt;
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 1);
        if (line == "end")
            return text.empty() ? std::optional(std::move(out)) : std::nullopt;
        if (line.starts_with('#'))
            continue;
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos)
            return std::nullopt;
        const auto kind = line.substr(0, tab);
        const std::string value(line.substr(tab + 1));
        if (kind == "plug-in")
        {
            const auto split = value.find('\t');
            if (split == std::string::npos || ! fileName(value.substr(0, split)))
                return std::nullopt;
            const auto file = value.substr(0, split);
            out.push_back({file, value.substr(split + 1), {lower(file)}, {}});
        }
        else if (out.empty())
            return std::nullopt;
        else if (kind == "name")
            out.back().names.push_back(lower(value));
        else if (kind == "shipped")
            out.back().shipped.push_back(value);
        else
            return std::nullopt;
    }
    return std::nullopt;
}

// The SHA-256 of a file, read in pieces, or nothing when it cannot be read to its end.
std::optional<std::string> sha256(const fs::path& path)
{
    const auto file = base::os::InputFile::open(path.string());
    if (! file)
        return std::nullopt;
    base::Sha256 hash;
    std::vector<std::byte> piece(std::size_t {256} * 1024);
    for (std::int64_t at = 0; at < file->size();)
    {
        const auto n = file->read(at, piece.data(), piece.size());
        if (n == 0)
            return std::nullopt;
        hash.update(std::span(piece).first(n));
        at += static_cast<std::int64_t>(n);
    }
    return base::Sha256::hex(hash.finish());
}

// Every plug-in file below Plugins by its name in lower case, as deep as the plug-in scan looks.
std::multimap<std::string, fs::path> pluginFiles(const fs::path& folder)
{
    std::multimap<std::string, fs::path> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
         ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        if (it.depth() >= 4 || name.starts_with('.') || fileName(name))
            it.disable_recursion_pending();
        std::error_code status;
        if (fileName(name) && it->is_regular_file(status))
            out.emplace(lower(name), it->path());
    }
    return out;
}

// A rename from one folder to another, on the stick in the order that is safe on FAT32: the old entry goes first. A stick
// pulled in between has then lost a file that the ZIP can bring back, and never has two entries for the same clusters.
int moveFile(const fs::path& from, const fs::path& to)
{
    if (auto moved = base::os::replaceFile(from.string(), to.string()); ! moved)
    {
        APP_LOG_WARN(kTag, "%s: not moved to %s (%s)", from.c_str(), to.c_str(), moved.error().detail.c_str());
        return moved.error().code != 0 ? moved.error().code : EIO;
    }
    (void) base::os::syncDirectory(from.parent_path().string());
    (void) base::os::syncDirectory(to.parent_path().string());
    return 0;
}

enum class Outcome { Installed, Updated, Current, Kept, Damaged, Waiting };

struct Folders
{
    fs::path waiting, plugins, replaced;
};

Outcome install(const Bundled& plugin, const Folders& at, const std::multimap<std::string, fs::path>& files, int& error)
{
    const auto source = at.waiting / plugin.file;
    std::error_code ec;
    const bool present = fs::is_regular_file(source, ec);
    const auto wait = [&](int code) {
        error = code;
        return Outcome::Waiting;
    };

    std::vector<fs::path> old;
    bool current = false;
    for (const auto& name : plugin.names)
        for (auto [it, end] = files.equal_range(name); it != end; ++it)
        {
            const auto hash = sha256(it->second);
            if (! hash)
                return present ? wait(EIO) : Outcome::Current; // whose it is cannot be told, so nothing happens to it
            if (*hash == plugin.sha256)
                current = true;
            // An empty file is what a pulled stick leaves of a copy.
            else if (std::ranges::find(plugin.shipped, *hash) != plugin.shipped.end() || fs::file_size(it->second, ec) == 0)
                old.push_back(it->second);
            else
                return Outcome::Kept;
        }

    if (! present) // an earlier start moved it, else it never reached the stick
        return current ? Outcome::Current : Outcome::Damaged;
    const auto hash = sha256(source);
    if (! hash)
        return wait(EIO);
    if (*hash != plugin.sha256)
        return Outcome::Damaged;

    // The earlier versions first: of two files with one plug-in the scan could choose the older.
    const auto target = current || old.empty() ? at.plugins / plugin.file : old.front().parent_path() / plugin.file;
    fs::path first;
    if (! old.empty() && ! fs::create_directories(at.replaced, ec) && ec)
        return wait(ec.value());
    for (const auto& file : old)
    {
        const auto copy = at.replaced / file.filename();
        if (const int code = moveFile(file, copy); code != 0)
            return wait(code);
        if (first.empty())
            first = copy;
    }
    if (current)
        return Outcome::Current;
    if (const int code = fs::exists(target, ec) ? EEXIST : moveFile(source, target); code != 0)
    {
        if (! old.empty())
            (void) moveFile(first, old.front());
        return wait(code);
    }
    return old.empty() ? Outcome::Installed : Outcome::Updated;
}
} // namespace

PluginInstall installBundledPlugins(const fs::path& shared, const fs::path& replaced)
{
    PluginInstall result;
    const Folders at {shared / base::kPackageFolder / kWaiting, shared / "Plugins", replaced};
    std::error_code ec;
    if (shared.empty() || replaced.empty() || ! fs::is_directory(at.waiting, ec))
        return result;
    const auto list = readList(at.waiting / kList);
    if (! list)
    {
        result.incomplete = true;
        APP_LOG_WARN(kTag, "%s: incomplete, no plug-in installed", at.waiting.c_str());
        return result;
    }
    fs::create_directories(at.plugins, ec);
    const auto files = pluginFiles(at.plugins);
    const auto leaveOut = [&](const std::string& name) {
        fs::remove(at.waiting / name, ec);
        fs::remove(at.waiting / ("._" + name), ec); // macOS writes one beside each file it copies
    };
    for (const auto& plugin : *list)
    {
        switch (install(plugin, at, files, result.error))
        {
            case Outcome::Installed: result.installed.push_back(plugin.file); break;
            case Outcome::Updated: result.updated.push_back(plugin.file); break;
            case Outcome::Current: break;
            case Outcome::Kept: result.kept.push_back(plugin.file); break;
            case Outcome::Damaged: result.damaged.push_back(plugin.file); break;
            case Outcome::Waiting: result.waiting.push_back(plugin.file); continue;
        }
        leaveOut(plugin.file);
    }
    if (result.waiting.empty())
    {
        leaveOut(kList);
        fs::remove(at.waiting / ".DS_Store", ec);
        fs::remove(at.waiting / "._.DS_Store", ec);
        fs::remove(at.waiting, ec); // only when it is empty
    }
    const auto log = [](const char* what, const std::vector<std::string>& names) {
        for (const auto& name : names)
            APP_LOG_INFO(kTag, "%s: %s", name.c_str(), what);
    };
    log("installed in Plugins", result.installed);
    log("updated in Plugins", result.updated);
    log("not installed, Plugins has a copy that is not from a DriftOS ZIP", result.kept);
    log("not copied to the stick completely", result.damaged);
    log("waits for the next start", result.waiting);
    return result;
}

std::vector<std::string> pluginInstallNotice(const PluginInstall& result)
{
    if (result.incomplete || ! result.damaged.empty())
        return {"Some plug-ins were not copied to the stick completely.",
                "Drag everything in the DriftOS ZIP onto the stick again."};
    if (! result.waiting.empty())
        return {"The new plug-ins are not installed: " + base::os::systemReason(result.error, "the stick") + ".",
                "DriftOS tries again the next time it starts."};
    return {};
}
} // namespace app
