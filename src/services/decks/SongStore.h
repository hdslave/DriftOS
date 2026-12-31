// What DriftOS knows about the songs of the DECK tracks, kept in one folder of its data so that a song has it again
// wherever it is loaded: its picture and beats (which take a minute to find) and its cues. A song is known by its id
// (SongReader.h songIdOf: its content, not its place or name).
//
//   <id>.song   text: its name and last place, length, beats and cues, a line each
//   <id>.wave   the picture: "DWV1", then 3 bytes a column (dsp/SongPeaks.h)
//
// About 25 KB a minute of music. Nothing is ever deleted here but by remove() (UTILITY's SONG DATA page).
//
// Files are written whole and renamed (store/AtomicWriter.h), on any thread, one at a time. A damaged or foreign file
// reads as nothing.
#pragma once

#include "base/Limits.h"
#include "base/Result.h"
#include "dsp/SongGrid.h"
#include "dsp/SongPeaks.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace services::decks
{
struct SongData
{
    static constexpr std::int64_t kNoCue = -1;
    std::string name {}, path {}; // its last place, as the project names it (services/library/Locations.h)
    std::int64_t frames = 0;
    double sampleRate = 0;
    bool analysed = false; // read through: `grid` and the picture are final
    dsp::BeatGrid grid {};
    std::int64_t framesPerColumn = 0; // the picture's
    std::int64_t beatOne = -1; // source frame marked by the DJ, independent of the analyser's grid
    std::int64_t cue = 0;
    std::array<std::int64_t, base::kPads> hotCues = [] {
        std::array<std::int64_t, base::kPads> none {};
        none.fill(kNoCue);
        return none;
    }();
    bool hasCues() const noexcept;
    friend bool operator== (const SongData&, const SongData&) = default;
};

class SongStore
{
public:
    explicit SongStore(std::filesystem::path folder) : folder_(std::move(folder)) {}

    std::optional<SongData> read(std::string_view song) const;
    // Its picture. False: there is none that fits; `peaks` may be filled in part, with the right columns.
    bool readWave(std::string_view song, dsp::SongPeaks& peaks) const;

    // Writes ask for their turn first, where they are ordered: one that comes after a later one's is left out.
    std::uint64_t turn() noexcept { return ++turns_; }
    // `peaks`: written once, with the first data that is `analysed`. Data that is not leaves what is known of the song's
    // picture and beats as it is: the song may be in two decks.
    base::Result<void> write(std::string_view song, const SongData& data, const dsp::SongPeaks* peaks,
                             std::uint64_t turn);

    struct Entry
    {
        std::string song; // its id
        SongData data;
        std::uint64_t bytes = 0;
    };
    std::vector<Entry> list() const; // by name
    void remove(std::string_view song);

private:
    std::filesystem::path file(std::string_view song, std::string_view extension) const; // empty: not a song's id

    const std::filesystem::path folder_;
    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> turns_ {0}; // (no lock: whoever writes holds it as long as the stick takes)
    bool tidied_ = false; // files that a power cut left half written are gone
    std::map<std::string, std::uint64_t, std::less<>> written_; // the latest turn of each song
};
} // namespace services::decks
