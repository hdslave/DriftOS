#include "services/library/SfzFiles.h"

#include "base/os/File.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
constexpr std::size_t kMostBytes = 2u << 20; // of an instrument with its parts; Palette takes no more, as with the rest
constexpr std::size_t kLongestValue = 2048, kMostMacros = 1024, kLongestHeader = 64;
constexpr int kDeepest = 6;
constexpr std::size_t kMostOpcodes = 100'000, kMostLooks = 16'384, kMostParts = 6; // Palette's too
constexpr std::string_view kSamples = "/Samples/";

bool isBlank(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool isGap(char c) { return c == ' ' || c == '\t'; } // within a line
bool isWord(char c)
{
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool isName(char c) { return isWord(c) || c == '$'; }

std::string trimmed(std::string_view s)
{
    while (! s.empty() && isBlank(s.front()))
        s.remove_prefix(1);
    while (! s.empty() && isBlank(s.back()))
        s.remove_suffix(1);
    return std::string(s);
}

std::string lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return s;
}

class Scan
{
public:
    // `direct`: "x/../a.wav" is a.wav, also when there is no x.
    Scan(const fs::path& sfz, const fs::path& other, bool direct) : direct_(direct)
    {
        std::error_code ec;
        const auto first = fs::canonical(sfz, ec);
        if (ec)
            return;
        places_.emplace_back(first);
        if (const auto real = other.empty() ? fs::path {} : fs::canonical(other, ec); ! real.empty() && ! ec)
            places_.emplace_back(real);
        if (read(first, 0))
            endOfSection();
    }
    void add(const std::string& name)
    {
        if (! name.empty() && seen_.insert(name).second)
            files.push_back(name);
    }
    bool has(const std::string& name) const
    {
        return std::ranges::any_of(places_, [&name](const Place& place) { return ! place.file(name).empty(); });
    }
    std::vector<std::string> files;
    bool wentDirect = false; // to one of them at least

private:
    struct Place
    {
        explicit Place(const fs::path& sfz) : folder(sfz.parent_path()), root(folder.string() + "/")
        {
            if (const auto at = root.find(kSamples); at != std::string::npos)
            {
                around = std::ranges::count(root.substr(at + kSamples.size()), '/');
                root.resize(at + kSamples.size());
            }
        }
        fs::path folder;           // the instrument's
        std::string root;          // what it may have is below this
        std::ptrdiff_t around = 0; // how many folders up that is
        std::map<std::string, bool> folders {}; // whether they are there: thousands of lost files share a few
        std::size_t looks = 0;

        fs::path file(const std::string& name) const
        {
            std::error_code ec;
            if (! fs::is_regular_file(folder / name, ec))
                return {};
            const auto real = fs::canonical(folder / name, ec);
            return ! ec && real.string().starts_with(root) ? real : fs::path {};
        }
        bool hasFolder(const std::string& name)
        {
            const auto [it, added] = folders.try_emplace(name, false);
            std::error_code ec;
            if (added)
            {
                ++looks;
                it->second = fs::is_directory(folder / name, ec);
            }
            return it->second;
        }
    };
    struct Found
    {
        std::string name {}; // from the instrument's folder
        fs::path file {};    // {}: it is nowhere
    };

    // Where the instrument says that `name` is. "": it may have nothing there.
    static std::string said(const Place& place, const std::string& name)
    {
        if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos)
            return {};
        fs::path path;
        for (const auto& part : fs::path(name))
            if (part != ".")
                path /= part;
        const bool below = path.has_filename() && path.filename() != ".." &&
                           (place.folder / path).lexically_normal().string().starts_with(place.root);
        return below ? path.generic_string() : std::string {};
    }
    static std::vector<std::string> partsOf(const std::string& name)
    {
        std::vector<std::string> out;
        for (std::size_t at = 0; at < name.size();)
        {
            const auto end = std::min(name.find('/', at), name.size());
            if (auto part = name.substr(at, end - at);
                ! part.empty() && part != "." && part != ".." && part.find(':') == std::string::npos)
                out.push_back(std::move(part));
            at = end + 1;
        }
        return out;
    }
    // Where the instrument says, else by the last parts of the path, as many as possible, in its folder and then in those
    // around it. A bare name only counts in its own.
    Found findIn(Place& place, const std::vector<std::string>& names)
    {
        for (const auto& name : names)
            if (auto there = said(place, name); ! there.empty())
                if (auto file = place.file(there); ! file.empty())
                    return {std::move(there), std::move(file)};
        // Only now, since a path that works is the right one. With the stroke first: "Drums../" is no folder.
        for (auto name = names.rbegin(); direct_ && name != names.rend(); ++name)
            if (const auto there = said(place, *name); ! there.empty())
                if (auto direct = fs::path(there).lexically_normal().generic_string(); direct != there)
                    if (auto file = place.file(direct); ! file.empty())
                    {
                        wentDirect = true;
                        return {std::move(direct), std::move(file)};
                    }
        for (const auto& name : names)
        {
            const auto parts = partsOf(name);
            for (auto first = parts.size() - std::min(parts.size(), kMostParts); first < parts.size(); ++first)
            {
                std::string there = parts[first];
                for (auto i = first + 1; i < parts.size(); ++i)
                    there += "/" + parts[i];
                const auto most = first + 1 < parts.size() ? place.around : 0;
                for (std::ptrdiff_t up = 0; up <= most && place.looks < kMostLooks; ++up, there.insert(0, "../"))
                {
                    if (! place.hasFolder(fs::path(there).parent_path().generic_string()))
                        continue;
                    ++place.looks;
                    if (auto file = place.file(there);
                        ! file.empty() && std::ranges::find(reading_, file) == reading_.end()) // no part has itself
                        return {std::move(there), std::move(file)};
                }
            }
        }
        return {};
    }
    // `before` is a folder, often without its last stroke.
    Found find(const std::string& before, const std::string& name)
    {
        std::vector<std::string> names {before + name};
        if (! before.empty() && before.back() != '/' && before.back() != '\\')
            names.push_back(before + "/" + name);
        for (auto& text : names)
            std::ranges::replace(text, '\\', '/');
        for (auto& place : places_)
            if (auto found = findIn(place, names); ! found.file.empty())
                return found;
        if (auto there = said(places_.front(), names.front()); ! there.empty())
            return {std::move(there)};
        const auto parts = partsOf(names.front());
        return {parts.empty() ? std::string {} : parts.back()};
    }

    // Each $name in `text`, by the longest one that is defined.
    std::string expanded(std::string_view text) const
    {
        std::string out;
        for (std::size_t i = 0; i < text.size() && out.size() < kLongestValue;)
        {
            std::size_t n = 1;
            while (text[i] == '$' && i + n < text.size() && isWord(text[i + n]))
                ++n;
            auto macro = macros_.end();
            while (n > 1 && (macro = macros_.find(text.substr(i, n))) == macros_.end())
                --n;
            if (n > 1)
                out += macro->second;
            else
                out += text[i];
            i += n;
        }
        return out;
    }

    // A header: what the section before it plays is known, and the new one starts with what is around it.
    void header(const std::string& name)
    {
        endOfSection();
        if (section_ == "global")
            global_ = master_ = group_ = sample_;
        else if (section_ == "master")
            master_ = group_ = sample_;
        else if (section_ == "group")
            group_ = sample_;
        section_ = name;
        if (name == "global")
            sample_.clear();
        else if (name == "master")
            sample_ = global_;
        else if (name == "group")
            sample_ = master_;
        else if (name == "region")
            sample_ = group_;
        else if (name == "control")
            folder_.clear();
    }
    void endOfSection()
    {
        if (section_ == "region" && ! sample_.empty() && sample_.front() != '*') // "*sine" is made, not read
            if (asked_.emplace(folder_, sample_).second)
                add(find(folder_, sample_).name);
    }
    void opcode(const std::string& name, std::string value)
    {
        if (section_ == "control" && name == "default_path")
            folder_ = std::move(value);
        else if (name == "sample")
            sample_ = std::move(value);
    }

    // `line` from its "#" on. How much of it was read.
    std::size_t directive(std::string_view line, int depth)
    {
        if (line.starts_with("#include"))
        {
            const auto from = line.find('"'), to = line.rfind('"');
            if (from != std::string_view::npos && from < to)
            {
                const auto part = find({}, expanded(line.substr(from + 1, to - from - 1)));
                add(part.name);
                whole_ = (part.file.empty() || read(part.file, depth + 1)) && whole_;
            }
        }
        else if (line.starts_with("#define"))
        {
            const auto word = [&line](std::size_t& at) {
                while (at < line.size() && isGap(line[at]))
                    ++at;
                const auto from = at;
                while (at < line.size() && ! isGap(line[at]))
                    ++at;
                return line.substr(from, at - from);
            };
            std::size_t at = std::string_view("#define").size();
            const auto name = word(at);
            const auto value = word(at);
            if (! name.starts_with('$') || value.empty() || macros_.size() == kMostMacros)
                return line.size();
            macros_.insert_or_assign(std::string(name), expanded(value));
            return at; // another opcode can follow
        }
        return line.size();
    }

    // Where the value ends that starts at `at`. The name of a file can have spaces: it ends where another opcode begins.
    static std::size_t endOfValue(std::string_view text, std::size_t at, bool file)
    {
        const auto past = [&text](std::size_t i, auto is) {
            while (i < text.size() && text[i] != '\n' && is(text[i]))
                ++i;
            return i;
        };
        while (at < text.size() && text[at] != '<' && text[at] != '\n' && ! text.substr(at).starts_with("//"))
        {
            if (! isBlank(text[at]))
            {
                ++at;
                continue;
            }
            const auto next = past(at, isBlank);
            const auto after = past(past(next, isName), isBlank);
            if (! file || text.substr(next).starts_with("/*") || (after < text.size() && text[after] == '='))
                return at;
            at = next;
        }
        return at;
    }

    // The instrument, or a part of it. False: it is one that no player reads to its end.
    bool read(const fs::path& file, int depth)
    {
        const auto bytes = base::os::readFile(file.string(), kMostBytes);
        std::error_code ec;
        if (! bytes)
            return ! fs::exists(file, ec);
        total_ += bytes->size();
        if (depth > kDeepest || total_ > kMostBytes)
            return false;
        reading_.push_back(file);
        const bool whole = scan(bytes.value(), depth);
        reading_.pop_back();
        return whole;
    }
    bool scan(const std::vector<std::byte>& bytes, int depth)
    {
        std::string all(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        std::ranges::replace(all, '\r', '\n'); // old Mac files end a line with it alone
        const std::string_view text(all);
        const auto lineEnd = [&text](std::size_t at) { return std::min(text.find('\n', at), text.size()); };
        for (std::size_t at = 0; at < text.size() && whole_;)
        {
            store::Pace::step();
            const auto rest = text.substr(at);
            if (isBlank(rest.front()))
                ++at;
            else if (rest.starts_with("//"))
                at = lineEnd(at);
            else if (rest.starts_with("/*"))
            {
                const auto end = rest.find("*/", 2);
                at = end == std::string_view::npos ? text.size() : at + end + 2;
            }
            else if (rest.front() == '#')
                at += directive(text.substr(at, lineEnd(at) - at), depth);
            else if (++opcodes_ >= kMostOpcodes)
                whole_ = false;
            else if (rest.front() == '<')
            {
                const auto end = rest.find('>');
                const bool closed = end < kLongestHeader;
                if (closed)
                    header(lower(trimmed(rest.substr(1, end - 1))));
                at += closed ? end + 1 : 1;
            }
            else
                at = assignment(text, at);
        }
        return whole_;
    }
    std::size_t assignment(std::string_view text, std::size_t at)
    {
        const auto skipGaps = [&] {
            while (at < text.size() && isGap(text[at]))
                ++at;
        };
        const auto from = at;
        while (at < text.size() && isName(text[at]))
            ++at;
        const auto name = lower(expanded(text.substr(from, at - from)));
        const bool stray = at == from;
        skipGaps();
        if (name.empty() || at == text.size() || text[at] != '=')
            return stray ? from + 1 : at;
        ++at;
        skipGaps();
        const auto quote = text.substr(at).starts_with('"') ? text.find('"', at + 1) : std::string_view::npos;
        const bool quoted = quote != std::string_view::npos;
        const bool file = name == "sample" || name == "default_path";
        const auto end = quoted ? quote : endOfValue(text, at, file);
        if (quoted)
            ++at;
        if (file)
            if (auto value = trimmed(expanded(text.substr(at, end - at))); ! value.empty() || name == "default_path")
                opcode(name, std::move(value));
        return end + (quoted ? 1 : 0);
    }

    std::vector<Place> places_;
    std::vector<fs::path> reading_;
    std::set<std::pair<std::string, std::string>> asked_; // samples, each with the default_path before it
    std::map<std::string, std::string, std::less<>> macros_;
    std::set<std::string> seen_;
    std::string section_, folder_, sample_, global_, master_, group_;
    std::size_t total_ = 0, opcodes_ = 0;
    bool whole_ = true, direct_;
};
} // namespace

std::vector<std::string> sfzFiles(const fs::path& sfz, const fs::path& other)
{
    Scan scan(sfz, other, true);
    if (scan.wentDirect) // Palette 0.1.0 does not, and can find another file by the last parts of the path: that one too
    {
        const Scan before(sfz, other, false);
        for (const auto& name : before.files)
            if (scan.has(name))
                scan.add(name);
    }
    return std::move(scan.files);
}
} // namespace services::library
