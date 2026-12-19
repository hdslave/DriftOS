// The peaks the UI's bars and clip lamps show: the highest since the last snapshot the UI took, so that none falls
// between two looks. A period is 1.5 ms on the unit and a UI frame 17 ms: the last period's peak alone would show the
// bars a tenth of the sound, and a rim shot would read 10 dB and more too low.
//
// Engine::publishFeed hands every period's peaks through period(); GuiHost says which snapshot it took
// (Engine::peaksTaken). The period after that starts anew. When the snapshot taken was not the newest any more (the
// audio thread published in between), the peaks are kept for one more look: shown twice rather than missed. With no
// UI looking they start anew every kForgetSeconds, so the first look after a pause shows the sound of now.
//
// Audio thread; a load and a maximum per meter and channel once a device period.
#pragma once

#include <algorithm>

namespace engine::mix
{
template <int kCount> class PeakCarry
{
public:
    static constexpr double kForgetSeconds = 0.25;

    void setSampleRate(double sampleRate) noexcept // message thread (prepare)
    {
        const double rate = sampleRate > 0 ? sampleRate : 48000.0; // lint-ok: a fallback
        forgetFrames_ = static_cast<int>(kForgetSeconds * rate);
        clear();
    }
    void clear() noexcept
    {
        for (auto& k : carried_)
            k[0] = k[1] = 0.0f;
        frames_ = 0;
    }
    // This period's peaks (linear) in, the highest since the snapshot taken last out. `taken`: the UI took the snapshot
    // published before this one.
    void period(float (&peak)[kCount][2], bool taken, int frames, bool alreadySilent = false) noexcept
    {
        const bool anew = taken || frames_ >= forgetFrames_;
        frames_ = anew ? frames : frames_ + frames;
        if (alreadySilent) // both the input and carried peaks are zero, still age the collection window
            return;
        for (int k = 0; k < kCount; ++k)
            for (int c = 0; c < 2; ++c)
            {
                if (! anew)
                    peak[k][c] = std::max(peak[k][c], carried_[k][c]);
                carried_[k][c] = peak[k][c];
            }
    }

private:
    float carried_[kCount][2] {};
    int frames_ = 0, forgetFrames_ = 12000; // lint-ok: kForgetSeconds at 48 kHz until setSampleRate
};
} // namespace engine::mix
