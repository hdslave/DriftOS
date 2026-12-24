#include "app/BundledPlugins.h"

#include "base/Log.h"
#include "base/PackageFolder.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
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
    std::string lines;                // its part of the list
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
        const auto whole = text.substr(0, end + 1);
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
            out.push_back({file, value.substr(split + 1), {lower(file)}, {}, {}});
        }
        else if (out.empty())
            return std::nullopt;
        else if (kind == "name")
            out.back().names.push_back(lower(value));
        else if (kind == "shipped")
            out.back().shipped.push_back(value);
        else
            return std::nullopt;
        out.back().lines += whole;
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

// Whether `part` holds the beginning of `whole` and nothing else: what is left when a copy of `whole` is cut off.
bool beginningOf(const fs::path& part, const fs::path& whole)
{
    const auto a = base::os::InputFile::open(part.string()), b = base::os::InputFile::open(whole.string());
    if (! a || ! b || a->size() >= b->size())
        return false;
    std::vector<std::byte> left(std::size_t {256} * 1024), right(left.size());
    for (std::int64_t at = 0; at < a->size();)
    {
        const auto n = a->read(at, left.data(), left.size());
        if (n == 0 || b->read(at, right.data(), n) != n || std::memcmp(left.data(), right.data(), n) != 0)
            return false;
        at += static_cast<std::int64_t>(n);
    }
    return true;
}

// Whether an ELF library ends before its section table, which linkers write last. It is then no complete plug-in.
bool cutOff(const fs::path& path)
{
    const auto file = base::os::InputFile::open(path.string());
    std::array<std::byte, 64> h {};
    if (! file || file->read(0, h.data(), h.size()) == 0)
        return false;
    const auto number = [&h](std::size_t at, std::size_t bytes) {
        std::uint64_t value = 0;
        while (bytes-- > 0)
            value = value << 8 | std::to_integer<std::uint64_t>(h[at + bytes]);
        return value;
    };
    const auto type = number(4, 1);
    if (number(0, 4) != 0x464C457F || (type != 1 && type != 2) || number(5, 1) != 1) // "\x7f" "ELF", little-endian
        return false;
    const auto size = static_cast<std::uint64_t>(file->size());
    if (size < (type == 1 ? 52U : 64U))
        return true;
    const auto table = type == 1 ? number(32, 4) : number(40, 8);
    const auto bytes = type == 1 ? number(46, 2) * number(48, 2) : number(58, 2) * number(60, 2);
    return table > size || bytes > size - table;
}

// Every plug-in below Plugins by its name in lower case, as deep as the plug-in scan looks.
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
        if (fileName(name))
            out.emplace(lower(name), it->path());
    }
    return out;
}

// A rename from one folder to another, on the stick in the order that is safe on FAT32: the old entry goes first. A stick
// pulled in between has then lost a file that the ZIP can bring back, and never has two entries for the same clusters.
// Between two mounts, which the unit can see one stick as, it is a copy, and the old file goes when that is complete.
int moveFile(const fs::path& from, const fs::path& to)
{
    auto moved = base::os::replaceFile(from.string(), to.string());
    if (! moved && moved.error().code == EXDEV)
    {
        const auto part = to.string() + ".part";
        std::error_code ec;
        moved = base::os::copyFile(from.string(), part);
        if (moved)
            moved = base::os::syncFile(part);
        if (moved)
            moved = base::os::replaceFile(part, to.string());
        if (moved)
            moved = base::os::syncDirectory(to.parent_path().string());
        if (! moved)
            fs::remove(part, ec);
        else if (! fs::remove(from, ec) && ec)
            return ec.value();
    }
    if (! moved)
    {
        APP_LOG_WARN(kTag, "%s: not moved to %s (%s)", from.c_str(), to.c_str(), moved.error().detail.c_str());
        return moved.error().code != 0 ? moved.error().code : EIO;
    }
    (void) base::os::syncDirectory(from.parent_path().string());
    (void) base::os::syncDirectory(to.parent_path().string());
    return 0;
}

enum class Outcome { Installed, Updated, Current, Kept, Cut, Damaged, Waiting };

struct Folders
{
    fs::path waiting, plugins, replaced;
};

Outcome install(const Bundled& plugin, const Folders& at, const std::multimap<std::string, fs::path>& files, int& error)
{
    const auto source = at.waiting / plugin.file;
    std::error_code ec;
    const auto wait = [&](int code) {
        error = code;
        return Outcome::Waiting;
    };
    const bool present = fs::is_regular_file(source, ec);
    const auto arrived = present ? sha256(source) : std::nullopt;
    if (present && ! arrived)
        return wait(EIO);
    const bool complete = arrived == plugin.sha256;

    std::vector<fs::path> old, begun; // earlier versions, and copies of this one that were cut off
    bool current = false, cut = false;
    for (const auto& name : plugin.names)
        for (auto [it, end] = files.equal_range(name); it != end; ++it)
        {
            const auto& file = it->second;
            if (! fs::is_regular_file(file, ec))
                return Outcome::Kept; // a folder with a plug-in's name
            const auto hash = sha256(file);
            if (! hash)
                return present ? wait(EIO) : Outcome::Current; // whose it is cannot be told, so nothing happens to it
            if (*hash == plugin.sha256)
                current = true;
            else if (std::ranges::find(plugin.shipped, *hash) != plugin.shipped.end())
                old.push_back(file);
            else if (complete && beginningOf(file, source))
                begun.push_back(file);
            else if (cutOff(file) || fs::is_empty(file, ec))
                cut = true;
            else
                return Outcome::Kept;
        }

    if (! complete) // an earlier start moved it, else it did not reach the stick whole
        return current ? Outcome::Current : Outcome::Damaged;
    if (cut && ! current)
        return Outcome::Cut;

    std::ranges::sort(old); // the same one of several decides the folder each time
    std::ranges::sort(begun);
    // The earlier versions first: of two files with one plug-in the scan could choose the older.
    const auto folder = ! old.empty() ? old.front().parent_path() : ! begun.empty() ? begun.front().parent_path() : at.plugins;
    const auto target = folder / plugin.file;
    if (! old.empty() && ! fs::create_directories(at.replaced, ec) && ec)
        return wait(ec.value());
    std::map<std::string, std::pair<fs::path, fs::path>> kept; // where from and where to, by the new name in lower case
    const auto putBack = [&](int code) {
        for (const auto& [name, move] : kept)
            (void) moveFile(move.second, move.first);
        return wait(code);
    };
    for (const auto& file : old)
    {
        auto name = file.filename().string();
        for (int n = 2; kept.contains(lower(name)); ++n)
            name = file.stem().string() + " " + std::to_string(n) + file.extension().string();
        if (const int code = moveFile(file, at.replaced / name); code != 0)
            return putBack(code);
        kept.emplace(lower(name), std::pair(file, at.replaced / name));
    }
    if (! current)
    {
        const bool taken = fs::exists(target, ec) &&
                           std::ranges::none_of(begun, [&](const auto& file) { return fs::equivalent(file, target, ec); });
        if (const int code = taken ? EEXIST : moveFile(source, target); code != 0)
            return putBack(code);
    }
    for (const auto& file : begun)
        if (current || ! fs::equivalent(file, target, ec))
            fs::remove(file, ec);
    return current ? Outcome::Current : old.empty() && begun.empty() ? Outcome::Installed : Outcome::Updated;
}

// Leaves only the plug-ins that still wait on the list, so that a later start doesn't look for the others. When none
// does, the folder goes too, unless it holds something that DriftOS did not put there.
void shorten(const fs::path& folder, const std::string& lines)
{
    std::error_code ec;
    bool others = false;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        others = others || (name != kList && name != std::string("._") + kList && name != ".DS_Store" && name != "._.DS_Store");
    }
    const auto list = folder / kList;
    if (lines.empty() && ! others && ! ec)
    {
        for (const auto* name : {".DS_Store", "._.DS_Store", "._list.tsv", kList})
            fs::remove(folder / name, ec);
        fs::remove(folder, ec);
        return;
    }
    const auto text = lines + "end\n";
    const auto part = list.string() + ".part";
    if (! base::os::writeFileSynced(part, std::as_bytes(std::span(text))) || ! base::os::replaceFile(part, list.string()))
        fs::remove(part, ec);
    (void) base::os::syncDirectory(folder.string());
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
    std::string left;
    std::size_t done = 0;
    for (const auto& plugin : *list)
    {
        switch (install(plugin, at, files, result.error))
        {
            case Outcome::Installed: result.installed.push_back(plugin.file); break;
            case Outcome::Updated: result.updated.push_back(plugin.file); break;
            case Outcome::Current: break;
            case Outcome::Kept: result.kept.push_back(plugin.file); break;
            case Outcome::Damaged: result.damaged.push_back(plugin.file); break;
            case Outcome::Cut: result.cut.push_back(plugin.file); left += plugin.lines; continue;
            case Outcome::Waiting: result.waiting.push_back(plugin.file); left += plugin.lines; continue;
        }
        fs::remove(at.waiting / plugin.file, ec);
        fs::remove(at.waiting / ("._" + plugin.file), ec); // macOS writes one beside each file it copies
        ++done;
    }
    if (done != 0)
        shorten(at.waiting, left);
    const auto log = [](const char* what, const std::vector<std::string>& names) {
        for (const auto& name : names)
            APP_LOG_INFO(kTag, "%s: %s", name.c_str(), what);
    };
    log("installed in Plugins", result.installed);
    log("updated in Plugins", result.updated);
    log("not installed, Plugins has a copy that is not from a DriftOS ZIP", result.kept);
    log("not installed, the copy in Plugins is cut off", result.cut);
    log("not copied to the stick completely", result.damaged);
    log("waits for the next start", result.waiting);
    return result;
}

std::vector<std::string> pluginInstallNotice(const PluginInstall& result)
{
    if (result.incomplete || ! result.damaged.empty())
        return {"Some plug-ins were not copied to the stick completely.",
                "Drag everything in the DriftOS ZIP onto the stick again."};
    if (! result.cut.empty())
        return {result.cut.front() + (result.cut.size() > 1 ? " and others" : "") + " in Plugins: only a part was copied.",
                "Delete it from the stick. DriftOS then installs its own."};
    if (! result.waiting.empty())
        return {"The new plug-ins are not installed: " + base::os::systemReason(result.error, "the stick") + ".",
                "DriftOS tries again the next time it starts."};
    return {};
}
} // namespace app
