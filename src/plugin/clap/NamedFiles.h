// The files that a plug-in's state names: the WAVs that Foundry's drums play, and the SoundFont or SFZ instrument in
// Palette. CLAP has no way to ask for them, so the two formats are read here. Any other plug-in names none.
//
// A project can have its own copies (domain/PluginFiles.h makes them as it is saved), so that it opens complete on another
// machine:
//
//   <name>.sixteen/plugin-files/shared/Samples/Keys.sf2   of "Samples/Keys.sf2", below the folder the plug-ins share
//   <name>.sixteen/plugin-files/other/media/KICK.WAV      of "/media/KICK.WAV"
//
// A state that DriftOS keeps always names the original: an earlier version, a preset and another host understand that, and
// it stays true wherever the project's folder goes. Instance names the copy instead in what it gives the plug-in, and the
// original again in what it takes from it. So the project's copy is what plays, until the player picks the original anew.
// A copy that another project has counts as any other file.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
inline constexpr const char* kPluginFilesFolder = "plugin-files"; // in a project's bundle

bool namesFiles(std::string_view id) noexcept; // plug-in `id` can
// The names in `state` of plug-in `id`, in their order. A state that is damaged names none.
std::vector<std::string> namedFiles(std::string_view id, std::span<const std::byte> state);
// `state` with `rename` of each name. A new name that is too long for a state leaves the old one.
std::vector<std::byte> withNamedFiles(std::string_view id, std::span<const std::byte> state,
                                      const std::function<std::string(const std::string&)>& rename);

// Where the project's copy of a file is, from its bundle. {}: a name that no plug-in writes.
std::filesystem::path projectCopyOf(std::string_view name);
// The name of the file that the project's copy at `path` was made from, or `path` when that is no project's copy.
std::string originalOf(std::string_view path);

// The folder that the plug-in in the file `binary` ("": it is not installed) shares with all others: the one its Plugins
// folder is in, else the disk that the start menu names.
std::filesystem::path sharedFolderOf(std::string_view binary);

// A file as it was at some time. FAT keeps the time in steps of 2 s.
struct NamedFileStamp
{
    std::uintmax_t bytes = 0;
    std::filesystem::file_time_type changed {};
    static std::optional<NamedFileStamp> of(const std::filesystem::path& file); // nullopt: no plain file is there
    bool same(const NamedFileStamp& o) const noexcept
    {
        return bytes == o.bytes && std::chrono::abs(changed - o.changed) <= std::chrono::seconds(2);
    }
};

// The open project's copies, for all instances of a DsoRegistry. Any thread.
class ProjectFiles
{
public:
    // `bundle`: the open project's ({}: it has none yet). `same`: it is the project of before, there now.
    void setBundle(std::filesystem::path bundle, bool same);

    struct Plugin
    {
        std::string_view id;
        std::filesystem::path shared; // sharedFolderOf(its file)
    };
    using Files = std::map<std::filesystem::path, std::string>; // what a plug-in has, and its name in the states kept
    // What to give the plug-in for a state that DriftOS keeps. `files`: those that it names then.
    std::vector<std::byte> toPlugin(const Plugin& plugin, std::span<const std::byte> state, Files& files);
    // The state to keep of what the plug-in gave. A file that was not in `files`, which becomes the ones it names now, is
    // one that the player picked.
    std::vector<std::byte> fromPlugin(const Plugin& plugin, std::span<const std::byte> state, Files& files);

    // The files that the player picked, by their names in the states kept. Each comes before the project's copy, until that
    // is made of it. Only while DriftOS runs: a session that RESUME brings back has the project's copies.
    struct Picked
    {
        std::filesystem::path file;
        NamedFileStamp stamp;
        std::uint64_t number = 0; // the next pick has the next one
        bool there() const // another stick can have another file by this name
        {
            const auto now = NamedFileStamp::of(file);
            return now && now->same(stamp);
        }
    };
    using AllPicked = std::map<std::string, Picked>;
    AllPicked picked() const;
    // A save that knew of the picks in `taken` has made the project's copies of those in `done`.
    void saved(const AllPicked& taken, const std::set<std::string>& done);
    // The player picked a file in the place of one of the project's copies since the last call. That is a change to save,
    // also when the state stays the same.
    bool replacedOne() noexcept { return replaced_.exchange(false); }
    // A plug-in was given one of `files` because the project's copy was away: on a FAT disk a save moves the project's
    // files for a moment. The copy is back, and it is another file or the one given is gone.
    bool missedCopyOf(const Files& files) const;

private:
    bool has(const std::string& name) const; // the project has a copy of the file by this name
    mutable std::mutex mutex_;
    std::filesystem::path bundle_;
    bool copies_ = false;        // it has some, but for the moment that a save has them away
    std::set<std::string> away_; // names of those that were missing nevertheless
    AllPicked picked_;
    std::uint64_t picks_ = 0;
    std::atomic<bool> replaced_ {false};
};
} // namespace plugin::clap
