// View "meter.stereo" (STEREO IMAGE, screen `mixer.image`): what the engine's stereo meter measured of the point SOURCE
// names, and the signal's own points for the pictures (app/views/frame/MasterMeterViews.cpp fills it from
// engine::UiFeed::meter.image and mix::StereoImage::points). Commands: `meter.keepImage` (the page is open: the engine
// measures the image, and everything MASTER METER shows, while these keep coming), `meter.reset`, `meter.pause`.
#pragma once

#include "gui/screens/mixer/MasterMeterView.h"

#include <cstdint>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kStereoImageView = "meter.stereo";

struct StereoImageView
{
    static constexpr int kSignals = 5; // the whole signal, then LOW, LOW MID, HIGH MID, HIGH
    static constexpr float kNone = MasterMeterView::kNone;
    struct Point // one frame of the signal; pointFull = full scale
    {
        std::int16_t l = 0, r = 0;
    };

    bool live = false, accumulating = false, paused = false;
    int tap = 2; // 0 = PRE FILTER, 1 = POST FILTER, 2 = the signal the METER knob picks:
    MeterSignal output = MeterSignal::MainOut;
    int outputTrack = 0;
    float correlation[kSignals] {};
    bool valid[kSignals] {}; // correlation[s] is shown
    float leftDb = kNone, rightDb = kNone, midDb = kNone, sideDb = kNone; // RMS; MID² + SIDE² = LEFT² + RIGHT²
    bool levelValid = false; // there is enough signal for the next three
    float width = 0.0f;      // 0 = mono … 100 = MID and SIDE equally strong … 200 = only SIDE
    float balanceDb = 0.0f;  // RIGHT over LEFT
    float monoDb = 0.0f;     // what the level loses in mono (≤ 0)
    bool programValid = false; // since RESET:
    float correlationMin = 1.0f, widthMax = 0.0f, monoWorstDb = 0.0f;
    double programSeconds = 0.0;

    // A ring of the newest points: point n (0 = the first) is at n % pointCapacity while it is among the last
    // pointCapacity of pointTotal.
    const Point* points = nullptr;
    int pointCapacity = 0;
    std::uint32_t pointTotal = 0;
    float pointsPerSecond = 11025.0f, pointFull = 16384.0f;

    std::uint64_t serial = 0; // changes whenever the view does
};
} // namespace gui::screens
