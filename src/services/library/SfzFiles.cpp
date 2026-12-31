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
    explicit Scan(const fs::path& sfz)
    {
        std::error_code ec;
        base_ = fs::canonical(sfz, ec).parent_path();
        const auto folder = base_.string() + "/";
        const auto at = folder.find(kSamples);
        root_ = at == std::string::npos ? folder : folder.substr(0, at + kSamples.size());
        if (! ec && read(sfz.filename().string(), 0))
            endOfSection();
    }
    std::vector<std::string> files;

private:
    // The path of what the instrument calls `name`, from its folder. "": it may not have it.
    std::string resolved(std::string name) const
    {
        std::ranges::replace(name, '\\', '/');
        if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos)
            return {};
        fs::path path;
        for (const auto& part : fs::path(name))
            if (part != ".")
                path /= part;
        const bool below = path.has_filename() && path.filename() != ".." &&
                           (base_ / path).lexically_normal().string().starts_with(root_);
        return below ? path.generic_string() : std::string {};
    }
    void add(std::string file)
    {
        if (! file.empty() && seen_.insert(file).second)
            files.push_back(std::move(file));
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
            add(resolved(folder_ + sample_));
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
                if (const auto part = resolved(expanded(line.substr(from + 1, to - from - 1))); ! part.empty())
                {
                    add(part);
                    whole_ = read(part, depth + 1) && whole_;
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
    bool read(const std::string& file, int depth)
    {
        const auto path = base_ / file;
        const auto bytes = base::os::readFile(path.string(), kMostBytes);
        std::error_code ec;
        if (! bytes)
            return ! fs::exists(path, ec);
        total_ += bytes->size();
        if (depth > kDeepest || total_ > kMostBytes)
            return false;
        std::string all(reinterpret_cast<const char*>(bytes->data()), bytes->size());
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

    fs::path base_;    // the folder of the instrument
    std::string root_; // what it may have is below this
    std::map<std::string, std::string, std::less<>> macros_;
    std::set<std::string> seen_;
    std::string section_, folder_, sample_, global_, master_, group_;
    std::size_t total_ = 0;
    bool whole_ = true;
};
} // namespace

std::vector<std::string> sfzFiles(const fs::path& sfz) { return Scan(sfz).files; }
} // namespace services::library
