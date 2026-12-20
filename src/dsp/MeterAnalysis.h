// Message-thread analysis of the most recent stereo scope window. Full scale is a unit sine on both sides.
// Pass the same channel twice to measure just that side. The pitch is for one pitched sound at a time.
#pragma once

#include "dsp/stretch/StretchFft.h"

#include <array>
#include <span>

namespace dsp
{
class MeterAnalysis
{
public:
    static constexpr int kSize = 8192;
    using Samples = std::span<const float, kSize>;
    struct Reading
    {
        float peakHz = 0, peakDb = -120;
        float pitchHz = 0; // zero without a clear series of harmonics
        float phase = 0;   // strongest partial, in cycles at the window centre
        bool right = false; // which channel supplied the phase
    };

    explicit MeterAnalysis(double rate);
    Reading measure(Samples left, Samples right) noexcept;
    // Log-spaced points, including both ends. Narrow columns interpolate, wide ones keep the loudest bin.
    void spectrum(std::span<float> db, float lowHz, float highHz) const noexcept;

private:
    struct Partial
    {
        float hz = 0, power = 0;
    };
    Partial partial(int bin) const noexcept;
    float fundamental(Partial strongest, float total) const noexcept;

    float binHz_;
    bool silent_ = true;
    stretch::StretchFft fft_;
    std::array<float, kSize> window_ {}, re_ {}, im_ {};
    std::array<float, kSize / 2 + 1> power_ {};
};
} // namespace dsp
