// One frame for each refresh of the display. A timer of 60 frames a second beside a panel of 59.5 Hz makes a picture
// too many every other second, one that nobody sees, and where the display's own memory is drawn on, the place where
// a new picture meets the old one wanders over the screen. FramePacer learns when the refreshes begin (RefreshClock)
// and starts each frame so that it is complete just before the display comes to what changed in it.
//
// The display reads its memory from the top to the bottom, all through a refresh. A new picture may be put there at any
// time but while it reads the rows that change (ChangedRows): a page whose upper fifth stands still has a fifth of a
// refresh more to be complete in, and can begin that much later. That is where a picture is newest when it is seen.
//
// It does not make the program slower: a frame that is not complete in time is shown at once and the next one follows
// it without a pause, as with the timer, and where frames take longer than a refresh, the GPU still draws one while
// the CPU works on the next. A long frame now and then makes no other frame wait. The display is asked only for the
// few refreshes that RefreshClock needs; every other time is worked out, and a display that cannot tell leaves the
// program on the timer.
#pragma once

#include "hal/Clock.h"
#include "hal/Display.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace app
{
// When a display's refreshes begin, from a few of them seen. A program that is woken for one is woken a little late and
// now and then much too late, never early: the line goes through the earliest ones.
class RefreshClock
{
public:
    explicit RefreshClock(double nominalHz) noexcept : nominalNs_(1e9 / nominalHz), periodNs_(nominalNs_) {}

    void add(std::int64_t seenNs) noexcept; // a refresh began, seen now
    void forget() noexcept;
    // Its times can be trusted at `nowNs`; the longer it was watched, the longer they can.
    bool knows(std::int64_t nowNs) const noexcept;
    bool fading(std::int64_t nowNs) const noexcept; // half of that time is over
    // Another look is worth it: soon at first, then every two seconds.
    bool due(std::int64_t nowNs) const noexcept;
    double periodNs() const noexcept { return periodNs_; }
    std::int64_t at(std::int64_t refresh) const noexcept;    // when that one begins
    std::int64_t after(std::int64_t timeNs) const noexcept;  // the first one to begin after a time

private:
    static constexpr std::size_t kSeen = 24, kFirst = 10; // looks kept; looks before the first answer
    struct Look
    {
        std::int64_t refresh = 0, ns = 0;
    };
    const Look& look(std::size_t i) const noexcept { return looks_[(begin_ + i) % kSeen]; } // 0: the oldest
    bool fit(double limitNs) noexcept;

    std::array<Look, kSeen> looks_ {};
    std::size_t begin_ = 0, count_ = 0;
    double nominalNs_, periodNs_;
    std::int64_t originNs_ = 0; // when refresh 0 began
    bool fitted_ = false;
    int astray_ = 0; // looks in a row far from where they were expected
};

// The rows of a frame that a display must not read while they change, as shares of its height. A few rows are read so
// fast that nobody sees which half was new: a frame that changes no more is shown whenever it is complete.
struct ChangedRows
{
    float top = 0.0f, bottom = 1.0f;
    bool tall = true; // false: nothing but a few rows here and there, between these two

    // `changed`: the areas that did, none for all of them.
    static ChangedRows of(std::span<const hal::Rect> changed, int height) noexcept;
};

class FramePacer
{
public:
    // What the frames came to, for the log.
    struct Tally
    {
        std::uint64_t onTime = 0, late = 0; // shown before the display came to what changed; complete after that
        std::uint64_t free = 0;             // nobody waited for them: slow ones, or flipped by the display itself
        std::uint64_t looks = 0;            // refreshes waited for
        double heldNs = 0.0;                // complete frames' wait for theirs, together
    };

    FramePacer(hal::Clock& clock, hal::Display& display, hal::RenderSurface& surface, double nominalHz) noexcept;

    void begin() noexcept;  // a frame begins
    // It has been handed over, and these areas changed (none: all of it). Returns when it should be shown.
    void beforeShown(std::span<const hal::Rect> changed) noexcept;
    // When the next frame begins; `timerNs`: when it would without a display to follow.
    std::int64_t next(std::int64_t timerNs) noexcept;
    // When the refresh that the frame begun last is for begins; 0 where that is not known.
    std::int64_t refreshNs() const noexcept { return following_ && planned_ ? refresh_.at(target_) : 0; }
    void rest() noexcept { planned_ = false; } // the frames stop for a while: the next one comes when it comes

    bool following() const noexcept { return following_; }
    double refreshHz() const noexcept { return 1e9 / refresh_.periodNs(); }
    const Tally& tally() const noexcept { return tally_; }

private:
    static constexpr int kSoon = 8; // frames
    // Frames are seen to their end, and wait to be shown where that is needed.
    bool held() const noexcept { return ! slow_ && surface_.showing() == hal::Showing::AtOnce; }
    // From a refresh's beginning, how long a picture may still come before the display reads its first changed row; and
    // from when on it may come before that beginning, as the display has read the last one.
    double afterNs(const ChangedRows& rows) const noexcept;
    double beforeNs(const ChangedRows& rows) const noexcept;
    void plan(const ChangedRows& rows) noexcept;
    bool look() noexcept; // waits for a refresh
    bool lookBefore(std::int64_t due) noexcept;
    void learn(std::int64_t tookNs) noexcept;
    std::int64_t startFor(std::int64_t refresh) const noexcept;
    void giveUp(std::int64_t nowNs) noexcept;

    hal::Clock& clock_;
    hal::Display& display_;
    hal::RenderSurface& surface_;
    RefreshClock refresh_;
    Tally tally_;
    std::int64_t beganNs_ = 0, apartNs_ = 0; // this frame; from the one before it to this
    std::int64_t target_ = 0;                // the refresh this frame is for
    std::int64_t askAgainNs_ = 0;            // after a display that did not answer
    // How long a frame takes at the most, but for a few of them, and what it changes: of the last kPage to twice as
    // many frames, by the ones before and the ones since.
    static constexpr int kPage = 48;
    double takesNs_, longestNs_ = 0.0;
    ChangedRows rows_, changing_;
    int sinceTakes_ = 0, sinceRows_ = 0;
    double mostlyNs_; // how long one takes on average
    int looking_ = 0, failures_ = 0;
    int answered_ = 0;        // looks since a failure
    int unmeasured_ = 0;      // frames since one was measured to its end
    int apart_ = 0;           // in a row, further apart than refreshes
    int sinceLonger_ = kSoon; // measured frames since one that took much longer than the others
    int inTime_ = 0;          // in a row, while the timer has them
    bool planned_ = false, following_ = false;
    bool slow_ = false; // frames take longer than a refresh
    bool told_ = false; // the log has the rate
};
} // namespace app
