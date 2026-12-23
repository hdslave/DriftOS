// Offline only. The editor advances one fixed synthesis hop per grain. The source cursor
// follows the grain centre, independent of file size, output block boundaries and pitch.
#pragma once

#include "dsp/stretch/StretchFft.h"

#include <cstdint>
#include <vector>

namespace dsp::stretch
{
struct PaulSettings
{
    static constexpr double maxRatio = 16.0;
    double ratio = 8.0;
    int window = 8192;

    // Zero for an invalid request, including a length outside the signed frame domain.
    std::int64_t frames(std::int64_t input) const noexcept;
    friend bool operator== (const PaulSettings&, const PaulSettings&) = default;
};

class PaulStretcher
{
public:
    // Reuse the tables and scratch across consecutive slices and normalization passes.
    bool prepare(PaulSettings settings, int channels);
    int hop() const noexcept { return fft_.size() / 4; }
    // Before each synthesise(), fill the returned tail of each input plane, padding past EOF.
    int advance(float** planes) noexcept;
    void synthesise() noexcept;
    const float* output(int channel) const noexcept { return acc_[channel].data(); }

private:
    StretchFft fft_;
    int channels_ = 0;
    double ratio_ = 1;
    std::int64_t centre_ = 0, read_ = 0;
    std::uint64_t seed_ = 0;
    std::vector<float> input_[2], acc_[2], spectrum_[2];
    std::vector<float> analysis_, synthesis_, cosine_, sine_;
};
} // namespace dsp::stretch
