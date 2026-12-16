// The DJS-1000's TEMPO fader (Jérémi Panneton's DJS-1000 port, freesp16 PR #32): it offsets the running tempo around
// a base without editing the project's BPM, like a deck's pitch fader. RANGE cycles ±6 / ±10 / ±16 / ±50 %, RESET
// takes the fader out (the base plays) until pressed again.
//
// The base is whatever plays while the fader leaves the tempo alone: a tempo set elsewhere (TAP, a knob, the project)
// becomes the new base and the fader applies on top of it. While an external clock sets the tempo (SYNC) the fader does
// nothing; once the clock lets go, the fader's last tempo comes back. `post` sends a tempo to the engine (false: not
// taken). Device-independent, UI thread only.
#pragma once

#include <cstdint>
#include <functional>

namespace app
{
class DeckTempo
{
public:
    std::function<bool(double bpm)> post;

    void move(int raw) // the fader, 0 (−) … 1023 (+), 512 = centre
    {
        raw_ = raw;
        apply(false);
    }
    void nextRange()
    {
        range_ = (range_ + 1) % kRangeCount;
        apply(false);
    }
    void toggleReset()
    {
        reset_ = ! reset_;
        apply(false);
    }
    bool reset() const noexcept { return reset_; }
    int rangePercent() const noexcept { return kRanges[range_]; }
    // SYNC may be pressed in the same input batch as a fader move, before the next engine feed.
    void holdForSync() noexcept
    {
        awaitingInternal_ = true;
        handBackAt_ = feedBlock_;
    }
    // Once per UI frame: the engine's tempo and block count (0 = not running yet), whether an external clock sets the
    // tempo, whether NUDGE is held.
    void frame(double bpm, std::uint64_t blocks, bool following, bool nudging);

private:
    static constexpr int kRanges[] = {6, 10, 16, 50};
    static constexpr int kRangeCount = static_cast<int>(sizeof kRanges / sizeof kRanges[0]);
    static constexpr int kFaderCentre = 512, kFaderDeadZone = 8, kFaderHalf = 511;
    // Engine blocks a posted tempo takes to show in the feed (before that the feed's tempo is not a new base).
    static constexpr std::uint64_t kSettleBlocks = 32;
    static double faderOffset(int raw) noexcept; // −1 … 1
    double offset() const noexcept;
    double target() const noexcept;
    void apply(bool force);

    int raw_ = kFaderCentre, range_ = 0;
    bool reset_ = false, awaitingInternal_ = false, started_ = false;
    bool retry_ = false; // the engine did not take the last requested tempo
    double base_ = 120, posted_ = 0;
    std::uint64_t feedBlock_ = 0, postedAt_ = 0, handBackAt_ = 0;
};
} // namespace app
