// UTILITY › SYSTEM › SONG DATA: what DriftOS keeps of the DECK tracks' songs (their pictures, beats and hot cues), a row
// each, to look at and to delete (view "songData.view", commands "songData.*"; app/views/system/SongData.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens
{
inline constexpr std::string_view kSongDataScreen = "utility.songData";
inline constexpr std::string_view kSongDataView = "songData.view";
inline constexpr std::string_view kSongDataRead = "songData.read";     // reads the list again
inline constexpr std::string_view kSongDataMark = "songData.mark";     // a = a row, b = 1 selected, 0 not
inline constexpr std::string_view kSongDataMarkAll = "songData.markAll"; // a = Marks
inline constexpr std::string_view kSongDataDelete = "songData.delete"; // the data of the selected rows

struct SongDataView
{
    enum Marks : int
    {
        None,
        All,
        NotFound // the songs whose file is not there now
    };
    struct Song
    {
        std::string name;
        double seconds = 0, bpm = 0; // bpm 0: not known
        int hotCues = 0;
        std::uint64_t bytes = 0;
        bool found = false, loaded = false; // its file is there now; it is in a deck of the project
        bool marked = false;
    };
    bool ready = false; // false: still being read
    std::vector<Song> songs;
    std::uint64_t changes = 0; // counts up with every change of the above
};
} // namespace gui::screens
