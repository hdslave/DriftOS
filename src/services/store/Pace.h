// The pace of a save written in the background. A save walks the whole model (4 MB) and builds its chunks in memory.
// Done in one go on a small multi-core processor, that takes the shared cache and memory bus from the audio thread for
// tens of blocks, and a render that has time to spare misses its deadline although nothing holds it up. So the worker
// works in short pieces and rests between them. A piece is short in time and in memory: looking through scenes that hold
// nothing is quick work, and would replace a good part of the cache within the time alone.
//
// The thread that saves holds a Pace::Scope; the code below it (the codec, the bundle and its writer) calls
// Pace::point() between small pieces of work, with the memory each went through, and Pace::step() between tiny ones
// (a step lock, a cell), where reading the clock each time would cost as much as the work. Pace::rest() rests however
// little was done: before a save first writes to the medium and after each file, calls that no pace can split, so
// that each meets an audio thread that has caught up. All three do nothing on any other thread. hurry() ends the
// rests: whoever waits for the save calls it first.
//
// The DECK tracks' songs are read and listened to at such a pace too (services/decks/DeckStreamer.h).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace services::store
{
class Pace
{
public:
    struct Rate
    {
        std::int64_t workNs = 300'000;   // about a fifth of an audio block of 64 frames
        std::int64_t restNs = 2'700'000; // then nearly two blocks for the audio thread to catch up
        std::size_t bytes = 64 * 1024;   // or once this much was gone through, whichever comes first
    };

    Pace() noexcept = default;
    explicit Pace(Rate rate) noexcept : rate_(rate) {}
    // Called after each rest, itself unpaced: for what cannot wait until the work is done. True: rest once more.
    Pace(Rate rate, std::function<bool()> between) : rate_(rate), between_(std::move(between)) {}
    Pace(const Pace&) = delete;
    Pace& operator= (const Pace&) = delete;

    // Any thread; a rest under way ends first. Off: it rests again (a SAVE does while music plays).
    void hurry(bool on = true) noexcept { hurry_.store(on, std::memory_order_relaxed); }
    // Replaces the rest sleep (scheduler thread only; must outlive the Scope that uses it).
    void setWait(std::function<void(std::int64_t)> wait) noexcept { wait_ = std::move(wait); }
    std::uint32_t rests() const noexcept { return rests_.load(std::memory_order_relaxed); }
    // The longest piece of work between two rests, waiting for the medium included.
    std::uint32_t longestUs() const noexcept { return longestUs_.load(std::memory_order_relaxed); }

    static void point(std::size_t bytes = 0) noexcept
    {
        if (current_ == nullptr)
            return;
        current_->bytes_ += bytes;
        current_->check();
    }
    static void step() noexcept // the clock is read at every 16th
    {
        if (current_ != nullptr && ++current_->steps_ % kSteps == 0)
            current_->check();
    }
    static void rest() noexcept
    {
        if (current_ != nullptr)
            current_->check(true);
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
    void check(bool due = false) noexcept;

    static inline thread_local Pace* current_ = nullptr;
    Rate rate_ {};
    std::function<bool()> between_;
    std::function<void(std::int64_t)> wait_;
    std::int64_t since_ = 0; // when the current piece of work began
    std::size_t bytes_ = 0;  // what it went through so far
    std::uint32_t steps_ = 0;
    bool hurried_ = false;   // since the last rest
    std::atomic<bool> hurry_ {false};
    std::atomic<std::uint32_t> rests_ {0}, longestUs_ {0};
};
} // namespace services::store
