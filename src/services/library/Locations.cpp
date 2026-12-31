// Sample path aliases and their resolution (Locations.h).
#include "services/library/Locations.h"

#include "base/Sha256.h"
#include "base/StickFolders.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <system_error>
#include <vector>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
// `rel` (validated) below `root`, one component at a time (never re-parsed as a native path).
fs::path child(const fs::path& root, std::string_view rel)
{
    fs::path p = root;
    std::size_t start = 0;
    while (start <= rel.size())
    {
        const auto end = rel.find('/', start);
        p /= std::string(rel.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    return p;
}

// `file` relative to `root` as '/'-separated components, when it lies strictly below it.
std::optional<std::string> below(const fs::path& file, const fs::path& root)
{
    if (root.empty())
        return std::nullopt;
    const fs::path f = file.lexically_normal(), r = root.lexically_normal();
    auto fi = f.begin();
    for (auto ri = r.begin(); ri != r.end(); ++ri, ++fi)
    {
        if (ri->empty()) // a trailing separator of the root
            continue;
        if (fi == f.end() || *fi != *ri)
            return std::nullopt;
    }
    std::string rel;
    for (; fi != f.end(); ++fi)
    {
        if (fi->empty())
            continue;
        if (! rel.empty())
            rel += '/';
        rel += fi->string();
    }
    if (! safeRelativePath(rel))
        return std::nullopt;
    return rel;
}
} // namespace

bool safeRelativePath(std::string_view rel) noexcept
{
    if (rel.empty() || rel.front() == '/')
        return false;
    std::size_t start = 0;
    while (start <= rel.size())
    {
        const auto end = rel.find('/', start);
        const auto part = rel.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (part.empty() || part == "." || part == ".." || part.find('\\') != std::string_view::npos ||
            part.find('\0') != std::string_view::npos)
            return false;
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    return true;
}

SampleLocation splitLocation(std::string_view s)
{
    const auto prefixed = [&](std::string_view prefix, LocationKind kind) -> std::optional<SampleLocation>
    {
        if (s.size() <= prefix.size() + 1 || s.substr(0, prefix.size()) != prefix || s[prefix.size()] != '/')
            return std::nullopt;
        return SampleLocation {kind, {}, std::string(s.substr(prefix.size() + 1))};
    };
    if (auto lib = prefixed(kLibPrefix, LocationKind::Library))
        return *lib;
    if (auto bundle = prefixed(kBundlePrefix, LocationKind::Bundle))
        return *bundle;
    if (s.substr(0, kExtPrefix.size()) == kExtPrefix)
    {
        const auto slash = s.find('/', kExtPrefix.size());
        if (slash != std::string_view::npos && slash > kExtPrefix.size() && slash + 1 < s.size())
            return {LocationKind::External, std::string(s.substr(kExtPrefix.size(), slash - kExtPrefix.size())),
                    std::string(s.substr(slash + 1))};
    }
    return {LocationKind::Absolute, {}, std::string(s)};
}

std::string joinLocation(const SampleLocation& l)
{
    switch (l.kind)
    {
    case LocationKind::Library:
        return std::string(kLibPrefix) + "/" + l.path;
    case LocationKind::Bundle:
        return std::string(kBundlePrefix) + "/" + l.path;
    case LocationKind::External:
        return std::string(kExtPrefix) + l.volume + "/" + l.path;
    case LocationKind::Absolute:
        break;
    }
    return l.path;
}

namespace
{
// `rel` below `root`, else below the first of `older` that has it.
fs::path childOf(const fs::path& root, const std::vector<fs::path>& older, std::string_view rel)
{
    auto file = child(root, rel);
    std::error_code ec;
    if (! older.empty() && ! fs::exists(file, ec))
        for (const auto& folder : older)
            if (auto there = child(folder, rel); fs::exists(there, ec))
                return there;
    return file;
}

// Where the start menu puts what a program kept for itself in a folder of its own. A project can name a sample there by
// its stick and folder, like any other. Empty: `rel` is not in such a folder.
std::string movedData(std::string_view rel)
{
    for (const auto before : {base::stick::kDataOld, base::stick::kDataOldest})
        if (rel.starts_with(before) && rel.substr(before.size()).starts_with('/'))
            return std::string(base::stick::kData).append(rel.substr(before.size()));
    return {};
}
} // namespace

std::optional<fs::path> resolveLocation(const SampleLocation& l, const SampleRoots& roots)
{
    switch (l.kind)
    {
    case LocationKind::Library:
        if (roots.library.empty() || ! safeRelativePath(l.path))
            return std::nullopt;
        return childOf(roots.library, roots.olderLibraries, l.path);
    case LocationKind::Bundle:
        if (roots.bundle.empty() || ! safeRelativePath(l.path))
            return std::nullopt;
        return child(roots.bundle / std::string(kBundleSamplesFolder), l.path);
    case LocationKind::External:
    {
        const auto it = roots.externals.find(l.volume);
        if (it == roots.externals.end() || it->second.empty() || ! safeRelativePath(l.path))
            return std::nullopt;
        const auto older = roots.olderExternals.find(l.volume);
        const auto look = [&](std::string_view rel)
        {
            return older == roots.olderExternals.end() ? child(it->second, rel) : childOf(it->second, older->second, rel);
        };
        auto file = look(l.path);
        std::error_code ec;
        if (const auto moved = movedData(l.path); ! moved.empty() && ! fs::exists(file, ec))
            if (auto there = look(moved); fs::exists(there, ec))
                return there;
        return file;
    }
    case LocationKind::Absolute:
        if (l.path.empty() || l.path.find('\0') != std::string::npos || ! fs::path(l.path).is_absolute())
            return std::nullopt;
        return fs::path(l.path);
    }
    return std::nullopt;
}

std::string modelPathOf(const fs::path& file, const SampleRoots& roots)
{
    struct Candidate
    {
        LocationKind kind;
        std::string volume;
        fs::path root;
    };
    std::vector<Candidate> candidates {{LocationKind::Library, {}, roots.library}};
    for (const auto& root : roots.olderLibraries) // unless a newer folder has another file there
        if (const auto rel = below(file, root);
            rel && resolveLocation({LocationKind::Library, {}, *rel}, roots) == file.lexically_normal())
            candidates.push_back({LocationKind::Library, {}, root});
    if (! roots.bundle.empty())
        candidates.push_back({LocationKind::Bundle, {}, roots.bundle / std::string(kBundleSamplesFolder)});
    for (const auto& [name, root] : roots.externals)
        if (! name.empty() && name.find('/') == std::string::npos)
            candidates.push_back({LocationKind::External, name, root});
    std::optional<SampleLocation> best;
    std::size_t bestDepth = 0;
    for (const auto& c : candidates)
    {
        const auto rel = below(file, c.root);
        if (! rel)
            continue;
        const auto depth = static_cast<std::size_t>(std::distance(c.root.begin(), c.root.end()));
        if (! best || depth > bestDepth)
            best = SampleLocation {c.kind, c.volume, *rel}, bestDepth = depth;
    }
    return best ? joinLocation(*best) : file.lexically_normal().string();
}

bool isShortName(std::string_view name)
{
    const auto dot = std::min(name.find('.'), name.size());
    const auto stem = name.substr(0, dot), extension = name.substr(std::min(dot + 1, name.size()));
    const auto tilde = stem.rfind('~');
    return stem.size() <= 8 && extension.size() <= 3 && extension.find('.') == std::string_view::npos &&
           tilde != std::string_view::npos && tilde + 1 < stem.size() &&
           stem.find_first_not_of("0123456789", tilde + 1) == std::string_view::npos;
}

bool hasShortName(const fs::path& relative)
{
    return std::any_of(relative.begin(), relative.end(), [](const auto& part) { return isShortName(part.string()); });
}

std::string safeFileName(std::string_view name)
{
    std::string s;
    s.reserve(name.size());
    for (const char ch : name)
    {
        const auto c = static_cast<unsigned char>(ch);
        const bool bad = c < 0x20 || c == 0x7f || std::strchr("<>:\"/\\|?*", ch) != nullptr;
        s.push_back(bad ? '_' : ch);
    }
    while (! s.empty() && (s.front() == ' ' || s.front() == '.'))
        s.erase(s.begin());
    while (! s.empty() && (s.back() == ' ' || s.back() == '.'))
        s.pop_back();
    constexpr std::size_t kMax = 64;
    if (s.size() > kMax)
    {
        const auto dot = s.rfind('.');
        std::string ext = dot != std::string::npos && s.size() - dot <= 8 ? s.substr(dot) : std::string();
        auto keep = kMax - ext.size();
        while (keep > 0 && (static_cast<unsigned char>(s[keep]) & 0xC0) == 0x80) // never split a UTF-8 sequence
            --keep;
        s = s.substr(0, keep) + ext;
    }
    return s.empty() ? std::string("sample") : s;
}

base::Result<std::string> contentIdOfFile(const fs::path& file, const std::function<bool()>& cancelled)
{
    std::ifstream in(file, std::ios::binary);
    if (! in)
        return base::Error {"Sample file not found", file.string()};
    base::Sha256 sha;
    std::vector<char> buf(256 * 1024);
    while (in)
    {
        if (cancelled && cancelled())
            return base::Error {"Cancelled", file.string()};
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto got = in.gcount();
        if (got > 0)
            sha.update(std::as_bytes(std::span(buf.data(), static_cast<std::size_t>(got))));
    }
    if (in.bad())
        return base::Error {"Cannot read the sample file", file.string()};
    return "sha256:" + base::Sha256::hex(sha.finish());
}
} // namespace services::library
