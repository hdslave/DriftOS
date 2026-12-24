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

constexpr double kMarginNs = 0.5 * kMs;  // a frame is complete so long before it must be, mostly
constexpr double kBeforeNs = 0.5 * kMs;  // the display is asked for a refresh so long before it is due
// A display tells that a refresh begins at some time in the pause between two pictures, which is a tenth of the whole
// at most: its first row is read then or by so much later. A picture is written from the top to the bottom too, much
// faster.
constexpr double kReading = 0.9;         // of a refresh, from the first row to the last
constexpr double kWritingNs = 1.0 * kMs; // the whole of a picture, at most
constexpr double kEarlyNs = 0.3 * kMs;   // one that changes everywhere comes so long before its refresh
constexpr double kGuardNs = 0.2 * kMs;   // and none comes nearer than this to a row that is read
constexpr float kFew = 0.1f;             // of the height: no more than a few rows
constexpr std::int64_t kAskAgainNs = 5'000'000'000;
constexpr int kMostLooks = 90, kMostFailures = 3, kUnmeasured = 32, kInTime = 8;
constexpr int kAnsweredWell = 100; // looks after which earlier failures are forgotten
constexpr double kMostly = 1.0 / 16.0;
constexpr double kMuchLongerNs = 2.0 * kMs, kApartNs = 0.3 * kMs;
constexpr double kSoonest = 1.3; // refreshes before its own that a slow frame begins
constexpr double kHalfWay = 0.5; // of a refresh, after which the longest of the flipped frames are complete
} // namespace

ChangedRows ChangedRows::of(std::span<const hal::Rect> changed, int height) noexcept
{
    if (changed.empty() || height <= 0)
        return {};
    // Areas beside each other or one above the other are one to the display. There are a few at most.
    int top = height, bottom = 0, tallTop = height, tallBottom = 0;
    for (const auto& c : changed)
    {
        int from = std::clamp(c.y, 0, height), to = std::clamp(c.y + c.height, 0, height);
        if (from >= to)
            continue;
        top = std::min(top, from);
        bottom = std::max(bottom, to);
        for (std::size_t more = changed.size(); more > 0; --more)
        {
            const int a = from, b = to;
            for (const auto& o : changed)
                if (o.y <= to && o.y + o.height >= from)
                {
                    from = std::max(std::min(from, o.y), 0);
                    to = std::min(std::max(to, o.y + o.height), height);
                }
            if (a == from && b == to)
                break;
        }
        if (static_cast<float>(to - from) > kFew * static_cast<float>(height))
        {
            tallTop = std::min(tallTop, from);
            tallBottom = std::max(tallBottom, to);
        }
    }
    const auto share = [height](int row) { return static_cast<float>(row) / static_cast<float>(height); };
    if (tallTop < tallBottom)
        return {share(tallTop), share(tallBottom), true};
    if (top < bottom)
        return {share(top), share(bottom), false};
    return {0.5f, 0.5f, false}; // nothing
}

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
    : clock_(clock), display_(display), surface_(surface), refresh_(nominalHz), takesNs_(0.5e9 / nominalHz),
      mostlyNs_(takesNs_)
{
}

double FramePacer::afterNs(const ChangedRows& rows) const noexcept
{
    const double read = kReading * refresh_.periodNs() - kWritingNs;
    return std::max(static_cast<double>(rows.top) * read - kGuardNs, -kEarlyNs);
}

double FramePacer::beforeNs(const ChangedRows& rows) const noexcept
{
    const double left = static_cast<double>(1.0f - rows.bottom) * kReading * refresh_.periodNs();
    return std::max(left - kGuardNs, kEarlyNs);
}

// What the next frames change is what the last ones did: the most of it counts, for a while.
void FramePacer::plan(const ChangedRows& rows) noexcept
{
    const auto join = [](ChangedRows& to, const ChangedRows& r)
    {
        if (r.tall == to.tall)
            to = {std::min(to.top, r.top), std::max(to.bottom, r.bottom), r.tall};
        else if (r.tall)
            to = r;
    };
    if (sinceRows_ == 0)
        changing_ = rows;
    else
        join(changing_, rows);
    join(rows_, rows);
    if (++sinceRows_ < kPage)
        return;
    rows_ = changing_;
    sinceRows_ = 0;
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
    // the next: it is shown when it is complete. A second one soon after it counts.
    const double period = refresh_.periodNs();
    const double took = std::min(static_cast<double>(tookNs) + kMarginNs, 2.0 * period);
    const bool rare = unmeasured_ > 0; // the only one in a while
    unmeasured_ = 0;
    const bool longer = took > takesNs_ + kMuchLongerNs, alone = longer && sinceLonger_ >= kSoon;
    sinceLonger_ = longer ? 0 : std::min(sinceLonger_ + 1, kSoon);
    if (alone)
        return;
    longestNs_ = std::max(longestNs_, took);
    takesNs_ = std::max(takesNs_, took);
    if (rare || ++sinceTakes_ >= kPage)
    {
        takesNs_ = std::exchange(longestNs_, 0.0);
        sinceTakes_ = 0;
    }
    // Frames that fit into a refresh on average catch up after one that did not.
    mostlyNs_ += (took - mostlyNs_) * (rare ? 0.5 : kMostly);
    slow_ = mostlyNs_ > period;
}

// When the frame for a refresh begins.
std::int64_t FramePacer::startFor(std::int64_t refresh) const noexcept
{
    const double period = refresh_.periodNs();
    double before = 0.0;
    if (surface_.showing() != hal::Showing::AtOnce)
        // The display takes the last one complete before a refresh. Half way between two, the longer and the shorter
        // ones still fall between the same two, and none takes the place of another.
        before = std::clamp(takesNs_ - kHalfWay * period, -0.3 * period, period);
    else if (slow_)
        // Nobody waits for it: in the middle of the time in which it may come.
        before = std::min(mostlyNs_ - 0.5 * (afterNs(rows_) - beforeNs(rows_)), kSoonest * period);
    else
    {
        // One that is to see its refresh begin is complete before that. Where a few rows change, one that comes too
        // late is not torn, but its refresh shows the one before again: they have half the time to spare.
        const double spare = refresh_.due(beganNs_) ? 0.0 : afterNs(rows_) * (rows_.tall ? 1.0 : 0.5);
        before = std::max(takesNs_, 2.0 * kMs) - spare;
    }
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

void FramePacer::beforeShown(std::span<const hal::Rect> changed) noexcept
{
    const auto rows = ChangedRows::of(changed, surface_.size().height);
    plan(rows);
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
        // It began as early as a slow one: now that they are quick, the next is still in time for the same refresh.
        if (held() && startFor(target_) > clock_.monotonicNs())
            --target_;
        return;
    }
    const auto due = refresh_.at(target_);
    const auto last = due + static_cast<std::int64_t>(afterNs(rows));
    auto now = clock_.monotonicNs();
    if (now < last)
    {
        surface_.finish();
        now = clock_.monotonicNs();
    }
    learn(now - beganNs_);
    if (now >= last)
    {
        ++tally_.late;
        return;
    }
    ++tally_.onTime;
    if (lookBefore(due))
        return;
    // The display is at the rows that change, for the refresh before.
    const auto first = due - static_cast<std::int64_t>(beforeNs(rows));
    if (! rows.tall || now >= first)
        return;
    tally_.heldNs += static_cast<double>(first - now);
    clock_.sleepUntilNs(first);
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
