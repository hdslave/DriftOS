// View "meter.master" (MASTER METER, screen `mixer.meter`): what the engine's master meter measured, in dB and LUFS,
// and the page's own history (app/views/frame/MasterMeterViews.cpp fills it from engine::UiFeed::meter). The page's
// settings are the meter.* values (MasterMeterParams.h). Commands: `meter.keepAlive` (the page is open: the engine
// measures while these keep coming), `meter.reset`, `meter.pause`.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kMasterMeterView = "meter.master";

struct MasterMeterView
{
    static constexpr int kTaps = 3;              // PRE FILTER, POST FILTER, OUTPUT
    static constexpr float kNone = -200.0f;      // no value (nothing measured yet)
    static constexpr int kDistributionBins = 60; // SHORT TERM's distribution: 1 LU bins from −60 to 0 LUFS
    static constexpr float kDistributionLow = -60.0f;

    enum class Filter : std::uint8_t
    {
        Off,
        Master, // between PRE FILTER and POST FILTER
        Out12,  // 8CH: on OUT 1-2
        Track   // on track filterTrack (1-based)
    };
    struct Tap
    {
        float peakDb[2] {kNone, kNone}, holdDb[2] {kNone, kNone}, rmsDb[2] {kNone, kNone}, maxDb[2] {kNone, kNone};
        bool clip[2] {};
    };

    bool live = false;         // the engine measures for this page
    bool accumulating = false; // program values grow now
    bool paused = false;
    std::array<Tap, kTaps> taps {};
    float truePeakDb[2] {kNone, kNone}, truePeakMaxDb = kNone;
    std::uint32_t overs = 0;
    float correlation = 0.0f;
    bool correlationValid = false;
    float momentary = kNone, shortTerm = kNone, integrated = kNone, momentaryMax = kNone, shortTermMax = kNone;
    float range = 0.0f; // LU
    bool rangeValid = false;
    Filter filter = Filter::Off;
    int filterTrack = 0;
    // What a stage does to the level (RMS of both channels): the filter (POST − PRE) and the output stage (OUTPUT −
    // POST: the output trim, MAIN OUT's level, mute-all).
    float filterDeltaDb = 0.0f, outputDeltaDb = 0.0f;
    bool filterDeltaValid = false, outputDeltaValid = false;
    double programSeconds = 0.0; // accumulated

    // The history (10 steps a second, the newest at head − 1): MOMENTARY and SHORT TERM in LUFS.
    const float* historyMomentary = nullptr;
    const float* historyShortTerm = nullptr;
    int historyCapacity = 0, historyCount = 0, historyHead = 0;
    std::uint32_t historyTotal = 0; // steps added since RESET: the newest is step historyTotal − 1
    // SHORT TERM's values since RESET over whole 3 s windows (as LOUDNESS RANGE counts them), per 1 LU: the distribution
    // beside the graph.
    std::array<std::uint32_t, kDistributionBins> distribution {};
    std::uint32_t distributionMax = 0;

    std::uint64_t serial = 0; // changes whenever the view does (the page redraws on a change)
};
} // namespace gui::screens
