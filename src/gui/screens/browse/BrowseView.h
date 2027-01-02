// What BROWSE shows of the sample library (LIB-001…018, UI-310…315; v1 ui/screens/browse/BrowseSource.h, which the
// screen drove itself): view "browse" — the library tree of the selected track as the domain's library adapter keeps
// it (locations, opened folders, search results), flattened in display order. The screen keeps the focus and scroll
// and asks for changes with UiCommands (browse/Commands.md). Null: "Library not available".
#pragma once

#include "gui/widgets/ListTable.h"

#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kBrowseBy = "BROWSE BY";
inline constexpr std::string_view kBrowseFolders = "FOLDERS";
inline constexpr std::string_view kBrowseSearch = "SEARCH";

// The filter value identifies the selected row even when several filters use the same search text.
inline constexpr std::string_view kBrowseFilters[] = {
    kBrowseFolders, kBrowseSearch, "FAVORITES", "RECENT", "MATCH PROJECT BPM", "MATCH BPM + KEY",
    "DRUMS", "BASS", "LOOPS", "VOCALS"};
inline constexpr std::string_view kBrowseShort[] = {
    kBrowseFolders, kBrowseSearch, "FAVORITES", "RECENT", "BPM", "BPM + KEY", "DRUMS", "BASS", "LOOPS", "VOCALS"};
inline constexpr int kLastFilter = static_cast<int>(std::size(kBrowseFilters)) - 1;
static_assert(std::size(kBrowseShort) == std::size(kBrowseFilters));

struct BrowseRowInfo // per row, beside the drawn TreeRowModel
{
    bool loadable = false;  // a file that can be loaded (not a folder, not "Empty" / a message)
    float seconds = 0;      // the file's length (INFO), 0 = none
    bool otherType = false; // choosing for a plug-in: a file of a type it does not read
    bool instrument = false; // no audio preview or sample editing
};

struct BrowseView
{
    std::span<const TreeRowModel> rows {};  // the tree, flattened (an empty folder holds one "Empty" row)
    std::span<const BrowseRowInfo> info {}; // same length as rows
    std::string_view title {};              // empty for FOLDERS, e.g. `SEARCH: "kick"` for results
    std::string_view onlyTypes {};          // choosing for a plug-in: what a file of another type answers
    std::string_view freeSpace {};          // "1.0 GB FREE" of the focused row's location (LIB-004)
    std::function<std::string_view(int)> folderCount {};
    bool instrumentsOnly = false;
    bool canTrash = false;
    bool canRename = false;
    bool assignedEmpty = true;              // the selected track has no sample (ASSIGNED SAMPLE, UNLOAD disabled)
    bool previewing = false;                // the focused file plays (▶ PREVIEW)
    float loading = -1;                     // the load's progress 0–1, < 0 none
    int loadingRow = -1;
    int focusRow = -1;          // a row the domain asks the screen to focus (entry, ASSIGNED SAMPLE: LIB-018)
    std::uint32_t focusSerial = 0; // bumps with every focusRow request
};
} // namespace gui::screens
