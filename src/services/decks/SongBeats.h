// Finds a DECK track's tempo, beats and downbeats (dsp/SongGrid.h) from the band levels its picture is made of
// (SongScan), a column at a time while the song is read in the background. The first answer comes after kFirstSeconds of
// the song, updates after a third more (half past the first minute with a pulse) and at the end.
//
// It takes the song to keep one tempo and to have four beats in a bar, as most music for DJs does:
//   1. every column gives the rise of each band's level (the hits);
//   2. how well the rises repeat after one to four beats gives a length to about half a percent: the beat's or a
//      multiple of it;
//   3. the rises' spectrum around that tempo gives it to about a hundredth of a BPM over a whole song. A whole number
//      as close as that is taken instead;
//   4. the song is laid over one bar of each tempo that this may stand for, kMinBpm … kMaxBpm. Every place in it is
//      judged by how far what is heard on the sixteenths from there on is what drums play in a bar. The best one tells
//      the tempo from its double and its half, the beat from what lies between, and mostly the bar's first beat;
//   5. for that last one it also counts where parts of the song begin. Only the final answer places the cues.
// A song whose rises do not repeat, or whose beats drift apart from one steady tempo, gets no grid.
//
// The worker paces the analysis in small pieces so it can refill the players between them.
// One thread; no allocation after the constructor, and nothing is freed before release().
#pragma once

#include "dsp/SongGrid.h"
#include "services/decks/SongMarkers.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace services::decks
{
class SongBeats
{
public:
    static constexpr double kMinBpm = 70.0, kMaxBpm = 180.0; // lint-ok: as AUDIO INPUT BPM's
    static constexpr double kFirstSeconds = 8.0;
    static constexpr double kMostSeconds = 600.0; // what it listens to of a longer song

    struct Levels // RMS of a column, full scale = 1
    {
        float low = 0, mid = 0, high = 0;
    };

    enum class Mode { Grid, TempoOnly };
    SongBeats(dsp::SongGrid& grid, std::int64_t columns, std::int64_t framesPerColumn, double sampleRate,
              Mode mode = Mode::Grid);
    // Browser excerpt only. Zero unless there is a regular train of isolated attacks.
    double isolatedBpm() const noexcept;

    SongMarkers markers() const noexcept { return markers_; } // after finish(), survives release()

    void add(const Levels& column) noexcept; // the song's columns in order, from its first one
    void finish() noexcept;                  // no more come
    void release() noexcept; // … and its memory is given back, more than half a megabyte

private:
    static constexpr int kLags = 512;
    static constexpr int kBarBins = 192; // a bar's: 48 a beat, 12 a sixteenth
    static constexpr int kPerBeat = kBarBins / dsp::BeatGrid::kBar;
    static constexpr int kMostTried = 5;  // tempos
    static constexpr std::size_t kParts = 3; // of the spectrum: at the beat, its half and its quarter
    static constexpr std::size_t kBlock = 128, kMostBlocks = 640; // columns added up for the spectrum
    static constexpr int kMostSteps = 400; // both ways from the tempo as first told
    struct alignas(4) Codes // of the lows, mids and highs: roots, so that a byte does
    {
        std::array<std::uint8_t, 4> v {};
    };
    struct Column
    {
        Codes rise, level;
    };
    struct Tempo
    {
        double beat = 0; // columns
        bool steady = false; // the beats of the song's parts lie on one line
    };
    struct alignas(16) Beat
    {
        std::array<float, 4> rise {}, level {};
        bool attackAbove(float fraction) const noexcept
        {
            for (std::size_t k = 0; k < 3; ++k)
                if (rise[k] > fraction * level[k] + 0.0001f)
                    return true;
            return false;
        }
    };

    void answer() noexcept;
    // The length between these that repeats best, in columns; 0 = none does.
    double coarse(double shortest, double longest) const noexcept;
    void sum(double beat) noexcept; // the rises' spectrum around such a beat, block by block, up to the last column
    Tempo fine() noexcept;
    struct Bar // the whole song laid over one bar
    {
        double beat = 0; // columns
        alignas(16) std::array<std::array<std::uint32_t, 4>, static_cast<std::size_t>(kBarBins)> sums {}; // of the rises
        std::array<std::uint32_t, static_cast<std::size_t>(kBarBins)> counts {};
        std::uint32_t at = 0, step = 0;
        std::size_t laid = 0; // columns already folded at this exact fixed-point step
    };
    struct Found
    {
        double beat = 0;  // columns
        double first = 0; // beats from the song's start to what looks most like a bar's first one, 0 … 4
        std::array<float, 4> looks {}; // how much that one does so, and the three after it
    };
    Found barOf(double beat) noexcept; // of that beat's length and its multiples the one that makes a bar
    void lay() noexcept;               // the song over the first tried_ of bars_
    struct BarScore
    {
        float rhythm = -1e9f, best = -1e9f; // before and after rewarding repeated midrange attacks
        int bin = 0;
        std::array<float, 4> looks {};
    };
    BarScore judge(const Bar& bar) noexcept;
    double place(const Bar& bar, int near) const noexcept;
    int partsBegin(const Found& bar) noexcept; // whole beats from there to the chosen bar origin
    int introStart(int start, int full, double first, double beat) const noexcept;
    void findMarkers(int downbeat, double first, double beat) noexcept;

    dsp::SongGrid& grid_;
    SongMarkers markers_;
    const Mode mode_;
    const std::int64_t framesPerColumn_;
    const double perSecond_; // columns
    std::vector<Column> columns_;
    std::vector<Beat> beats_;
    std::size_t most_ = 0, next_ = 0; // columns to hear; those heard at the next answer
    bool over_ = false;
    std::array<float, 3> last_ {};
    float mean_ = 0;
    double lastFirst_ = 0; // first downbeat of the previous provisional answer, in beats
    double latest_ = 0; // the last answer's columns a beat
    int firstLag_ = 0, lastLag_ = 0; // the ones coarse() asks for, a multiple of four each
    float energy_ = 0; // of the rises
    alignas(16) std::array<float, static_cast<std::size_t>(kLags)> repeats_ {}; // how well they repeat after so many columns
    alignas(16) std::array<float, static_cast<std::size_t>(2 * kLags)> past_ {}; // the latest, the newest at at_, twice
    int at_ = 0;
    double summed_ = 0; // the beat that re_ and im_ are for
    std::size_t added_ = 0; // columns in them
    std::array<std::array<float, kMostBlocks>, kParts> re_ {}, im_ {};
    alignas(16) std::array<float, static_cast<std::size_t>(2 * kMostSteps + 8)> power_ {};
    int tried_ = 0;
    std::array<Bar, static_cast<std::size_t>(kMostTried)> bars_ {};
    alignas(16) std::array<std::array<float, 4>, static_cast<std::size_t>(kBarBins)> hits_ {}; // a bar's, evened out
    std::array<float, static_cast<std::size_t>(kBarBins)> looks_ {}; // like a bar's first beat, bin by bin
};
} // namespace services::decks
