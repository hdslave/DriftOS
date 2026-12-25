// When the analog filter's two streams can go without service (audio_filter_loop_rest=1). Nothing uses the loop while
// the filter is off, yet FILTER SEND takes a period of silence and FILTER RETURN gives one that nobody hears. Once the
// SEND ring holds only silence, both streams run on by themselves. When the loop is needed again, each moves past
// exactly the periods it missed, so the loop's delay is the one it had. Host-testable; CodecGroup does the ALSA side.
#pragma once

namespace platform::imx6::io
{
class LoopRest
{
public:
    enum class Step
    {
        Serve, // transfer as usual
        Enter, // transfer this period, then rest
        Rest,  // no transfer
        Leave, // move past the missed periods, then transfer
    };
    // The longest rest: well inside the range of ALSA's stream positions, and a regular check that the loop still runs.
    static constexpr int kLongest = 4096;

    void reset(int ringPeriods) noexcept
    {
        ring_ = ringPeriods;
        quiet_ = missed_ = 0;
        resting_ = false;
    }
    // Once a period, before FILTER SEND's write. silent: nothing uses the loop and the period is all zeros.
    Step next(bool silent, bool healthy) noexcept
    {
        if (resting_)
        {
            ++missed_;
            if (silent && missed_ < kLongest)
                return Step::Rest;
            resting_ = false;
            quiet_ = 0;
            return Step::Leave;
        }
        quiet_ = silent && healthy ? quiet_ + 1 : 0;
        if (quiet_ <= ring_)
            return Step::Serve;
        resting_ = true;
        missed_ = 0;
        return Step::Enter;
    }
    bool resting() const noexcept { return resting_; }
    // At Leave: the periods each stream went without. SEND still gets this one; RETURN's was skipped before the engine ran.
    int missedWrites() const noexcept { return missed_ > 0 ? missed_ - 1 : 0; }
    int missedReads() const noexcept { return missed_; }

private:
    int ring_ = 0, quiet_ = 0, missed_ = 0;
    bool resting_ = false;
};
} // namespace platform::imx6::io
