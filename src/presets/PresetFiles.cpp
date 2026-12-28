#include "presets/PresetFiles.h"

#include "base/JsonNumber.h"
#include "base/Names.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <ratio>
#include <system_error>
#include <utility>

namespace presets
{
namespace
{
namespace fs = std::filesystem;

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kHex[] = "0123456789abcdef";
constexpr int kMaxDepth = 32; // nesting a preset file may have (it has none: anything deeper is refused)

int base64Digit(char c) noexcept
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

// A JSON string's content as juce's JSONFormatter::writeString writes it (UTF-8 kept, control characters escaped).
void appendEscaped(std::string& out, std::string_view s)
{
    for (const char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        switch (c)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\n':
            out += "\\n";
            break;
        default:
            if (c < 0x20)
            {
                out += "\\u00";
                out += kHex[c >> 4];
                out += kHex[c % 16u];
            }
            else
                out += ch;
            break;
        }
    }
}

void appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80)
        out += static_cast<char>(cp);
    else if (cp < 0x800)
    {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Read the preset envelope, keeping the last value of any repeated member and skipping other members.
class Reader
{
public:
    Reader(std::string_view t, std::string_view idMember) : t_(t), idMember_(idMember) {}

    struct Member
    {
        enum class Kind : std::uint8_t
        {
            None,
            String,
            Number,
            Other
        } kind = Kind::None;
        std::string text; // a string's value or a number's spelling
    };
    Member version, id, state;

    bool read()
    {
        ws();
        if (! take('{') || ! object(0, true))
            return false;
        ws();
        return i_ == t_.size(); // nothing after the object but white space
    }

private:
    void ws() noexcept
    {
        while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r' || t_[i_] == '\n'))
            ++i_;
    }
    bool take(char c) noexcept
    {
        if (i_ < t_.size() && t_[i_] == c)
        {
            ++i_;
            return true;
        }
        return false;
    }
    int hex() noexcept
    {
        if (i_ >= t_.size())
            return -1;
        const char c = t_[i_++];
        return c >= '0' && c <= '9'   ? c - '0'
               : c >= 'a' && c <= 'f' ? c - 'a' + 10
               : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                      : -1;
    }
    bool unit(std::uint32_t& u) noexcept
    {
        u = 0;
        for (int k = 0; k < 4; ++k)
        {
            const int d = hex();
            if (d < 0)
                return false;
            u = u * 16 + static_cast<std::uint32_t>(d);
        }
        return true;
    }
    // After the opening quote.
    bool string(std::string& out)
    {
        out.clear();
        while (i_ < t_.size())
        {
            const char c = t_[i_++];
            if (c == '"')
                return true;
            if (static_cast<unsigned char>(c) < 0x20)
                return false;
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (i_ >= t_.size())
                return false;
            const char e = t_[i_++];
            switch (e)
            {
                case '"':
                case '\\':
                case '/': out += e; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u':
                {
                    std::uint32_t u = 0;
                    if (! unit(u))
                        return false;
                    if (u >= 0xDC00 && u <= 0xDFFF)
                        return false; // a low surrogate alone
                    if (u >= 0xD800 && u <= 0xDBFF)
                    {
                        std::uint32_t lo = 0;
                        if (! take('\\') || ! take('u') || ! unit(lo) || lo < 0xDC00 || lo > 0xDFFF)
                            return false;
                        u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    appendUtf8(out, u);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool literal(std::string_view word) noexcept
    {
        if (t_.substr(i_, word.size()) != word)
            return false;
        i_ += word.size();
        return true;
    }
    bool value(int depth, Member* into)
    {
        ws();
        if (i_ >= t_.size())
            return false;
        Member m;
        m.kind = Member::Kind::Other;
        const char c = t_[i_];
        bool ok = false;
        if (c == '"')
        {
            ++i_;
            ok = string(m.text);
            m.kind = Member::Kind::String;
        }
        else if (c == '{')
        {
            ++i_;
            ok = object(depth + 1, false);
        }
        else if (c == '[')
        {
            ++i_;
            ok = array(depth + 1);
        }
        else if (c == '-' || (c >= '0' && c <= '9'))
        {
            const auto number = base::jsonNumber(t_, i_);
            ok = ! number.empty();
            m.kind = Member::Kind::Number;
            if (into != nullptr)
                m.text.assign(number);
        }
        else
            ok = literal("true") || literal("false") || literal("null");
        if (ok && into != nullptr)
            *into = std::move(m);
        return ok;
    }
    bool array(int depth)
    {
        if (depth > kMaxDepth)
            return false;
        ws();
        if (take(']'))
            return true;
        for (;;)
        {
            if (! value(depth, nullptr))
                return false;
            ws();
            if (take(']'))
                return true;
            if (! take(','))
                return false;
        }
    }
    bool object(int depth, bool top)
    {
        if (depth > kMaxDepth)
            return false;
        ws();
        if (take('}'))
            return true;
        std::string key;
        for (;;)
        {
            ws();
            if (! take('"') || ! string(key))
                return false;
            ws();
            if (! take(':'))
                return false;
            Member* into = ! top              ? nullptr
                           : key == "version" ? &version
                           : key == idMember_ ? &id
                           : key == "state"   ? &state
                                              : nullptr;
            if (! value(depth, into))
                return false;
            ws();
            if (take('}'))
                return true;
            if (! take(','))
                return false;
        }
    }

    std::string_view t_, idMember_;
    std::size_t i_ = 0;
};

// The preset name a file name holds ("" = not a preset file).
std::string_view nameOfFile(std::string_view file) noexcept
{
    if (file.size() <= PresetFiles::kPrefix.size() + PresetFiles::kExtension.size() ||
        file.substr(0, PresetFiles::kPrefix.size()) != PresetFiles::kPrefix ||
        file.substr(file.size() - PresetFiles::kExtension.size()) != PresetFiles::kExtension)
        return {};
    return file.substr(PresetFiles::kPrefix.size(),
                       file.size() - PresetFiles::kPrefix.size() - PresetFiles::kExtension.size());
}

std::string fileOf(std::string_view name)
{
    return std::string(PresetFiles::kPrefix) + std::string(name) + std::string(PresetFiles::kExtension);
}

// The existing file of `name` in `dir`: the same name, else one with the ASCII case ignored; "" = none.
std::string existingFile(const std::string& dir, std::string_view name)
{
    // Use the spelling stored by the filesystem, including on FAT and case-insensitive mounts.
    std::error_code ec;
    std::string match;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string file = it->path().filename().string();
        const auto current = nameOfFile(file);
        if (current.empty() || ! base::sameName(current, name) || ! it->is_regular_file(ec))
            continue;
        if (current == name)
            return it->path().string();
        if (match.empty())
            match = it->path().string();
    }
    return match;
}

constexpr const char* kOtherFile = "That preset is not there any more: another one has its name";

// PresetFiles::Listed::file
std::string whichFile(const fs::path& path)
{
    using TwoSeconds = std::chrono::duration<long long, std::ratio<2>>; // what FAT keeps
    std::error_code ec;
    const auto written = fs::last_write_time(path, ec);
    return path.string() + '\n' +
           std::to_string(ec ? 0 : std::chrono::floor<TwoSeconds>(written.time_since_epoch()).count());
}

// A plain family names its folder itself: nothing that could leave the root or trouble FAT.
bool plainFamily(std::string_view f) noexcept
{
    if (f.empty() || f.size() > 64 || f.front() == '.')
        return false;
    return std::all_of(f.begin(), f.end(),
                       [](char c)
                       {
                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == '-' || c == '_' || c == '.';
                       });
}
} // namespace

// juce::Base64::toBase64 (RFC 4648 with '=' padding), as PR #16 wrote the state.
std::string toBase64(std::span<const std::byte> bytes)
{
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3)
    {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k)
            v = (v << 8) | (k < n ? static_cast<std::uint32_t>(bytes[i + k]) : 0u);
        out += kBase64[(v >> 18) & 63u];
        out += kBase64[(v >> 12) & 63u];
        out += n > 1 ? kBase64[(v >> 6) & 63u] : '=';
        out += n > 2 ? kBase64[v & 63u] : '=';
    }
    return out;
}

// Whole groups of four, '=' only as the padding of the last one (what juce::Base64::convertFromBase64 takes of
// what toBase64 writes).
std::optional<std::vector<std::byte>> fromBase64(std::string_view s)
{
    if (s.empty() || s.size() % 4 != 0)
        return std::nullopt;
    std::vector<std::byte> out;
    out.reserve(s.size() / 4 * 3);
    for (std::size_t i = 0; i < s.size(); i += 4)
    {
        const bool last = i + 4 == s.size();
        const int pad = last ? (s[i + 3] == '=' ? (s[i + 2] == '=' ? 2 : 1) : 0) : 0;
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 4; ++k)
        {
            const int d = k >= 4 - static_cast<std::size_t>(pad) ? 0 : base64Digit(s[i + k]);
            if (d < 0)
                return std::nullopt;
            v = (v << 6) | static_cast<std::uint32_t>(d);
        }
        if ((pad == 2 && (v & 0xffffu) != 0) || (pad == 1 && (v & 0xffu) != 0))
            return std::nullopt;
        out.push_back(static_cast<std::byte>((v >> 16) & 0xffu));
        if (pad < 2)
            out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
        if (pad < 1)
            out.push_back(static_cast<std::byte>(v & 0xffu));
    }
    return out;
}

base::Result<void> writeAtomically(const std::string& path, std::span<const std::byte> bytes)
{
    const std::string tmp = path + ".tmp"; // never ends in .preset: a reader never lists it
    if (auto r = base::os::writeFileSynced(tmp, bytes); ! r)
        return r;
    if (auto r = base::os::replaceFile(tmp, path); ! r)
    {
        std::error_code ec;
        fs::remove(tmp, ec);
        return r;
    }
    const auto dir = fs::path(path).parent_path().string();
    return base::os::syncDirectory(dir.empty() ? "." : dir);
}

std::string PresetFiles::nameError(std::string_view name)
{
    if (const auto why = base::validateName(name))
        return std::string(*why);
    if (name.size() > kMaxNameBytes) // only names of long multi-byte characters reach this
        return "The name is too long";
    return {};
}

bool PresetFiles::sameName(std::string_view a, std::string_view b) noexcept
{
    return base::sameName(a, b);
}

std::string PresetFiles::folderIn(const std::string& root, const std::string& family) const
{
    if (folder_ == Folder::Plain)
        return root + "/" + (plainFamily(family) ? family : std::string("_"));
    const auto* b = reinterpret_cast<const std::byte*>(family.data());
    return root + "/" + base::Sha256::hex(base::Sha256::of({b, family.size()}));
}

std::string PresetFiles::noFolder(const Places& at)
{
    return at.missing.empty() ? "There is no preset folder" : at.missing;
}

std::string PresetFiles::folderWith(const Places& at, const std::string& family, const std::string& name,
                                    std::string* previousId) const
{
    const auto find = [&](const std::string& id) -> std::string
    {
        if (! at.path.empty())
            if (auto dir = folderIn(at.path, id); ! existingFile(dir, name).empty())
                return dir;
        for (const auto& root : at.others)
            if (auto dir = folderIn(root, id); ! existingFile(dir, name).empty())
                return dir;
        return {};
    };
    if (auto dir = find(family); ! dir.empty())
        return dir;
    if (auto old = previous(family); ! old.empty())
        if (auto dir = find(old); ! dir.empty())
        {
            if (previousId)
                *previousId = old;
            return dir;
        }
    return at.path.empty() ? std::string {} : folderIn(at.path, family);
}

std::vector<PresetFiles::Listed> PresetFiles::listed(const std::string& family) const
{
    std::vector<Listed> out;
    const auto add = [&](const std::string& root, const std::string& id)
    {
        const auto before = static_cast<std::ptrdiff_t>(out.size());
        std::error_code ec;
        for (fs::directory_iterator it(folderIn(root, id), ec), end; ! ec && it != end; it.increment(ec))
        {
            const std::string file = it->path().filename().string();
            const auto name = nameOfFile(file);
            if (! name.empty() && nameError(name).empty() && it->is_regular_file(ec) &&
                std::none_of(out.begin(), out.begin() + before,
                             [&](const Listed& other) { return sameName(other.name, name); }))
                out.push_back({std::string(name), whichFile(it->path())});
        }
    };
    const auto at = root_.now();
    const auto listFamily = [&](const std::string& id)
    {
        if (! at.path.empty())
            add(at.path, id);
        for (const auto& other : at.others)
            add(other, id);
    };
    listFamily(family);
    if (auto old = previous(family); ! old.empty())
        listFamily(old);
    auto lower = [](std::string s)
    {
        for (auto& c : s)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c + ('a' - 'A'));
        return s;
    };
    std::sort(out.begin(), out.end(),
              [&](const Listed& a, const Listed& b)
              {
                  const auto la = lower(a.name), lb = lower(b.name);
                  return la != lb ? la < lb : a.name < b.name;
              });
    return out;
}

std::vector<std::string> PresetFiles::names(const std::string& family) const
{
    std::vector<std::string> out;
    for (auto& preset : listed(family))
        out.push_back(std::move(preset.name));
    return out;
}

std::string PresetFiles::pathOf(const std::string& family, const std::string& name) const
{
    const std::string dir = folderWith(root_.now(), family, name);
    if (dir.empty())
        return {};
    auto found = existingFile(dir, name);
    return found.empty() ? dir + "/" + fileOf(name) : found;
}

bool PresetFiles::exists(const std::string& family, const std::string& name) const
{
    if (! nameError(name).empty())
        return false;
    const auto dir = folderWith(root_.now(), family, name);
    return ! dir.empty() && ! existingFile(dir, name).empty();
}

base::Result<std::string> PresetFiles::read(const std::string& family, const std::string& name) const
{
    using R = base::Result<std::string>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    const auto at = root_.now();
    std::string old;
    const std::string dir = folderWith(at, family, name, &old);
    if (dir.empty())
        return R::failure(noFolder(at));
    const std::string path = existingFile(dir, name);
    if (path.empty())
        return R::failure("The preset is missing", dir + "/" + fileOf(name));
    auto bytes = base::os::readFile(path, kMaxFileBytes);
    if (! bytes)
        return R::failure("The preset could not be read", bytes.error().detail);
    const std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    auto payload = decode(text, old.empty() ? family : old);
    if (! payload)
        return R::failure(payload.error().message, path);
    return payload;
}

base::Result<bool> PresetFiles::save(const std::string& family, const std::string& name, std::string_view payload,
                                     bool replace, const std::string& file) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (family.empty() || family.find('\0') != std::string::npos || payload.empty())
        return R::failure("There is no state to save", family);
    const auto at = root_.now();
    if (at.path.empty())
        return R::failure(noFolder(at));
    std::string old;
    std::string dir = folderWith(at, family, name, &old);
    if (! old.empty())
    {
        // Save an edited legacy preset under the current ID. The original
        // remains usable in the old host. Never replace a concurrent save.
        const auto prior = existingFile(dir, name);
        if (! replace || prior.empty() || (! file.empty() && whichFile(prior) != file))
            return false;
        dir = folderIn(at.path, family);
        replace = false;
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return R::failure("Cannot create the preset folder", dir + ": " + ec.message());
    // The case-blind look-up and the rename, one writer at a time (another app on the same stick takes it too).
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    std::string path = existingFile(dir, name);
    if (! path.empty() && (! replace || (! file.empty() && whichFile(path) != file)))
        return false;
    if (path.empty())
        path = dir + "/" + fileOf(name);
    const std::string text = encode(family, payload);
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    if (auto r = writeAtomically(path, {b, text.size()}); ! r)
        return r.error();
    if (const auto after = root_.now(); after.path != at.path && dir == folderIn(at.path, family))
        return R::failure(noFolder(after), dir); // the place went out while it was written
    return true;
}

std::string PresetFiles::whichOf(const std::string& family, const std::string& name) const
{
    const auto dir = folderWith(root_.now(), family, name);
    const auto path = dir.empty() ? dir : existingFile(dir, name);
    return path.empty() ? path : whichFile(path);
}

bool SaveCheck::same(const PresetFiles& files, const std::string& family, const std::string& name,
                     const std::function<bool()>& holds)
{
    file_ = files.whichOf(family, name);
    return ! file_.empty() && (files.onePlace(family) || holds());
}

void SaveCheck::ask(const PresetFiles& files, const std::string& family, const std::string& name)
{
    file_ = files.whichOf(family, name);
}

base::Result<void> PresetFiles::remove(const std::string& family, const std::string& name,
                                       const std::string& file) const
{
    using R = base::Result<void>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    const auto at = root_.now();
    const std::string dir = folderWith(at, family, name);
    if (dir.empty())
        return R::failure(noFolder(at));
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    const std::string path = existingFile(dir, name);
    if (path.empty())
        return R::failure("The preset is missing", dir + "/" + fileOf(name));
    if (! file.empty() && whichFile(path) != file)
        return R::failure(kOtherFile, path);
    std::error_code ec;
    if (! fs::remove(path, ec) || ec)
        return R::failure("The preset could not be deleted", path + (ec ? ": " + ec.message() : std::string()));
    return base::os::syncDirectory(dir);
}

base::Result<bool> PresetFiles::rename(const std::string& family, const std::string& from, const std::string& to,
                                       const std::string& file) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(from); ! why.empty())
        return R::failure(why, from);
    if (auto why = nameError(to); ! why.empty())
        return R::failure(why, to);
    const auto at = root_.now();
    const std::string dir = folderWith(at, family, from);
    if (dir.empty())
        return R::failure(noFolder(at));
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    const std::string source = existingFile(dir, from);
    if (source.empty())
        return R::failure("The preset is missing", dir + "/" + fileOf(from));
    if (! file.empty() && whichFile(source) != file)
        return R::failure(kOtherFile, source);
    const std::string targetDir = folderWith(at, family, to);
    const std::string target = targetDir.empty() ? targetDir : existingFile(targetDir, to);
    if (! target.empty() && target != source)
        return false; // another preset has that name
    if (fs::path(source).filename() == fileOf(to))
        return true; // nothing to do
    const std::string destination = dir + "/" + fileOf(to);
    std::error_code ec;
    if (target.empty())
        fs::rename(source, destination, ec);
    else
    {
        // FAT may treat a case-only rename as a no-op. Move through a name outside the library.
        const std::string tmp = source + ".rename";
        if (fs::exists(tmp, ec) || ec)
            return R::failure("The preset's temporary name is in use", tmp);
        fs::rename(source, tmp, ec);
        if (! ec)
        {
            fs::rename(tmp, destination, ec);
            if (ec)
            {
                std::error_code rollback;
                fs::rename(tmp, source, rollback);
                if (rollback)
                    return R::failure("The preset could not be restored after the rename failed", tmp);
            }
        }
    }
    if (ec)
        return R::failure("The preset could not be renamed", source + ": " + ec.message());
    if (auto r = base::os::syncDirectory(dir); ! r)
        return r.error();
    return true;
}

std::string PresetFiles::encode(const std::string& family, std::string_view payload) const
{
    // PR #16: a DynamicObject {version, <id>, state} through juce::JSON::toString (multi-line).
    std::string out = "{\r\n  \"version\": 1,\r\n  \"";
    appendEscaped(out, idMember_);
    out += "\": \"";
    appendEscaped(out, family);
    out += "\",\r\n  \"state\": \"";
    appendEscaped(out, payload);
    out += "\"\r\n}";
    return out;
}

base::Result<std::string> PresetFiles::decode(std::string_view text, const std::string& family) const
{
    using R = base::Result<std::string>;
    using Kind = Reader::Member::Kind;
    Reader r(text, idMember_);
    if (! base::isValidUtf8(text) || ! r.read())
        return R::failure("The preset is damaged");
    // version: the integer 1 (PR #16: isInt() and == 1).
    if (r.version.kind != Kind::Number || r.version.text != "1")
        return R::failure("The preset is of an unknown kind");
    if (r.id.kind != Kind::String || r.id.text != family)
        return R::failure(idMember_ == "pluginId" ? "The preset is for another plug-in"
                                                  : "The preset is for another effect");
    if (r.state.kind != Kind::String || r.state.text.empty())
        return R::failure("The preset is damaged");
    return std::move(r.state.text);
}
} // namespace presets
