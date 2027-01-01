#include "services/interop/sp16/StockDisk.h"

#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <system_error>
#include <utility>

namespace services::interop::sp16
{
namespace
{
constexpr std::array<std::string_view, 2> kDiskRootNames {"PIONEER DJ SAMPLER", "TORAIZ"}; // manual p.41

// The folders a path alias stands for, tried in order. %Smp: observed (every sample of a real project). %Tmp: not
// documented; where the unit keeps unsaved recordings is a guess (plan §17). EMBER16 unpacks a package's samples to
// System/.tmp and names them by it.
struct Alias
{
    std::string_view alias;
    std::array<std::string_view, 5> dirs;
    int count;
    Evidence evidence;
};
constexpr Alias kAliases[] = {
    {"%Smp", {"Samples", "", "", "", ""}, 1, Evidence::Observed},
    {"%Tmp", {"System/.tmp", "Samples", "Samples/Tmp", "Tmp", ""}, 5, Evidence::Assumed},
};

std::string lower(std::string_view s)
{
    std::string out(s);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool iequals(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

// One path component the disk may hold: not empty, not "." or "..", no separator or NUL.
bool safeComponent(std::string_view c)
{
    return ! c.empty() && c != "." && c != ".." && c.find('\\') == std::string_view::npos &&
           c.find('\0') == std::string_view::npos;
}

std::vector<std::string> split(std::string_view s)
{
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i <= s.size())
    {
        const auto j = std::min(s.find('/', i), s.size());
        if (j > i)
            out.emplace_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

// `file` (canonical) lies inside `root` (canonical): a symbolic link on the disk does not lead off it.
bool within(const fs::path& file, const fs::path& root)
{
    auto f = file.begin();
    for (auto r = root.begin(); r != root.end(); ++r, ++f)
    {
        if (r->empty() && std::next(r) == root.end())
            break; // a trailing separator
        if (f == file.end() || *f != *r)
            return false;
    }
    return true;
}

fs::path canonicalOr(const fs::path& p)
{
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

bool isFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool isAudio(const fs::path& p)
{
    const auto e = lower(p.extension().string());
    return e == ".wav" || e == ".aif" || e == ".aiff";
}

// A stock project file: *.prj whatever its case (FAT sticks: BASIC.PRJ), but not macOS "._" metadata.
bool isProjectFile(const std::string& name)
{
    return name.size() > 4 && iequals(std::string_view(name).substr(name.size() - 4), ".prj") && ! name.starts_with("._");
}
} // namespace

fs::path stockChild(const fs::path& path)
{
    std::error_code ec;
    if (fs::exists(path, ec))
        return path;
    const auto wanted = path.filename().string();
    if (! safeComponent(wanted))
        return {};
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    fs::path found;
    for (fs::directory_iterator it(parent, ec), end; ! ec && it != end; it.increment(ec))
        if (iequals(it->path().filename().string(), wanted))
        {
            if (! found.empty())
                return {};
            found = it->path();
        }
    return ec ? fs::path {} : found;
}

fs::path sampleSidecar(const fs::path& audio)
{
    const fs::path exact = audio.string() + ".dat";
    std::error_code ec;
    auto regular = [&](const fs::path& file) { return fs::is_regular_file(fs::symlink_status(file, ec)); };
    if (regular(exact))
        return exact;

    // A folder of untagged samples should cost one directory walk, not one per pad.
    // Only cache alternate spellings, for the current folder on this worker.
    struct Adjuncts
    {
        fs::path folder;
        fs::file_time_type modified {};
        std::map<std::string, fs::path> names;
    };
    thread_local Adjuncts cache;
    const auto folder = audio.has_parent_path() ? audio.parent_path() : fs::path(".");
    const auto modified = fs::last_write_time(folder, ec);
    if (ec)
        return {};
    if (folder != cache.folder || modified != cache.modified)
    {
        cache = {};
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            if (! iequals(p.extension().string(), ".dat"))
                continue;
            const auto name = lower(p.filename().string());
            if (cache.names.size() >= 4096)
            {
                cache = {};
                const auto match = stockChild(exact);
                return regular(match) ? match : fs::path {};
            }
            if (auto [pos, added] = cache.names.emplace(name, p); ! added)
                pos->second.clear();
        }
        if (ec)
            return {};
        cache.folder = folder;
        cache.modified = modified;
    }
    const auto hit = cache.names.find(lower(exact.filename().string()));
    return hit != cache.names.end() && regular(hit->second) ? hit->second : fs::path {};
}

Result<WavDat> parseWavDat(std::span<const std::byte> bytes)
{
    if (bytes.size() > kMaxWavDatBytes)
        return Result<WavDat>::failure("sample sidecar larger than 64 KB");
    Limits limits;
    limits.maxDepth = 4;
    limits.maxChildren = 256;
    limits.maxString = 4096;
    limits.maxInflated = kMaxWavDatBytes;
    auto tree = decodeTree(bytes, limits);
    if (! tree)
        return tree.error();
    const auto& n = tree.value();
    if (splitSuffix(n.type).first != "SampleAdjunctData")
        return Result<WavDat>::failure("not a sample sidecar (root " + n.type + ")");
    WavDat w;
    if (const auto* v = n.prop("bar"); v != nullptr && v->isNumber())
        w.bar = v->number();
    if (const auto* v = n.prop("bpm"); v != nullptr && v->isNumber())
        w.bpm = v->number();
    if (const auto* v = n.prop("sampleNum"); v != nullptr && (v->t == Var::T::Int || v->t == Var::T::Int64))
        w.sampleNum = v->i;
    return w;
}

std::vector<std::byte> encodeWavDat(const WavDat& w)
{
    Node n;
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofDouble(w.bar)}, {"bpm", Var::ofDouble(w.bpm)}, {"sampleNum", Var::ofInt64(w.sampleNum)}};
    return encodeTree(n);
}

fs::path inferDiskRoot(const fs::path& file)
{
    fs::path backup;
    for (auto d = file.parent_path(); ! d.empty() && d != d.parent_path(); d = d.parent_path())
    {
        for (const auto name : kDiskRootNames)
            if (iequals(d.filename().string(), name))
                return d;
        const auto folder = d.filename().string();
        if (backup.empty() && (iequals(folder, "Projects") || iequals(folder, kEarlyProjects) ||
                               iequals(folder, "System")))
            backup = d.parent_path();
    }
    return backup.empty() ? file.parent_path() : backup;
}

namespace
{
// StockScan::References: every *.prj (and System/data.rsm) below root, as the scan was before the project list was
// bounded to Projects/ and System/. Hidden folders and links are not entered.
StockProjects findAllStockProjects(const fs::path& root)
{
    StockProjects out;
    std::size_t listed = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        std::error_code e2;
        if (it->is_symlink(e2))
        {
            it.disable_recursion_pending(); // a link: not followed, not listed
            continue;
        }
        if (it->is_directory(e2))
        {
            if (name.starts_with('.') || it.depth() + 1 > kMaxProjectDepth || // its files would be deeper
                iequals(it->path().extension().string(), ".sixteen")) // a bundle, with its source's copy
                it.disable_recursion_pending();
            continue;
        }
        const bool rsm = iequals(name, "data.rsm") && iequals(it->path().parent_path().filename().string(), "System");
        if (! (isProjectFile(name) || rsm) || ! it->is_regular_file(e2))
            continue;
        if (listed++ >= kMaxListedProjects)
        {
            out.truncated = true;
            break;
        }
        (name.starts_with('.') ? out.hidden : out.projects).push_back(it->path());
    }
    std::sort(out.projects.begin(), out.projects.end());
    std::sort(out.hidden.begin(), out.hidden.end());
    return out;
}
} // namespace

std::vector<fs::path> stockDiskRoots(const fs::path& root)
{
    std::error_code ec;
    std::vector<fs::path> disks {root};
    for (fs::directory_iterator it(root, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (it->is_symlink(e2) || ! it->is_directory(e2))
            continue;
        const auto name = it->path().filename().string();
        if (std::any_of(kDiskRootNames.begin(), kDiskRootNames.end(),
                         [&](std::string_view disk) { return iequals(name, disk); }))
            disks.push_back(it->path());
    }
    return disks;
}

Result<StockProjects> findStockProjects(const fs::path& root, StockScan scan)
{
    std::error_code ec;
    if (! fs::is_directory(root, ec))
        return Result<StockProjects>::failure("No folder at " + root.string());
    if (scan == StockScan::References)
        return findAllStockProjects(root);
    // The disk roots: `root` itself (a volume, a backup folder, or the disk's PIONEER DJ SAMPLER folder) and a
    // PIONEER DJ SAMPLER / TORAIZ folder directly below it. Both project folder names and System/ are read:
    // the firmware saves its projects there, and walking a whole volume (its samples included) stalls the project
    // list on the unit. A .prj nested anywhere else is not listed.
    const auto listedFile = [scan](const fs::path& path) {
        const auto name = path.filename().string();
        return isProjectFile(name) || (scan == StockScan::ProjectBrowser && ! name.starts_with('.') &&
                                       iequals(path.extension().string(), ".tpkg"));
    };
    const auto disks = stockDiskRoots(root);
    StockProjects out;
    std::size_t listed = 0;
    const auto add = [&](const fs::path& p) {
        if (listed++ >= kMaxListedProjects)
        {
            out.truncated = true;
            return false;
        }
        (p.filename().string().starts_with('.') ? out.hidden : out.projects).push_back(p);
        return true;
    };
    for (const auto& disk : disks)
    {
        if (out.truncated)
            break;
        std::vector<fs::path> projectDirs, systemDirs; // vectors: a case-sensitive disk can hold both cases
        for (fs::directory_iterator it(disk, ec), end; ! ec && it != end && ! out.truncated; it.increment(ec))
        {
            std::error_code e2;
            if (it->is_symlink(e2))
                continue; // a link: not followed, not listed
            if (it->is_directory(e2))
            {
                const auto name = it->path().filename().string();
                if (iequals(name, "Projects") || iequals(name, kEarlyProjects))
                    projectDirs.push_back(it->path());
                else if (iequals(name, "System"))
                    systemDirs.push_back(it->path());
                continue;
            }
            if (listedFile(it->path()) && it->is_regular_file(e2) && ! add(it->path()))
                break;
        }
        for (const auto& folder : projectDirs)
        {
            if (out.truncated)
                break;
            for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
                 ! ec && it != end && ! out.truncated; it.increment(ec))
            {
                const auto name = it->path().filename().string();
                if (it->is_symlink(ec))
                {
                    it.disable_recursion_pending(); // a link: not followed, not listed
                    continue;
                }
                if (it->is_directory(ec))
                {
                    if (name.starts_with('.') || it.depth() + 1 > kMaxProjectDepth || // its files would be deeper
                        iequals(it->path().extension().string(), ".sixteen")) // a bundle, with its source's copy
                        it.disable_recursion_pending();
                    continue;
                }
                if (listedFile(it->path()) && it->is_regular_file(ec))
                    add(it->path());
            }
        }
        for (const auto& folder : systemDirs) // the resume file: only the disk's own System/data.rsm
        {
            if (out.truncated)
                break;
            for (fs::directory_iterator it(folder, ec), end; ! ec && it != end && ! out.truncated; it.increment(ec))
            {
                std::error_code e2;
                if (! it->is_symlink(e2) && it->is_regular_file(e2) &&
                    iequals(it->path().filename().string(), "data.rsm"))
                    add(it->path());
            }
        }
    }
    std::sort(out.projects.begin(), out.projects.end());
    std::sort(out.hidden.begin(), out.hidden.end());
    return out;
}

StockDisk::StockDisk(StockDiskOptions options) : options_(std::move(options)) {}

std::optional<StockSample> StockDisk::locate(const std::string& url, MigrationReport& report)
{
    const std::string where = "Samples › " + url;
    const auto parts = split(url);
    if (parts.empty())
        return std::nullopt;
    std::size_t k = 0;

    // When volumes are mounted, do not replace missing audio with a same-named file from another disk.
    // Standalone backups have no mapping and retain the existing disk and filename fallback.
    std::vector<fs::path> bases;
    if (parts[0].starts_with('$'))
    {
        for (const auto& v : options_.volumes)
            if (v.name == parts[0] && ! v.root.empty())
                bases.push_back(v.root);
        // A disconnected or ambiguous USB stick must not silently turn into internal storage.
        if (bases.empty() && parts[0] == "$Ext0" && ! options_.volumes.empty())
            return std::nullopt;
        if (bases.empty() && parts[0] != "$Int0" && parts[0] != "$Ext0")
            report.add(Severity::Info, where, "volume " + parts[0], "", "read as the project's disk", Evidence::Assumed);
        ++k;
    }
    else
        report.add(Severity::Info, where, "no volume", "", "read as the project's disk", Evidence::Assumed);
    const bool mappedVolume = ! bases.empty();
    if (! mappedVolume && ! options_.diskRoot.empty())
        bases.push_back(options_.diskRoot);

    // The path alias.
    std::vector<std::string_view> dirs {""};
    if (k < parts.size() && parts[k].starts_with('%'))
    {
        const auto* a = std::find_if(std::begin(kAliases), std::end(kAliases),
                                     [&](const Alias& x) { return x.alias == parts[k]; });
        if (a != std::end(kAliases))
            dirs.assign(a->dirs.begin(), a->dirs.begin() + a->count);
        else
        {
            dirs = {"Samples", ""};
            report.add(Severity::Info, where, "path alias " + parts[k], "", "unknown: looked in Samples/ and the disk root",
                       Evidence::Assumed);
        }
        ++k;
    }

    fs::path rest;
    for (std::size_t j = k; j < parts.size(); ++j)
    {
        if (! safeComponent(parts[j]))
        {
            report.add(Severity::Lost, where, "string \"" + url + "\"", "", "sample path leaves the disk (refused)",
                       Evidence::Documented);
            return std::nullopt;
        }
        rest /= parts[j];
    }
    if (rest.empty() || bases.empty())
        return std::nullopt;

    std::optional<StockSample> hit;
    for (const auto& root : bases)
    {
        for (const auto d : dirs)
        {
            const auto relative = fs::path(d) / rest;
            fs::path f = root / relative;
            if (! isFile(f))
            {
                f = root;
                for (const auto& component : relative)
                {
                    f = stockChild(f / component);
                    if (f.empty() || ! within(canonicalOr(f), canonicalOr(root)))
                    {
                        f.clear();
                        break;
                    }
                }
                if (f.empty() || ! isFile(f))
                    continue;
            }
            if (! within(canonicalOr(f), canonicalOr(root)))
            {
                report.add(Severity::Lost, where, f.generic_string(), "", "a link that leaves the disk (refused)",
                           Evidence::Documented);
                return std::nullopt;
            }
            hit = StockSample {f, false, std::nullopt};
            break;
        }
        if (hit)
            break;
    }
    if (! hit && ! mappedVolume && options_.searchByName)
    {
        buildIndex();
        if (const auto it = index_.find(lower(rest.filename().string())); it != index_.end())
        {
            if (it->second.empty())
            {
                report.add(Severity::Lost, where, url, "", "ambiguous file name, left missing", Evidence::Assumed);
                return std::nullopt;
            }
            hit = StockSample {it->second, true, std::nullopt};
            report.add(Severity::Approx, where, "string \"" + url + "\"", it->second.generic_string(),
                       "found by file name only", Evidence::Assumed);
        }
    }
    if (! hit)
        return std::nullopt;

    if (const auto dat = sampleSidecar(hit->file); ! dat.empty())
    {
        auto bytes = base::os::readFile(dat.string(), kMaxWavDatBytes + 1);
        auto parsed = bytes ? parseWavDat(bytes.value()) : Result<WavDat>(bytes.error());
        if (parsed)
            hit->sidecar = parsed.value();
        else
            report.add(Severity::Info, where + ".dat", parsed.error().message, "", "unreadable sidecar (ignored)",
                       Evidence::Documented);
    }
    return hit;
}

SampleResolver StockDisk::resolver()
{
    return [this](const std::string& url, MigrationReport& report) -> std::optional<model::SampleRef>
    {
        auto s = locate(url, report);
        if (! s)
            return std::nullopt;
        const auto file = canonicalOr(s->file);
        const auto key = file.generic_string();
        if (const auto it = idOfFile_.find(key); it != idOfFile_.end())
        {
            const auto& prev = found_.at(it->second);
            return model::SampleRef {it->second, canonicalOr(prev.file).generic_string(),
                                     prev.file.filename().string(), {}};
        }
        const std::string id = "sp16:" + url;
        idOfFile_.emplace(key, id);
        found_.emplace(id, *s);
        return model::SampleRef {id, key, s->file.filename().string(), {}};
    };
}

void StockDisk::buildIndex()
{
    if (indexed_)
        return;
    indexed_ = true;
    std::vector<fs::path> roots;
    for (const auto& v : options_.volumes)
        if (! v.root.empty())
            roots.push_back(v.root);
    if (! options_.diskRoot.empty())
        roots.push_back(options_.diskRoot);
    int files = 0;
    for (const auto& root : roots)
    {
        const auto croot = canonicalOr(root);
        if (std::any_of(roots.begin(), roots.end(), [&](const fs::path& o)
                        { const auto co = canonicalOr(o); return co != croot && within(croot, co); }))
            continue; // walked with the root that holds it
        std::vector<fs::path> list;
        std::error_code ec;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            if (p.filename().string().starts_with('.'))
            {
                if (it->is_directory(ec))
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_symlink(ec))
            {
                it.disable_recursion_pending(); // not followed: a link may lead off the disk
                continue;
            }
            if (it->is_directory(ec))
            {
                if (it.depth() >= options_.indexMaxDepth)
                    it.disable_recursion_pending();
                continue;
            }
            if (++files > options_.indexMaxFiles)
                break;
            if (isAudio(p))
                list.push_back(p);
        }
        std::sort(list.begin(), list.end());
        for (const auto& f : list)
            if (auto [pos, added] = index_.emplace(lower(f.filename().string()), f); ! added && pos->second != f)
                pos->second.clear(); // two recordings with this leaf: require the original path
        if (files > options_.indexMaxFiles)
            break;
    }
}
} // namespace services::interop::sp16
