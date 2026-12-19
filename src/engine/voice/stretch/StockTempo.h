// Independent time-domain splice player for the SP16 sound profile. The transport cursor follows tempo,
// while the two read cursors run at pitch and share one splice decision across both channels.
#pragma once

#include "dsp/Filters.h"
#include "engine/voice/VoiceHead.h"

namespace engine::voice::stretch
{
class StockTempo
{
public:
    void reset() noexcept;
    void setRatios(double timeRatio, double pitchScale) noexcept;
    bool render(Head&, float* const out[2], int frames, float* const scratch[2]) noexcept;

private:
    double tempo_ = 1.0, pitch_ = 1.0;
    Fixed cursor_ = 0, incoming_ = 0;
    Fixed error_ = 0; // transport distance minus read distance, independent of loop wraps
    int fade_ = 0, fadeLength_ = 0;
    bool started_ = false;
    dsp::Biquad2 tone_;
    double filteredPitch_ = 1.0;
};
} // namespace engine::voice::stretch
