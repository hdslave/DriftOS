#include "plugin/scan/Scanner.h"
#include "plugin/scan/SearchFolder.h"

#include "plugin/lv2/Metadata.h"

#include "plugin/clap/StateFiles.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace plugin::scan
{
namespace
{
constexpr const char* kTag = "clap-scan";
constexpr const char* kCacheMagic = "sp16-clap-cache";
constexpr const char* kProbeMagic = "sp16-clap-probe";
namespace fs = std::filesystem;

std::string cacheHeader(const AbiPolicy& abi)
{
    // Version 3 classifies live-input instruments separately from effects.
    return std::string(kCacheMagic) + "\t3\t" + std::to_string(abi.unit) + "\t" +
           std::to_string(abi.maxGlibcMajor) + "." + std::to_string(abi.maxGlibcMinor);
}

// File names from before a plug-in's release was renamed, in lower case (tools/retired-plugins.tsv).
constexpr std::array<std::string_view, 4> kRetiredFiles {"minitonic.clap", "riptide.clap", "syllable.clap",
                                                         "tb-mpc-3-p-0.clap"};

// FAT32 file names, compared without ASCII case. `lower` is in lower case.
bool sameName(const std::string& name, std::string_view lower)
{
    return std::ranges::equal(name, lower, [](char a, char b) {
        return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
    });
}

bool clapExtension(const fs::path& path)
{
    return sameName(path.extension().string(), ".clap");
}

bool retiredFile(const fs::path& path)
{
    const auto name = path.filename().string();
    return std::ranges::any_of(kRetiredFiles, [&](std::string_view old) { return sameName(name, old); });
}

// Whether plug-in version `a` is newer than `b`: number by number ("0.10.0" after "0.9.31"), and a longer one is newer
// than its start ("0.4.4-sp16.29" after "0.4.4").
bool newerVersion(std::string_view a, std::string_view b)
{
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto number = [&](std::string_view& s) {
        const auto end = std::ranges::find_if_not(s, digit);
        auto run = s.substr(0, static_cast<std::size_t>(end - s.begin()));
        s.remove_prefix(run.size());
        run.remove_prefix(std::min(run.find_first_not_of('0'), run.size()));
        return run;
    };
    while (! a.empty() && ! b.empty())
    {
        if (digit(a.front()) && digit(b.front()))
        {
            const auto x = number(a), y = number(b);
            if (x != y)
                return x.size() != y.size() ? x.size() > y.size() : x > y;
        }
        else if (a.front() != b.front())
            return a.front() > b.front();
        else
        {
            a.remove_prefix(1);
            b.remove_prefix(1);
        }
    }
    return ! a.empty();
}

bool fileStamp(const std::string& path, std::uint64_t& size, std::int64_t& mtime)
{
    std::error_code ec;
    size = fs::file_size(path, ec);
    if (ec)
        return false;
    const auto t = fs::last_write_time(path, ec);
    if (ec)
        return false;
    mtime = static_cast<std::int64_t>(t.time_since_epoch().count());
    return true;
}

std::vector<std::string> lines(const std::vector<std::byte>& bytes)
{
    std::vector<std::string> out;
    std::string cur;
    for (std::byte b : bytes)
    {
        const char c = static_cast<char>(b);
        if (c == '\n')
        {
            out.push_back(cur);
            cur.clear();
        }
        else
            cur += c;
    }
    if (! cur.empty())
        out.push_back(cur);
    return out;
}

} // namespace

std::vector<std::string> sharedPluginFolders(const fs::path& shared)
{
    std::vector<fs::path> programs;
    std::error_code ec;
    constexpr std::string_view ending = "-system";
    for (fs::directory_iterator it(shared, ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        std::error_code status;
        if (name.size() > ending.size() && name.front() != '.' && sameName(name.substr(name.size() - ending.size()), ending) &&
            fs::is_directory(it->path() / "Plugins", status))
            programs.push_back(it->path() / "Plugins");
    }
    std::sort(programs.begin(), programs.end(), [](const fs::path& a, const fs::path& b) { return a.native() < b.native(); });
    std::vector<std::string> out {(shared / "Plugins").string()};
    for (const auto& folder : programs)
        out.push_back(folder.string());
    return out;
}

Scanner::Scanner(ScanOptions options) : opt_(std::move(options))
{
    // User-mode QEMU cannot exec another ARM program on a host without an ARM binfmt handler.
    const auto emulator = base::os::environment("FREESP16_QEMU");
    const auto sysroot = base::os::environment("FREESP16_QEMU_SYSROOT");
    if (emulator && ! emulator->empty() && sysroot && ! sysroot->empty() && ! opt_.probeExe.empty())
    {
        opt_.probeArgs.insert(opt_.probeArgs.begin(), {"-L", *sysroot, opt_.probeExe});
        opt_.probeExe = *emulator;
    }
    if (opt_.workDir.empty())
        opt_.workDir = base::os::tempDirectory();
    if (! opt_.documentationFolder.empty())
    {
        std::error_code ec;
        auto path = fs::weakly_canonical(opt_.documentationFolder, ec);
        if (! ec)
            opt_.documentationFolder = std::move(path);
    }
}

std::vector<std::string> Scanner::defaultSearchPaths()
{
    std::vector<std::string> dirs;
    if (auto env = base::os::environment("CLAP_PATH"))
    {
        std::string cur;
        for (char c : *env + ":")
            if (c == ':')
            {
                if (! cur.empty())
                    dirs.push_back(cur);
                cur.clear();
            }
            else
                cur += c;
    }
    dirs.push_back(base::os::homeDirectory() + "/.clap");
    dirs.emplace_back("/usr/lib/clap");
    dirs.emplace_back("/usr/local/lib/clap");
    return dirs;
}

std::vector<std::string> Scanner::findBinaries(const std::vector<std::string>& dirs,
                                               const fs::path& excludedFolder)
{
    std::vector<std::string> out;
    std::unordered_set<std::string> visited;
    for (const auto& d : dirs)
    {
        std::error_code ec;
        const auto root = fs::canonical(d, ec);
        if (ec || containsPath(excludedFolder, root) || ! fs::is_directory(root, ec))
            continue;
        std::vector<fs::path> binaries;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             ! ec && it != end; it.increment(ec))
        {
            if (it->path() == excludedFolder || it->path().filename().native().starts_with('.'))
            {
                it.disable_recursion_pending();
                continue;
            }
            const bool clap = clapExtension(it->path());
            if (it.depth() >= 4 || clap)
                it.disable_recursion_pending();
            std::error_code status;
            if (clap && it->is_regular_file(status))
                binaries.push_back(it->path());
        }
        // An old copy left beside its renamed release comes last, so the release wins.
        std::sort(binaries.begin(), binaries.end(), [](const fs::path& a, const fs::path& b) {
            const bool oldA = retiredFile(a), oldB = retiredFile(b);
            return oldA != oldB ? oldB : a.native() < b.native();
        });
        for (const auto& binary : binaries)
        {
            const auto path = fs::weakly_canonical(binary, ec);
            if (ec || containsPath(excludedFolder, path))
                continue;
            auto name = path.string();
            if (visited.insert(name).second)
                out.push_back(std::move(name));
        }
    }
    return out;
}

ScannedFile& Scanner::slot(const std::string& path)
{
    for (auto& f : files_)
        if (f.path == path)
            return f;
    files_.emplace_back();
    files_.back().path = path;
    return files_.back();
}

const ScannedFile* Scanner::find(const std::string& path) const
{
    for (const auto& f : files_)
        if (f.path == path)
            return &f;
    return nullptr;
}

const ScannedPlugin* Scanner::plugin(const std::string& pluginId, std::string* binary) const
{
    for (const auto& f : files_)
        if (f.blocked.empty())
            for (const auto& p : f.plugins)
                if (p.info.id == pluginId && p.usable())
                {
                    if (binary != nullptr)
                        *binary = f.path;
                    return &p;
                }
    return nullptr;
}

const ScannedFile& Scanner::scan(const std::string& path)
{
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    ScannedFile& s = slot(path);
    if (! fileStamp(path, size, mtime))
    {
        s = {};
        s.path = path;
        s.blocked = "The plug-in file cannot be read";
        return s;
    }
    if (s.fromCache && s.size == size && s.mtime == mtime)
        return s;
    if (! s.fromCache && s.size == size && s.mtime == mtime && (! s.plugins.empty() || ! s.blocked.empty()))
        return s; // scanned in this session
    s = probe(path, size, mtime);
    return s;
}

void Scanner::scanAll(const std::vector<std::string>& dirs)
{
    // The cache supplies probe results, not a search order or a list of installed binaries.
    std::unordered_map<std::string, ScannedFile> cached;
    for (auto& f : files_)
        cached.emplace(f.path, std::move(f));
    files_.clear();
    const auto paths = findBinaries(dirs, opt_.documentationFolder);
    files_.reserve(paths.size());
    struct Winner
    {
        std::size_t file, plugin;
    };
    std::unordered_map<std::string, Winner> winners;
    for (const auto& path : paths)
    {
        if (auto found = cached.find(path); found != cached.end())
            files_.push_back(std::move(found->second));
        scan(path);
        auto& file = files_.back();
        if (! file.blocked.empty())
            continue;
        const auto here = files_.size() - 1;
        for (std::size_t i = 0; i < file.plugins.size(); ++i)
        {
            auto& p = file.plugins[i];
            p.shadowedBy.clear();
            if (! p.usable())
                continue;
            const auto [winner, first] = winners.try_emplace(p.info.id, Winner {here, i});
            const auto& used = files_[winner->second.file].plugins[winner->second.plugin];
            // An old copy must not hide an update, whether the user added it or a program brought it.
            if (! first && newerVersion(p.info.version, used.info.version))
                winner->second = {here, i};
        }
    }
    for (std::size_t f = 0; f < files_.size(); ++f)
        for (std::size_t i = 0; i < files_[f].plugins.size(); ++i)
        {
            auto& p = files_[f].plugins[i];
            const auto winner = files_[f].blocked.empty() && p.usable() ? winners.find(p.info.id) : winners.end();
            if (winner == winners.end() || (winner->second.file == f && winner->second.plugin == i))
                continue;
            p.shadowedBy = files_[winner->second.file].path;
            APP_LOG_WARN(kTag, "%s: ignoring duplicate plug-in %s %s (using %s)", files_[f].path.c_str(), p.info.id.c_str(),
                         p.info.version.c_str(), p.shadowedBy.c_str());
        }
}

void Scanner::scanLv2(const std::vector<std::string>& dirs)
{
    for (const auto& path : lv2::findBundles(dirs, opt_.documentationFolder))
    {
        ScannedFile file;
        file.path = path;
        auto parsed = lv2::readBundle(path);
        if (! parsed)
        {
            file.blocked = parsed.error().message;
            file.detail = parsed.error().detail;
            APP_LOG_WARN(kTag, "%s: %s (%s)", path.c_str(), file.blocked.c_str(), file.detail.c_str());
        }
        else
            for (const auto& desc : parsed.value())
            {
                ScannedPlugin p;
                p.info.id = desc.id();
                p.info.name = desc.name;
                p.info.vendor = "LV2";
                p.info.path = path;
                p.info.instrument = desc.instrument;
                p.info.effect = desc.effect;
                if (desc.effect)
                    p.info.features.emplace_back("audio-effect"); // the existing effect selector's capability
                p.inChannels = static_cast<std::uint32_t>(desc.inputs);
                p.outChannels = static_cast<std::uint32_t>(desc.outputs);
                p.notes = desc.notes;
                if (auto accepted = lv2::check(desc, opt_.abi); ! accepted)
                {
                    p.problem = accepted.error().message;
                    APP_LOG_WARN(kTag, "%s: %s (%s)", desc.uri.c_str(), p.problem.c_str(),
                                 accepted.error().detail.c_str());
                }
                file.plugins.push_back(std::move(p));
            }
        slot(path) = std::move(file);
    }
}

void Scanner::unblock(const std::string& path)
{
    files_.erase(std::remove_if(files_.begin(), files_.end(), [&](const ScannedFile& f) { return f.path == path; }),
                 files_.end());
}

ScannedFile Scanner::probe(const std::string& path, std::uint64_t size, std::int64_t mtime)
{
    ScannedFile out;
    out.path = path;
    out.size = size;
    out.mtime = mtime;
    const auto block = [&](std::string why, std::string detail, bool crashed) {
        out.blocked = std::move(why);
        out.detail = std::move(detail);
        out.crashed = crashed;
        APP_LOG_WARN(kTag, "%s: %s (%s)", path.c_str(), out.blocked.c_str(), out.detail.c_str());
        return out;
    };

    auto elf = readElf(path);
    if (! elf)
        return block(elf.error().message, elf.error().detail, false);
    if (const ElfInfo* host = hostElf(); host != nullptr)
    {
        if (auto ok = checkCompatible(elf.value(), *host, opt_.abi); ! ok)
            return block(ok.error().message, ok.error().detail, false);
    }
    else if (opt_.abi.unit)
        return block("The host's ARM ABI could not be checked", base::os::executablePath(), false);

    const std::string stem = opt_.workDir + "/clap-probe-" + std::to_string(base::os::processId()) + "-" +
                             std::to_string(++serial_);
    const std::string result = stem + ".txt", log = stem + ".log";
    std::vector<std::string> args = opt_.probeArgs;
    args.push_back(path);
    args.push_back(result);
    ++probes_;
    auto child = base::os::Child::spawn(opt_.probeExe, args, log);
    if (! child)
        return block("The plug-in could not be checked", child.error().message + " " + child.error().detail, false);
    const auto status = child.value().wait(opt_.timeoutNs);
    std::error_code ec;
    if (! status)
    {
        child.value().kill();
        fs::remove(result, ec);
        return block("The plug-in hangs while loading",
                     "no answer in " + std::to_string(opt_.timeoutNs / 1'000'000) + " ms (log: " + log + ")", true);
    }
    constexpr int kSignalBase = 128;
    if (*status > kSignalBase)
    {
        fs::remove(result, ec);
        return block("The plug-in crashes while loading",
                     "probe killed by signal " + std::to_string(*status - kSignalBase) + " (log: " + log + ")", true);
    }
    auto bytes = base::os::readFile(result);
    fs::remove(result, ec);
    if (*status != 0 || ! bytes)
        return block("The plug-in could not be checked", "probe exit status " + std::to_string(*status), true);
    fs::remove(log, ec);
    const auto ls = lines(bytes.value());
    if (ls.empty() || splitFields(ls.front()).front() != kProbeMagic || ls.back() != "end")
        return block("The plug-in could not be checked", "incomplete probe result", true);
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f.front() == "error")
            return block(f.size() > 1 ? f[1] : "error", f.size() > 2 ? f[2] : "", false);
        ScannedPlugin p;
        if (parsePluginLine(f, p))
        {
            p.info.path = path;
            out.plugins.push_back(std::move(p));
        }
    }
    if (out.plugins.empty())
        return block("The file holds no plug-ins", "", false);
    APP_LOG_INFO(kTag, "%s: %zu plug-in(s)", path.c_str(), out.plugins.size());
    return out;
}

// file <path> <size> <mtime> <crashed> <blocked> <detail>, followed by its plugin lines.
base::Result<void> Scanner::saveCache() const
{
    if (opt_.cacheFile.empty())
        return {};
    std::string text = cacheHeader(opt_.abi) + "\n";
    for (const auto& f : files_)
    {
        text += "file\t" + escapeField(f.path) + "\t" + std::to_string(f.size) + "\t" + std::to_string(f.mtime) + "\t" +
                (f.crashed ? "1" : "0") + "\t" + escapeField(f.blocked) + "\t" + escapeField(f.detail) + "\n";
        for (const auto& p : f.plugins)
            text += pluginLine(p) + "\n";
    }
    text += "end\n";
    return clap::writeFileAtomically(opt_.cacheFile, {reinterpret_cast<const std::byte*>(text.data()), text.size()});
}

base::Result<void> Scanner::loadCache()
{
    if (opt_.cacheFile.empty())
        return {};
    auto bytes = base::os::readFile(opt_.cacheFile);
    if (! bytes)
        return base::Result<void>::failure("No plug-in cache", bytes.error().detail);
    const auto ls = lines(bytes.value());
    if (ls.empty() || ls.front() != cacheHeader(opt_.abi) || ls.back() != "end")
        return base::Result<void>::failure("The plug-in cache needs a new scan", opt_.cacheFile);
    std::vector<ScannedFile> loaded;
    enum Field : std::size_t { Kind, Path, Size, Mtime, Crashed, Blocked, Detail, kFileFields };
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f[Kind] == "file" && f.size() == kFileFields)
        {
            ScannedFile s;
            s.path = f[Path];
            s.size = std::strtoull(f[Size].c_str(), nullptr, 10);
            s.mtime = std::strtoll(f[Mtime].c_str(), nullptr, 10);
            s.crashed = f[Crashed] == "1";
            s.blocked = f[Blocked];
            s.detail = f[Detail];
            s.fromCache = true;
            loaded.push_back(std::move(s));
        }
        else if (ScannedPlugin p; ! loaded.empty() && parsePluginLine(f, p))
        {
            p.info.path = loaded.back().path;
            loaded.back().plugins.push_back(std::move(p));
        }
        else
            return base::Result<void>::failure("The plug-in cache is damaged", "line " + std::to_string(i + 1));
    }
    files_ = std::move(loaded);
    return {};
}
} // namespace plugin::scan
