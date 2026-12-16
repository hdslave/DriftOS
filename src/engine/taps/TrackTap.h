// One producer (audio) and one consumer (network). The producer fills the
// published slot in place and the consumer keeps it until its read completes.
#pragma once

#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine
{
class TrackTap
{
public:
    static constexpr std::uint32_t kCapacity = base::kMaxDevicePeriod / kBlockFrames;
    static_assert(kCapacity > 0 && (kCapacity & (kCapacity - 1)) == 0);
    static_assert(kBlockFrames % 4 == 0 && std::atomic<std::uint32_t>::is_always_lock_free);

    // Adjacent slots can be read and written on different cores. Keep
    // the metadata off the next slot's first line and every row aligned.
    struct alignas(64) Block
    {
        std::array<std::array<float, kBlockFrames>, kTracks> samples;
        std::uint32_t index;
        std::uint32_t session;
    };

    // The tap stays attached until the device stops. A new session rejects
    // even an in-flight producer that publishes after the old worker exits.
    void deactivate() noexcept { session_.store(0, std::memory_order_release); }
    void activate() noexcept
    {
        trim(0);
        if (++nextSession_ == 0)
            ++nextSession_;
        session_.store(nextSession_, std::memory_order_release);
    }

    void capture(const std::array<StereoBlock, kTracks>& tracks, std::uint16_t valid, const float* gain) noexcept
    {
        const auto session = session_.load(std::memory_order_acquire);
        if (session == 0)
            return;
        using base::simd::F32x4;
        const auto w = written_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) == kCapacity)
        {
            // Only the audio producer increments this counter. No atomic
            // read-modify-write retry loop on ARM when the network stalls.
            dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            return;
        }
        auto& block = slots_[w % kCapacity];
        block.session = session;
        block.index = w + dropped_.load(std::memory_order_relaxed); // gaps stay visible even when the queue was full
        for (std::size_t t = 0; t < tracks.size(); ++t)
        {
            auto& dst = block.samples[t];
            if ((valid & (1u << t)) == 0)
            {
                dst.fill(0.0f); // absent strips can contain audio from an older block
                continue;
            }
            const auto& src = tracks[t];
            for (std::size_t i = 0; i < dst.size(); i += 4)
            {
                const auto mono = (F32x4::load(src.l + i) + F32x4::load(src.r + i)) * 0.5f;
                (gain ? mono * F32x4::load(gain + i) : mono).store(dst.data() + i);
            }
        }
        written_.store(w + 1, std::memory_order_release);
    }

    // Consumer only. The borrowed slot cannot escape the callback.
    template <typename Fn> bool consume(Fn&& fn) noexcept
    {
        const auto r = read_.load(std::memory_order_relaxed);
        if (r == written_.load(std::memory_order_acquire))
            return false;
        const Block& block = slots_[r % kCapacity];
        if (block.session == session_.load(std::memory_order_acquire))
            fn(block);
        read_.store(r + 1, std::memory_order_release);
        return true;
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
    alignas(64) std::atomic<std::uint32_t> written_{0};
    std::atomic<std::uint32_t> dropped_{0};
    std::atomic<std::uint32_t> session_{1};
    std::uint32_t nextSession_ = 1; // control thread only, while the consumer is stopped
    alignas(64) std::atomic<std::uint32_t> read_{0};
    alignas(64) std::array<Block, kCapacity> slots_{};
};
} // namespace engine
