// MASTER METER (MIXER › tap the MASTER meter): the master's levels at three points and the loudness of what leaves
// MAIN OUT, measured while the page is open.
//
//   PreFilter    the master after the master fader and limiter, before the analog filter (step 11; MIXER's MASTER
//                meter shows the same point)
//   PostFilter   after the analog filter's MASTER point (the return of the loop, or the driven signal without one); the
//                same as PreFilter when the filter is off or used elsewhere (a track, or OUT 1-2 in 8CH)
//   Output       the signal METER picks (MeterSource), at step 13. MAIN OUT as it goes to the device (after the output
//                trim, the MAIN OUT level and mute-all) unless the page asks for another: the master DriftNet sends (the
//                master after the analog filter, or before it, with mute-all but without MAIN OUT's trim and level), a
//                track after its fader, or the unit's external inputs as they come in. Another signal starts the
//                measurement anew, as RESET does.
//
// Per tap and channel: a peak (instant rise, 20 dB/s fall: no transient is lost between two UI frames), a held peak
// (2 s, then the same fall), the RMS (300 ms exponential), the highest sample since RESET and a 2 s clip latch (a sample
// at or over full scale). On Output also: the true peak (dsp::loudness::TruePeak) as a display value and its maximum,
// the samples at or over full scale (OVERS), the correlation (300 ms), and the loudness (dsp/Loudness.h): 100 ms steps
// cut sample-exactly; MOMENTARY over the last 4 steps (400 ms) and SHORT TERM over the last 30 (3 s), averaged over the
// steps measured so far while a window fills; INTEGRATED from the 400 ms gating blocks (75 % overlap) and LOUDNESS RANGE
// from the short-term values (one every 100 ms), both gated; the maxima of MOMENTARY and SHORT TERM over full windows.
//
// Program values (INTEGRATED, LRA, the maxima, OVERS) accumulate only while the meter runs (Active), is not paused
// and, with PlayingOnly, while the transport plays; a gating block or short-term window counts only when all its steps
// accumulated. Live values (the bars, MOMENTARY, SHORT TERM) follow the signal whenever the meter runs.
//
// Threads: prepare() on the message thread (allocates the two histograms); everything else on the audio thread
// (setField from the bridge's ControlId::MasterMeter, the taps from Engine's steps 11 and 13, publish at the period).
#pragma once

#include "base/Limits.h"
#include "dsp/Loudness.h"
#include "engine/mix/StereoImage.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace engine::mix
{
enum class MeterTap : std::uint8_t
{
    PreFilter,
    PostFilter,
    Output,
    Count
};
inline constexpr int kMeterTaps = static_cast<int>(MeterTap::Count);

// What the Output tap measures. Tracks: Track1 + t (t = 0 … 15).
enum class MeterSource : std::uint8_t
{
    MainOut,
    DriftNetPost, // DriftNet's master channel with NETWORK MASTER at POST DSI
    DriftNetPre,  // … at PRE DSI
    ExtIn,
    Track1
};
inline constexpr int kMeterSources = static_cast<int>(MeterSource::Track1) + base::kTracks;

enum class MasterMeterField : std::uint8_t
{
    Active,      // value ≥ 0.5: measure (the page is open); a start clears the live windows, not the program values
    Reset,       // any value: clear the program values (and the live windows' history)
    Pause,       // value ≥ 0.5: program values hold
    PlayingOnly, // value ≥ 0.5: program values accumulate only while the transport plays
    HoldSeconds, // the held peak's time (value seconds, default 2); ≤ 0: held until RESET. The clip lamp holds as long,
                 // at least 2 s
    Image,       // value ≥ 0.5: STEREO IMAGE is open (measured only while Active too)
    ImageSource, // value = the MeterTap it looks at
    Source,      // value = the MeterSource of the Output tap
    Count
};

// Where the analog filter acts, as the page names it.
enum class MeterFilterPoint : std::uint8_t
{
    Off,    // ACTIVE off
    Master, // between PreFilter and PostFilter
    Out12,  // 8CH: on OUT 1-2 (not the master)
    Track   // on a track (filterTrack)
};

struct MasterMeterFeed
{
    static constexpr int kRecent = 16; // the last accumulated steps (the UI reads them at its frame rate)
    bool active = false, accumulating = false, paused = false, playingOnly = false;
    MeterFilterPoint filterPoint = MeterFilterPoint::Off;
    std::int8_t filterTrack = -1;
    std::uint8_t source = 0; // MeterSource
    // Linear (1.0 = 0 dBFS).
    float peak[kMeterTaps][2] {}, hold[kMeterTaps][2] {}, rms[kMeterTaps][2] {}, max[kMeterTaps][2] {};
    std::uint8_t clip = 0; // bit 2 · tap + channel: a sample at or over full scale in the last 2 s
    float truePeak[2] {}, truePeakMax = 0.0f;
    std::uint32_t overs = 0;
    float correlation = 0.0f;
    bool correlationValid = false; // both channels above −60 dBFS RMS
    // LUFS (LU for the range); dsp::loudness::kSilenceLufs = none yet.
    float momentary = dsp::loudness::kSilenceLufs, shortTerm = dsp::loudness::kSilenceLufs;
    float integrated = dsp::loudness::kSilenceLufs, momentaryMax = dsp::loudness::kSilenceLufs;
    float shortTermMax = dsp::loudness::kSilenceLufs;
    float range = 0.0f;
    bool rangeValid = false;
    std::uint32_t steps = 0;  // 100 ms steps accumulated since RESET (the program's length)
    std::uint32_t resets = 0; // RESETs so far
    // Step s (1 … steps) is at [(s − 1) % kRecent] while steps − s < kRecent: MOMENTARY and SHORT TERM as shown then.
    float recentMomentary[kRecent] {}, recentShortTerm[kRecent] {};
    // Bit (s − 1) % kRecent: that SHORT TERM covers 3 s that all accumulated. Only those are in SHORT TERM's maximum and
    // LOUDNESS RANGE; in the first 3 s after RESET, PAUSE or a start the window is still filling.
    std::uint16_t recentWhole = 0;
    StereoImageFeed image {}; // STEREO IMAGE (all zero while its page is closed)
};
static_assert(std::is_trivially_copyable_v<MasterMeterFeed>);

class MasterMeter
{
public:
    static constexpr double kFallDbPerSecond = 20.0, kHoldSeconds = 2.0, kRmsSeconds = 0.3;
    static constexpr int kMomentarySteps = 4, kShortTermSteps = 30;

    void prepare(double sampleRate); // message thread
    void setField(MasterMeterField f, float v) noexcept;
    bool active() const noexcept { return active_; }
    MeterSource source() const noexcept { return static_cast<MeterSource>(s_.source); } // Engine feeds output() it

    // One engine block of `frames` frames at a tap (null = silence there). Output last: it closes the block
    // (`playing`: the transport plays, for PlayingOnly).
    void tap(MeterTap t, const float* l, const float* r, int frames) noexcept;
    void output(const float* l, const float* r, int frames, bool playing) noexcept;
    void publish(MasterMeterFeed& f) const noexcept;
    // Engine's persistent snapshot. While the meter is closed only a control change can affect it.
    bool updateFeed(MasterMeterFeed& f) noexcept
    {
        if (! active_ && ! feedDirty_)
            return false;
        publish(f);
        feedDirty_ = false;
        return true;
    }

    // ---- inspection (tests) ----
    const MasterMeterFeed& state() const noexcept { return s_; }
    StereoImage& image() noexcept { return image_; }

private:
    bool feedDirty_ = true;
    struct Ballistics
    {
        float peak = 0.0f, hold = 0.0f, ms = 0.0f, max = 0.0f;
        int holdAge = 0, clipLeft = 0;
    };
    void start() noexcept;   // Active on: live windows and filters from silence
    void setSource(int source) noexcept;
    void clearProgram() noexcept;
    void ballistics(Ballistics& b, int frames, float blockPeak, double sumSq) noexcept;
    void setHold(double seconds) noexcept;
    float fallOver(int frames) const noexcept;  // the peaks' fall over `frames`
    float rmsAlpha(int frames) const noexcept;  // the RMS average's step over `frames`
    void closeStep() noexcept;
    bool accumulating(bool playing) const noexcept { return active_ && ! s_.paused && (! s_.playingOnly || playing); }

    double fs_ = 44100.0;
    int stepFrames_ = 4410;
    float fallPerFrame_ = 0.0f; // ln of the fall per frame
    float rmsCoefPerFrame_ = 0.0f;
    float fallBlock_ = 1.0f, alphaBlock_ = 0.0f; // the same over one engine block
    int holdFrames_ = 0, clipFrames_ = 0; // the held peak's and the clip lamp's time (INT_MAX: until RESET)
    bool active_ = false;
    bool accNow_ = false; // this block's steps accumulate
    bool stepAcc_ = true; // every block of the open 100 ms step accumulated (a step across PLAY does not count)

    std::array<std::array<Ballistics, 2>, kMeterTaps> taps_ {};
    std::array<dsp::loudness::KFilter, 2> kw_ {};
    std::array<dsp::loudness::TruePeak, 2> tp_ {};
    std::array<float, 2> tpShown_ {};
    double corrLR_ = 0.0, corrLL_ = 0.0, corrRR_ = 0.0;

    // The 100 ms steps: the energy of the one being cut, the ring of the last 30, how many are valid, and how many
    // in a row accumulated.
    double stepSum_ = 0.0;
    int stepLeft_ = 4410;
    std::array<double, kShortTermSteps> ring_ {};
    int ringPos_ = 0, ringValid_ = 0, accRun_ = 0;
    dsp::loudness::LoudnessHistogram blocks_, shortTerms_;
    StereoImage image_;

    MasterMeterFeed s_ {};
};
} // namespace engine::mix
