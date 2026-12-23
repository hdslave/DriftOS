#include "app/FramePacer.h"

#include "base/Log.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace app
{
namespace
{
constexpr double kMs = 1e6;
constexpr double kNominalSpan = 0.08; // a display's rate and the one it goes by, apart at most
constexpr double kScatter = 0.4 * kMs; // looks this near the line are on it
constexpr double kAstray = 2.0 * kMs;

constexpr double kMarginNs = 0.6 * kMs;  // a frame is complete so long before its refresh, mostly
constexpr double kBeforeNs = 0.5 * kMs;  // the display is asked for a refresh so long before it is due
constexpr std::int64_t kAskAgainNs = 5'000'000'000;
constexpr int kMostLooks = 90, kMostFailures = 3, kUnmeasured = 32, kInTime = 8;
constexpr int kAnsweredWell = 100; // looks after which earlier failures are forgotten
constexpr double kUp = 0.5;
constexpr double kMuchLongerNs = 2.0 * kMs, kApartNs = 0.3 * kMs;
constexpr double kHalfWay = 0.6; // of a refresh, after which the longest of the slow frames are complete
} // namespace

void RefreshClock::forget() noexcept
{
    begin_ = count_ = 0;
    fitted_ = false;
    astray_ = 0;
    periodNs_ = nominalNs_;
}

std::int64_t RefreshClock::at(std::int64_t refresh) const noexcept
{
    return originNs_ + std::llround(static_cast<double>(refresh) * periodNs_);
}

std::int64_t RefreshClock::after(std::int64_t timeNs) const noexcept
{
    auto refresh = static_cast<std::int64_t>(std::floor(static_cast<double>(timeNs - originNs_) / periodNs_));
    while (at(refresh) <= timeNs)
        ++refresh;
    return refresh;
}

bool RefreshClock::knows(std::int64_t nowNs) const noexcept
{
    if (! fitted_)
        return false;
    const auto newest = look(count_ - 1).ns;
    return nowNs - newest <= 4 * (newest - look(0).ns);
}

bool RefreshClock::fading(std::int64_t nowNs) const noexcept
{
    return fitted_ && ! knows(nowNs + (nowNs - look(count_ - 1).ns));
}

bool RefreshClock::due(std::int64_t nowNs) const noexcept
{
    if (! fitted_)
        return true;
    const auto newest = look(count_ - 1).ns;
    return nowNs - newest > std::min<std::int64_t>((newest - look(0).ns) / 4, 2'000'000'000);
}

// The straight line through the looks no more than `limitNs` later than the one there is.
bool RefreshClock::fit(double limitNs) noexcept
{
    const auto base = look(count_ - 1);
    double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    for (std::size_t i = 0; i < count_; ++i)
    {
        const auto& l = look(i);
        if (static_cast<double>(l.ns - at(l.refresh)) > limitNs)
            continue;
        const auto x = static_cast<double>(l.refresh - base.refresh), y = static_cast<double>(l.ns - base.ns);
        n += 1.0;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    const double spread = n * sxx - sx * sx;
    if (n < 0.5 * static_cast<double>(std::min(count_, kFirst)) || spread <= 0.0)
        return false;
    periodNs_ = (n * sxy - sx * sy) / spread;
    originNs_ = base.ns + std::llround((sy - sx * periodNs_) / n - static_cast<double>(base.refresh) * periodNs_);
    return true;
}

void RefreshClock::add(std::int64_t seenNs) noexcept
{
    std::int64_t refresh = 0;
    if (count_ > 0)
    {
        const auto& newest = look(count_ - 1);
        const auto since = static_cast<double>(seenNs - newest.ns);
        if (! fitted_ && since * kNominalSpan > 0.4 * nominalNs_)
        {
            // Too long ago to tell how many refreshes there were, as the rate is not known yet.
            forget();
            add(seenNs);
            return;
        }
        refresh = fitted_ ? std::llround(static_cast<double>(seenNs - originNs_) / periodNs_)
                          : newest.refresh + std::max<std::int64_t>(std::llround(since / nominalNs_), 1);
        if (fitted_ && std::abs(static_cast<double>(seenNs - at(refresh))) > kAstray)
        {
            // Woken much too late, most likely. Again and again, the display has another rate or was off.
            if (++astray_ >= 4)
                forget();
            return;
        }
        if (refresh <= newest.refresh)
            return;
    }
    astray_ = 0;
    if (count_ == 0)
        originNs_ = seenNs;
    if (count_ == kSeen)
        begin_ = (begin_ + 1) % kSeen;
    else
        ++count_;
    looks_[(begin_ + count_ - 1) % kSeen] = {refresh, seenNs};
    if (count_ < kFirst)
        return;
    // All of them, then those on the line or before it, twice: the late ones no longer pull it.
    bool good = fit(1e18) && fit(0.0) && fit(kScatter);
    int on = 0;
    for (std::size_t i = 0; good && i < count_; ++i)
        on += std::abs(static_cast<double>(look(i).ns - at(look(i).refresh))) <= kScatter ? 1 : 0;
    good = good && 2 * on > static_cast<int>(count_) && std::abs(periodNs_ / nominalNs_ - 1.0) < kNominalSpan;
    fitted_ = good;
    if (good)
        return;
    periodNs_ = nominalNs_;
    if (count_ == kSeen)
        forget();
}

FramePacer::FramePacer(hal::Clock& clock, hal::Display& display, hal::RenderSurface& surface, double nominalHz) noexcept
    : clock_(clock), display_(display), surface_(surface), refresh_(nominalHz), takesNs_(0.5e9 / nominalHz)
{
}

// Off, or no such display. The timer has the frames for a while, after some of these for good.
void FramePacer::giveUp(std::int64_t nowNs) noexcept
{
    refresh_.forget();
    looking_ = answered_ = 0;
    askAgainNs_ = nowNs + kAskAgainNs;
    if (++failures_ < kMostFailures)
        return;
    askAgainNs_ = std::int64_t {1} << 62;
    APP_LOG_INFO("loop", "frames keep the timer: the display does not tell its refreshes");
}

bool FramePacer::look() noexcept
{
    const auto asked = clock_.monotonicNs();
    const bool answered = display_.waitForRefresh();
    const auto now = clock_.monotonicNs();
    ++tally_.looks;
    const bool good = answered && static_cast<double>(now - asked) < 3.0 * refresh_.periodNs();
    if (good)
    {
        refresh_.add(now);
        if (++answered_ == kAnsweredWell)
            failures_ = 0;
    }
    else
        giveUp(now);
    if (! refresh_.knows(now))
        planned_ = false; // the plan was made with what is forgotten now
    return good;
}

void FramePacer::learn(std::int64_t tookNs) noexcept
{
    // Frames of one page take much the same time. One that takes much longer, as when a page opens, says little about
    // the next: it is shown when it is complete. A second one soon after it counts, up at once and down slowly.
    const double period = refresh_.periodNs();
    const double took = std::min(static_cast<double>(tookNs) + kMarginNs, 2.0 * period);
    const double down = unmeasured_ > 0 ? 0.6 : 0.010;
    unmeasured_ = 0;
    const bool longer = took > takesNs_ + kMuchLongerNs, alone = longer && sinceLonger_ >= kSoon;
    sinceLonger_ = longer ? 0 : std::min(sinceLonger_ + 1, kSoon);
    if (alone)
        return;
    takesNs_ += (took - takesNs_) * (took > takesNs_ ? kUp : down);
    slow_ = takesNs_ > period - (slow_ ? 1.5 * kMs : 0.0);
}

// When the frame for a refresh begins.
std::int64_t FramePacer::startFor(std::int64_t refresh) const noexcept
{
    // A frame that nothing holds is complete as far from a refresh as it can be, half way between two: then the longer
    // and the shorter ones still fall between the same two, and none takes the place of another.
    const double period = refresh_.periodNs();
    const double before = held() ? std::max(takesNs_, 2.0 * kMs)
                                 : std::clamp(takesNs_ - kHalfWay * period, -0.3 * period, period);
    return refresh_.at(refresh) - static_cast<std::int64_t>(before);
}

void FramePacer::begin() noexcept
{
    const auto before = std::exchange(beganNs_, clock_.monotonicNs());
    apartNs_ = beganNs_ - before;
    if (! following_ || ! planned_)
        return;
    // A frame that began a little late is still for its own refresh; one after a long frame is for the next to come.
    ++target_;
    if (static_cast<double>(beganNs_ - refresh_.at(target_)) > 0.5 * refresh_.periodNs())
        target_ = refresh_.after(beganNs_);
}

void FramePacer::beforeShown() noexcept
{
    // The first frame after a rest is not planned: what the user did shows at once.
    if (! following_ || ! planned_)
        return;
    if (! held())
    {
        // Nothing is left to wait for, and the GPU may still be at this frame when the CPU begins the next. How long a
        // whole frame takes is then seen from one in a while. Where one after the other comes later than the next refresh,
        // they take that long at least, and have no time to spare for a closer look.
        ++tally_.free;
        const bool apart = static_cast<double>(apartNs_) > refresh_.periodNs() + kApartNs;
        apart_ = apart ? std::min(apart_ + 1, kSoon) : 0;
        if (apart_ == kSoon)
            learn(apartNs_);
        else if (++unmeasured_ >= kUnmeasured)
        {
            surface_.finish();
            learn(clock_.monotonicNs() - beganNs_);
        }
        return;
    }
    const auto due = refresh_.at(target_);
    auto now = clock_.monotonicNs();
    if (now < due)
    {
        surface_.finish();
        now = clock_.monotonicNs();
    }
    learn(now - beganNs_);
    if (now >= due)
    {
        ++tally_.late;
        return;
    }
    ++tally_.onTime;
    tally_.heldNs += static_cast<double>(due - now);
    if (! lookBefore(due))
        clock_.sleepUntilNs(due);
}

// Another look at a refresh that is to come, when it is time for one: true when that has taken until it began.
bool FramePacer::lookBefore(std::int64_t due) noexcept
{
    if (! refresh_.due(clock_.monotonicNs()))
        return false;
    clock_.sleepUntilNs(due - static_cast<std::int64_t>(kBeforeNs));
    return static_cast<double>(due - clock_.monotonicNs()) > 0.2 * kBeforeNs && look();
}

std::int64_t FramePacer::next(std::int64_t timerNs) noexcept
{
    const auto now = clock_.monotonicNs();
    const bool known = refresh_.knows(now);
    if (known != following_)
    {
        following_ = known;
        planned_ = false;
        inTime_ = 0;
        if (known)
        {
            looking_ = 0;
            if (! std::exchange(told_, true))
                APP_LOG_INFO("loop", "frames follow the display: %.3f Hz", refreshHz());
        }
        else
            refresh_.forget();
    }
    if (! following_)
    {
        // Looking for a refresh takes the pause after a frame, so it is left until frames have one.
        inTime_ = timerNs > now ? std::min(inTime_ + 1, kInTime) : 0;
        if (now < askAgainNs_ || inTime_ < kInTime)
            return timerNs;
        if (++looking_ > kMostLooks)
        {
            giveUp(now);
            return timerNs;
        }
        return look() ? clock_.monotonicNs() : timerNs;
    }
    if (! planned_)
    {
        planned_ = true;
        target_ = refresh_.after(now) - 1;
    }
    const auto start = startFor(target_ + 1);
    if (held() && ! refresh_.fading(now))
        return start;
    // No frame waits for a refresh, or none has been drawn for a while: one is looked at when it comes before the next
    // frame, or when it has been too long.
    const auto passing = refresh_.at(refresh_.after(now));
    if (refresh_.fading(now) ? look() : start > passing && lookBefore(passing))
        return std::max(start, clock_.monotonicNs());
    return start;
}
} // namespace app
