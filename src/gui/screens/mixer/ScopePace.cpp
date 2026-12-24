#include "gui/screens/mixer/ScopePace.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
std::uint64_t ScopePace::step(std::uint64_t first, std::uint64_t total, double rate, double nowMs, bool held,
                              bool anew) noexcept
{
    constexpr int kSpan = 128;    // pictures: about two seconds
    constexpr double kSpare = 8.0; // samples that may wait for good
    constexpr double kMostAhead = 32.0; // samples a picture: under what ScopeRing's window has to spare
    constexpr double kEarly = 0.05; // of a refresh: a picture so much before one still counts for it
    constexpr int kOdd = 6;         // more in a row than late pictures make
    const double since = nowMs - atMs_, newest = static_cast<double>(total);
    atMs_ = nowMs;
    if (anew)
    {
        refreshes_ = 1.0;
        refreshAtMs_ = nowMs;
        end_ = newest;
        ahead_ = 0.0;
        least_ = 1e18;
        pictures_ = 0;
        odd_ = 0;
        return total;
    }
    // The refresh from the nearest whole number of them. A late picture and the early one after it say little of it and
    // do not count; when they are all far off, the display has another rate.
    const double whole = std::max(std::round(since / refreshMs_), 1.0), off = since - whole * refreshMs_;
    if (std::abs(off) < 0.1 * refreshMs_)
    {
        odd_ = 0;
        refreshMs_ += off / whole / 32.0;
    }
    else
    {
        odd_ = off < 0.0 ? std::min(odd_, 0) - 1 : std::max(odd_, 0) + 1;
        if (std::abs(odd_) > kOdd)
            refreshMs_ += off / whole / 8.0;
    }
    // The refreshes gone by, of which the pictures that were not late show where they are. Late by less than one it is
    // still the one it was for; later, it is for the next one too, and a picture before that has passed is none.
    refreshes_ = std::max(std::floor((nowMs - refreshAtMs_) / refreshMs_ + kEarly), 0.0);
    refreshAtMs_ += refreshes_ * refreshMs_;
    refreshAtMs_ = std::min(refreshAtMs_ + (nowMs - refreshAtMs_) / kSpan, nowMs);
    if (! held && refreshes_ > 0.0)
    {
        end_ = std::clamp(end_ + refreshes_ * refreshMs_ * 0.001 * rate + ahead_, static_cast<double>(first), newest);
        least_ = std::min(least_, newest - end_);
        if (++pictures_ == kSpan)
        {
            ahead_ = std::clamp((least_ - kSpare) / kSpan, 0.0, kMostAhead);
            least_ = 1e18;
            pictures_ = 0;
        }
    }
    return std::min(static_cast<std::uint64_t>(end_ + 0.5), total);
}
} // namespace gui::screens
