// Time for the platform-independent code above the engine: the UI loop, animations, coalescing windows, MIDI
// scheduling. Real platforms use the monotonic clock; the headless platform can run a virtual clock that tests
// advance explicitly. The engine itself counts frames, not nanoseconds.
#pragma once

#include <cstdint>

namespace hal
{
class Clock
{
public:
    virtual ~Clock() = default;
    virtual std::int64_t monotonicNs() const noexcept = 0;
    virtual std::int64_t wallNs() const noexcept = 0;
    // False when the wall clock is not set (the unit boots at 2016): file dates are then not meaningful.
    virtual bool wallTrusted() const noexcept { return true; }
    virtual bool canSetWall() const noexcept { return false; }
    virtual bool setWallNs(std::int64_t, bool) noexcept { return false; }
    virtual void sleepUntilNs(std::int64_t deadline) noexcept = 0;
};

// The operating system's clocks.
class SystemClock final : public Clock
{
public:
    explicit SystemClock(bool settable = false) noexcept : settable_(settable) {}
    std::int64_t monotonicNs() const noexcept override;
    std::int64_t wallNs() const noexcept override;
    bool wallTrusted() const noexcept override;
    bool canSetWall() const noexcept override { return settable_; }
    bool setWallNs(std::int64_t ns, bool fromNetwork) noexcept override;
    void sleepUntilNs(std::int64_t deadline) noexcept override;
private:
    bool settable_;
};
} // namespace hal
