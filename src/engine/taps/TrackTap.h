// One producer (audio) and one consumer (network). The producer fills the
// published slot in place and the consumer keeps it until its read completes.
#pragma once

#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace engine
{
class TrackTap
{
public:
    // Rows 0-31 carry the tracks: a mono session writes (L+R)/2 of track t
    // to row t, a stereo session writes its L and R to rows 2t and 2t+1.
    // Rows 32-37 carry the buses (master, FX return and phones, L and R).
    // A stereo session with buses adds the dry INPUT L and R in rows 38-39.
    // A session leaves the rows it does not carry unwritten; the reader
    // takes only its own session's rows.
    static constexpr int kBusChannels = 6;
    static constexpr int kInputChannels = 2;
    static constexpr int kTrackRows = 2 * kTracks;
    static constexpr int kBusBase = kTrackRows;
    static constexpr int kInputBase = kBusBase + kBusChannels;
    static constexpr int kChannels = kInputBase + kInputChannels;
    using BusSources = std::array<const float*, kBusChannels>;
    using InputSources = std::array<const float*, kInputChannels>;
    static constexpr std::uint32_t kCapacity = 2 * base::kMaxDevicePeriod / kBlockFrames; // see setPeriod
    static_assert(kCapacity > 0 && (kCapacity & (kCapacity - 1)) == 0);
    static_assert(kBlockFrames % 4 == 0 && std::atomic<std::uint32_t>::is_always_lock_free);

    // Adjacent slots can be read and written on different cores. Keep
    // the metadata off the next slot's first line and every row aligned.
    struct alignas(64) Block
    {
        std::array<std::array<float, kBlockFrames>, kChannels> samples;
        // Bit r: row r has sound. The producer only marks a silent row, it
        // does not write one. Read through row().
        std::uint64_t present = ~std::uint64_t {0};
        std::uint32_t index;
        std::uint32_t session;

        bool has(int r) const noexcept { return ((present >> r) & 1u) != 0; }
        const float* row(int r) const noexcept
        {
            return has(r) ? samples[static_cast<std::size_t>(r)].data() : kSilence.data();
        }
    };

    // The tap stays attached until the device stops. A new session rejects
    // even an in-flight producer that publishes after the old worker exits.
    void deactivate() noexcept { session_.store(0, std::memory_order_release); }
    void activate(bool buses = false, bool stereo = false) noexcept
    {
        trim(0);
        if (++nextSession_ == kStereo)
            nextSession_ = 1;
        session_.store(nextSession_ | (buses ? kBuses : 0) | (stereo ? kStereo : 0), std::memory_order_release);
    }

    // Before the device starts. The audio thread writes the slots in turn, and
    // each is 10 KB: using them all would push the engine's samples out of the
    // SP-16's shared cache. The sender reads the slots in place and can hold
    // one device period, so two are enough, and never less than 16 slots:
    // 23 ms at 64 frames, where it has been at most 2 ms late on a unit.
    void setPeriod(int frames) noexcept
    {
        std::uint32_t slots = 16;
        while (slots < kCapacity && static_cast<int>(slots) * kBlockFrames < 2 * frames)
            slots *= 2;
        slotsInUse_ = slots;
    }
    std::uint32_t capacity() const noexcept { return slotsInUse_; }

    void setPreFilter(bool pre) noexcept { preFilter_.store(pre, std::memory_order_relaxed); }
    bool wantsPreFilter() const noexcept
    {
        return (session_.load(std::memory_order_acquire) & kBuses) && preFilter_.load(std::memory_order_relaxed);
    }

    // `gain` (the mute-all ramp, null = unity) applies to tracks and buses.
    // The inputs are what the device delivered: never gained, never muted.
    void capture(const std::array<StereoBlock, kTracks>& tracks, std::uint16_t valid, const float* gain,
                 const BusSources& buses = {}, const InputSources& inputs = {}) noexcept
    {
        const auto session = session_.load(std::memory_order_acquire);
        if (session == 0)
            return;
        using base::simd::F32x4;
        const auto w = written_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) == slotsInUse_)
        {
            // Only the audio producer increments this counter. No atomic
            // read-modify-write retry loop on ARM when the network stalls.
            dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            return;
        }
        auto& block = slots_[w & (slotsInUse_ - 1)];
        block.session = session;
        block.index = w + dropped_.load(std::memory_order_relaxed); // gaps stay visible even when the queue was full
        std::uint64_t present = 0;
        const auto put = [&](int row, const float* src, const float* scale)
        {
            if (! src)
                return;
            present |= std::uint64_t {1} << row;
            auto& dst = block.samples[static_cast<std::size_t>(row)];
            if (! scale)
                std::memcpy(dst.data(), src, sizeof(float) * kBlockFrames);
            else
                for (std::size_t i = 0; i < dst.size(); i += 4)
                    (F32x4::load(src + i) * F32x4::load(scale + i)).store(dst.data() + i);
        };
        const bool stereo = (session & kStereo) != 0;
        for (std::size_t t = 0; t < tracks.size(); ++t)
        {
            if ((valid & (1u << t)) == 0) // absent strips can contain audio from an older block
                continue;
            const auto& src = tracks[t];
            const int row = static_cast<int>(t);
            if (stereo)
            {
                put(2 * row, src.l, gain);
                put(2 * row + 1, src.r, gain);
                continue;
            }
            present |= std::uint64_t {1} << row;
            auto& dst = block.samples[t];
            for (std::size_t i = 0; i < dst.size(); i += 4)
            {
                const auto mono = (F32x4::load(src.l + i) + F32x4::load(src.r + i)) * 0.5f;
                (gain ? mono * F32x4::load(gain + i) : mono).store(dst.data() + i);
            }
        }
        if (session & kBuses)
        {
            for (int c = 0; c < kBusChannels; ++c)
                put(kBusBase + c, buses[static_cast<std::size_t>(c)], gain);
            if (stereo)
                for (int c = 0; c < kInputChannels; ++c)
                    put(kInputBase + c, inputs[static_cast<std::size_t>(c)], nullptr);
        }
        block.present = present;
        written_.store(w + 1, std::memory_order_release);
    }

    // Consumer only. The borrowed slot cannot escape the callback.
    template <typename Fn> bool consume(Fn&& fn) noexcept
    {
        const auto r = read_.load(std::memory_order_relaxed);
        if (r == written_.load(std::memory_order_acquire))
            return false;
        const Block& block = slots_[r & (slotsInUse_ - 1)];
        if (block.session == session_.load(std::memory_order_acquire))
            fn(block);
        read_.store(r + 1, std::memory_order_release);
        return true;
    }

    // Consumer only: the block `ahead` of the oldest one not yet released, or
    // null. The producer leaves it alone until release().
    const Block* peek(std::uint32_t ahead) noexcept
    {
        for (;;)
        {
            const auto r = read_.load(std::memory_order_relaxed);
            if (written_.load(std::memory_order_acquire) - r <= ahead)
                return nullptr;
            const Block& block = slots_[(r + ahead) & (slotsInUse_ - 1)];
            if (block.session == session_.load(std::memory_order_acquire))
                return &block;
            if (ahead != 0)
                return nullptr; // another session's: skipped once it is the oldest
            release(1);
        }
    }
    void release(std::uint32_t count) noexcept
    {
        read_.store(read_.load(std::memory_order_relaxed) + count, std::memory_order_release);
    }

    // On a new timeline, retain only the latest device burst and priming margin.
    std::uint32_t trim(std::uint32_t keep) noexcept
    {
        const auto r = read_.load(std::memory_order_relaxed);
        const auto queued = written_.load(std::memory_order_acquire) - r;
        if (queued <= keep)
            return 0;
        const auto removed = queued - keep;
        read_.store(r + removed, std::memory_order_release);
        return removed;
    }

    std::uint32_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    alignas(64) static constexpr std::array<float, kBlockFrames> kSilence {};
    static constexpr std::uint32_t kBuses = 1u << 31, kStereo = 1u << 30;
    std::atomic<bool> preFilter_{false};
    std::uint32_t slotsInUse_ = kCapacity; // a power of two
    alignas(64) std::atomic<std::uint32_t> written_{0};
    std::atomic<std::uint32_t> dropped_{0};
    std::atomic<std::uint32_t> session_{1};
    std::uint32_t nextSession_ = 1; // control thread only, while the consumer is stopped
    alignas(64) std::atomic<std::uint32_t> read_{0};
    alignas(64) std::array<Block, kCapacity> slots_{};
};
} // namespace engine
