// A sample's waveform for the screen, and the one place that makes it: from a buffer (Overview::build), or while the file
// is being read (OverviewBuilder), so that a long sample is not read a second time for it.
#pragma once

#include "dsp/SampleBuffer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace services::library
{
// Min/max pyramid for waveform widgets: level 0 = kFinestBin frames per bin, each further level 4× coarser, down to one
// bin; values are the min/max over all channels of the bin, and its power: the mean square of the bin's samples over
// all channels (WAVEFORM STYLE TWO TONE's loudness band; ≈ 1/4 byte per frame in all). build(b, c) is channel c's
// alone. Of a sample that plays from the drive, level 0 is as coarse as it takes to keep to kMostBins: 4 MB however
// long it is.
struct Overview
{
    static constexpr std::int64_t kFinestBin = 64;
    static constexpr std::int64_t kMostBins = std::int64_t {1} << 18;
    struct Level
    {
        std::int64_t framesPerBin = 0;
        std::vector<float> min, max;
        std::vector<float> power;
    };
    std::vector<Level> levels;
    static Overview build(const dsp::SampleBuffer&, int channel = -1); // −1 = every channel
    std::size_t bytes() const noexcept;
};

// The same pyramid from frames that come one piece after another. It does not depend on where one piece ends and the
// next begins. 16- and 24-bit values are summed as whole numbers: that is exact, and far less work for the unit's
// processor.
class OverviewBuilder
{
public:
    // Of `frames` frames with 1 or 2 channels, held as `format`.
    OverviewBuilder(std::int64_t frames, int channels, dsp::SampleFormat format);

    // The next frames of a file that plays as it is (`format` is one of the File… formats): as they lie in the file,
    // the first one at an even address. Frames past the last one are ignored.
    void add(const void* interleaved, std::int64_t frames);
    Overview finish(); // once all frames are in

private:
    friend struct Overview;
    struct Part // what the bin that is being filled holds of one channel: floats, or whole numbers
    {
        float min, max;
        double squares;
        std::int32_t least, most;
        std::int64_t wholeSquares;
    };
    template <typename T> void addTyped(const T* const* channels, std::int64_t frames) noexcept;
    template <typename T> static void take(Part& part, const T* x, std::int64_t frames) noexcept;
    void clearParts() noexcept;
    void closeBin() noexcept;

    std::int64_t frames_, done_ = 0;
    std::int64_t inBin_ = 0; // frames that the bin has so far
    std::size_t bin_ = 0;
    int channels_;
    dsp::SampleFormat format_;
    std::array<Part, 2> parts_ {};
    Overview::Level finest_;
};
} // namespace services::library
