// The feedback guard of the MIDI stage (the rule follows tristantinus's SP-16 APP, its own design): what the engine
// itself sent comes back from a synth that echoes its input (a soft THRU, a merge) on the channel it was sent on. The
// stage drops such an echo before anything uses it, so it cannot loop (a CC that moves a parameter which sends it
// again, a bank select read as CC0 / CC32 scene select, a key played through a MIDI / AS-1 track and sent again).
//
//   mark    every Control Change and Note On (velocity > 0) the stage queued in a block (MidiStage::processOut, after
//           the track and clock output, before OutScheduler::endBlock), at the engine frame it belongs to; one
//           entry per message whatever the number of ports it goes to (an echo may come back on any port)
//   echo    an incoming message is an echo when an entry of the same kind, channel, number (controller / key) and
//           value (CC value / velocity) was marked at most kWindowS before the frame the message is due at, on top of
//           the stage's own delay (beginBlock: a message leaves the output lead after its frame, and MIDI IN plays
//           what arrives the input latency after its arrival). A different value always passes, so a real controller
//           moving the same CC is not held back.
//   release a key let go on MIDI IN (its Note Off): the Note Ons we sent on that channel and key up to it (those
//           this block's output marks too) stop counting once they are kSettleS old, on top of the delay. A
//           keyboard sends a key's Off before it plays the key again, and a soft THRU's echo comes back within
//           kSettleS of leaving, so a real repeat of the key at the same velocity, well inside kWindowS (a
//           fixed-velocity controller playing 1/16s), still plays; a tap shorter than the echo's round trip still
//           has its echo caught. A repeat comes the key's own interval after its first press, an echo the delay
//           plus its round trip: at a device period over about 1,000 frames the two overlap at fast rates, and the
//           guard then keeps dropping the repeat (no loop).
//
// A fixed ring of kRing entries (newest first in the scan; the scan stops at the first entry older than the window).
// Audio thread only, no allocation.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>

namespace engine::midi_rt
{
class EchoGuard
{
public:
    static constexpr double kWindowS = 0.2;   // an echo arrives within 200 ms of what we sent
    static constexpr double kSettleS = 0.05;  // ... and within 50 ms when it is only a synth's soft THRU
    static constexpr int kRing = 256;       // more than a DIN port carries in the window (~640 messages a second)

    enum class Kind : std::uint8_t { Cc, NoteOn };

    void prepare(double sampleRate) noexcept
    {
        const double rate = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
        window_ = static_cast<std::int64_t>(kWindowS * rate);
        settle_ = static_cast<std::int64_t>(kSettleS * rate);
        clear();
    }
    void clear() noexcept
    {
        ring_.fill(Entry {});
        head_ = 0;
        numReleased_ = 0;
    }
    // Once per block before MIDI IN is handled (MidiStage::processIn): the frames from a message's engine frame to the
    // earliest frame its echo can be due at (the output lead plus the input latency). The last block's releases are
    // forgotten: its output has been marked.
    void beginBlock(std::int64_t delayFrames) noexcept
    {
        delay_ = delayFrames > 0 ? delayFrames : 0;
        numReleased_ = 0;
    }
    // A message the engine sent: Control Change (number, value) or Note On (key, velocity > 0) on channel 0–15.
    void mark(Kind kind, int channel, int number, int value, std::int64_t frame) noexcept
    {
        Entry e {frame, pack(kind, channel, number, value), true, false};
        if (kind == Kind::NoteOn) // a key let go in this block before its Note On went out (a tap within the block)
            for (int i = 0; i < numReleased_; ++i)
                if (released_[static_cast<std::size_t>(i)].key == (e.key & ~0x7Fu) &&
                    frame <= released_[static_cast<std::size_t>(i)].frame)
                    e.released = true;
        const auto& last = ring_[static_cast<std::size_t>((head_ - 1) & (kRing - 1))];
        if (last.used && last.key == e.key && last.frame == e.frame)
            return; // the same message to another port
        ring_[static_cast<std::size_t>(head_ & (kRing - 1))] = e;
        ++head_;
    }
    // True: the message due at `frame` repeats one we sent at most kWindowS before.
    bool echo(Kind kind, int channel, int number, int value, std::int64_t frame) const noexcept
    {
        const std::uint32_t key = pack(kind, channel, number, value);
        for (int k = 1; k <= kRing; ++k)
        {
            const auto& e = ring_[static_cast<std::size_t>((head_ - static_cast<std::uint32_t>(k)) & (kRing - 1))];
            if (! e.used)
                return false;
            const std::int64_t age = frame - e.frame;
            if (age > window_ + delay_)
                return false; // this one and every older one is out of the window
            if (age >= -kEarly && e.key == key && ! (e.released && age >= settle_ + delay_))
                return true;
        }
        return false;
    }
    // A key let go on MIDI IN at `frame`: the Note Ons we sent on its channel and key (any velocity) up to then.
    void release(int channel, int key, std::int64_t frame) noexcept
    {
        const std::uint32_t want = pack(Kind::NoteOn, channel, key, 0) & ~0x7Fu;
        if (numReleased_ < kMaxReleased) // more in one block: those keys' Note Ons of this block count the full window
            released_[static_cast<std::size_t>(numReleased_++)] = {frame, want};
        for (int k = 1; k <= kRing; ++k)
        {
            auto& e = ring_[static_cast<std::size_t>((head_ - static_cast<std::uint32_t>(k)) & (kRing - 1))];
            if (! e.used || frame - e.frame > window_ + delay_)
                return;
            if (e.frame <= frame && (e.key & ~0x7Fu) == want)
                e.released = true;
        }
    }

private:
    static constexpr std::int64_t kEarly = 64; // a message stamped at a frame of the block it was sent in
    static constexpr int kMaxReleased = 16;    // keys let go in one block
    struct Entry
    {
        std::int64_t frame = 0;
        std::uint32_t key = 0;
        bool used = false;
        bool released = false; // the key was let go on MIDI IN after this was sent (release)
    };
    struct Released
    {
        std::int64_t frame = 0;
        std::uint32_t key = 0; // pack(NoteOn, channel, key, 0)
    };
    static std::uint32_t pack(Kind kind, int channel, int number, int value) noexcept
    {
        const auto ch = static_cast<std::uint32_t>(channel & (base::kMidiChannels - 1));
        return static_cast<std::uint32_t>(kind) << 24 | ch << 16 | static_cast<std::uint32_t>(number & 127) << 8 |
               static_cast<std::uint32_t>(value & 127);
    }
    std::array<Entry, kRing> ring_ {};
    std::uint32_t head_ = 0;
    std::int64_t window_ = static_cast<std::int64_t>(kWindowS * base::kEngineRate); // until prepare()
    std::int64_t settle_ = static_cast<std::int64_t>(kSettleS * base::kEngineRate);
    std::int64_t delay_ = 0;
    std::array<Released, kMaxReleased> released_ {};
    int numReleased_ = 0;
};
} // namespace engine::midi_rt
