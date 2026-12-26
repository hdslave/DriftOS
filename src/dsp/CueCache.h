// Lock-free seqlock cache of decoded cue heads for instant hot-cue jumps on DECK tracks.
// Each slot holds up to kSlotFrames (0.25 s at 44.1 kHz) of interleaved 16-bit stereo PCM (~44 KiB/slot; ~750 KiB for
// all 17 slots: 1 main CUE + 16 hot cues). One background writer updates a slot; the audio thread reads wait-free and
// falls back to SongWindow refill whenever read() returns false (slot empty, out of range, or torn by a concurrent write).
//
// Memory is allocated once in the constructor (worker / message thread). read() and clear() are RT-safe / lock-free.
#pragma once

#include "base/simd/F32x4.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace dsp
{
class CueCache
{
public:
    static constexpr int kMaxSlots = 17;         // slot 0 = main CUE, slots 1..16 = hot cues
    static constexpr int kSlotFrames = 11025;    // 0.25 s at 44.1 kHz

    CueCache() : pcm_(std::make_unique<std::int16_t[]>(static_cast<std::size_t>(kMaxSlots) * kSlotFrames * 2)) {} // rt-ok: deck loader worker
    CueCache(const CueCache&) = delete;
    CueCache& operator= (const CueCache&) = delete;

    static constexpr std::size_t totalBytes() noexcept
    {
        return static_cast<std::size_t>(kMaxSlots) * kSlotFrames * 2 * sizeof(std::int16_t);
    }

    // Writer thread (single writer per slot): replaces slot `slot` with `frames` interleaved stereo samples starting at
    // `startFrame`. `frames` is clamped to kSlotFrames.
    void write(int slot, std::int64_t startFrame, const std::int16_t* interleavedStereo, int frames) noexcept
    {
        if (slot < 0 || slot >= kMaxSlots || interleavedStereo == nullptr || frames <= 0)
            return;
        auto& meta = slots_[static_cast<std::size_t>(slot)];
        const int count = std::min(frames, kSlotFrames);
        const auto seq = meta.seq.load(std::memory_order_relaxed);
        meta.seq.store(seq + 1u, std::memory_order_relaxed); // odd = write in progress
        std::atomic_thread_fence(std::memory_order_acq_rel); // prevent payload writes floating before odd seq
        meta.startFrame.store(startFrame, std::memory_order_relaxed);
        meta.count.store(count, std::memory_order_relaxed);
        std::memcpy(slotData(slot), interleavedStereo, static_cast<std::size_t>(count) * 2 * sizeof(std::int16_t));
        meta.seq.store(seq + 2u, std::memory_order_release); // even = stable
    }

    // Writer thread: empties a slot.
    void clear(int slot) noexcept
    {
        if (slot < 0 || slot >= kMaxSlots)
            return;
        auto& meta = slots_[static_cast<std::size_t>(slot)];
        const auto seq = meta.seq.load(std::memory_order_relaxed);
        meta.seq.store(seq + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        meta.startFrame.store(-1, std::memory_order_relaxed);
        meta.count.store(0, std::memory_order_relaxed);
        meta.seq.store(seq + 2u, std::memory_order_release);
    }

    // Audio thread (wait-free, zero allocations): returns the largest contiguous frame count available starting at
    // `frame` in any consistent slot (0 if no slot covers `frame` or the slot is mid-write).
    int availableFrom(std::int64_t frame) const noexcept
    {
        if (frame < 0)
            return 0;
        int best = 0;
        for (int slot = 0; slot < kMaxSlots; ++slot)
        {
            const auto& meta = slots_[static_cast<std::size_t>(slot)];
            const auto s1 = meta.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0)
                continue;
            const auto start = meta.startFrame.load(std::memory_order_relaxed);
            const auto count = meta.count.load(std::memory_order_relaxed);
            if (count <= 0 || frame < start || frame >= start + count)
                continue;
            const int avail = static_cast<int>(start + count - frame);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s1 == meta.seq.load(std::memory_order_relaxed) && avail > best)
                best = avail;
        }
        return best;
    }

    // Audio thread (wait-free, zero allocations): reads up to `maxFrames` contiguous stereo frames starting at `frame`
    // in a single pass across slots. Returns the number of frames copied (0 on miss or concurrent write tear).
    int readUpTo(std::int64_t frame, int maxFrames, float* l, float* r) const noexcept
    {
        if (frame < 0 || maxFrames <= 0 || l == nullptr || r == nullptr)
            return 0;
        constexpr float kScale = 1.0f / 32768.0f;
        for (int slot = 0; slot < kMaxSlots; ++slot)
        {
            const auto& meta = slots_[static_cast<std::size_t>(slot)];
            const auto s1 = meta.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0)
                continue;
            const auto start = meta.startFrame.load(std::memory_order_relaxed);
            const auto count = meta.count.load(std::memory_order_relaxed);
            if (count <= 0 || frame < start || frame >= start + count)
                continue;
            const int take = std::min(maxFrames, static_cast<int>(start + count - frame));
            const auto* src = slotData(slot) + static_cast<std::size_t>(frame - start) * 2;
            int i = 0;
#if APP_SIMD_NEON
            for (; i + 4 <= take; i += 4, src += 8)
            {
                const auto both = vld2_s16(src);
                vst1q_f32(l + i, vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(both.val[0])), kScale));
                vst1q_f32(r + i, vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(both.val[1])), kScale));
            }
#endif
            for (; i < take; ++i, src += 2)
            {
                l[i] = static_cast<float>(src[0]) * kScale;
                r[i] = static_cast<float>(src[1]) * kScale;
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s1 == meta.seq.load(std::memory_order_relaxed))
                return take;
        }
        return 0;
    }

    // Audio thread (wait-free, zero allocations): reads `n` stereo frames starting at `frame` from any slot covering
    // [frame, frame + n). Returns true on a consistent hit; false on miss or concurrent write contention.
    bool read(std::int64_t frame, int n, float* l, float* r) const noexcept
    {
        if (n <= 0 || l == nullptr || r == nullptr)
            return false;
        for (int slot = 0; slot < kMaxSlots; ++slot)
            if (readSlot(slot, frame, n, l, r))
                return true;
        return false;
    }

    // Audio thread: reads from a specific slot. Returns true on a consistent hit.
    bool readSlot(int slot, std::int64_t frame, int n, float* l, float* r) const noexcept
    {
        if (slot < 0 || slot >= kMaxSlots || n <= 0 || l == nullptr || r == nullptr)
            return false;
        const auto& meta = slots_[static_cast<std::size_t>(slot)];
        const auto s1 = meta.seq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0)
            return false;
        const auto start = meta.startFrame.load(std::memory_order_relaxed);
        const auto count = meta.count.load(std::memory_order_relaxed);
        if (count <= 0 || frame < start || frame + n > start + count)
            return false;

        constexpr float kScale = 1.0f / 32768.0f;
        const auto* src = slotData(slot) + static_cast<std::size_t>(frame - start) * 2;
        int i = 0;
#if APP_SIMD_NEON
        for (; i + 4 <= n; i += 4, src += 8)
        {
            const auto both = vld2_s16(src);
            vst1q_f32(l + i, vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(both.val[0])), kScale));
            vst1q_f32(r + i, vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(both.val[1])), kScale));
        }
#endif
        for (; i < n; ++i, src += 2)
        {
            l[i] = static_cast<float>(src[0]) * kScale;
            r[i] = static_cast<float>(src[1]) * kScale;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const auto s2 = meta.seq.load(std::memory_order_relaxed);
        return s1 == s2;
    }

private:
    struct SlotMeta
    {
        std::atomic<std::uint32_t> seq {0};
        std::atomic<std::int64_t> startFrame {-1};
        std::atomic<int> count {0};
    };

    std::int16_t* slotData(int slot) noexcept
    {
        return pcm_.get() + static_cast<std::size_t>(slot) * kSlotFrames * 2;
    }
    const std::int16_t* slotData(int slot) const noexcept
    {
        return pcm_.get() + static_cast<std::size_t>(slot) * kSlotFrames * 2;
    }

    std::array<SlotMeta, kMaxSlots> slots_ {};
    std::unique_ptr<std::int16_t[]> pcm_;
};
} // namespace dsp
