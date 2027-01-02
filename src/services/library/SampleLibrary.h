// The sample library's folder tree for BROWSE (LIB-001…003, LIB-010, LIB-014; ported from v1
// services/library/SampleLibrary without JUCE): the library root plus extra locations shown as one tree, listings and
// search on a worker. Alias paths name every node (the same strings a SampleRef::path holds, Locations.h):
//
//   ""                          the tree root: one folder per location, in order (library first)
//   "$Lib/Samples/Drums"        the library root's folders (only its audio folders are browsable: Samples/,
//                               RenderedAudio/, Recordings/)
//   "$Ext:<name>/…"             an added or removable location (a USB stick, the unit's internal stock disk)
//
// Listing drops names starting with '.' and non-audio files (LIB-003, LIB-010), lists folders first, sorts by natural
// order without case; length / channels / rate come from the file header only (AudioFile.h), BPM / bars from the stock
// "<file>.dat" sidecar (looked up only when the folder holds one). A symbolic link to a file is listed, one to a folder
// is not followed (no loops). Budget: 10,000 entries ≤ 300 ms on the A9.
//
// Which removable volumes exist is the platform's knowledge (hal storage: mount points never reach services/); the
// composition root passes them in with setRemovable(). File operations (copy / move / rename / trash) live
// separately (FileOps.h). Message thread API; list() / search() run on Workers.
#pragma once

#include "base/Result.h"
#include "services/library/Locations.h"
#include "services/library/Workers.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace services::library
{
enum class SortOrder : std::uint8_t
{
    AToZ,
    ZToA
}; // browse.sort (UI-312); folders always first

struct Location
{
    std::string alias; // "$Lib", "$Ext:<name>" (LIB-002)
    std::filesystem::path root;
    std::string name;      // shown in the tree root ("" = derived from the alias)
    bool removable = false;
    bool readOnly = false; // the stock firmware's tree, a stick's TORAIZ folder (UI-315)
    // SampleRoots::olderExternals. "$Lib": olderLibraries, which are listed and searched with the root.
    std::vector<std::filesystem::path> olderRoots {};
    std::vector<std::string_view> notSearched {}; // folders of the root with none of the user's audio (literals)
};

// Ordinary BROWSE lists audio. A plug-in picker can also ask for instrument
// definitions, which only the plug-in can validate and load.
struct BrowseFiles
{
    bool audio = true;
    bool sf2 = false;
    bool sfz = false;

    bool instrument(std::string_view name) const noexcept;
    bool includes(std::string_view name) const noexcept;
};

struct Entry
{
    std::string name;
    bool folder = false;
    std::int64_t frames = 0; // 0 for folders and unreadable files
    int channels = 0;
    double rate = 0;
    double bpm = 0, bars = 0; // the stock sidecar's (0 = none)
    bool removable = false;
    std::string aliasPath; // "$Lib/Samples/kick.wav" — what a load stores as SampleRef::path
    std::filesystem::path file;
    std::vector<std::filesystem::path> older {}; // a library folder's other places (Location::olderRoots)
    bool instrument = false;
    bool readable = true; // false: an audio name whose header does not parse (shown, never loaded)
};

class SampleLibrary
{
public:
    static constexpr std::size_t kMaxSearchResults = 2000;
    static constexpr int kMaxSearchDepth = 32;
    static constexpr const char* kLayout[] = {"Projects", "Samples", "RenderedAudio", "Recordings", "Scenes", "System"};
    static constexpr const char* kAudioFolders[] = {"Samples", "RenderedAudio", "Recordings"};

    explicit SampleLibrary(Workers& workers) : workers_(workers) {}

    // LIB-001: creates the layout folders under `root` and makes it the "$Lib" location. `userFoldersElsewhere`: new
    // projects and samples go to folders of the stick's root, so only System is created here. A second, empty Projects
    // or Samples would only confuse. Folders that an earlier version filled keep working.
    base::Result<void> setRoot(const std::filesystem::path& root, bool userFoldersElsewhere = false,
                               std::vector<std::filesystem::path> older = {});
    const std::filesystem::path& root() const noexcept { return root_; }

    std::span<const Location> locations() const noexcept { return locations_; }
    void addLocation(Location); // LIB-002; replaces one with the same alias
    void removeLocation(std::string_view alias);
    // The platform's current removable volumes: replaces every removable location (true when the list changed).
    bool setRemovable(std::vector<Location> volumes);
    const Location* findLocation(std::string_view alias) const noexcept;

    // Alias path ↔ file (refuses "..", absolute rests and unknown aliases).
    std::optional<std::filesystem::path> resolve(std::string_view aliasPath) const;
    std::optional<std::string> aliasPathOf(const std::filesystem::path&) const;
    // The roots for sample resolution ($Lib and every $Ext:<name>; the bundle is the open project's, set by the
    // caller).
    SampleRoots roots() const;
    // A nested sample folder uses its own access rules, even when the surrounding volume can be browsed.
    bool isReadOnly(const std::filesystem::path& f) const;

    // Listing / search on a worker; `done` runs on the message thread.
    void list(std::string aliasPath, SortOrder, std::function<void(std::vector<Entry>)> done);
    void search(std::string text, std::function<void(std::vector<Entry>)> done); // LIB-014, all locations
    // The same work, synchronously (worker threads, tests, bench).
    std::vector<Entry> listNow(std::string_view aliasPath, SortOrder sort) const
    {
        return listIn(locations_, aliasPath, sort);
    }
    std::vector<Entry> searchNow(std::string_view text, std::size_t maxResults = kMaxSearchResults) const
    {
        return searchIn(locations_, text, maxResults);
    }

    // Count exactly the visible direct children without probing audio headers or sorting. `older`: Entry::older.
    static std::optional<std::size_t> countChildren(const std::filesystem::path&, bool libraryRoot,
                                                    std::span<const std::filesystem::path> older = {},
                                                    BrowseFiles files = {});
    // With sortedNames, only probe and return those filenames (bookmarks on a large volume).
    static std::vector<Entry> listIn(const std::vector<Location>&, std::string_view aliasPath, SortOrder,
                                     std::stop_token stop = {}, BrowseFiles files = {},
                                     std::span<const std::string_view> sortedNames = {});
    static std::vector<Entry> searchIn(const std::vector<Location>&, std::string_view text, std::size_t maxResults,
                                       std::stop_token stop = {}, BrowseFiles files = {});

private:
    Workers& workers_;
    std::filesystem::path root_;
    std::vector<Location> locations_;
};

void sortEntries(std::vector<Entry>&, SortOrder);
// Natural order without case: "kick 2" < "kick 10" < "Kick 11". Negative / 0 / positive.
int compareNatural(std::string_view a, std::string_view b) noexcept;
} // namespace services::library
