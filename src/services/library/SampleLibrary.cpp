// The BROWSE folder tree, listings and search (SampleLibrary.h).
#include "services/library/SampleLibrary.h"

#include "base/FileOrder.h"
#include "base/Names.h"
#include "base/os/File.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"
#include "services/library/SampleQuery.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <system_error>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
const Location* findIn(const std::vector<Location>& locations, std::string_view alias) noexcept
{
    for (const auto& l : locations)
        if (l.alias == alias)
            return &l;
    return nullptr;
}

std::string displayName(const Location& l)
{
    if (! l.name.empty())
        return l.name;
    if (l.alias == kLibPrefix)
        return "Library";
    const std::string_view a = l.alias;
    return std::string(a.substr(0, kExtPrefix.size()) == kExtPrefix ? a.substr(kExtPrefix.size()) : a);
}

// "$Lib/Samples/x" → ("$Lib", "Samples/x"); a rest with "..", "." or an empty component is refused.
std::optional<std::pair<std::string, std::string>> splitAlias(std::string_view aliasPath)
{
    const auto slash = aliasPath.find('/');
    const std::string_view alias = aliasPath.substr(0, slash);
    const std::string_view rest = slash == std::string_view::npos ? std::string_view() : aliasPath.substr(slash + 1);
    if (alias.empty() || alias.front() != '$' || (slash != std::string_view::npos && ! safeRelativePath(rest)))
        return std::nullopt;
    return std::make_pair(std::string(alias), std::string(rest));
}

fs::path below(const fs::path& root, const std::string& rest)
{
    return rest.empty() ? root : root / fs::path(rest).lexically_normal();
}

bool endsWithNoCase(std::string_view s, std::string_view suffix) noexcept
{
    if (s.size() < suffix.size())
        return false;
    for (std::size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i])))
            return false;
    return true;
}

std::string_view trim(std::string_view s) noexcept
{
    while (! s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (! s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

struct DirItem
{
    std::string name;
    bool folder;
};

// The visible files and folders of a folder; a linked folder is not followed, a linked file is.
template<class Visit>
bool visitFolder(const fs::path& folder, Visit visit, std::stop_token stop = {})
{
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (stop.stop_requested())
            return false;
        std::string name = it->path().filename().string();
        if (name.empty() || name.front() == '.')
            continue;
        std::error_code e2;
        const bool link = it->is_symlink(e2);
        const bool dir = ! link && it->is_directory(e2);
        if (dir || it->is_regular_file(e2))
            visit(DirItem {std::move(name), dir});
    }
    return ! ec;
}

std::vector<DirItem> readFolder(const fs::path& folder, std::stop_token stop)
{
    std::vector<DirItem> out;
    visitFolder(folder, [&](DirItem item) { out.push_back(std::move(item)); }, stop);
    return out;
}

void probe(Entry& e)
{
    if (e.instrument)
        return;
    if (auto info = probeAudioFile(e.file))
    {
        e.frames = info.value().frames;
        e.channels = info.value().channels;
        e.rate = info.value().sampleRate;
    }
    else
        e.readable = false;
}

Entry fileEntry(const fs::path& f, std::string aliasPath, bool removable, bool maySidecar, BrowseFiles files)
{
    Entry e;
    e.name = f.filename().string();
    e.file = f;
    e.aliasPath = std::move(aliasPath);
    e.removable = removable;
    e.instrument = files.instrument(e.name);
    if (e.instrument)
        return e;
    if (maySidecar)
    {
        const auto file = interop::sp16::sampleSidecar(f);
        if (! file.empty())
            if (auto bytes = base::os::readFile(file.string(), interop::sp16::kMaxWavDatBytes + 1))
                if (auto dat = interop::sp16::parseWavDat(bytes.value()))
                {
                    e.bpm = std::max(0.0, dat.value().bpm);
                    e.bars = std::max(0.0, dat.value().bar);
                }
    }
    return e;
}

Entry folderEntry(std::string name, fs::path file, std::string aliasPath, bool removable)
{
    Entry e;
    e.name = std::move(name);
    e.folder = true;
    e.file = std::move(file);
    e.aliasPath = std::move(aliasPath);
    e.removable = removable;
    return e;
}

std::vector<Entry> listFolder(const fs::path& folder, const std::string& aliasPath, bool removable, SortOrder sort,
                              std::stop_token stop, BrowseFiles files,
                              std::span<const std::string_view> sortedNames)
{
    std::vector<Entry> out;
    std::vector<std::string> names;
    bool sidecars = false; // no lookup for the common no-sidecar folder
    for (auto& item : readFolder(folder, stop))
    {
        if (item.folder)
        {
            if (sortedNames.empty())
                out.push_back(folderEntry(item.name, folder / item.name, aliasPath + "/" + item.name, removable));
        }
        else if (files.includes(item.name))
        {
            if (sortedNames.empty() || std::ranges::binary_search(sortedNames, std::string_view(item.name)))
                names.push_back(std::move(item.name));
        }
        else if (endsWithNoCase(item.name, ".dat"))
            sidecars = true;
    }
    out.reserve(out.size() + names.size());
    for (const auto& name : names)
    {
        if (stop.stop_requested())
            return {};
        out.push_back(fileEntry(folder / name, aliasPath + "/" + name, removable, sidecars, files));
        probe(out.back());
    }
    sortEntries(out, sort);
    return out;
}

// A folder that is a location itself is searched there only, so a file is found once. A project's own copies are not
// the library's: its folder is not searched.
void searchFolder(const std::vector<Location>& locations, const fs::path& folder, const std::string& aliasPath,
                  bool removable, const SampleQuery& text, std::vector<Entry>& out, std::size_t maxResults, int depth,
                  std::stop_token stop, BrowseFiles files)
{
    if (depth > SampleLibrary::kMaxSearchDepth || stop.stop_requested() || out.size() >= maxResults)
        return;
    const auto parent = text.folder(aliasPath);
    const auto entries = readFolder(folder, stop);
    const bool sidecars = std::ranges::any_of(entries, [](const auto& item) {
        return !item.folder && endsWithNoCase(item.name, ".dat");
    });
    for (const auto& item : entries)
    {
        if (stop.stop_requested() || out.size() >= maxResults)
            return;
        if (item.folder)
        {
            const auto path = folder / item.name;
            if (! endsWithNoCase(item.name, ".sixteen") && std::ranges::none_of(locations, [&](const Location& l) {
                    return l.root == path || (l.root == folder && std::ranges::any_of(l.notSearched, [&](auto name) {
                                                  return base::sameName(name, item.name);
                                              }));
                }))
                searchFolder(locations, path, aliasPath + "/" + item.name, removable, text, out, maxResults, depth + 1,
                             stop, files);
        }
        else if (parent.include && files.includes(item.name) && text.matchesFile(parent, item.name))
        {
            // Read metadata first. A tempo rejection never needs an audio file open.
            if (!sidecars && !text.tempo(item.name, 0))
                continue;
            auto entry = fileEntry(folder / item.name, aliasPath + "/" + item.name, removable, sidecars, files);
            if (sidecars && !text.tempo(item.name, entry.bpm))
                continue;
            probe(entry);
            out.push_back(std::move(entry));
        }
    }
}

bool isDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// The folders that `rest` of the library stands for, the newest first.
std::vector<fs::path> libraryFolders(const Location& library, const std::string& rest)
{
    std::vector<fs::path> out {below(library.root, rest)};
    for (const auto& root : library.olderRoots)
        out.push_back(below(root, rest));
    std::erase_if(out, [](const fs::path& folder) { return ! isDir(folder); });
    return out;
}

// A name that a newer folder of the library has too means the file there: the older one is left out.
void dropReplaced(const Location& library, std::vector<Entry>& entries)
{
    SampleRoots roots;
    roots.library = library.root;
    roots.olderLibraries = library.olderRoots;
    std::erase_if(entries, [&](const Entry& e) {
        return e.aliasPath.starts_with(kLibPrefix) && resolveSamplePath(e.aliasPath, roots) != e.file;
    });
}

Entry libraryEntry(std::string name, const std::vector<fs::path>& folders, std::string aliasPath)
{
    auto e = folderEntry(std::move(name), folders.front(), std::move(aliasPath), false);
    e.older.assign(folders.begin() + 1, folders.end());
    return e;
}
} // namespace

bool BrowseFiles::instrument(std::string_view name) const noexcept
{
    return (sf2 && endsWithNoCase(name, ".sf2")) || (sfz && endsWithNoCase(name, ".sfz"));
}

bool BrowseFiles::includes(std::string_view name) const noexcept
{
    return (audio && isAudioFileName(name)) || instrument(name);
}

int compareNatural(std::string_view a, std::string_view b) noexcept { return base::compareNatural(a, b); }

void sortEntries(std::vector<Entry>& entries, SortOrder sort)
{
    std::stable_sort(entries.begin(), entries.end(), [sort](const Entry& a, const Entry& b) {
        if (a.folder != b.folder)
            return a.folder;
        const int c = compareNatural(a.name, b.name);
        return sort == SortOrder::AToZ ? c < 0 : c > 0;
    });
}

base::Result<void> SampleLibrary::setRoot(const fs::path& root, bool userFoldersElsewhere, std::vector<fs::path> older)
{
    for (const std::string_view sub : kLayout)
    {
        if (userFoldersElsewhere && sub != "System")
            continue;
        std::error_code ec;
        fs::create_directories(root / sub, ec);
        if (! isDir(root / sub))
            return base::Error {"Cannot create the library folder", (root / sub).string()};
    }
    root_ = root;
    addLocation({std::string(kLibPrefix), root, {}, false, false, std::move(older)});
    return {};
}

void SampleLibrary::addLocation(Location l)
{
    for (auto& existing : locations_)
        if (existing.alias == l.alias)
        {
            existing = std::move(l);
            return;
        }
    locations_.push_back(std::move(l));
}

void SampleLibrary::removeLocation(std::string_view alias)
{
    std::erase_if(locations_, [alias](const Location& l) { return l.alias == alias; });
}

bool SampleLibrary::setRemovable(std::vector<Location> volumes)
{
    std::vector<Location> next;
    for (const auto& l : locations_)
        if (! l.removable)
            next.push_back(l);
    for (auto& v : volumes)
        if (findIn(next, v.alias) == nullptr)
        {
            v.removable = true;
            next.push_back(std::move(v));
        }
    const bool same = next.size() == locations_.size() &&
                      std::equal(next.begin(), next.end(), locations_.begin(), [](const Location& a, const Location& b) {
                          return a.alias == b.alias && a.root == b.root && a.removable == b.removable &&
                                 a.readOnly == b.readOnly && a.olderRoots == b.olderRoots;
                      });
    locations_ = std::move(next);
    return ! same;
}

const Location* SampleLibrary::findLocation(std::string_view alias) const noexcept
{
    return findIn(locations_, alias);
}

std::optional<fs::path> SampleLibrary::resolve(std::string_view aliasPath) const
{
    const auto split = splitAlias(aliasPath);
    if (! split)
        return std::nullopt;
    const Location* l = findLocation(split->first);
    if (l == nullptr)
        return std::nullopt;
    return split->second.empty() ? l->root : resolveSamplePath(aliasPath, roots());
}

std::optional<std::string> SampleLibrary::aliasPathOf(const fs::path& f) const
{
    SampleRoots r;
    for (const auto& l : locations_)
        if (l.alias == kLibPrefix)
            r.library = l.root, r.olderLibraries = l.olderRoots;
        else if (std::string_view(l.alias).substr(0, kExtPrefix.size()) == kExtPrefix)
            r.externals[l.alias.substr(kExtPrefix.size())] = l.root;
    const std::string p = modelPathOf(f, r);
    if (p.empty() || p.front() != '$')
        return std::nullopt;
    return p;
}

SampleRoots SampleLibrary::roots() const
{
    SampleRoots r;
    r.library = root_;
    if (const auto* library = findLocation(kLibPrefix))
        r.olderLibraries = library->olderRoots;
    for (const auto& l : locations_)
        if (std::string_view(l.alias).substr(0, kExtPrefix.size()) == kExtPrefix)
        {
            const auto name = l.alias.substr(kExtPrefix.size());
            r.externals[name] = l.root;
            if (! l.olderRoots.empty())
                r.olderExternals[name] = l.olderRoots;
        }
    return r;
}

bool SampleLibrary::isReadOnly(const fs::path& f) const
{
    const Location* owner = nullptr;
    std::size_t ownerDepth = 0;
    const auto file = f.lexically_normal();
    const auto claim = [&](const Location& location, const fs::path& folder) {
        if (folder.empty())
            return;
        const auto root = folder.lexically_normal();
        const auto rel = file.lexically_relative(root);
        if (rel.empty() || *rel.begin() == "..")
            return;
        const auto depth = static_cast<std::size_t>(std::distance(root.begin(), root.end()));
        if (! owner || depth > ownerDepth || (depth == ownerDepth && location.readOnly))
        {
            owner = &location;
            ownerDepth = depth;
        }
    };
    for (const auto& location : locations_)
    {
        claim(location, location.root);
        if (location.alias == kLibPrefix)
            for (const auto& older : location.olderRoots)
                claim(location, older);
    }
    return owner && owner->readOnly;
}

std::optional<std::size_t> SampleLibrary::countChildren(const fs::path& folder, bool libraryRoot,
                                                        std::span<const fs::path> older, BrowseFiles files)
{
    if (libraryRoot)
    {
        if (! isDir(folder))
            return {};
        return std::count_if(std::begin(kAudioFolders), std::end(kAudioFolders), [&](const char* name) {
            return isDir(folder / name) ||
                   std::ranges::any_of(older, [&](const fs::path& root) { return isDir(root / name); });
        });
    }
    std::size_t count = 0;
    std::vector<fs::path> newer;
    const auto add = [&](const fs::path& from) {
        const bool read = visitFolder(from, [&](const DirItem& item) {
            std::error_code ec;
            if ((item.folder || files.includes(item.name)) &&
                std::ranges::none_of(newer, [&](const fs::path& other) { return fs::exists(other / item.name, ec); }))
                ++count;
        });
        newer.push_back(from);
        return read;
    };
    if (! add(folder))
        return {};
    for (const auto& other : older)
        (void) add(other);
    return count;
}

std::vector<Entry> SampleLibrary::listIn(const std::vector<Location>& locations, std::string_view aliasPath,
                                         SortOrder sort, std::stop_token stop, BrowseFiles files,
                                         std::span<const std::string_view> sortedNames)
{
    std::vector<Entry> out;
    if (aliasPath.empty())
    {
        for (const auto& l : locations) // locations keep their order: library first
        {
            // On a boot stick the library only has folders that an earlier version filled (setRoot).
            if (l.alias == kLibPrefix && locations.size() > 1 && countChildren(l.root, true, l.olderRoots) == 0)
                continue;
            if (l.alias != kLibPrefix && ! l.removable && ! isDir(l.root)) // made by the first save into it
                continue;
            out.push_back(folderEntry(displayName(l), l.root, l.alias, l.removable));
            if (l.alias == kLibPrefix)
                out.back().older = l.olderRoots;
        }
        return out;
    }
    const auto split = splitAlias(aliasPath);
    if (! split)
        return out;
    const Location* l = findIn(locations, split->first);
    if (l == nullptr)
        return out;
    if (l->alias == kLibPrefix && split->second.empty()) // only the audio folders of the library root
    {
        for (const char* sub : kAudioFolders)
            if (const auto folders = libraryFolders(*l, sub); ! folders.empty())
                out.push_back(libraryEntry(sub, folders, std::string(aliasPath) + "/" + sub));
        return out;
    }
    if (l->alias == kLibPrefix && ! l->olderRoots.empty())
    {
        for (const auto& folder : libraryFolders(*l, split->second))
            for (auto& e : listFolder(folder, std::string(aliasPath), false, sort, stop, files, sortedNames))
                out.push_back(std::move(e));
        dropReplaced(*l, out);
        for (auto& e : out)
            if (e.folder)
                e = libraryEntry(e.name, libraryFolders(*l, split->second + "/" + e.name), e.aliasPath);
        sortEntries(out, sort);
        return out;
    }
    const fs::path folder = below(l->root, split->second);
    if (! isDir(folder))
        return out;
    return listFolder(folder, std::string(aliasPath), l->removable, sort, stop, files, sortedNames);
}

std::vector<Entry> SampleLibrary::searchIn(const std::vector<Location>& locations, std::string_view text,
                                           std::size_t maxResults, std::stop_token stop, BrowseFiles files)
{
    std::vector<Entry> out;
    text = trim(text);
    const SampleQuery query(text);
    if (text.empty() || !query.valid() || !maxResults)
        return out;
    for (const auto& l : locations)
    {
        if (stop.stop_requested())
            return {};
        if (!query.location(l.alias))
            continue;
        if (l.alias == kLibPrefix)
        {
            for (const char* sub : kAudioFolders)
                for (const auto& folder : libraryFolders(l, sub))
                    searchFolder(locations, folder, l.alias + "/" + sub, l.removable, query, out, maxResults, 0, stop, files);
            if (! l.olderRoots.empty())
                dropReplaced(l, out);
        }
        else if (isDir(l.root))
            searchFolder(locations, l.root, l.alias, l.removable, query, out, maxResults, 0, stop, files);
    }
    sortEntries(out, SortOrder::AToZ);
    return out;
}

void SampleLibrary::list(std::string aliasPath, SortOrder sort, std::function<void(std::vector<Entry>)> done)
{
    auto result = std::make_shared<std::vector<Entry>>();
    workers_.run([locations = locations_, aliasPath = std::move(aliasPath), sort,
                  result] { *result = listIn(locations, aliasPath, sort); },
                 [done = std::move(done), result] {
                     if (done)
                         done(std::move(*result));
                 });
}

void SampleLibrary::search(std::string text, std::function<void(std::vector<Entry>)> done)
{
    auto result = std::make_shared<std::vector<Entry>>();
    workers_.run([locations = locations_, text = std::move(text),
                  result] { *result = searchIn(locations, text, kMaxSearchResults); },
                 [done = std::move(done), result] {
                     if (done)
                         done(std::move(*result));
                 });
}
} // namespace services::library
