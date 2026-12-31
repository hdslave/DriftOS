// The decoded part of a song around its playhead: what a DECK track plays. One background thread decodes into it
// (services/decks/DeckStreamer), one audio thread reads it (engine/sources/DeckSource), neither waits for the other.
//
// A ring of 16-bit stereo frames holds the song's frames [begin, end). The streamer appends at `end` and drops the
// oldest frames to make room. The reader says which frame it still needs (hold); that frame and everything after it
// stays. Both sides announce first and look second (sequentially consistent), so either the streamer sees the reader's
// new place and leaves it alone, or the reader sees that the place is gone:
//
//   reader    hold(f): needed = f,  then begin <= f ?       streamer  append: begin = b,  then needed >= b ?
//
// A place outside the window is asked for (want): the reader then leaves the ring alone until the streamer has started
// again there (ready). Asked again meanwhile, only the last place counts.
//
// The memory is allocated once, by the constructor (a worker thread). Everything else is real-time safe.
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/SampleStream.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>

namespace dsp
{
class SongWindow
{
public:
    static constexpr int kDefaultBits = 21; // 2,097,152 frames: 47.6 s at 44.1 kHz, 8 MB
    static constexpr int kMinBits = 8;
    static constexpr int kMaxBits = 24; // lint-ok: ring size

    explicit SongWindow(int bits = kDefaultBits, std::shared_ptr<StreamWake> wake = {})
        : capacity_(std::int64_t {1} << std::clamp(bits, kMinBits, kMaxBits)),
          data_(std::make_unique<std::int16_t[]>(static_cast<std::size_t>(2 * capacity_))), // rt-ok: worker thread
          wake_(std::move(wake))
    {
    }
    SongWindow(const SongWindow&) = delete;
    SongWindow& operator= (const SongWindow&) = delete;

    std::int64_t capacity() const noexcept { return capacity_; }

    // ---- the reader (audio thread) ----
    // Asks for the song from `frame` on. The ring is the streamer's until ready().
    void want(std::int64_t frame) noexcept
    {
        needed_.store(frame, std::memory_order_seq_cst);
        history_.store(0, std::memory_order_relaxed);
        wanted_.store(frame, std::memory_order_relaxed);
        asked_.store(++asks_, std::memory_order_release);
        if (wake_ != nullptr)
            wake_->wake();
    }
    bool ready() const noexcept { return answered_.load(std::memory_order_acquire) == asks_; }
    // Frames from `frame` on stay readable. False: some of them are gone already (ask for the place with want).
    // A loop retains already played frames. The decoder still needs to know
    // the actual margin in front of the playhead when deciding which song is urgent.
    bool hold(std::int64_t frame, int history = 0) noexcept
    {
        history_.store(history, std::memory_order_relaxed);
        needed_.store(frame, std::memory_order_seq_cst);
        return begin_.load(std::memory_order_seq_cst) <= frame;
    }
    std::int64_t end() const noexcept { return end_.load(std::memory_order_acquire); }
    // No more frames come after end(): the song is over there, or its file cannot be read on.
    bool finished() const noexcept { return finished_.load(std::memory_order_acquire); }
    // Frames [first, first + n) as floats, silence before the song's start. The caller holds them (hold, end).
    void read(std::int64_t first, int n, float* l, float* r) const noexcept
    {
        constexpr float kScale = 1.0f / 32768.0f;
        const auto mask = capacity_ - 1;
        int i = static_cast<int>(std::clamp<std::int64_t>(-first, 0, std::max(n, 0)));
        std::fill_n(l, i, 0.0f);
        std::fill_n(r, i, 0.0f);
        while (i < n) // up to the ring's end, and on from its start
        {
            const auto at = (first + i) & mask;
            const auto end = i + static_cast<int>(std::min<std::int64_t>(n - i, capacity_ - at));
            const auto* frame = data_.get() + 2 * at;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
            // As below, with what GCC does not find for ARMv7: a store that steps on by eight frames.
            if (int eights = (end - i) / 8; eights > 0)
            {
                float *toL = l + i, *toR = r + i;
                i += 8 * eights;
                asm volatile("1:\n\t"
                             "vld2.16 {d16-d19}, [%[frame]]!\n\t"
                             "vmovl.s16 q10, d16\n\t"
                             "vmovl.s16 q11, d17\n\t"
                             "vmovl.s16 q12, d18\n\t"
                             "vmovl.s16 q13, d19\n\t"
                             "vcvt.f32.s32 q10, q10, #15\n\t"
                             "vcvt.f32.s32 q11, q11, #15\n\t"
                             "vcvt.f32.s32 q12, q12, #15\n\t"
                             "vcvt.f32.s32 q13, q13, #15\n\t"
                             "subs %[eights], %[eights], #1\n\t"
                             "vst1.32 {d20-d23}, [%[toL]]!\n\t"
                             "vst1.32 {d24-d27}, [%[toR]]!\n\t"
                             "bne 1b"
                             : [frame] "+r"(frame), [toL] "+r"(toL), [toR] "+r"(toR), [eights] "+r"(eights)
                             :
                             : "q8", "q9", "q10", "q11", "q12", "q13", "cc", "memory");
            }
#elif APP_SIMD_NEON
            const auto whole = [](float* to, int16x4_t x) { vst1q_f32(to, vcvtq_n_f32_s32(vmovl_s16(x), 15)); };
            for (; i + 8 <= end; i += 8, frame += 16)
            {
                const auto both = vld2q_s16(frame);
                whole(l + i, vget_low_s16(both.val[0]));
                whole(l + i + 4, vget_high_s16(both.val[0]));
                whole(r + i, vget_low_s16(both.val[1]));
                whole(r + i + 4, vget_high_s16(both.val[1]));
            }
#endif
            for (; i < end; ++i, frame += 2)
            {
                l[i] = static_cast<float>(frame[0]) * kScale;
                r[i] = static_cast<float>(frame[1]) * kScale;
            }
        }
    }

    // ---- the streamer (one thread) ----
    // A place asked for and not answered yet.
    bool asked(std::int64_t& frame, std::uint32_t& serial) const noexcept
    {
        serial = asked_.load(std::memory_order_acquire);
        if (serial == answered_.load(std::memory_order_relaxed))
            return false;
        frame = wanted_.load(std::memory_order_relaxed);
        return true;
    }
    // The ring starts again, empty, at `frame`: the answer to that request.
    void restart(std::int64_t frame, std::uint32_t serial) noexcept
    {
        finished_.store(false, std::memory_order_relaxed);
        begin_.store(frame, std::memory_order_seq_cst);
        end_.store(frame, std::memory_order_relaxed);
        answered_.store(serial, std::memory_order_release);
    }
    // Decoded frames after the place the reader holds.
    std::int64_t ahead() const noexcept
    {
        return end_.load(std::memory_order_relaxed) - needed_.load(std::memory_order_acquire);
    }
    std::int64_t playableAhead() const noexcept
    {
        return ahead() - history_.load(std::memory_order_relaxed);
    }
    // Adds n interleaved frames at end(), dropping the oldest. False: the reader still needs what they would replace
    // (try again later; nothing was written).
    bool append(const std::int16_t* frames, std::int64_t n) noexcept
    {
        const auto end = end_.load(std::memory_order_relaxed);
        const auto first = end + n - capacity_; // the oldest frame left once they are in
        const auto oldest = begin_.load(std::memory_order_relaxed);
        if (first > oldest)
        {
            if (needed_.load(std::memory_order_acquire) < first)
                return false;
            begin_.store(first, std::memory_order_seq_cst);
        }
        if (needed_.load(std::memory_order_seq_cst) < first)
        {
            begin_.store(oldest, std::memory_order_seq_cst); // the reader went back at that moment: they stay
            return false;
        }
        const auto at = end & (capacity_ - 1);
        const auto head = std::min(n, capacity_ - at);
        std::memcpy(data_.get() + 2 * at, frames, static_cast<std::size_t>(head) * kFrameBytes);
        std::memcpy(data_.get(), frames + 2 * head, static_cast<std::size_t>(n - head) * kFrameBytes);
        end_.store(end + n, std::memory_order_release);
        return true;
    }
    void finish() noexcept { finished_.store(true, std::memory_order_release); }

private:
    static constexpr std::size_t kFrameBytes = 2 * sizeof(std::int16_t);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);

    const std::int64_t capacity_;
    const std::unique_ptr<std::int16_t[]> data_;
    const std::shared_ptr<StreamWake> wake_;
    std::atomic<std::int64_t> begin_ {0}, end_ {0}; // written by the streamer
    std::atomic<int> history_ {0}; // scheduling hint only, never used for ring ownership
    std::atomic<std::int64_t> needed_ {0}, wanted_ {0}; // written by the reader
    std::atomic<std::uint32_t> asked_ {0}, answered_ {0};
    std::atomic<bool> finished_ {false};
    std::uint32_t asks_ = 0; // reader
};
} // namespace dsp
