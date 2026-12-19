// The UI's one view of the engine's audio → UI feeds (v1 ui/shell/Feeds.h): per-track, master and send levels in dB
// with the UI-side decay (20 dB per motion.meter-release), peak hold (motion.peak-hold), a 2 s clip latch, trigger
// flashes detected from the meter rise (UID-503) and the per-track play positions (PLY-045). v2: the GUI does not see
// the engine (layering); the app supplies plain snapshots once per frame (supply()), the shell polls.
//
// Unsupplied (tests, previews), the widgets fall back to the shell's UiState (master meter, pad-press flashes).
// No allocation; message thread only.
#pragma once

#include "base/Limits.h"
#include "base/MidiActivity.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gui
{
struct UiState;

float toDb(float linear) noexcept; // linear peak → dBFS, −120 for silence
inline constexpr std::array<std::string_view, 13> kXyOutputLabels = {
    "MASTER", "OUT 1-2", "OUT 3-4", "OUT 5-6", "OUT 7-8", "OUT 1", "OUT 2",
    "OUT 3", "OUT 4", "OUT 5", "OUT 6", "OUT 7", "OUT 8"};

struct MidiMeter
{
    int velocity = 0, notes = 0;
    bool hanging = false;
    bool operator==(const MidiMeter&) const = default;
};

struct MeterSnapshot
{
    std::array<std::array<float, 2>, base::kTracks> trackPeak {}; // linear
    std::array<base::MidiActivity, base::kTracks> midi {};
    bool playing = false;
    std::array<float, 2> masterPeak {}, sendPeak {};
    std::array<float, 2> xyPeak {};
    std::array<float, 2> phonesPeak {}; // the headphones as they leave the unit
    bool phones = false;                // it has them
    std::uint16_t xyOutputs = 1;
    std::uint8_t xyOutput = 0;
    bool xyActive = false;
    // MIXER's peak readouts (freesp16): the engine's held peaks (linear), engine::UiFeed::peakHold.
    std::array<std::array<float, 2>, base::kTracks> trackHold {};
    std::array<float, 2> masterHold {}, sendHold {};
};
// TIME STRETCH GRAIN's and WAVE's marks of one track's sounding note (PLAYBACK draws them on the waveform): positions
// 0–1.
struct GrainMarks
{
    static constexpr int kGrains = 8; // the cloud's grains per note (engine voice::ResynthMarks)
    float head = -1.0f;               // the cloud's position (WAVE: the table position); < 0 = none
    int count = 0;                    // live grains
    std::array<float, kGrains> pos {}, level {}; // their read positions and windows (0–1)
    float band0 = -1.0f, band1 = -1.0f;          // WAVE: the frame nearest the position; < 0 = none
};
struct PlayheadSnapshot
{
    std::array<float, base::kTracks> trackPosition {}; // 0–1, negative = idle
    std::int64_t auditionFrame = -1; // the frame a wave screen's audition plays, −1 none
    std::array<GrainMarks, base::kTracks> grains {};
    PlayheadSnapshot() { trackPosition.fill(-1.0f); }
};

class EngineFeeds
{
public:
    static constexpr float kSilenceFloorDb = -120.0f;
    static constexpr double kClipLatchMs = 2000; // UI-216: the clip indicator latches 2 s (no token)

    // The app (or a test): this frame's snapshots, read by the next poll.
    void supply(const MeterSnapshot& m, const PlayheadSnapshot& p) noexcept;
    void reset() noexcept { *this = EngineFeeds {}; }

    // Once per frame (a second call with the same nowMs does nothing). `state` may be null.
    void pollMidi(double nowMs) noexcept; // advance low-rate activity even while the display is idle
    void poll(double nowMs, const UiState* state) noexcept;
    bool live() const noexcept { return live_; }
    // MIXER displays the held peak readouts for all tracks and both buses.
    bool peakReadoutUpdatePending() const noexcept { return peakReadoutUpdatePending_; }

    struct Level
    {
        float db[2] = {kSilenceFloorDb, kSilenceFloorDb}, peakDb[2] = {kSilenceFloorDb, kSilenceFloorDb};
        double peakAtMs[2] = {-1e9, -1e9}, clipAtMs[2] = {-1e9, -1e9};
        float holdDb = kSilenceFloorDb; // the readout's recent peak (both channels' max; held 2 s, then falling 20 dB/s)
        bool peakUpdatePending = false; // new input since the last draw polled this level
        bool levelNeedsRedraw(float floorDb = kSilenceFloorDb) const noexcept
        {
            return peakUpdatePending || db[0] > floorDb || db[1] > floorDb;
        }
        bool peakNeedsRedraw() const noexcept
        {
            return levelNeedsRedraw() || peakDb[0] > kSilenceFloorDb || peakDb[1] > kSilenceFloorDb;
        }
    };
    const Level& track(int track1Based) const noexcept
    {
        return tracks_[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    const MidiMeter& midi(int track1Based) const noexcept { return midi_[static_cast<std::size_t>(track1Based - 1)]; }
    const Level& master() const noexcept { return master_; }
    const Level& send() const noexcept { return send_; }
    bool phonesAvailable() const noexcept { return live_ && supplied_.phones; }
    const Level& phones() const noexcept { return phonesAvailable() ? phones_ : master_; } // none: the master's
    const Level& xy() const noexcept { return supplied_.xyOutput == 0 && xyAvailable(0) ? master_ : xy_; }
    std::uint8_t xyOutput() const noexcept { return supplied_.xyOutput; }
    bool xyAvailable(int output) const noexcept
    {
        return output >= 0 && output < static_cast<int>(kXyOutputLabels.size()) &&
               (supplied_.xyOutputs & (1u << output)) != 0;
    }
    bool xyActive() const noexcept { return supplied_.xyActive; }
    double lastHitMs(int track1Based) const noexcept
    {
        return hitMs_[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    float position(int track1Based) const noexcept
    {
        return playhead_.trackPosition[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    std::int64_t auditionFrame() const noexcept { return playhead_.auditionFrame; }
    const GrainMarks& grains(int track1Based) const noexcept
    {
        return playhead_.grains[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    std::uint64_t frames() const noexcept { return polls_; }

private:
    MeterSnapshot supplied_ {};
    PlayheadSnapshot suppliedPlayhead_ {}, playhead_ {};
    bool live_ = false;
    bool peakReadoutUpdatePending_ = false;
    double lastPollMs_ = -1e18;
    std::uint64_t polls_ = 0;
    std::array<Level, base::kTracks> tracks_ {};
    std::array<double, base::kTracks> hitMs_ {};
    std::array<MidiMeter, base::kTracks> midi_ {};
    std::array<std::uint16_t, base::kTracks> attacks_ {};
    std::array<double, base::kTracks> velocityAt_ {}, stoppedSince_ {};
    bool wasPlaying_ = false;
    double nextMidiPoll_ = -1;
    Level master_ {}, send_ {}, xy_ {}, phones_ {};
};
} // namespace gui
