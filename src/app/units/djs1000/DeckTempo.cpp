// The DJS-1000's TEMPO fader (see DeckTempo.h).
#include "app/units/djs1000/DeckTempo.h"

#include "model/MusicTime.h"

#include <algorithm>
#include <cmath>

namespace app
{
namespace
{
constexpr double kSameBpm = 0.05; // tempos closer than this are the same
} // namespace

double DeckTempo::faderOffset(int raw) noexcept
{
    const int d = std::clamp(raw, 0, 1023) - kFaderCentre;
    if (std::abs(d) <= kFaderDeadZone)
        return 0.0;
    const double span = kFaderHalf - kFaderDeadZone;
    return std::clamp((d > 0 ? d - kFaderDeadZone : d + kFaderDeadZone) / span, -1.0, 1.0);
}

double DeckTempo::offset() const noexcept
{
    return reset_ ? 0.0 : faderOffset(raw_);
}

double DeckTempo::target() const noexcept
{
    const double t = base_ * (1.0 + offset() * kRanges[range_] / 100.0);
    return model::musictime::clampBpm(std::round(t * 10.0) / 10.0);
}

void DeckTempo::apply(bool force)
{
    if (! started_ || following_)
        return;
    const double t = target();
    if (! force && std::abs(t - posted_) < kSameBpm)
    {
        retry_ = false;
        return;
    }
    retry_ = ! post || ! post(t);
    if (retry_)
        return;
    posted_ = t;
    postedAt_ = feedBlock_;
}

void DeckTempo::frame(double bpm, std::uint64_t blocks, bool following, bool nudging)
{
    following_ = following;
    feedBlock_ = blocks;
    if (blocks == 0 || bpm <= 0.0)
        return; // the engine is not running yet
    if (! started_)
    {
        started_ = true;
        base_ = posted_ = bpm;
        if (offset() != 0.0 && ! following_)
            apply(true); // a fader read before the engine ran (the panel sends it again only when it moves)
        return;
    }
    if (following_)
    {
        // The clock sets the tempo. posted_ keeps the tempo the fader last set, for when the clock lets go.
        followed_ = true;
        handBackAt_ = blocks;
        return;
    }
    if (followed_)
    {
        // The clock let go (SYNC, or SYNC SOURCE in UTILITY): once the feed shows the internal tempo again, that is
        // the fader's own last tempo (the base stays) or another one (the new base, the fader applies on top).
        if (blocks < handBackAt_ + kSettleBlocks)
            return;
        followed_ = false;
        if (std::abs(bpm - posted_) < kSameBpm)
        {
            apply(false);
            return;
        }
        base_ = posted_ = bpm;
        retry_ = false;
        if (offset() != 0.0)
            apply(true);
        return;
    }
    if (retry_)
    {
        // Retry the latest request before using the feed as a new base (e.g. RESET was rejected).
        apply(true);
        return;
    }
    if (blocks < postedAt_ + kSettleBlocks)
        return;
    if (offset() == 0.0)
    {
        base_ = posted_ = bpm; // the fader leaves the tempo alone: whatever plays is the base
        return;
    }
    if (std::abs(bpm - posted_) >= kSameBpm && ! nudging)
    {
        base_ = bpm; // someone else set the tempo: it is the new base, the fader applies on top
        apply(true);
    }
}
} // namespace app
