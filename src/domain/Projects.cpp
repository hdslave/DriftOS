#include "domain/Projects.h"

#include "domain/SceneOps.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/FileOps.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include "base/Names.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <memory>
#include <chrono>
#include <system_error>

namespace domain::projects
{
namespace fs = std::filesystem;

namespace
{
std::int64_t seconds(fs::file_time_type t)
{
    const auto sys = std::chrono::file_clock::to_sys(t);
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

// Skip untouched slots without opening 16 files per project. Size alone cannot tell a mix edit from a song.
const services::store::SceneSignatures& emptyScenes()
{
    static const auto signatures = [] {
        services::store::SceneSignatures out {};
        for (int s = 0; s < base::kScenes; ++s)
        {
            const auto bytes = services::store::cbor::encode(services::store::toCbor(scenes::defaultScene(s)));
            out[static_cast<std::size_t>(s)] = {bytes.size(), services::store::crc32c(bytes)};
        }
        return out;
    }();
    return signatures;
}

char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

// The JSON string literal at s[i] (i on its opening quote), unescaped; i moves past it. nullopt when malformed.
std::optional<std::string> jsonString(std::string_view s, std::size_t& i)
{
    if (i >= s.size() || s[i] != '"')
        return std::nullopt;
    std::string out;
    for (++i; i < s.size(); ++i)
    {
        const char c = s[i];
        if (c == '"')
        {
            ++i;
            return out;
        }
        if (c != '\\')
        {
            out += c;
            continue;
        }
        if (++i >= s.size())
            return std::nullopt;
        switch (s[i])
        {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u':
        {
            if (i + 4 >= s.size())
                return std::nullopt;
            const auto cp = static_cast<char32_t>(std::strtoul(std::string(s.substr(i + 1, 4)).c_str(), nullptr, 16));
            i += 4;
            if (cp < 0x80)
                out += static_cast<char>(cp);
            else if (cp < 0x800)
            {
                out += static_cast<char>(0xC0 | (cp >> 6));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            else // lint-ok: a BMP code point (JUCE writes no surrogate pairs for file names)
            {
                out += static_cast<char>(0xE0 | (cp >> 12));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            break;
        }
        default: out += s[i]; break; // \" \\ \/
        }
    }
    return std::nullopt;
}

// The string member `key` of the JSON object that starts at s[open] ('{'), nested objects and strings skipped.
std::string jsonMember(std::string_view s, std::size_t open, std::string_view key)
{
    int depth = 0;
    for (std::size_t i = open; i < s.size();)
    {
        const char c = s[i];
        if (c == '"')
        {
            auto name = jsonString(s, i);
            if (! name)
                return {};
            std::size_t j = i;
            while (j < s.size() && (s[j] == ' ' || s[j] == '\n' || s[j] == '\r' || s[j] == '\t'))
                ++j;
            if (depth == 1 && *name == key && j < s.size() && s[j] == ':')
            {
                for (++j; j < s.size() && (s[j] == ' ' || s[j] == '\n' || s[j] == '\r' || s[j] == '\t'); ++j)
                {
                }
                auto value = jsonString(s, j);
                return value ? *value : std::string();
            }
            continue;
        }
        if (c == '{' || c == '[')
            ++depth;
        else if ((c == '}' || c == ']') && --depth == 0)
            return {};
        ++i;
    }
    return {};
}

bool isBundle(const fs::directory_entry& e)
{
    std::error_code ec;
    return e.is_directory(ec) && e.path().extension() == kExtension && ! e.path().stem().empty() &&
           e.path().filename().string().front() != '.';
}
} // namespace

bool extensionIs(const fs::path& path, std::string_view ext)
{
    return equalsIgnoreCase(path.extension().string(), ext);
}

std::optional<V1Bundle> v1Bundle(const fs::path& bundle)
{
    std::error_code ec;
    if (fs::exists(bundle / "manifest.cbor", ec) ||
        ! (fs::is_regular_file(bundle / "project.json", ec) || fs::is_regular_file(bundle / "meta.json", ec)))
        return std::nullopt;
    V1Bundle out;
    // project.json holds everything but the steps (patterns/): a few hundred KB.
    const auto bytes = base::os::readFile((bundle / "project.json").string(), 64 << 20);
    if (! bytes)
        return out;
    const std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    for (auto at = text.find("\"origin\""); at != std::string_view::npos; at = text.find("\"origin\"", at + 1))
    {
        auto i = at + 8;
        while (i < text.size() && std::string_view(" :\n\r\t").find(text[i]) != std::string_view::npos)
            ++i;
        if (i >= text.size() || text[i] != '{')
            continue;
        if (jsonMember(text, i, "format") != "sp16-prj")
            break;
        out.file = jsonMember(text, i, "file");
        out.contentId = jsonMember(text, i, "contentId");
        break;
    }
    return out;
}

std::optional<fs::path> stockSourceOf(const V1Bundle& v1, const std::vector<StockFile>& files)
{
    if (v1.file.empty())
        return std::nullopt;
    std::optional<fs::path> byName;
    for (const auto& f : files)
    {
        if (f.package || ! equalsIgnoreCase(f.path.filename().string(), v1.file))
            continue;
        if (v1.contentId.empty())
            return f.path;
        if (auto bytes = base::os::readFile(f.path.string(), 256 << 20);
            bytes && base::Sha256::contentId({bytes.value().data(), bytes.value().size()}) == v1.contentId)
            return f.path;
        if (! byName)
            byName = f.path; // re-saved on the stock firmware since the import: still that project
    }
    return byName;
}

std::optional<std::string_view> validateName(std::string_view name) noexcept
{
    return base::validateName(name);
}

fs::path bundleFor(const fs::path& folder, std::string_view name)
{
    return folder / (std::string(name) + std::string(kExtension));
}

std::optional<int> scenesWithContent(const fs::path& bundle)
{
    namespace store = services::store;
    const auto signatures = store::sceneSignatures(bundle);
    if (! signatures)
        return std::nullopt;
    const auto& defaults = emptyScenes();
    int n = 0;
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto i = static_cast<std::size_t>(s);
        const auto& entry = (*signatures)[i];
        if (entry == defaults[i])
            continue;
        const auto path = bundle / store::sceneChunkName(s);
        std::error_code ec;
        if (! fs::is_regular_file(fs::symlink_status(path, ec)))
            return std::nullopt;
        auto bytes = base::os::readFile(path.string(), 64u << 20);
        if (! bytes || bytes.value().size() != entry.size || store::crc32c(bytes.value()) != entry.crc)
            return std::nullopt;
        auto value = store::cbor::decode(bytes.value());
        if (! value)
            return std::nullopt;
        auto scene = std::make_unique<model::Scene>();
        store::DecodeReport report;
        store::fromCbor(value.value(), *scene, report);
        if (report.damaged || report.unknownValues)
            return std::nullopt;
        if (scenes::hasContent(*scene))
            ++n;
    }
    return n;
}

std::vector<Info> list(const fs::path& folder)
{
    std::vector<Info> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (! isBundle(*it))
            continue;
        Info info;
        info.path = it->path();
        info.name = it->path().stem().string();
        std::error_code tec;
        auto when = fs::last_write_time(it->path() / "manifest.cbor", tec);
        if (tec)
            when = fs::last_write_time(it->path(), tec);
        info.modifiedSeconds = tec ? 0 : seconds(when);
        info.scenesWithContent = scenesWithContent(it->path());
        info.v1 = v1Bundle(it->path());
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const Info& a, const Info& b) {
        return a.modifiedSeconds != b.modifiedSeconds ? a.modifiedSeconds > b.modifiedSeconds : a.name < b.name;
    });
    return out;
}

std::optional<Info> find(const fs::path& folder, std::string_view name)
{
    for (auto& i : list(folder))
        if (i.name == name)
            return i;
    return std::nullopt;
}

base::Result<fs::path> rename(const fs::path& bundle, std::string_view newName)
{
    if (const auto why = validateName(newName))
        return base::Result<fs::path>::failure(std::string(*why));
    const auto target = bundleFor(bundle.parent_path(), newName);
    std::error_code ec;
    if (target == bundle)
        return target;
    if (fs::exists(target, ec))
        return base::Result<fs::path>::failure("A project named " + std::string(newName) + " already exists");
    if (const auto whole = services::store::AtomicWriter::finish(bundle); ! whole)
        return whole.error();
    fs::rename(bundle, target, ec);
    if (ec)
        return base::Result<fs::path>::failure("Could not rename the project", ec.message());
    (void) base::os::syncRenamed(target.string()); // the stick may be pulled any moment
    (void) base::os::syncDirectory(bundle.parent_path().string());
    return target;
}

base::Result<fs::path> duplicate(const fs::path& bundle)
{
    std::error_code ec;
    if (! fs::is_directory(bundle, ec))
        return base::Result<fs::path>::failure("Project not found: " + bundle.stem().string());
    const auto folder = bundle.parent_path();
    const std::string stem = bundle.stem().string() + " COPY";
    auto target = bundleFor(folder, stem);
    for (int n = 2; fs::exists(target, ec); ++n)
        target = bundleFor(folder, stem + " " + std::to_string(n));
    if (validateName(target.stem().string()))
        return base::Result<fs::path>::failure("The copy's name would be too long");
    // Copied under another name first, then renamed: a half-copied bundle is never listed. On the medium before it is
    // reported: the stick may be pulled any moment.
    services::store::AtomicWriter copy(target);
    auto copied = copy.copyOver(bundle);
    if (copied)
        copied = copy.commitNew();
    if (! copied)
        return base::Result<fs::path>::failure("Could not duplicate the project", copied.error().detail);
    return target;
}

base::Result<void> remove(const fs::path& bundle, const fs::path& trashFolder)
{
    std::error_code ec;
    if (! fs::is_directory(bundle, ec))
        return base::Result<void>::failure("Project not found: " + bundle.stem().string());
    if (auto whole = services::store::AtomicWriter::finish(bundle); ! whole)
        return whole;
    services::library::FileOps ops(trashFolder);
    auto r = ops.trash(bundle);
    if (! r)
        return base::Result<void>::failure(r.error().message, r.error().detail);
    return {};
}

std::vector<StockFile> stockFiles(const fs::path& root)
{
    namespace sp = services::interop::sp16;
    std::vector<StockFile> out;
    // Collect packages in the project walk, including folders with no .prj beside them.
    if (auto found = sp::findStockProjects(root, sp::StockScan::ProjectBrowser))
        for (const auto& p : found.value().projects)
        {
            if (extensionIs(p, ".rsm"))
                continue;
            StockFile f;
            f.name = p.stem().string();
            f.path = p;
            std::error_code ec;
            const auto t = fs::last_write_time(p, ec);
            f.modifiedSeconds = ec ? 0 : seconds(t);
            f.package = extensionIs(p, sp::kPackageExtension);
            out.push_back(std::move(f));
        }
    return out;
}
} // namespace domain::projects
