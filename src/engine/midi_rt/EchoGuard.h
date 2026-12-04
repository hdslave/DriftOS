// The feedback guard of the MIDI stage (the rule follows tristantinus's SP-16 APP, its own design): what the engine
// itself sent comes back from a synth that echoes its input (a soft THRU, a merge) on the channel it was sent on. The
// stage drops such an echo before anything uses it, so it cannot loop (a CC that moves a parameter which sends it
// again, a bank select read as CC0 / CC32 scene select, a key played through a MIDI / AS-1 track and sent again).
//
//   mark    every Control Change and Note On (velocity > 0) the stage queued in a block (MidiStage::processOut, after
//           the track and clock output, before OutScheduler::endBlock), at the engine frame it belongs to; one
//           entry per message whatever the number of ports it goes to (an echo may come back on any port)
//   echo    an incoming message is an echo when an entry of the same kind, channel, number (controller / key) and
//           value (CC value / velocity) was marked at most kWindowS before the frame the message is due at. A
//           different value always passes, so a real controller moving the same CC is not held back.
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
    static constexpr double kWindowS = 0.2; // an echo arrives within 200 ms of what we sent
    static constexpr int kRing = 256;       // more than a DIN port carries in the window (~640 messages a second)

    enum class Kind : std::uint8_t { Cc, NoteOn };

    void prepare(double sampleRate) noexcept
    {
        window_ = static_cast<std::int64_t>(kWindowS * (sampleRate > 0.0 ? sampleRate : base::kEngineRate));
        clear();
    }
    void clear() noexcept
    {
        ring_.fill(Entry {});
        head_ = 0;
    }
    // A message the engine sent: Control Change (number, value) or Note On (key, velocity > 0) on channel 0–15.
    void mark(Kind kind, int channel, int number, int value, std::int64_t frame) noexcept
    {
        const Entry e {frame, pack(kind, channel, number, value), true};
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
            if (age > window_)
                return false; // this one and every older one is out of the window
            if (age >= -kEarly && e.key == key)
                return true;
        }
        return false;
    }

private:
    static constexpr std::int64_t kEarly = 64; // a message stamped at a frame of the block it was sent in
    struct Entry
    {
        std::int64_t frame = 0;
        std::uint32_t key = 0;
        bool used = false;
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
};
} // namespace engine::midi_rt
