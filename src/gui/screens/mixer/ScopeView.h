// View "meter.scope" (OSCILLOSCOPE, screen `mixer.scope`, and its small picture on STEREO IMAGE): the two traces on the
// screen, as the engine hands them over (mix::SignalScope), and what was measured of them
// (app/views/frame/ScopeViews.cpp fills it). Commands: `meter.keepScope` (the page is open: the traces run while these
// keep coming; a = 1 from STEREO IMAGE), `meter.holdScope` (the picture stands still, or runs on).
//
// With INPUT 2 off the traces are INPUT 1's left and right. With both set they are INPUT 1 and INPUT 2, each as CHANNEL
// says. Every reading is of the pair, whatever it is.
#pragma once

#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/screens/mixer/StereoImageView.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kScopeView = "meter.scope";

struct ScopeView
{
    static constexpr int kTraces = 2;
    static constexpr float kNone = MasterMeterView::kNone;
    enum class Side : std::uint8_t // what of a stereo signal the trace is
    {
        Sum, // half of left and right together
        Left,
        Right
    };
    struct Trace
    {
        MeterSignal signal = MeterSignal::MainOut;
        int track = 0;
        Side side = Side::Left;
        // Sample n (0 = the first ever) is at samples[n % capacity] while first ≤ n < total. 1 = full scale.
        const float* samples = nullptr;
        float peakDb = kNone; // held a second after it was reached, then falling 20 dB a second
    };

    bool live = false, held = false;
    bool paired = false; // INPUT 2 is set
    std::array<Trace, kTraces> traces {};
    int capacity = 0; // a power of two
    std::uint64_t first = 0, total = 0; // the samples of one take: the same inputs, without a gap (a HOLD let go starts
                                        // another)
    double rate = 44100.0;

    // VIEW = PHASE only. The correlation of the two, whole and by band (as StereoImageView's).
    std::array<float, StereoImageView::kSignals> correlation {};
    std::array<bool, StereoImageView::kSignals> correlated {}; // correlation[s] is shown
    bool sumValid = false;
    float sumDb = 0.0f; // the level of both together against their levels: +3 = in step, 0 = unrelated, less = cancelled
    bool offsetValid = false, inverted = false; // they look alike (inverted: one upside down), and
    float offsetMs = 0.0f;                      // so much later the second is (below 0: earlier)
    bool phaseValid = false;
    float phaseDegrees = 0.0f, phaseHz = 0.0f; // the second is so far behind at the strongest frequency they share

    std::uint64_t serial = 0; // changes whenever the view does
};
} // namespace gui::screens
