#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/ProjectSidecar.h"

#include "base/Limits.h"
#include "base/os/File.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <map>
#include <set>
#include <system_error>
#include <utility>

namespace services::interop::sp16
{
namespace
{
namespace fs = std::filesystem;
using Bytes = std::vector<std::byte>;

constexpr std::string_view kUrlProp = "audioSourceUrl"; // PlaybackData: the track's sample
constexpr std::string_view kSidecarSuffix = ".dat";
constexpr int kMaxFolderTries = 999; // "<stem> (999)": then the package is refused

std::string lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool endsWithNoCase(std::string_view s, std::string_view suffix)
{
    return s.size() >= suffix.size() && lower(s.substr(s.size() - suffix.size())) == lower(suffix);
}

std::string fileNameOf(std::string_view url)
{
    const auto slash = url.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? url : url.substr(slash + 1));
}

// "kick.wav" taken → "kick (1).wav", "kick (2).wav", … (the unit's rule); case-insensitive (FAT).
std::string uniqueName(std::string name, std::set<std::string>& used)
{
    if (! isPlainEntryName(name))
        name = "sample.wav";
    if (used.insert(lower(name)).second)
        return name;
    const auto dot = name.find_last_of('.');
    const std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
    const std::string ext = dot == std::string::npos || dot == 0 ? std::string() : name.substr(dot);
    for (int n = 1;; ++n)
        if (auto c = stem + " (" + std::to_string(n) + ")" + ext; used.insert(lower(c)).second)
            return c;
}

// Check the whole destination before creating it. A case-sensitive ZIP can hold two names that
// would overwrite one another on a stick, including the scene identifier written after the samples.
Result<void> checkSampleNames(const StockPackage& package)
{
    std::set<std::string> names;
    if (package.scenePack)
        names.emplace(kScenePackIdEntry);
    for (const auto& file : package.files)
    {
        if (! isPlainEntryName(file.name))
            return Result<void>::failure("Invalid package file name", file.name);
        if (! names.insert(lower(file.name)).second)
            return Result<void>::failure("Conflicting file names in package: " + file.name);
    }
    return {};
}

// Only stock playback URLs are sample references. Another app's nodes may use the same property name.
template <typename F>
void visitPlayback(Node& project, F& f)
{
    for (auto& scene : project.children)
    {
        if (splitSuffix(scene.type).first != "SceneData")
            continue;
        int pos = 0;
        for (auto& track : scene.children)
        {
            const auto [type, suffix] = splitSuffix(track.type);
            if (type != "TrackData")
                continue;
            const int index = suffix.value_or(pos++);
            for (auto& child : track.children)
                if (child.type == "PlaybackData")
                {
                    f(child, index);
                    break;
                }
        }
    }
}

Var* urlOf(Node& n)
{
    for (auto& [name, v] : n.props)
        if (name == kUrlProp && v.t == Var::T::String)
            return &v;
    return nullptr;
}

// The scene-th SceneData child (the importer's rule), or null.
const Node* sceneNode(const Node& project, int scene, bool& suffixed)
{
    int pos = 0;
    for (const auto& c : project.children)
    {
        const auto [base, suffix] = splitSuffix(c.type);
        if (base != "SceneData")
            continue;
        const int at = suffix ? *suffix : pos;
        ++pos;
        if (at == scene)
        {
            suffixed = suffix.has_value();
            return &c;
        }
    }
    return nullptr;
}

Result<Bytes> readSmall(const fs::path& p, std::size_t max)
{
    auto r = base::os::readFile(p.string(), max);
    if (! r)
        return Result<Bytes>::failure("Could not read " + p.filename().string(), r.error().detail);
    return std::move(r.value());
}

// A scene id records the source paths and sizes. Different audio or sidecars can have the same id.
// Compare in blocks so checking an existing folder never needs another whole sample in memory.
bool sameContents(const StockPackage& package, const fs::path& folder)
{
    if (package.scenePack)
    {
        auto have = readSmall(folder / std::string(kScenePackIdEntry), kMaxPrjBytes);
        if (! have)
            return false;
        auto tree = readContainer(have.value());
        if (! tree || tree.value() != *package.scenePack)
            return false;
    }
    // An extra file could silently satisfy a missing reference in a different package with the same name.
    std::error_code scanError;
    std::size_t entries = 0;
    const auto expected = package.files.size() + (package.scenePack ? 1u : 0u);
    for (fs::directory_iterator it(folder, scanError), end; ! scanError && it != end; it.increment(scanError))
        if (++entries > expected || it->is_symlink(scanError))
            return false;
    if (scanError || entries != expected)
        return false;
    std::set<std::string> sidecars;
    for (const auto& f : package.files)
        if (endsWithNoCase(f.name, kSidecarSuffix))
            sidecars.insert(lower(f.name));
    constexpr std::size_t kBlockBytes = 64 * 1024;
    Bytes block;
    for (const auto& f : package.files)
    {
        auto file = base::os::InputFile::open((folder / f.name).string());
        if (! file || file->size() != static_cast<std::int64_t>(f.data.size()))
            return false;
        // StockDisk automatically reads an adjacent .dat, even if this package supplied none.
        if (! endsWithNoCase(f.name, kSidecarSuffix))
        {
            const auto sidecar = f.name + std::string(kSidecarSuffix);
            std::error_code ec;
            if (! sidecars.contains(lower(sidecar)) && (fs::exists(folder / sidecar, ec) || ec))
                return false;
        }
        if (block.empty())
            block.resize(kBlockBytes);
        for (std::size_t pos = 0; pos < f.data.size();)
        {
            const auto count = std::min(block.size(), f.data.size() - pos);
            if (file->read(static_cast<std::int64_t>(pos), block.data(), count) != count ||
                ! std::equal(block.data(), block.data() + count, f.data.data() + pos))
                return false;
            pos += count;
        }
    }
    return true;
}

enum class FolderState { Free, Matching, Occupied };

FolderState folderState(const StockPackage& package, const fs::path& folder)
{
    std::error_code ec;
    const auto status = fs::symlink_status(folder, ec);
    if (status.type() == fs::file_type::not_found)
        return FolderState::Free;
    if (! fs::is_directory(status))
        return FolderState::Occupied;
    if (fs::is_empty(folder, ec))
        return FolderState::Free;
    return ! ec && sameContents(package, folder) ? FolderState::Matching : FolderState::Occupied;
}

std::string stemOf(const fs::path& file)
{
    constexpr std::size_t kLongest = 200; // of 255: a number and the writer's own ends come after it
    auto s = file.stem().string();
    if (s.size() > kLongest)
    {
        auto end = kLongest;
        while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xc0) == 0x80) // inside a letter
            --end;
        s.resize(end);
        s.resize(s.find_last_not_of(" .") + 1);
    }
    return isPlainEntryName(s) ? s : std::string("Imported");
}
} // namespace

Result<StockPackage> readPackage(std::span<const std::byte> bytes)
{
    auto zip = readZip(bytes, kMaxPackageBytes);
    if (! zip)
        return zip.error();
    StockPackage out;
    bool haveProject = false;
    for (auto& e : zip.value())
    {
        if (! haveProject && endsWithNoCase(e.name, ".prj"))
        {
            auto tree = readProjectContainer(e.data);
            if (! tree)
                return Result<StockPackage>::failure("The package's project cannot be read", tree.error().message);
            if (tree.value().type != "ProjectData")
                return Result<StockPackage>::failure("The package holds no project",
                                                     "the tree is a " + tree.value().type);
            out.projectEntry = e.name;
            out.project = std::move(tree.value());
            haveProject = true;
        }
        else if (! out.scenePack && e.name == kScenePackIdEntry)
        {
            auto tree = readContainer(e.data);
            if (! tree || tree.value().type != "ScenePackId")
                return Result<StockPackage>::failure("The scene package is damaged", "uid.spid");
            out.scenePack = std::move(tree.value());
        }
        else
            out.files.push_back(std::move(e));
    }
    if (! haveProject)
        return Result<StockPackage>::failure("The package holds no project"); // the unit's error 1
    const auto sidecar = lower(out.projectEntry + std::string(kProjectSidecarSuffix));
    const auto match = [&](const ZipEntry& entry) { return lower(entry.name) == sidecar; };
    if (const auto it = std::find_if(out.files.begin(), out.files.end(), match); it != out.files.end())
    {
        if (it->data.size() > kMaxProjectSidecarBytes || std::any_of(it + 1, out.files.end(), match))
            return Result<StockPackage>::failure("The package has an oversized or duplicate project sidecar");
        out.projectSidecar = std::move(it->data);
        out.files.erase(it);
    }
    if (auto checked = checkSampleNames(out); ! checked)
        return checked.error();
    // A case-sensitive host needs the exact audio filename followed by ".dat" to find its tempo.
    std::map<std::string, std::string> adjuncts;
    for (const auto& file : out.files)
        if (! endsWithNoCase(file.name, kSidecarSuffix))
            adjuncts.emplace(lower(file.name) + ".dat", file.name + ".dat");
    for (auto& file : out.files)
        if (endsWithNoCase(file.name, kSidecarSuffix))
            if (const auto found = adjuncts.find(lower(file.name)); found != adjuncts.end())
                file.name = found->second;
    return out;
}

Result<void> checkPackageReplacement(const fs::path& file, std::span<const std::byte> foreign)
{
    std::error_code ec;
    if (! fs::exists(file, ec) && ! ec)
        return {};
    auto reader = ZipFileReader::open(file, kMaxPackageBytes);
    if (! reader)
        return Result<void>::failure("Cannot check the existing package. Choose another name.", reader.error().message);
    constexpr std::string_view kSuffix = ".prj.sp16x";
    std::optional<std::size_t> match;
    const auto& entries = reader->entries();
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        if (! endsWithNoCase(entries[i].name, kSuffix))
            continue;
        if (match)
            return Result<void>::failure("Cannot check the existing package. Choose another name.",
                                         "multiple project sidecars");
        match = i;
    }
    if (match)
    {
        auto data = reader->readEntry(*match, kMaxProjectSidecarBytes);
        if (! data)
            return Result<void>::failure("Cannot check the existing package. Choose another name.",
                                         data.error().message);
        if (! data->empty() && ! isDriftSidecar(data.value()) && ! std::ranges::equal(data.value(), foreign))
            return Result<void>::failure("Another app has settings in this package. Choose another name.");
    }
    return {};
}

Result<Bytes> writePackage(const StockPackage& package)
{
    std::vector<ZipEntry> entries;
    entries.reserve(package.files.size() + 3);
    entries.push_back({package.projectEntry, writeContainer(package.project), 0});
    if (package.scenePack)
        entries.push_back({std::string(kScenePackIdEntry), writeContainer(*package.scenePack), 0});
    if (! package.projectSidecar.empty())
        entries.push_back({package.projectEntry + std::string(kProjectSidecarSuffix), package.projectSidecar,
                           kSidecarLevel});
    entries.insert(entries.end(), package.files.begin(), package.files.end());
    return writeZip(entries);
}

Result<StockPackage> packTree(const Node& project, std::string_view name, const PackLocate& locate, int scene,
                              MigrationReport* report)
{
    StockPackage out;
    out.projectEntry = std::string(name) + ".prj";
    if (! isPlainEntryName(out.projectEntry))
        return Result<StockPackage>::failure("This name cannot be used for a package", std::string(name));
    if (scene >= 0)
    {
        bool suffixed = false;
        const Node* s = sceneNode(project, scene, suffixed);
        if (s == nullptr)
            return Result<StockPackage>::failure("The project has no scene " + std::to_string(scene + 1));
        out.project.type = project.type;
        out.project.props = project.props;
        out.project.children.push_back(*s);
        out.project.children.back().type = suffixed ? "SceneData0" : "SceneData";
    }
    else
        out.project = project;

    struct Packed
    {
        std::string entry; // "" = missing
        std::int32_t size = 0, adjunct = 0;
    };
    std::map<std::string, Packed> packed; // original URL → what it became
    std::set<std::string> used {lower(out.projectEntry), lower(kScenePackIdEntry),
                                lower(out.projectEntry + std::string(kProjectSidecarSuffix))};
    struct Source
    {
        std::string url;
        std::int32_t size = 0, adjunct = 0;
    };
    std::array<std::optional<Source>, base::kTracks> sources;
    std::optional<Result<StockPackage>> failure;
    auto visit = [&](Node& n, int track) {
        Var* url = urlOf(n);
        if (url == nullptr || url->s.empty() || failure)
            return;
        const std::string original = url->s;
        auto it = packed.find(original);
        if (it == packed.end())
        {
            Packed p;
            if (auto sample = locate ? locate(original) : std::nullopt)
            {
                if (sample->data.size() > static_cast<std::size_t>(INT32_MAX))
                {
                    failure = Result<StockPackage>::failure("A sample is too large for a package", original);
                    return;
                }
                p.entry = uniqueName(fileNameOf(original), used);
                p.size = static_cast<std::int32_t>(sample->data.size());
                out.files.push_back({p.entry, std::move(sample->data), kSampleLevel});
                if (sample->sidecar)
                {
                    auto datName = p.entry + std::string(kSidecarSuffix);
                    used.insert(lower(datName));
                    p.adjunct = static_cast<std::int32_t>(sample->sidecar->size());
                    out.files.push_back({std::move(datName), std::move(*sample->sidecar), kSidecarLevel});
                }
            }
            else if (report != nullptr)
                report->add(Severity::Lost, "Package › " + original, "string \"" + original + "\"", "—",
                            "sample not found: left out (its track has no sample in the package)", Evidence::Firmware);
            it = packed.emplace(original, std::move(p)).first;
        }
        url->s = it->second.entry.empty() ? std::string() : std::string(kTempUrlPrefix) + it->second.entry;
        url->unterminated = false;
        if (track >= 0 && track < base::kTracks && ! sources[static_cast<std::size_t>(track)] &&
            ! it->second.entry.empty())
            sources[static_cast<std::size_t>(track)] = Source {original, it->second.size, it->second.adjunct};
    };
    visitPlayback(out.project, visit);
    if (failure)
        return std::move(*failure);
    if (scene >= 0)
    {
        Node id;
        id.type = "ScenePackId";
        for (int t = 0; t < base::kTracks; ++t)
        {
            Node c;
            c.type = "SourceId" + std::to_string(t);
            const auto& s = sources[static_cast<std::size_t>(t)];
            c.props.emplace_back("size", Var::ofInt(s ? s->size : 0));
            c.props.emplace_back("adjunctSize", Var::ofInt(s ? s->adjunct : 0));
            c.props.emplace_back("url", Var::ofString(s ? s->url : std::string()));
            id.children.push_back(std::move(c));
        }
        out.scenePack = std::move(id);
    }
    return out;
}

Result<StreamedPackPlan> planPackTree(const Node& project, std::string_view name, const PackFileLocate& locate,
                                      int scene, MigrationReport* report)
{
    StreamedPackPlan out;
    out.projectEntry = std::string(name) + ".prj";
    if (! isPlainEntryName(out.projectEntry))
        return Result<StreamedPackPlan>::failure("This name cannot be used for a package", std::string(name));
    if (scene >= 0)
    {
        bool suffixed = false;
        const Node* s = sceneNode(project, scene, suffixed);
        if (s == nullptr)
            return Result<StreamedPackPlan>::failure("The project has no scene " + std::to_string(scene + 1));
        out.project.type = project.type;
        out.project.props = project.props;
        out.project.children.push_back(*s);
        out.project.children.back().type = suffixed ? "SceneData0" : "SceneData";
    }
    else
        out.project = project;

    struct Packed
    {
        std::string entry;
        std::int32_t size = 0, adjunct = 0;
    };
    std::map<std::string, Packed> packed;
    std::set<std::string> used {lower(out.projectEntry), lower(kScenePackIdEntry),
                                lower(out.projectEntry + std::string(kProjectSidecarSuffix))};
    struct Source
    {
        std::string url;
        std::int32_t size = 0, adjunct = 0;
    };
    std::array<std::optional<Source>, base::kTracks> sources;
    std::optional<Result<StreamedPackPlan>> failure;
    auto visit = [&](Node& n, int track) {
        Var* url = urlOf(n);
        if (url == nullptr || url->s.empty() || failure)
            return;
        const std::string original = url->s;
        auto it = packed.find(original);
        if (it == packed.end())
        {
            Packed p;
            if (auto sample = locate ? locate(original) : std::nullopt)
            {
                if (sample->size > static_cast<std::uint64_t>(INT32_MAX))
                {
                    failure = Result<StreamedPackPlan>::failure("A sample is too large for a package", original);
                    return;
                }
                p.entry = uniqueName(fileNameOf(original), used);
                p.size = static_cast<std::int32_t>(sample->size);
                out.estimatedBytes += sample->size;
                if (sample->sidecar)
                {
                    if (! used.insert(lower(p.entry + std::string(kSidecarSuffix))).second)
                    {
                        failure = Result<StreamedPackPlan>::failure("Two files in the package share a name",
                                                                    p.entry + std::string(kSidecarSuffix));
                        return;
                    }
                    p.adjunct = static_cast<std::int32_t>(sample->sidecarSize);
                    out.estimatedBytes += sample->sidecarSize;
                }
                out.files.emplace_back(p.entry, std::move(*sample));
            }
            else if (report != nullptr)
                report->add(Severity::Lost, "Package › " + original, "string \"" + original + "\"", "—",
                            "sample not found: left out (its track has no sample in the package)", Evidence::Firmware);
            it = packed.emplace(original, std::move(p)).first;
        }
        url->s = it->second.entry.empty() ? std::string() : std::string(kTempUrlPrefix) + it->second.entry;
        url->unterminated = false;
        if (track >= 0 && track < base::kTracks && ! sources[static_cast<std::size_t>(track)] &&
            ! it->second.entry.empty())
            sources[static_cast<std::size_t>(track)] = Source {original, it->second.size, it->second.adjunct};
    };
    visitPlayback(out.project, visit);
    if (failure)
        return std::move(*failure);
    if (scene >= 0)
    {
        Node id;
        id.type = "ScenePackId";
        for (int t = 0; t < base::kTracks; ++t)
        {
            Node c;
            c.type = "SourceId" + std::to_string(t);
            const auto& s = sources[static_cast<std::size_t>(t)];
            c.props.emplace_back("size", Var::ofInt(s ? s->size : 0));
            c.props.emplace_back("adjunctSize", Var::ofInt(s ? s->adjunct : 0));
            c.props.emplace_back("url", Var::ofString(s ? s->url : std::string()));
            id.children.push_back(std::move(c));
        }
        out.scenePack = std::move(id);
    }
    return out;
}

Result<void> writeStreamedPackage(const StreamedPackPlan& plan, const fs::path& target,
                                  const WriteConvertedWav& writeConverted)
{
    constexpr std::size_t kChunk = 64 * 1024;
    constexpr std::int64_t kDropEvery = 1024 * 1024;
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    auto staged = store::StagedFile::create(target);
    if (! staged)
        return base::Error {"Could not write the package", staged.error().detail, staged.error().code};
    ZipFileWriter writer(staged->file());
    if (auto r = writer.addBytes(plan.projectEntry, writeContainer(plan.project), 0); ! r)
        return r;
    if (plan.scenePack)
        if (auto r = writer.addBytes(kScenePackIdEntry, writeContainer(*plan.scenePack), 0); ! r)
            return r;
    if (! plan.projectSidecar.empty())
        if (auto r = writer.addBytes(plan.projectEntry + std::string(kProjectSidecarSuffix), plan.projectSidecar,
                                     kSidecarLevel);
            ! r)
            return r;
    for (const auto& [entryName, src] : plan.files)
    {
        if (src.convertToWav)
        {
            if (! writeConverted)
                return Result<void>::failure("Could not convert " + src.file.filename().string());
            if (auto r = writeConverted(src.file, writer, entryName, kSampleLevel); ! r)
                return r;
        }
        else
        {
            auto opened = base::os::InputFile::open(src.file.string());
            if (! opened)
                return Result<void>::failure("Could not read " + src.file.filename().string(), opened.error().detail);
            auto& in = opened.value();
            std::int64_t offset = 0, dropped = 0;
            auto r = writer.addStream(entryName, kSampleLevel,
                                      [&](std::span<std::byte> dst) -> Result<std::size_t> {
                                          const auto want = std::min(dst.size(), kChunk);
                                          const auto n = in.read(offset, dst.data(), want);
                                          offset += static_cast<std::int64_t>(n);
                                          if (offset - dropped >= kDropEvery)
                                          {
                                              in.dropCache(dropped, offset - dropped);
                                              dropped = offset;
                                          }
                                          return n;
                                      });
            if (offset > dropped)
                in.dropCache(dropped, offset - dropped);
            if (! r)
                return r;
            if (static_cast<std::uint64_t>(offset) != src.size)
                return Result<void>::failure("Could not read " + src.file.filename().string(),
                                             "file changed or unreadable while saving");
        }
        if (src.sidecar)
        {
            auto d = base::os::readFile(src.sidecar->string(), kMaxWavDatBytes);
            if (! d)
                return Result<void>::failure("Could not read " + src.sidecar->filename().string(), d.error().detail);
            if (auto r = writer.addBytes(entryName + std::string(kSidecarSuffix), d.value(), kSidecarLevel); ! r)
                return r;
        }
    }
    if (auto r = writer.finish(); ! r)
        return r;
    if (auto r = staged->commit(target); ! r)
        return base::Error {"Could not write the package", r.error().detail, r.error().code};
    return {};
}

namespace
{
struct Destination
{
    fs::path folder;
    bool reuse = false;
};

Destination chooseFolder(const StockPackage& package, const fs::path& samplesRoot, std::string_view stem)
{
    const fs::path base = samplesRoot / std::string(kImportedFolder);
    for (int n = 0; n <= kMaxFolderTries; ++n)
    {
        const auto name = n == 0 ? std::string(stem) : std::string(stem) + " (" + std::to_string(n) + ")";
        const auto folder = base / name;
        const auto state = folderState(package, folder);
        if (state != FolderState::Occupied)
            return {folder, state == FolderState::Matching};
    }
    return {};
}

Result<void> writeSamples(const StockPackage& package, const fs::path& folder)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec)
        return base::Error {"Could not create the folder " + folder.filename().string(), ec.message(), ec.value()};
    for (const auto& f : package.files)
        if (auto w = base::os::writeFileSynced((folder / f.name).string(), f.data); ! w)
            return base::Error {"Could not write " + f.name, w.error().detail, w.error().code};
    if (package.scenePack)
        if (auto w = base::os::writeFileSynced((folder / std::string(kScenePackIdEntry)).string(),
                                               writeContainer(*package.scenePack));
            ! w)
            return base::Error {"Could not write the scene package's id", w.error().detail, w.error().code};
    return {};
}

std::string unpackedPrefix(const fs::path& folder)
{
    return "$Int0/%Smp/" + std::string(kImportedFolder) + "/" + folder.filename().string() + "/";
}

// Where the sample of a scene file's track came from: uid.spid keeps it. A scene file may hold no samples and clear the
// tracks' own paths (EMBER16 writes them all like that, stock firmware those with its factory samples).
struct SceneSource
{
    std::string url;
    std::int64_t size = 0; // 0: not in the file
};
SceneSource sceneSource(const StockPackage& package, int track)
{
    if (package.scenePack)
        for (const auto& source : package.scenePack->children)
            if (source.type == "SourceId" + std::to_string(track))
            {
                const auto* url = source.prop("url");
                const auto* size = source.prop("size");
                if (url != nullptr && url->t == Var::T::String)
                    return {url->s, size != nullptr && size->isNumber() ? static_cast<std::int64_t>(size->number()) : 0};
            }
    return {};
}

Node linkedTree(const StockPackage& package, const fs::path& folder)
{
    std::map<std::string, const ZipEntry*> present;
    for (const auto& f : package.files)
        if (! endsWithNoCase(f.name, kSidecarSuffix))
            present.emplace(lower(f.name), &f);
    Node tree = package.project;
    const auto prefix = unpackedPrefix(folder);
    auto visit = [&](Node& n, int track) {
        Var* url = urlOf(n);
        if (url != nullptr && ! url->s.empty())
        {
            const auto file = fileNameOf(url->s);
            const auto found = present.find(lower(file));
            // Keep missing samples scoped to the package. Never substitute a file from the main Samples folder.
            url->s = prefix + (found != present.end() ? found->second->name : file);
            url->unterminated = false;
            return;
        }
        auto source = sceneSource(package, track);
        if (source.url.empty())
            return;
        const auto found = present.find(lower(fileNameOf(source.url)));
        if (found != present.end() &&
            (source.size == 0 || source.size == static_cast<std::int64_t>(found->second->data.size())))
            source.url = prefix + found->second->name;
        if (url == nullptr)
            n.props.emplace_back(std::string(kUrlProp), Var::ofString(std::move(source.url)));
        else
            *url = Var::ofString(std::move(source.url));
    };
    visitPlayback(tree, visit);
    return tree;
}

struct Unpacked
{
    Node tree;
    fs::path folder;
};

struct StreamedEntry
{
    std::size_t index = 0;
    std::string name;
    std::uint32_t usize = 0;
};

struct StreamedPackageMeta
{
    std::string projectEntry;
    Node project;
    std::optional<Node> scenePack;
    std::vector<StreamedEntry> files;
    std::vector<std::byte> projectSidecar;
};

Result<void> checkStreamedNames(const StreamedPackageMeta& meta)
{
    std::set<std::string> names;
    if (meta.scenePack)
        names.emplace(kScenePackIdEntry);
    for (const auto& file : meta.files)
    {
        if (! isPlainEntryName(file.name))
            return Result<void>::failure("Invalid package file name", file.name);
        if (! names.insert(lower(file.name)).second)
            return Result<void>::failure("Conflicting file names in package: " + file.name);
    }
    return {};
}

bool sameContentsStreamed(const ZipFileReader& reader, const StreamedPackageMeta& meta, const fs::path& folder)
{
    if (meta.scenePack)
    {
        auto have = readSmall(folder / std::string(kScenePackIdEntry), kMaxPrjBytes);
        if (! have)
            return false;
        auto tree = readContainer(have.value());
        if (! tree || tree.value() != *meta.scenePack)
            return false;
    }
    std::error_code scanError;
    std::size_t entries = 0;
    const auto expected = meta.files.size() + (meta.scenePack ? 1u : 0u);
    for (fs::directory_iterator it(folder, scanError), end; ! scanError && it != end; it.increment(scanError))
        if (++entries > expected || it->is_symlink(scanError))
            return false;
    if (scanError || entries != expected)
        return false;
    std::set<std::string> sidecars;
    for (const auto& f : meta.files)
        if (endsWithNoCase(f.name, kSidecarSuffix))
            sidecars.insert(lower(f.name));
    for (const auto& f : meta.files)
    {
        if (! endsWithNoCase(f.name, kSidecarSuffix))
        {
            const auto sidecar = f.name + std::string(kSidecarSuffix);
            std::error_code ec;
            if (! sidecars.contains(lower(sidecar)) && (fs::exists(folder / sidecar, ec) || ec))
                return false;
        }
        auto eq = reader.entryEqualsFile(f.index, folder / f.name);
        if (! eq || ! eq.value())
            return false;
    }
    return true;
}

FolderState folderStateStreamed(const ZipFileReader& reader, const StreamedPackageMeta& meta, const fs::path& folder)
{
    std::error_code ec;
    const auto status = fs::symlink_status(folder, ec);
    if (status.type() == fs::file_type::not_found)
        return FolderState::Free;
    if (! fs::is_directory(status))
        return FolderState::Occupied;
    if (fs::is_empty(folder, ec))
        return FolderState::Free;
    return ! ec && sameContentsStreamed(reader, meta, folder) ? FolderState::Matching : FolderState::Occupied;
}

Destination chooseFolderStreamed(const ZipFileReader& reader, const StreamedPackageMeta& meta,
                                 const fs::path& samplesRoot, std::string_view stem)
{
    const fs::path base = samplesRoot / std::string(kImportedFolder);
    for (int n = 0; n <= kMaxFolderTries; ++n)
    {
        const auto name = n == 0 ? std::string(stem) : std::string(stem) + " (" + std::to_string(n) + ")";
        const auto folder = base / name;
        const auto state = folderStateStreamed(reader, meta, folder);
        std::error_code ec; // the writer of the folder has a journal beside it: not one that is there
        if (state == FolderState::Matching || (state == FolderState::Free && ! fs::exists(store::AtomicWriter::journalOf(folder), ec)))
            return {folder, state == FolderState::Matching};
    }
    return {};
}

// The samples on their way to the medium. It takes them while the next ones are unpacked, and a few megabytes at most wait
// for it: what plays from the same disk would wait for them too.
class OnTheWay
{
public:
    Result<void> add(base::os::OutputFile file, std::uint64_t bytes)
    {
        if (auto r = file.beginOut(); ! r)
            return r;
        files_.emplace_back(std::move(file), bytes);
        bytes_ += bytes;
        while (bytes_ > kMostBytes || files_.size() > kMostFiles)
        {
            if (auto r = files_.front().first.awaitOut(); ! r)
                return r;
            bytes_ -= files_.front().second;
            files_.pop_front();
        }
        return {};
    }

private:
    static constexpr std::uint64_t kMostBytes = 2u << 20;
    static constexpr std::size_t kMostFiles = 32;
    std::deque<std::pair<base::os::OutputFile, std::uint64_t>> files_;
    std::uint64_t bytes_ = 0;
};

// The folder gets its name once all of it is on the medium: whatever ends this early leaves no folder that looks like the
// package's. And the medium writes what names the files once, not for each of them.
Result<void> writeSamplesStreamed(const ZipFileReader& reader, const StreamedPackageMeta& meta,
                                  const fs::path& folder)
{
    const auto failure = [](const std::string& what, const base::Error& e) {
        return base::Error {"Could not write " + what, e.detail, e.code};
    };
    const auto name = folder.filename().string();
    if (auto r = base::os::makeDirectories(folder.parent_path().string()); ! r)
        return base::Error {"Could not create the folder " + name, r.error().detail, r.error().code};
    store::AtomicWriter writer(folder);
    if (auto r = writer.ready(); ! r)
        return base::Error {"Could not create the folder " + name, r.error().detail, r.error().code};
    std::vector<const StreamedEntry*> files;
    for (const auto& f : meta.files)
        files.push_back(&f);
    // FAT finds a file by its short name too: one that is called so comes before those that get such a name.
    std::stable_partition(files.begin(), files.end(), [](const auto* f) { return library::hasShortName(f->name); });
    std::vector<std::string> names;
    for (const auto* f : files)
        names.push_back(f->name);
    if (meta.scenePack)
        names.emplace_back(kScenePackIdEntry);
    if (auto r = writer.beginNew(names); ! r)
        return base::Error {"Could not create the folder " + name, r.error().detail, r.error().code};
    OnTheWay onTheWay;
    for (const auto* f : files)
    {
        auto out = base::os::OutputFile::create(writer.stagingFile(f->name).string());
        if (! out)
            return failure(f->name, out.error());
        if (auto r = reader.extractEntry(f->index, out.value()); ! r)
            return failure(f->name, r.error());
        if (auto r = onTheWay.add(std::move(out.value()), f->usize); ! r)
            return failure(f->name, r.error());
    }
    if (meta.scenePack)
        if (auto w = writer.writeFile(std::string(kScenePackIdEntry), writeContainer(*meta.scenePack)); ! w)
            return failure("the scene package's id", w.error());
    static_cast<void>(base::os::removeDirectory(folder.string())); // an empty one, else it stays and the next line fails
    if (auto r = writer.commitNew(); ! r)
        return failure("the samples of " + name, r.error());
    return {};
}

SceneSource sceneSourceMeta(const StreamedPackageMeta& meta, int track)
{
    if (meta.scenePack)
        for (const auto& source : meta.scenePack->children)
            if (source.type == "SourceId" + std::to_string(track))
            {
                const auto* url = source.prop("url");
                const auto* size = source.prop("size");
                if (url != nullptr && url->t == Var::T::String)
                    return {url->s, size != nullptr && size->isNumber() ? static_cast<std::int64_t>(size->number()) : 0};
            }
    return {};
}

Node linkedTreeMeta(const StreamedPackageMeta& meta, const fs::path& folder)
{
    std::map<std::string, const StreamedEntry*> present;
    for (const auto& f : meta.files)
        if (! endsWithNoCase(f.name, kSidecarSuffix))
            present.emplace(lower(f.name), &f);
    Node tree = meta.project;
    const auto prefix = unpackedPrefix(folder);
    auto visit = [&](Node& n, int track) {
        Var* url = urlOf(n);
        if (url != nullptr && ! url->s.empty())
        {
            const auto file = fileNameOf(url->s);
            const auto found = present.find(lower(file));
            url->s = prefix + (found != present.end() ? found->second->name : file);
            url->unterminated = false;
            return;
        }
        auto source = sceneSourceMeta(meta, track);
        if (source.url.empty())
            return;
        const auto found = present.find(lower(fileNameOf(source.url)));
        if (found != present.end() &&
            (source.size == 0 || source.size == static_cast<std::int64_t>(found->second->usize)))
            source.url = prefix + found->second->name;
        if (url == nullptr)
            n.props.emplace_back(std::string(kUrlProp), Var::ofString(std::move(source.url)));
        else
            *url = Var::ofString(std::move(source.url));
    };
    visitPlayback(tree, visit);
    return tree;
}

Result<Unpacked> unpackFile(const fs::path& file, const fs::path& diskRoot, StreamedPackageMeta& meta)
{
    constexpr std::uint64_t kKeepOnDisk = 32u << 20;
    auto reader = ZipFileReader::open(file, kMaxPackageBytes);
    if (! reader)
        return reader.error();
    const auto& entries = reader->entries();
    bool haveProject = false;
    meta = {};
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        const auto& e = entries[i];
        if (! haveProject && endsWithNoCase(e.name, ".prj"))
        {
            auto data = reader->readEntry(i, kMaxPrjBytes);
            if (! data)
                return data.error();
            auto tree = readProjectContainer(data.value());
            if (! tree)
                return Result<Unpacked>::failure("The package's project cannot be read", tree.error().message);
            if (tree.value().type != "ProjectData")
                return Result<Unpacked>::failure("The package holds no project", "the tree is a " + tree.value().type);
            meta.projectEntry = e.name;
            meta.project = std::move(tree.value());
            haveProject = true;
        }
        else if (! meta.scenePack && e.name == kScenePackIdEntry)
        {
            auto data = reader->readEntry(i, kMaxPrjBytes);
            if (! data)
                return data.error();
            auto tree = readContainer(data.value());
            if (! tree || tree.value().type != "ScenePackId")
                return Result<Unpacked>::failure("The scene package is damaged", "uid.spid");
            meta.scenePack = std::move(tree.value());
        }
        else
            meta.files.push_back({i, e.name, e.usize});
    }
    if (! haveProject)
        return Result<Unpacked>::failure("The package holds no project");
    const auto sidecar = lower(meta.projectEntry + std::string(kProjectSidecarSuffix));
    const auto match = [&](const StreamedEntry& entry) { return lower(entry.name) == sidecar; };
    if (const auto it = std::find_if(meta.files.begin(), meta.files.end(), match); it != meta.files.end())
    {
        if (it->usize > kMaxProjectSidecarBytes || std::any_of(it + 1, meta.files.end(), match))
            return Result<Unpacked>::failure("The package has an oversized or duplicate project sidecar");
        auto data = reader->readEntry(it->index, kMaxProjectSidecarBytes);
        if (! data)
            return data.error();
        meta.projectSidecar = std::move(data.value());
        meta.files.erase(it);
    }
    if (auto checked = checkStreamedNames(meta); ! checked)
        return checked.error();
    std::map<std::string, std::string> adjuncts;
    for (const auto& f : meta.files)
        if (! endsWithNoCase(f.name, kSidecarSuffix))
            adjuncts.emplace(lower(f.name) + ".dat", f.name + ".dat");
    for (auto& f : meta.files)
        if (endsWithNoCase(f.name, kSidecarSuffix))
            if (const auto found = adjuncts.find(lower(f.name)); found != adjuncts.end())
                f.name = found->second;

    const auto samplesRoot = diskRoot / "Samples";
    const auto [folder, reuse] = chooseFolderStreamed(reader.value(), meta, samplesRoot, stemOf(file));
    if (folder.empty())
        return Result<Unpacked>::failure("Too many imported folders named " + stemOf(file));
    if (! reuse)
    {
        std::uint64_t needBytes = 0;
        for (const auto& f : meta.files)
            needBytes += f.usize;
        std::error_code ec;
        auto probeDir = fs::exists(samplesRoot, ec) ? samplesRoot : diskRoot;
        if (auto free = base::os::freeBytes(probeDir.string()); free && free.value() < needBytes + kKeepOnDisk)
            return Result<Unpacked>::failure("Not enough space to unpack the package",
                                             std::to_string((needBytes + kKeepOnDisk) >> 20) + " MB needed, " +
                                                 std::to_string(free.value() >> 20) + " MB free");
        if (auto result = writeSamplesStreamed(reader.value(), meta, folder); ! result)
            return result.error();
    }
    return Unpacked {linkedTreeMeta(meta, folder), folder};
}
} // namespace

bool tidyImported(const fs::path& diskRoot)
{
    return store::AtomicWriter::tidyNew(diskRoot / "Samples" / std::string(kImportedFolder)).needsDiskCheck;
}

fs::path importFolder(const StockPackage& package, const fs::path& samplesRoot, std::string_view stem)
{
    return chooseFolder(package, samplesRoot, stem).folder;
}

Result<Node> unpackSamples(const StockPackage& package, const fs::path& folder)
{
    if (auto checked = checkSampleNames(package); ! checked)
        return checked.error();
    const auto state = folderState(package, folder);
    if (state == FolderState::Occupied)
        return Result<Node>::failure("The folder holds different samples", folder.filename().string());
    if (state == FolderState::Free)
        if (auto result = writeSamples(package, folder); ! result)
            return result.error();
    return linkedTree(package, folder);
}

Result<PrjBundleImport> openPackageFile(const fs::path& tpkg, const fs::path& diskRoot, const fs::path& bundle,
                                        const PrjBundleOptions& options)
{
    StreamedPackageMeta package;
    auto u = unpackFile(tpkg, diskRoot, package);
    if (! u)
        return u.error();
    auto o = options;
    o.disk.diskRoot = diskRoot;
    o.disk.searchByName = false; // the package's samples are where the URLs say
    return importPrjBytes(writeContainer(u.value().tree), tpkg.filename().string(), bundle, o,
                          package.projectSidecar, &package.project);
}

Result<ImportedScene> importScenePackageFile(const fs::path& scn, const fs::path& diskRoot,
                                             const std::vector<StockVolume>& volumes)
{
    StreamedPackageMeta package;
    auto u = unpackFile(scn, diskRoot, package);
    if (! u)
        return u.error();
    StockDiskOptions d;
    d.diskRoot = diskRoot;
    d.searchByName = false;
    StockDisk unpacked(d);
    // A sample that is not in the scene file stays where uid.spid says it is: on the internal disk or on a stick.
    d.volumes = volumes;
    StockDisk original(std::move(d));
    ImportOptions io;
    io.samples = [prefix = unpackedPrefix(u.value().folder), inFile = unpacked.resolver(),
                  elsewhere = original.resolver()](const std::string& url, MigrationReport& report) {
        return url.starts_with(prefix) ? inFile(url, report) : elsewhere(url, report);
    };
    auto im = importTree(u.value().tree, io);
    if (! im)
        return im.error();
    restoreProjectExtras(package.project, package.projectSidecar, *im.value().project, im.value().report);
    for (auto& track : im.value().project->scenes[0].tracks) // a scene has no folder of its own for a plug-in's state
        if (! track.plugin.state.empty())
        {
            track.plugin.state.clear();
            im.value().report.add(Severity::Lost, "EMBER16", "sp16xPluginState", "the plug-in's defaults",
                                  "IMPORT SCENE does not bring a plug-in's sound", Evidence::Observed);
            im.value().report.unused("the sound of a plug-in");
        }
    ImportedScene out;
    out.folder = u.value().folder.filename().string();
    out.project = std::move(im.value().project);
    out.report = std::move(im.value().report);
    out.project->scenes[0].name = out.folder; // the unit names the scene after its folder
    if (! out.project->scenes[0].bpm)
        out.project->scenes[0].bpm = out.project->settings.tempo;
    return out;
}
} // namespace services::interop::sp16
