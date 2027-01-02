// The UI owns all controller mapping and touch decisions. Once it has accepted
// a gesture the audio thread can follow its CC and the matching lift
// between UI updates. This history never consumes the controller's tap queue.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::midi_rt
{
class SurfaceMotion
{
public:
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    using Serial = std::uint32_t;
    struct Cursor
    {
        const SurfaceMotion* source = nullptr; // engine-owned, never a port or player pointer
        Serial serial = 0;
        std::uint16_t cc = 0; // status and controller number
        std::uint16_t release = 0; // matching note-off status and note, or zero for CC only
        double framesPerCount = 0;
    };

    // Reader only. Stamp every tapped message, including barriers such as
    // touch release, layer switches and other controls. Publish a whole read
    // only after the parser and the ordinary tap queue have accepted it.
    Serial append(std::int64_t timeNs, const std::array<std::uint8_t, 3>& bytes) noexcept
    {
        const auto serial = ++written_;
        auto& item = ring_[serial % kSize];
        const auto tag = static_cast<std::uint64_t>(serial) << 32;
        const auto value = (static_cast<Serial>(bytes[0]) << 16) | (static_cast<Serial>(bytes[1]) << 8) | bytes[2];
        item.time.store(tag | static_cast<Serial>(timeNs), std::memory_order_relaxed);
        item.data.store(tag | value, std::memory_order_relaxed);
        return serial;
    }
    void publish() noexcept
    {
        // Reports received while learning must not replay on re-enable.
        if (! enabled_.load(std::memory_order_acquire))
            written_ += kSize;
        published_.store(written_, std::memory_order_release);
    }
    // Reader, or after joining it. A new attachment cannot continue an old turn.
    void interrupt() noexcept
    {
        written_ += kSize;
        published_.store(written_, std::memory_order_release);
    }
    void enable(bool on) noexcept { enabled_.store(on, std::memory_order_release); }

    // Audio thread. A writer may already be wrapping the ring. Both words
    // must name the expected report. Never spin or read a partial replacement.
    bool next(Cursor& cursor, std::int64_t now, std::int64_t& timeNs, int& delta, bool& lift) const noexcept
    {
        const auto end = published_.load(std::memory_order_acquire);
        if (end == cursor.serial || end - cursor.serial > kSize || ! enabled_.load(std::memory_order_acquire))
            return false;
        auto serial = cursor.serial;
        do
        {
            ++serial;
            const auto& item = ring_[serial % kSize];
            const auto data = item.data.load(std::memory_order_relaxed);
            const auto key = static_cast<std::uint16_t>(data >> 8);
            if (data >> 32 != serial)
                return false;
            lift = key != cursor.cc;
            if (lift)
            {
                // Independent mixer CCs can interleave with the wheel.
                // Only the accepted touch's own release may end the grab.
                if ((key >> 12) == 0xb && (key >> 8) != (cursor.cc >> 8))
                    continue;
                const auto off = cursor.release;
                if (! off || (key != off && (key != (off | 0x1000) || (data & 0xffu) != 0)))
                    return false;
            }
            else
            {
                delta = static_cast<int>(data & 127u) - 64;
                if (! delta)
                    continue;
            }
            const auto time = item.time.load(std::memory_order_relaxed);
            if (time >> 32 != serial)
                return false;
            // Only a few milliseconds of history are useful. Recover the nearby
            // timestamp across the low word wrapping, even if the block is early.
            const auto age = static_cast<std::int32_t>(static_cast<Serial>(now) - static_cast<Serial>(time));
            if (age < -20'000'000 || age > 50'000'000)
                return false;
            timeNs = now - age;
            cursor.serial = serial;
            return true;
        } while (serial != end);
        return false;
    }

private:
    static constexpr Serial kSize = 32;
    struct Item
    {
        std::atomic<std::uint64_t> time {0}, data {0};
    };
    std::array<Item, kSize> ring_ {};
    Serial written_ = 0;
    std::atomic<Serial> published_ {0};
    std::atomic<bool> enabled_ {false};
};
} // namespace engine::midi_rt
