// OSCILLOSCOPE (STEREO IMAGE's vectorscope opens it): the samples of two signals, handed to the message thread while the
// page is open. Nothing is measured here: the page's side draws and measures (app/views/frame/ScopeViews.cpp).
//
//   First, Second   what INPUT 1 and INPUT 2 name, as MASTER METER's METER does (MeterSource); Second may be off
//   the two traces  with Second off: First's left and right. With both: one of each, as Channel says: half the sum of
//                   left and right, left, or right
//
// A block is one chunk, pushed whole. `take` changes with every start, every other input or channel, and after chunks
// were lost to a full queue (nobody took them for 0.18 s): the samples of one take follow each other without a gap.
//
// Threads: prepare() and chunks().pop() on the message thread; everything else on the audio thread.
#pragma once

#include "base/Limits.h"
#include "base/rt/SpscQueue.h"
#include "engine/mix/MasterMeter.h"

#include <array>
#include <cstdint>

namespace engine::mix
{
enum class ScopeField : std::uint8_t
{
    Active,  // value ≥ 0.5: the page is open
    First,   // value = the MeterSource of INPUT 1
    Second,  // value = that of INPUT 2, below 0 = off
    Channel, // value = ScopeChannel
    Count
};
enum class ScopeChannel : std::uint8_t
{
    Sum,
    Left,
    Right,
    Count
};

struct ScopeChunk
{
    static constexpr int kFrames = base::kBlockFrames;
    static constexpr std::uint8_t kOff = 255; // no second input
    std::uint32_t take = 0;
    std::uint8_t first = 0, second = kOff, channel = 0;
    std::array<float, static_cast<std::size_t>(kFrames)> a {}, b {};
};

class SignalScope
{
public:
    using Chunks = base::rt::SpscQueue<ScopeChunk, 128>; // 0.18 s
    struct Stereo // null = silence there
    {
        const float* l = nullptr;
        const float* r = nullptr;
    };

    void prepare() noexcept; // message thread
    void setField(ScopeField f, float v) noexcept;
    bool active() const noexcept { return active_; }
    MeterSource first() const noexcept { return static_cast<MeterSource>(first_); }
    bool paired() const noexcept { return second_ != ScopeChunk::kOff; }
    MeterSource second() const noexcept { return static_cast<MeterSource>(second_); }
    bool reads(MeterSource s) const noexcept
    {
        return active_ && (first() == s || (paired() && second() == s));
    }
    // One engine block of both inputs.
    void process(Stereo first, Stereo second) noexcept;
    Chunks& chunks() noexcept { return chunks_; }

private:
    void set(std::uint8_t& field, int value) noexcept;

    bool active_ = false, lost_ = false;
    std::uint8_t first_ = 0, second_ = ScopeChunk::kOff, channel_ = 0;
    std::uint32_t take_ = 0;
    ScopeChunk chunk_ {};
    Chunks chunks_;
};
} // namespace engine::mix
