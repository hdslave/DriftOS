#include "plugin/clap/NamedFiles.h"

#include "base/Names.h"
#include "base/os/Process.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <system_error>
#include <utility>

namespace plugin::clap
{
namespace fs = std::filesystem;

namespace
{
constexpr std::string_view kBundleEnd = ".sixteen/", kShared = "shared/", kOther = "other/";
constexpr std::size_t kLongestName = 1023; // in both formats
constexpr std::uint32_t kMostNames = 256;   // Foundry has far fewer drums

class Reader
{
public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}
    std::size_t at() const noexcept { return at_; }
    std::size_t left() const noexcept { return bytes_.size() - at_; }
    bool skip(std::uint64_t n) noexcept
    {
        if (n > left())
            return false;
        at_ += static_cast<std::size_t>(n);
        return true;
    }
    bool is(std::string_view tag) noexcept
    {
        return tag.size() <= left() && std::memcmp(bytes_.data() + at_, tag.data(), tag.size()) == 0 && skip(tag.size());
    }
    bool number(std::uint32_t& out, std::size_t size) noexcept // little-endian
    {
        out = 0;
        for (std::size_t i = 0; i < std::min(size, left()); ++i)
            out |= std::to_integer<std::uint32_t>(bytes_[at_ + i]) << (8 * i);
        return skip(size);
    }

private:
    std::span<const std::byte> bytes_;
    std::size_t at_ = 0;
};

struct Name // in a state: 16 bits with its length, then its bytes
{
    std::size_t at, size;
};
constexpr std::size_t kLengthBytes = 2;

// "FNDY", a version, how many values, then each one's id and value (32 bits each). Then, if a drum plays a WAV: "WAVE", a
// version, how many, then for each the drum, a zero and its name.
bool readFoundry(Reader r, std::vector<Name>& out)
{
    std::uint32_t version = 0, count = 0, length = 0;
    if (! r.is("FNDY") || ! r.number(version, 4) || ! r.number(count, 4) || ! r.skip(std::uint64_t {count} * 8))
        return false;
    if (! r.is("WAVE"))
        return true;
    if (! r.number(version, 4) || version != 1 || ! r.number(count, 4) || count > kMostNames)
        return false;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        if (! r.skip(2))
            return false;
        const auto at = r.at();
        if (! r.number(length, kLengthBytes) || ! r.skip(length))
            return false;
        out.push_back({at, length});
    }
    return true;
}

// A version (8 bits), how many values (16), each one's id (32) and value (64). Then "PL", in older states "MP", five bytes
// and the name, which is empty when it plays no file. Nothing comes after it.
bool readPalette(Reader r, std::vector<Name>& out)
{
    std::uint32_t count = 0, length = 0;
    if (! r.skip(1) || ! r.number(count, 2) || ! r.skip(std::uint64_t {count} * 12) || ! (r.is("PL") || r.is("MP")) ||
        ! r.skip(5))
        return false;
    const auto at = r.at();
    if (! r.number(length, kLengthBytes) || r.left() != length)
        return false;
    if (length > 0)
        out.push_back({at, length});
    return true;
}

struct Format
{
    std::string_view id;
    bool (*read)(Reader, std::vector<Name>&);
};
constexpr std::array kFormats {Format {"com.hdslave.foundry", readFoundry},
                               Format {"io.github.hdslave.palette", readPalette}};

std::vector<Name> namesIn(std::string_view id, std::span<const std::byte> state)
{
    std::vector<Name> out;
    const auto format = std::ranges::find(kFormats, id, &Format::id);
    if (format != kFormats.end() && ! format->read(Reader(state), out))
        out.clear();
    return out;
}

std::string textOf(std::span<const std::byte> state, const Name& name)
{
    return {reinterpret_cast<const char*>(state.data()) + name.at + kLengthBytes, name.size};
}

// What both plug-ins take for a path. They refuse a state with another one, and all its settings with it.
bool isName(std::string_view path)
{
    if (path.empty() || path.size() > kLongestName ||
        std::ranges::any_of(path, [](char c) { return static_cast<unsigned char>(c) < ' ' || c == 0x7F || c == '\\'; }))
        return false;
    for (std::size_t at = path.front() == '/' ? 1 : 0;;)
    {
        const auto end = std::min(path.find('/', at), path.size());
        const auto part = path.substr(at, end - at);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (end == path.size())
            return true;
        at = end + 1;
    }
}
} // namespace

bool namesFiles(std::string_view id) noexcept { return std::ranges::find(kFormats, id, &Format::id) != kFormats.end(); }

std::vector<std::string> namedFiles(std::string_view id, std::span<const std::byte> state)
{
    std::vector<std::string> out;
    for (const auto& name : namesIn(id, state))
        out.push_back(textOf(state, name));
    return out;
}

std::vector<std::byte> withNamedFiles(std::string_view id, std::span<const std::byte> state,
                                      const std::function<std::string(const std::string&)>& rename)
{
    std::vector<std::byte> out;
    std::size_t done = 0;
    for (const auto& name : namesIn(id, state))
    {
        const auto before = textOf(state, name);
        const auto now = rename(before);
        if (now == before || ! isName(now) || (base::isValidUtf8(before) && ! base::isValidUtf8(now)))
            continue; // Foundry takes no state with such a name
        out.insert(out.end(), state.begin() + static_cast<std::ptrdiff_t>(done),
                   state.begin() + static_cast<std::ptrdiff_t>(name.at));
        out.push_back(static_cast<std::byte>(now.size() & 0xFFu));
        out.push_back(static_cast<std::byte>(now.size() >> 8));
        const auto bytes = std::as_bytes(std::span(now.data(), now.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
        done = name.at + kLengthBytes + name.size;
    }
    out.insert(out.end(), state.begin() + static_cast<std::ptrdiff_t>(done), state.end());
    return out;
}

fs::path projectCopyOf(std::string_view name)
{
    if (! isName(name))
        return {};
    const bool whole = name.front() == '/';
    return fs::path(kPluginFilesFolder) / std::string(whole ? kOther : kShared) / std::string(name.substr(whole ? 1 : 0));
}

std::string originalOf(std::string_view path)
{
    const auto folder = std::string(kBundleEnd) + kPluginFilesFolder + "/";
    if (const auto at = path.find(folder); at != std::string_view::npos)
    {
        const auto rest = path.substr(at + folder.size());
        if (rest.starts_with(kShared) && rest.size() > kShared.size())
            return std::string(rest.substr(kShared.size()));
        if (rest.starts_with(kOther) && rest.size() > kOther.size())
            return "/" + std::string(rest.substr(kOther.size()));
    }
    return std::string(path);
}

fs::path sharedFolderOf(std::string_view binary)
{
    constexpr std::string_view kPlugins = "/plugins/";
    std::string small(binary);
    std::ranges::transform(small, small.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    if (const auto at = small.rfind(kPlugins); at != std::string::npos && small.front() == '/')
        return at == 0 ? fs::path("/") : fs::path(binary.substr(0, at));
    const auto stick = base::os::environment("BOOTMENU_STICK").value_or("");
    return stick.empty() ? fs::path("/root/data") : fs::path(stick);
}

std::optional<NamedFileStamp> NamedFileStamp::of(const fs::path& file)
{
    std::error_code ec;
    if (! fs::is_regular_file(file, ec))
        return {};
    NamedFileStamp out;
    out.bytes = fs::file_size(file, ec);
    if (! ec)
        out.changed = fs::last_write_time(file, ec);
    return ec ? std::nullopt : std::optional(out);
}

void ProjectFiles::setBundle(fs::path bundle, bool same)
{
    const std::lock_guard lock(mutex_);
    bundle_ = std::move(bundle);
    std::error_code ec;
    copies_ = ! bundle_.empty() && fs::is_directory(bundle_ / kPluginFilesFolder, ec);
    if (! same)
    {
        away_.clear();
        picked_.clear();
        pickedOne_ = false;
    }
}

ProjectFiles::AllPicked ProjectFiles::picked() const
{
    const std::lock_guard lock(mutex_);
    return picked_;
}

bool ProjectFiles::has(const std::string& name) const
{
    const auto copy = projectCopyOf(name);
    std::error_code ec;
    return ! bundle_.empty() && ! copy.empty() && fs::is_regular_file(bundle_ / copy, ec);
}

void ProjectFiles::saved(const AllPicked& taken, const std::set<std::string>& done)
{
    const std::lock_guard lock(mutex_);
    std::erase_if(picked_, [&](const auto& picked) {
        const auto it = taken.find(picked.first);
        return done.contains(picked.first) && it != taken.end() && it->second.number == picked.second.number;
    });
}

ProjectFiles::Opening::Opening(ProjectFiles* files, bool wait) : files_(files)
{
    if (files_ == nullptr)
        return;
    std::unique_lock lock(files_->gate_);
    if (wait)
        files_->gateMoved_.wait(lock, [this] { return ! files_->takenAway_; });
    missed_ = files_->takenAway_;
    if (! missed_)
        ++files_->opening_;
}

ProjectFiles::Opening::~Opening()
{
    if (files_ == nullptr || missed_)
        return;
    {
        const std::lock_guard lock(files_->gate_);
        --files_->opening_;
    }
    files_->gateMoved_.notify_all();
}

std::shared_ptr<void> ProjectFiles::takeAway()
{
    std::unique_lock lock(gate_);
    gateMoved_.wait(lock, [this] { return opening_ == 0 && ! takenAway_; });
    takenAway_ = true;
    return {this, [this](void*) {
                {
                    const std::lock_guard back(gate_);
                    takenAway_ = false;
                }
                back_ = true;
                gateMoved_.notify_all();
            }};
}

bool ProjectFiles::missedCopyOf(const Files& files, bool missed) const
{
    const std::lock_guard lock(mutex_);
    return std::ranges::any_of(files, [&](const auto& given) {
        const auto& [file, name] = given;
        const auto path = bundle_ / projectCopyOf(name);
        const auto copy = NamedFileStamp::of(path);
        if (file == path)
            return missed && copy;
        if (! away_.contains(name) || picked_.contains(name))
            return false;
        const auto now = NamedFileStamp::of(file);
        return copy && ! (now && now->same(*copy));
    });
}

std::vector<std::byte> ProjectFiles::toPlugin(const Plugin& plugin, std::span<const std::byte> state, Files& files)
{
    const std::lock_guard lock(mutex_);
    auto out = withNamedFiles(plugin.id, state, [&](const std::string& name) {
        if (const auto it = picked_.find(name); it != picked_.end() && it->second.there())
            return it->second.file == plugin.shared / name ? name : it->second.file.string();
        if (has(name))
            return (bundle_ / projectCopyOf(name)).string();
        if (copies_)
            away_.insert(name);
        return name;
    });
    files.clear();
    const auto given = namedFiles(plugin.id, out), kept = namedFiles(plugin.id, state);
    for (std::size_t i = 0; i < given.size(); ++i)
        files.emplace(plugin.shared / given[i], kept[i]); // an absolute name stays as it is
    return out;
}

std::vector<std::byte> ProjectFiles::fromPlugin(const Plugin& plugin, std::span<const std::byte> state, Files& files)
{
    Files now;
    const std::lock_guard lock(mutex_);
    auto out = withNamedFiles(plugin.id, state, [&](const std::string& path) {
        const auto file = plugin.shared / path;
        if (const auto it = files.find(file); it != files.end())
            return now.insert(*it).first->second;
        const auto original = originalOf(path);
        std::error_code ec;
        const bool ours = ! bundle_.empty() && fs::equivalent(file, bundle_ / projectCopyOf(original), ec);
        const auto& name = now.emplace(file, ours ? original : path).first->second;
        if (ours)
            picked_.erase(name);
        else if (const auto stamp = NamedFileStamp::of(file))
        {
            picked_.insert_or_assign(name, Picked {file, *stamp, ++picks_});
            pickedOne_ = true;
        }
        return name;
    });
    files = std::move(now);
    return out;
}
} // namespace plugin::clap
