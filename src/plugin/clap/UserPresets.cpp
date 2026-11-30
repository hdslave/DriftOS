#include "plugin/clap/UserPresets.h"

#include "plugin/clap/ParamsState.h"
#include "plugin/clap/StateFiles.h"

#include "base/Names.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <system_error>

namespace plugin::clap
{
namespace
{
namespace fs = std::filesystem;

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kHex[] = "0123456789abcdef";
constexpr int kMaxDepth = 32; // nesting a preset file may have (it has none: anything deeper is refused)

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

// A JSON string's content as juce's JSONFormatter::writeString writes it (UTF-8 kept, control characters escaped).
void appendEscaped(std::string& out, std::string_view s)
{
    for (const char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        switch (c)
        {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            case '\n': out += "\\n"; break;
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

// A small JSON reader for a preset file: the top-level object's "version", "pluginId" and "state" (other members are
// skipped; a member given twice: the last one, as juce's parser keeps it). Strings take JSON's escapes and juce's
// \a and \' (PR #16's parser).
class Reader
{
public:
    explicit Reader(std::string_view t) : t_(t) {}

    struct Member
    {
        enum class Kind : std::uint8_t { None, String, Integer, Other } kind = Kind::None;
        std::string text; // a string's value, an integer's digits
    };
    Member version, pluginId, state;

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
            if (c == '\0')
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
                case 'a': out += '\a'; break;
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
                    if (u == 0)
                        return false;
                    appendUtf8(out, u);
                    break;
                }
                default: out += e; break; // " \ / ' (and juce keeps any other escaped character as is)
            }
        }
        return false;
    }
    bool number(std::string& digits, bool& integer)
    {
        const std::size_t from = i_;
        if (take('-'))
            integer = false; // a preset's version is never negative
        else
            integer = true;
        while (i_ < t_.size() && std::string_view("0123456789.eE+-").find(t_[i_]) != std::string_view::npos)
        {
            if (t_[i_] < '0' || t_[i_] > '9')
                integer = false;
            ++i_;
        }
        digits.assign(t_.substr(from, i_ - from));
        return i_ > from && digits != "-";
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
            bool integer = false;
            ok = number(m.text, integer);
            if (integer)
                m.kind = Member::Kind::Integer;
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
            Member* into = ! top               ? nullptr
                           : key == "version"  ? &version
                           : key == "pluginId" ? &pluginId
                           : key == "state"    ? &state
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

    std::string_view t_;
    std::size_t i_ = 0;
};

bool asciiEqualNoCase(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t k = 0; k < a.size(); ++k)
    {
        auto x = static_cast<unsigned char>(a[k]), y = static_cast<unsigned char>(b[k]);
        if (x >= 'A' && x <= 'Z')
            x = static_cast<unsigned char>(x + ('a' - 'A'));
        if (y >= 'A' && y <= 'Z')
            y = static_cast<unsigned char>(y + ('a' - 'A'));
        if (x != y)
            return false;
    }
    return true;
}

// The preset name a file name holds ("" = not a preset file).
std::string_view nameOfFile(std::string_view file) noexcept
{
    if (file.size() <= UserPresets::kPrefix.size() + UserPresets::kExtension.size() ||
        file.substr(0, UserPresets::kPrefix.size()) != UserPresets::kPrefix ||
        file.substr(file.size() - UserPresets::kExtension.size()) != UserPresets::kExtension)
        return {};
    return file.substr(UserPresets::kPrefix.size(),
                       file.size() - UserPresets::kPrefix.size() - UserPresets::kExtension.size());
}

std::string fileOf(std::string_view name)
{
    return std::string(UserPresets::kPrefix) + std::string(name) + std::string(UserPresets::kExtension);
}

// The existing file of `name` in `dir`: the same name, else one with the ASCII case ignored; "" = none.
std::string existingFile(const std::string& dir, std::string_view name)
{
    std::error_code ec;
    if (fs::is_regular_file(dir + "/" + fileOf(name), ec))
        return dir + "/" + fileOf(name);
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string file = it->path().filename().string();
        if (asciiEqualNoCase(nameOfFile(file), name) && ! nameOfFile(file).empty() && it->is_regular_file(ec))
            return it->path().string();
    }
    return {};
}
} // namespace

std::string UserPresets::nameError(std::string_view name)
{
    if (const auto why = base::validateName(name))
        return std::string(*why);
    if (name.size() > kMaxNameBytes) // only names of long multi-byte characters reach this
        return "The name is too long";
    return {};
}

std::string UserPresets::folderOf(const std::string& pluginId) const
{
    const auto* b = reinterpret_cast<const std::byte*>(pluginId.data());
    return root_ + "/" + base::Sha256::hex(base::Sha256::of({b, pluginId.size()}));
}

std::vector<std::string> UserPresets::names(const std::string& pluginId) const
{
    std::vector<std::string> out;
    if (root_.empty())
        return out;
    std::error_code ec;
    for (fs::directory_iterator it(folderOf(pluginId), ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string file = it->path().filename().string();
        const auto name = nameOfFile(file);
        if (! name.empty() && nameError(name).empty() && it->is_regular_file(ec))
            out.emplace_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string UserPresets::pathOf(const std::string& pluginId, const std::string& name) const
{
    const std::string dir = folderOf(pluginId);
    auto found = existingFile(dir, name);
    return found.empty() ? dir + "/" + fileOf(name) : found;
}

bool UserPresets::exists(const std::string& pluginId, const std::string& name) const
{
    return ! root_.empty() && nameError(name).empty() && ! existingFile(folderOf(pluginId), name).empty();
}

base::Result<UserPresets::State> UserPresets::read(const std::string& pluginId, const std::string& name) const
{
    using R = base::Result<State>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string path = existingFile(folderOf(pluginId), name);
    if (path.empty())
        return R::failure("The preset is missing", folderOf(pluginId) + "/" + fileOf(name));
    auto bytes = base::os::readFile(path, kMaxFileBytes);
    if (! bytes)
        return R::failure("The preset could not be read", bytes.error().detail);
    const std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    auto state = decode(text, pluginId);
    if (! state)
        return R::failure(state.error().message, path);
    return state;
}

base::Result<bool> UserPresets::save(const std::string& pluginId, const std::string& name,
                                     std::span<const std::byte> state, bool replace, bool nativeState) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (pluginId.empty() || pluginId.find('\0') != std::string::npos || state.empty())
        return R::failure("The plug-in did not give a state to save", pluginId);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string dir = folderOf(pluginId);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return R::failure("Cannot create the preset folder", dir + ": " + ec.message());
    // The case-blind look-up and the rename, one writer at a time (another app on the same stick takes it too).
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    std::string path = existingFile(dir, name);
    if (! path.empty() && ! replace)
        return false;
    if (path.empty())
        path = dir + "/" + fileOf(name);
    const std::string text = encode(pluginId, state, nativeState);
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    if (auto r = writeFileAtomically(path, {b, text.size()}); ! r)
        return r.error();
    return true;
}

std::string UserPresets::encode(const std::string& pluginId, std::span<const std::byte> state, bool nativeState)
{
    // PR #16: a DynamicObject {version, pluginId, state} through juce::JSON::toString (multi-line).
    std::string out = "{\r\n  \"version\": 1,\r\n  \"pluginId\": \"";
    appendEscaped(out, pluginId);
    out += "\",\r\n  \"state\": \"";
    if (! nativeState && isParamsState(state))
        appendEscaped(out, {reinterpret_cast<const char*>(state.data()), state.size()});
    else
        out += toBase64(state);
    out += "\"\r\n}";
    return out;
}

base::Result<UserPresets::State> UserPresets::decode(std::string_view text, const std::string& pluginId)
{
    using R = base::Result<State>;
    using Kind = Reader::Member::Kind;
    Reader r(text);
    if (! r.read())
        return R::failure("The preset is damaged");
    // version: the integer 1 (PR #16: isInt() and == 1).
    const auto& v = r.version.text;
    if (r.version.kind != Kind::Integer || v.empty() || v.find_first_not_of('0') == std::string::npos ||
        v.substr(v.find_first_not_of('0')) != "1")
        return R::failure("The preset is of an unknown kind");
    if (r.pluginId.kind != Kind::String || r.pluginId.text != pluginId)
        return R::failure("The preset is for another plug-in");
    if (r.state.kind != Kind::String || r.state.text.empty())
        return R::failure("The preset is damaged");
    const std::string& s = r.state.text;
    if (s.compare(0, kParamsStatePrefix.size(), kParamsStatePrefix) == 0) // PR #16 tried this before base64
    {
        const auto* b = reinterpret_cast<const std::byte*>(s.data());
        return State {State::Format::Parameters, {b, b + s.size()}};
    }
    auto bytes = fromBase64(s);
    if (! bytes)
        return R::failure("The preset is damaged");
    return State {State::Format::Native, std::move(*bytes)};
}
} // namespace plugin::clap
