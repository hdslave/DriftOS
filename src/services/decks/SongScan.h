// Listens to a DECK track's song as it is decoded and writes its picture (dsp/SongPeaks.h): for every column the peaks
// of the lows (below about 200 Hz), the mids and the highs (above about 2.5 kHz) of both channels together. A peak dies
// away over the next columns: a bass note's cycle is longer than one, and its columns would be tall and short in turn.
// The song may come in pieces of any length and from any place; a column is written once all of it has gone by. The
// scan that hears the whole song in order also gives the bands' levels to SongBeats, which finds the beats in them.
//
// It works on groups of four samples at a time, about a dozen instructions a sample. One thread at a time; no allocation.
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/SongPeaks.h"

#include <array>
#include <cstdint>

namespace services::decks
{
class SongBeats;

class SongScan
{
public:
    // `beats` (optional) hears every column; such a scan takes the song in order, from its start.
    SongScan(dsp::SongPeaks& peaks, double sampleRate, SongBeats* beats = nullptr) noexcept;

    // Browser tempo analysis only needs the RMS envelope, without a waveform buffer.
    SongScan(SongBeats& beats, double sampleRate, std::int64_t framesPerColumn) noexcept;

    // How many frames a column of such a song has.
    static std::int64_t framesPerColumn(std::int64_t frames, double sampleRate) noexcept;

    // How many frames are taken together as one sample: 22 kHz are enough for a picture.
    static int framesPerSample(double sampleRate) noexcept;

    // The song's frames [first, first + n), stereo. Where they do not follow on the last ones it starts anew: the column
    // they begin in only warms it up and is left to another pass.
    void take(std::int64_t first, const std::int16_t* stereo, std::int64_t n) noexcept;
    // The same of n samples that were made already (full scale = 1), the first of them at a multiple of eight.
    void hear(std::int64_t firstSample, const float* samples, std::int64_t n) noexcept;
    // The song ended with the last frame taken: its last column is as long as it got.
    void finish() noexcept;

private:
    using F32x4 = base::simd::F32x4;
    static constexpr int kGroup = 4; // samples
    struct Split // two one-pole low passes in a row, four samples at a time: each looks back over the last ones instead
    {            // of waiting for the one before
        explicit Split(float pole) noexcept;
        F32x4 operator() (F32x4 x) noexcept;
        void clear() noexcept;

        F32x4 gain, once, twice, four; // 1 - q, and q, q squared and q to the fourth
        std::array<F32x4, 6> past;
    };

    void begin(std::int64_t first) noexcept;
    void listen(const float* samples, std::int64_t n) noexcept; // whole groups
    void write() noexcept;

    template<bool Picture>
    void listenBlocks(const float* samples, std::int64_t n) noexcept;
    SongScan(dsp::SongPeaks*, double sampleRate, SongBeats*, std::int64_t framesPerColumn) noexcept;

    dsp::SongPeaks* const peaks_;
    SongBeats* const beats_;
    const int step_;
    const std::int64_t perColumn_; // samples
    const float scale_;
    Split lows_, highs_;
    std::int64_t next_ = -1; // the frame that would follow
    std::int64_t drop_ = 0;  // frames until the next group begins
    std::int64_t column_ = 0, inColumn_ = 0; // samples
    bool warming_ = false;
    int sum_ = 0, inStep_ = 0, waiting_ = 0;
    std::array<float, kGroup> group_ {};
    F32x4 low_, mid_, high_;          // the column's peaks so far, or what is left of the last ones
    F32x4 lowSum_, midSum_, highSum_; // of its squares
};
} // namespace services::decks
