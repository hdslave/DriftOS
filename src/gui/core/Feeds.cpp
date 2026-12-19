#include "gui/core/Feeds.h"

#include "gui/core/UiState.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kFlashRiseDb = 6.0f; // UID-503: a rise of ≥ 6 dB within one frame above −40 dB = a trigger
constexpr float kFlashFloorDb = -40.0f;
constexpr float kClipDb = 0.0f; // a sample at full scale: as MIXER's readouts turn red and MASTER METER's lamps light
constexpr float kSilenceFloorLinear = 1e-6f;

bool meterChanged(float old, float next) noexcept
{
    return old != next && (old > kSilenceFloorLinear || next > kSilenceFloorLinear);
}

void decay(EngineFeeds::Level& l, const float in[2], double nowMs, double frameMs) noexcept
{
    l.peakUpdatePending = false;
    constexpr float floor = EngineFeeds::kSilenceFloorDb;
    const float fall = 20.0f * static_cast<float>(frameMs) / static_cast<float>(tk::motionMeterReleaseMs);
    for (int ch = 0; ch < 2; ++ch)
    {
        l.db[ch] = std::max(in[ch], l.db[ch] - fall);
        const bool holdExpired = nowMs - l.peakAtMs[ch] > tk::motionPeakHoldMs;
        if (in[ch] > floor && (in[ch] >= l.peakDb[ch] || holdExpired))
        {
            l.peakDb[ch] = in[ch];
            l.peakAtMs[ch] = nowMs;
        }
        else if (holdExpired && l.peakDb[ch] > floor)
            l.peakDb[ch] = floor;
        if (in[ch] >= kClipDb)
            l.clipAtMs[ch] = nowMs;
    }
}
} // namespace

float toDb(float linear) noexcept
{
    return linear > kSilenceFloorLinear ? 20.0f * std::log10(linear) : EngineFeeds::kSilenceFloorDb;
}

void EngineFeeds::supply(const MeterSnapshot& m, const PlayheadSnapshot& p) noexcept
{
    const auto noteUpdate = [](Level& level, const std::array<float, 2>& old, const std::array<float, 2>& next)
    {
        level.peakUpdatePending =
            level.peakUpdatePending || meterChanged(old[0], next[0]) || meterChanged(old[1], next[1]);
    };
    const auto readoutChanged = [](const std::array<float, 2>& old, const std::array<float, 2>& next)
    {
        return meterChanged(std::max(old[0], old[1]), std::max(next[0], next[1]));
    };
    noteUpdate(master_, supplied_.masterPeak, m.masterPeak);
    noteUpdate(send_, supplied_.sendPeak, m.sendPeak);
    if (supplied_.xyOutput != m.xyOutput || supplied_.xyOutputs != m.xyOutputs)
        xy_ = {};
    noteUpdate(xy_, supplied_.xyPeak, m.xyPeak);
    noteUpdate(phones_, supplied_.phonesPeak, m.phonesPeak);
    peakReadoutUpdatePending_ = peakReadoutUpdatePending_ || readoutChanged(supplied_.masterHold, m.masterHold) ||
                                readoutChanged(supplied_.sendHold, m.sendHold);
    for (std::size_t t = 0; t < m.trackPeak.size(); ++t)
    {
        noteUpdate(tracks_[t], supplied_.trackPeak[t], m.trackPeak[t]);
        peakReadoutUpdatePending_ = peakReadoutUpdatePending_ || readoutChanged(supplied_.trackHold[t], m.trackHold[t]);
    }
    supplied_ = m;
    suppliedPlayhead_ = p;
    live_ = true;
}

void EngineFeeds::pollMidi(double nowMs) noexcept
{
    if (! live_ || nowMs < nextMidiPoll_)
        return;
    nextMidiPoll_ = nowMs + 50.0;
    const auto& m = supplied_;
    for (std::size_t t = 0; t < midi_.size(); ++t)
    {
        const auto& src = m.midi[t];
        auto& meter = midi_[t];
        if (src.notes > 0 || attacks_[t] != src.attacks || meter.notes > 0)
            velocityAt_[t] = nowMs;
        if (m.playing || wasPlaying_ || src.notes == 0 || meter.notes == 0 || attacks_[t] != src.attacks)
            stoppedSince_[t] = nowMs;
        attacks_[t] = src.attacks;
        meter.notes = src.notes;
        meter.hanging = src.notes > 0 && ! m.playing && nowMs - stoppedSince_[t] >= 4000.0;
        const double remaining = std::clamp(1.0 - (nowMs - velocityAt_[t]) / 300.0, 0.0, 1.0);
        meter.velocity = static_cast<int>(std::lround(src.velocity * remaining));
    }
    wasPlaying_ = m.playing;
}

void EngineFeeds::poll(double nowMs, const UiState* state) noexcept
{
    if (nowMs == lastPollMs_)
        return;
    const double frameMs = lastPollMs_ < -1e17 ? 1000.0 / 60.0 : std::clamp(nowMs - lastPollMs_, 0.0, 100.0);
    lastPollMs_ = nowMs;
    ++polls_;
    pollMidi(nowMs);
    if (live_)
    {
        peakReadoutUpdatePending_ = false;
        playhead_ = suppliedPlayhead_;
        const auto& m = supplied_;
        for (std::size_t t = 0; t < base::kTracks; ++t)
        {
            const float in[2] = {toDb(m.trackPeak[t][0]), toDb(m.trackPeak[t][1])};
            const float before = std::max(tracks_[t].db[0], tracks_[t].db[1]);
            const float now = std::max(in[0], in[1]);
            if (now > kFlashFloorDb && now - before >= kFlashRiseDb)
                hitMs_[t] = nowMs;
            decay(tracks_[t], in, nowMs, frameMs);
            tracks_[t].holdDb = toDb(std::max(m.trackHold[t][0], m.trackHold[t][1]));
        }

        master_.holdDb = toDb(std::max(m.masterHold[0], m.masterHold[1]));
        send_.holdDb = toDb(std::max(m.sendHold[0], m.sendHold[1]));
        const float master[2] = {toDb(m.masterPeak[0]), toDb(m.masterPeak[1])};
        const float send[2] = {toDb(m.sendPeak[0]), toDb(m.sendPeak[1])};
        decay(master_, master, nowMs, frameMs);
        decay(send_, send, nowMs, frameMs);
        if (m.phones)
        {
            const float phones[2] = {toDb(m.phonesPeak[0]), toDb(m.phonesPeak[1])};
            decay(phones_, phones, nowMs, frameMs);
        }
        if (m.xyOutput != 0)
        {
            const float xy[2] = {toDb(m.xyPeak[0]), toDb(m.xyPeak[1])};
            decay(xy_, xy, nowMs, frameMs);
        }
    }
    else if (state != nullptr) // no feed: the shell's master meter
        for (int ch = 0; ch < 2; ++ch)
        {
            master_.db[ch] = state->masterDb[ch];
            master_.peakDb[ch] = state->masterPeakDb[ch];
        }
    if (state != nullptr)
        for (std::size_t t = 0; t < base::kTracks; ++t)
            hitMs_[t] = std::max(hitMs_[t], state->tracks[t].lastHitMs); // pad presses (shell)
}
} // namespace gui
