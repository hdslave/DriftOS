// Clocks and sleeping. All engine/MIDI timing uses the monotonic clock in nanoseconds; the wall clock is for file
// dates, logs and explicitly synchronized network audio only.
#pragma once

#include <cstdint>
#include <ctime>
#include <optional>

namespace base::os
{
std::int64_t monotonicNs() noexcept; // never jumps; arbitrary origin
// Unadjusted oscillator for pacing direct media against a physical sample clock.
// Its epoch is unrelated to monotonicNs(). Returns -1 when unavailable.
std::int64_t rawMonotonicNs() noexcept;
std::int64_t threadCpuNs() noexcept; // time spent running by the calling thread; -1 if unavailable
std::int64_t wallNs() noexcept;      // Unix time
// The stock kernel uses signed 32-bit seconds. Accept edits and network replies only in its usable range.
inline constexpr bool validWallTime(std::int64_t ns) noexcept
{
    return ns >= 1'577'836'800'000'000'000LL && ns < 2'147'483'648'000'000'000LL;
}
bool setWallNs(std::int64_t ns, bool fromNetwork) noexcept;
// The host time zone, or a fixed local offset on a unit without a time-zone database.
std::tm localWallTime(std::int64_t seconds, std::optional<int> utcOffsetMinutes = std::nullopt) noexcept;

// Sleep until an absolute monotonic time (no drift accumulates over repeated periods). Returns early only on a
// signal; callers re-check their own condition.
void sleepUntilNs(std::int64_t monotonicDeadline) noexcept;
void sleepForNs(std::int64_t duration) noexcept;

// A periodic or one-shot timer whose expirations are read through a pollable handle (Poller). Not for real-time
// threads' own pacing (they use sleepUntilNs): for loops that also wait on device handles.
class Timer
{
public:
    Timer() noexcept;
    ~Timer();
    Timer(const Timer&) = delete;
    Timer& operator= (const Timer&) = delete;
    Timer(Timer&& o) noexcept;
    Timer& operator= (Timer&& o) noexcept;

    bool valid() const noexcept { return handle_ >= 0; }
    // First expiry after `firstNs`, then every `periodNs` (0 = one shot). False on failure.
    bool arm(std::int64_t firstNs, std::int64_t periodNs) noexcept;
    void disarm() noexcept;
    // Number of expirations since the last call (0 if none).
    std::uint64_t consume() noexcept;
    int nativeHandle() const noexcept { return handle_; }

private:
    int handle_ = -1;
};
} // namespace base::os
