// Shared tuner and spectrum reading. The app analyses the scope's stereo pair while meter.keepAnalysis
// is coming in. Both pages freeze the same window with meter.holdScope.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kAnalysisView = "meter.analysis";

struct AnalysisView
{
    static constexpr float kLowHz = 20, kHighHz = 20000, kFloor = -120;
    static constexpr int kPoints = 361;
    std::array<float, kPoints> spectrum {}; // dBFS, logarithmic from kLowHz to kHighHz inclusive
    float pitchHz = 0, peakHz = 0, peakDb = kFloor;
    bool ready = false, held = false;
    std::uint64_t serial = 0, take = 0; // a discontinuity starts a new take
    double seconds = 0; // audio time at the window centre
    float phase = 0;    // cycles at peakHz
    bool right = false; // phase from the right channel
};
} // namespace gui::screens
