// The pace of a save written in the background. A save walks the whole model (4 MB) and builds its chunks in memory.
// Done in one go on a small multi-core processor, that takes the shared cache and memory bus from the audio thread for
// tens of blocks, and a render that has time to spare misses its deadline although nothing holds it up. So the worker
// works in short pieces and rests between them.
//
// The thread that saves holds a Pace::Scope; the code below it (the codec, the bundle and its writer) calls
// Pace::point() between small pieces of work, and Pace::step() between tiny ones (a step lock, a cell), where reading
// the clock each time would cost as much as the work. Both do nothing on any other thread. hurry() ends the rests:
// whoever waits for the save calls it first.
#pragma once

#include <atomic>
#include <cstdint>

namespace services::store
{
class Pace
{
public:
    struct Rate
    {
        std::int64_t workNs = 300'000;   // about a fifth of an audio block of 64 frames
        std::int64_t restNs = 2'700'000; // then nearly two blocks for the audio thread to catch up
    };

    Pace() noexcept = default;
    explicit Pace(Rate rate) noexcept : rate_(rate) {}
    Pace(const Pace&) = delete;
    Pace& operator= (const Pace&) = delete;

    void hurry() noexcept { hurry_.store(true, std::memory_order_relaxed); } // any thread; a rest under way ends first
    std::uint32_t rests() const noexcept { return rests_.load(std::memory_order_relaxed); }
    // The longest piece of work between two rests, waiting for the medium included.
    std::uint32_t longestUs() const noexcept { return longestUs_.load(std::memory_order_relaxed); }

    static void point() noexcept
    {
        if (current_ != nullptr)
            current_->check();
    }
    static void step() noexcept // the clock is read at every 16th
    {
        if (current_ != nullptr && ++current_->steps_ % kSteps == 0)
            current_->check();
    }
    static constexpr std::uint32_t kSteps = 16;

    // Paces the calling thread while it lives.
    class Scope
    {
    public:
        explicit Scope(Pace& pace) noexcept;
        ~Scope() { current_ = before_; }
        Scope(const Scope&) = delete;
        Scope& operator= (const Scope&) = delete;

    private:
        Pace* before_;
    };

private:
    void check() noexcept;

    static inline thread_local Pace* current_ = nullptr;
    Rate rate_ {};
    std::int64_t since_ = 0; // when the current piece of work began
    std::uint32_t steps_ = 0;
    std::atomic<bool> hurry_ {false};
    std::atomic<std::uint32_t> rests_ {0}, longestUs_ {0};
};
} // namespace services::store
