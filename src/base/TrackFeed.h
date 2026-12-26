// The tracks' sound for the plug-ins that listen to them (org.sixteen.track-input/1). The tracks render side by side on
// two threads, so nobody can hear this block's: a plug-in hears the last block of the track it asks for, always
// kBlockFrames late, whichever thread renders which track. Only the tracks asked for in the last block are copied
// (engine/mix/Mixer, after the track's effects, crossfader, pan and mute, before its fader), so a track asked for anew
// is heard from the block after next, and nothing is done while nobody asks.
//
// Audio thread. beginBlock() before the tracks render, on the thread that then shares them out; want() and sound() on
// any thread of the block; write() only by the track's own strip.
#pragma once

#include "base/Compiler.h"
#include "base/Limits.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace base
{
class TrackFeed
{
public:
    struct alignas(kCacheLine) Block
    {
        alignas(16) float l[kBlockFrames];
        alignas(16) float r[kBlockFrames];
    };

    void beginBlock() noexcept
    {
        const auto wanted = wanted_.load(std::memory_order_relaxed);
        if ((wanted | capture_ | ready_) == 0)
            return;
        ready_ = 0;
        for (std::size_t t = 0; t < written_.size(); ++t)
        {
            if (written_[t])
                ready_ |= 1u << t;
            written_[t] = false;
        }
        writing_ ^= 1u;
        capture_ = wanted;
        wanted_.store(0, std::memory_order_relaxed); // every listener asks again in every block
    }

    // Tracks count from 0 here.
    void want(int track) noexcept
    {
        const auto bit = 1u << track;
        if ((wanted_.load(std::memory_order_relaxed) & bit) == 0)
            wanted_.fetch_or(bit, std::memory_order_relaxed);
    }
    bool captures(int track) const noexcept { return (capture_ >> track & 1u) != 0; }
    Block& write(int track) noexcept // this block of a captured track, all of it
    {
        written_[static_cast<std::size_t>(track)] = true;
        return banks_[writing_][static_cast<std::size_t>(track)];
    }
    // The track's last block; null = it made no sound, or nobody had asked for it.
    const Block* sound(int track) const noexcept
    {
        return (ready_ >> track & 1u) != 0 ? &banks_[writing_ ^ 1u][static_cast<std::size_t>(track)] : nullptr;
    }

private:
    std::atomic<std::uint32_t> wanted_ {0};
    std::uint32_t capture_ = 0, ready_ = 0; // of this block, of the last
    unsigned writing_ = 0;
    std::array<bool, kTracks> written_ {}; // one per track: the strips run side by side
    std::array<std::array<Block, kTracks>, 2> banks_ {};
};

// What a plug-in is given to listen through: the feed (null = no tracks, silence) and the track it is on, counted from
// 1 (0 = a SEND or MASTER slot), whose own sound it never gets. heard = false: it may ask but gets silence, so that
// the sound is there when it is heard again.
struct TrackInputs
{
    TrackFeed* feed = nullptr;
    int own = 0;
    bool heard = true;
};
} // namespace base
