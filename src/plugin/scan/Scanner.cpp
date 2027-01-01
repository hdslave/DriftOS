#include "plugin/scan/Scanner.h"
#include "plugin/scan/SearchFolder.h"

#include "plugin/lv2/Metadata.h"

#include "plugin/clap/StateFiles.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/os/Time.h"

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

struct Scanner::Check
{
    std::size_t file = 0; // in the files of check()
    std::string result, log;
    std::int64_t deadline = 0;
    base::os::Child child;
};

const ScannedFile& Scanner::scan(const std::string& path)
{
    ScannedFile& s = slot(path);
    check({&s, 1});
    return s;
}

void Scanner::scanAll(const std::vector<std::string>& dirs)
{
    // The cache supplies probe results, not a search order or a list of installed binaries.
    std::unordered_map<std::string, ScannedFile> cached;
    for (auto& f : files_)
        cached.emplace(f.path, std::move(f));
    files_.clear();
    for (const auto& path : findBinaries(dirs, opt_.documentationFolder))
    {
        if (auto found = cached.find(path); found != cached.end())
            files_.push_back(std::move(found->second));
        else
            files_.emplace_back().path = path;
    }
    check(files_);
    std::unordered_map<std::string, std::string> winners;
    for (auto& file : files_)
    {
        if (! file.blocked.empty())
            continue;
        for (auto& p : file.plugins)
        {
            p.shadowedBy.clear();
            if (! p.usable())
                continue;
            const auto [winner, first] = winners.emplace(p.info.id, file.path);
            if (! first)
            {
                p.shadowedBy = winner->second;
                APP_LOG_WARN(kTag, "%s: ignoring duplicate plug-in %s (using %s)", file.path.c_str(),
                             p.info.id.c_str(), p.shadowedBy.c_str());
            }
        }
    }
}

void Scanner::check(std::span<ScannedFile> files)
{
    const auto most = static_cast<std::size_t>(std::max(1, opt_.atOnce));
    std::vector<Check> running;
    for (std::size_t next = 0; next < files.size() || ! running.empty();)
    {
        while (next < files.size() && running.size() < most)
        {
            if (auto started = begin(files[next]))
            {
                started->file = next;
                running.push_back(std::move(*started));
            }
            ++next;
        }
        bool ended = false;
        for (auto c = running.begin(); c != running.end();)
        {
            const bool late = base::os::monotonicNs() >= c->deadline;
            const auto status = c->child.wait(0);
            if (! status && ! late)
            {
                ++c;
                continue;
            }
            finish(files[c->file], *c, status);
            c = running.erase(c);
            ended = true;
        }
        if (! ended && ! running.empty())
            base::os::sleepForNs(2'000'000);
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
                p.info.version = desc.version;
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

namespace
{
void block(ScannedFile& file, std::string why, std::string detail, bool unfinished)
{
    file.blocked = std::move(why);
    file.detail = std::move(detail);
    file.failures = unfinished ? file.failures + 1 : 0;
    APP_LOG_WARN(kTag, "%s: %s (%s)", file.path.c_str(), file.blocked.c_str(), file.detail.c_str());
}
} // namespace

// Starts a binary's check in a child process. Nothing when the answer is there already.
std::optional<Scanner::Check> Scanner::begin(ScannedFile& file)
{
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    const std::string path = file.path;
    if (! fileStamp(path, size, mtime))
    {
        file = {};
        file.path = path;
        file.blocked = "The plug-in file cannot be read";
        return {};
    }
    const bool same = file.size == size && file.mtime == mtime;
    if (file.fromCache && same && (file.failures == 0 || file.failures >= kFailures))
        return {};
    if (! file.fromCache && same && (! file.plugins.empty() || ! file.blocked.empty()))
        return {}; // scanned in this session
    const int failures = same ? file.failures : 0;
    file = {};
    file.path = path;
    file.size = size;
    file.mtime = mtime;
    file.failures = failures;

    auto elf = readElf(path);
    if (! elf)
        return block(file, elf.error().message, elf.error().detail, true), std::nullopt;
    if (const ElfInfo* host = hostElf(); host != nullptr)
    {
        if (auto ok = checkCompatible(elf.value(), *host, opt_.abi); ! ok)
            return block(file, ok.error().message, ok.error().detail, false), std::nullopt;
    }
    else if (opt_.abi.unit)
        return block(file, "The host's ARM ABI could not be checked", base::os::executablePath(), false), std::nullopt;

    Check c;
    const std::string stem = opt_.workDir + "/clap-probe-" + std::to_string(base::os::processId()) + "-" +
                             std::to_string(++serial_);
    c.result = stem + ".txt";
    c.log = stem + ".log";
    std::vector<std::string> args = opt_.probeArgs;
    args.push_back(path);
    args.push_back(c.result);
    ++probes_;
    auto child = base::os::Child::spawn(opt_.probeExe, args, c.log);
    if (! child)
        return block(file, "The plug-in could not be checked", child.error().message + " " + child.error().detail, true),
               std::nullopt;
    c.child = std::move(child.value());
    c.deadline = base::os::monotonicNs() + opt_.timeoutNs;
    return c;
}

// What the child answered. No `status`: it was still running at its deadline.
void Scanner::finish(ScannedFile& file, Check& check, std::optional<int> status)
{
    std::error_code ec;
    if (! status)
    {
        check.child.kill();
        fs::remove(check.result, ec);
        return block(file, "The plug-in hangs while loading",
                     "no answer in " + std::to_string(opt_.timeoutNs / 1'000'000) + " ms (log: " + check.log + ")", true);
    }
    constexpr int kSignalBase = 128;
    if (*status > kSignalBase)
    {
        fs::remove(check.result, ec);
        return block(file, "The plug-in crashes while loading",
                     "probe killed by signal " + std::to_string(*status - kSignalBase) + " (log: " + check.log + ")",
                     true);
    }
    auto bytes = base::os::readFile(check.result);
    fs::remove(check.result, ec);
    if (*status != 0 || ! bytes)
        return block(file, "The plug-in could not be checked", "probe exit status " + std::to_string(*status), true);
    fs::remove(check.log, ec);
    const auto ls = lines(bytes.value());
    if (ls.empty() || splitFields(ls.front()).front() != kProbeMagic || ls.back() != "end")
        return block(file, "The plug-in could not be checked", "incomplete probe result", true);
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f.front() == "error")
            return block(file, f.size() > 1 ? f[1] : "error", f.size() > 2 ? f[2] : "", false);
        ScannedPlugin p;
        if (parsePluginLine(f, p))
        {
            p.info.path = file.path;
            file.plugins.push_back(std::move(p));
        }
    }
    if (file.plugins.empty())
        return block(file, "The file holds no plug-ins", "", false);
    file.failures = 0;
    APP_LOG_INFO(kTag, "%s: %zu plug-in(s)", file.path.c_str(), file.plugins.size());
}

// file <path> <size> <mtime> <failures> <blocked> <detail>, followed by its plugin lines.
base::Result<void> Scanner::saveCache() const
{
    if (opt_.cacheFile.empty())
        return {};
    std::string text = cacheHeader(opt_.abi) + "\n";
    for (const auto& f : files_)
    {
        text += "file\t" + escapeField(f.path) + "\t" + std::to_string(f.size) + "\t" + std::to_string(f.mtime) + "\t" +
                std::to_string(f.failures) + "\t" + escapeField(f.blocked) + "\t" + escapeField(f.detail) + "\n";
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
    enum Field : std::size_t { Kind, Path, Size, Mtime, Failures, Blocked, Detail, kFileFields };
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f[Kind] == "file" && f.size() == kFileFields)
        {
            ScannedFile s;
            s.path = f[Path];
            s.size = std::strtoull(f[Size].c_str(), nullptr, 10);
            s.mtime = std::strtoll(f[Mtime].c_str(), nullptr, 10);
            s.failures = static_cast<int>(std::strtol(f[Failures].c_str(), nullptr, 10));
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
