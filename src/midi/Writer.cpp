#include "midi/Writer.h"

#include <algorithm>

namespace midi
{
using engine::midi_rt::OutClass;

namespace
{
constexpr std::uint8_t kSustain = 64, kSostenuto = 66, kPedalDown = 64, kAllSoundOff = 120, kAllNotesOff = 123;

bool noteOn(const std::array<std::uint8_t, 3>& b, int size) noexcept
{
    return size == 3 && (b[0] & 0xF0) == 0x90 && b[2] != 0;
}
// A message that lets go of sounding notes: a Note-Off, a sustain or sostenuto pedal up, All Sound / Notes Off.
bool releases(const std::array<std::uint8_t, 3>& b, int size) noexcept
{
    if (size != 3 || b[0] >= 0xF0)
        return false;
    const int type = b[0] & 0xF0;
    if (type == 0x80 || (type == 0x90 && b[2] == 0))
        return true;
    return type == 0xB0 && (((b[1] == kSustain || b[1] == kSostenuto) && b[2] < kPedalDown) || b[1] == kAllSoundOff ||
                            b[1] == kAllNotesOff);
}
bool transport(std::uint8_t status) noexcept // Start / Continue / Stop / Song Position
{
    return status == 0xFA || status == 0xFB || status == 0xFC || status == 0xF2;
}
} // namespace

void Writer::configure(const Config& c) noexcept
{
    config_ = c;
    budget_.setRate(c.bytesPerSecond);
    running_ = 0;
}

void Writer::clear() noexcept
{
    size_ = 0;
    sysexHead_ = sysexLen_ = sysexEnd_ = 0;
    sysexOpen_ = false;
    partialLen_ = 0;
    hasRefused_ = stuck_ = false;
    running_ = 0;
}

int Writer::roomFor(const Entry& e) const noexcept
{
    // The entry due first among those `pick` accepts (−1: none).
    const auto oldest = [this](auto&& pick) noexcept
    {
        int best = -1;
        for (int i = 0; i < size_; ++i)
        {
            const Entry& c = heap_[static_cast<std::size_t>(i)];
            if (pick(c) && (best < 0 || before(c, heap_[static_cast<std::size_t>(best)])))
                best = i;
        }
        return best;
    };
    if (transport(e.bytes[0])) // a full heap is a port that takes no data: its queued ticks are stale anyway
        return oldest([](const Entry& c) { return c.bytes[0] == 0xF8; });
    if (! releases(e.bytes, e.size))
        return -1;
    // A release: the oldest Note-On goes (its own Note-Off, if queued, then lets go of nothing), else the oldest
    // message that is neither a release nor Start / Continue / Stop / SPP.
    const int on = oldest([](const Entry& c) { return noteOn(c.bytes, c.size); });
    return on >= 0 ? on : oldest([](const Entry& c) { return ! releases(c.bytes, c.size) && ! transport(c.bytes[0]); });
}

bool Writer::insert(const Entry& e) noexcept
{
    if (size_ == kCapacity)
    {
        const int victim = roomFor(e);
        ++dropped_; // `e`, or the entry that makes room for it
        if (victim < 0)
            return false;
        removeAt(victim);
    }
    int i = size_++;
    while (i > 0)
    {
        const int parent = (i - 1) / 2;
        if (! before(e, heap_[static_cast<std::size_t>(parent)]))
            break;
        heap_[static_cast<std::size_t>(i)] = heap_[static_cast<std::size_t>(parent)];
        i = parent;
    }
    heap_[static_cast<std::size_t>(i)] = e;
    return true;
}

void Writer::removeAt(int i) noexcept
{
    const Entry last = heap_[static_cast<std::size_t>(--size_)];
    if (i >= size_)
        return; // it was the last entry
    // Up while `last` is due before the parent (only when an inner entry was removed), then down.
    while (i > 0)
    {
        const int parent = (i - 1) / 2;
        if (! before(last, heap_[static_cast<std::size_t>(parent)]))
            break;
        heap_[static_cast<std::size_t>(i)] = heap_[static_cast<std::size_t>(parent)];
        i = parent;
    }
    for (;;)
    {
        const int l = 2 * i + 1, r = l + 1;
        int m = i;
        const Entry* best = &last;
        if (l < size_ && before(heap_[static_cast<std::size_t>(l)], *best))
        {
            m = l;
            best = &heap_[static_cast<std::size_t>(l)];
        }
        if (r < size_ && before(heap_[static_cast<std::size_t>(r)], *best))
            m = r;
        if (m == i)
            break;
        heap_[static_cast<std::size_t>(i)] = heap_[static_cast<std::size_t>(m)];
        i = m;
    }
    heap_[static_cast<std::size_t>(i)] = last;
}

bool Writer::tooLate(const Entry& e, std::int64_t now) const noexcept
{
    if (! stuck_)
        return false;
    if (e.bytes[0] == 0xF8)
        return now - e.deadline > config_.staleClockNs;
    return noteOn(e.bytes, e.size) && now - e.deadline > config_.staleNoteNs;
}

bool Writer::push(const engine::midi_rt::MidiOutEvent& e, const engine::midi_rt::TimeAnchor& a) noexcept
{
    if (e.size < 1 || e.size > 3)
        return false;
    const Entry en{
        a.deadlineNs(e) + config_.offsetNs, seq_++, static_cast<std::uint8_t>(e.cls()), e.order(), e.size, e.bytes};
    if (e.bytes[0] == 0xFC)
    {
        // A Stop drops the unit's own ticks still waiting at or after it: a followed master's Stop is stamped where
        // it was heard, and what the unit rendered past it (up to the device's lead) the master never sent.
        int kept = 0;
        for (int i = 0; i < size_; ++i)
        {
            const Entry& w = heap_[static_cast<std::size_t>(i)];
            if (! (w.bytes[0] == 0xF8 && w.order != kMergedOrder && w.deadline >= en.deadline))
                heap_[static_cast<std::size_t>(kept++)] = w;
        }
        if (kept != size_)
        {
            size_ = kept;
            const auto later = [](const Entry& x, const Entry& y) { return before(y, x); }; // the earliest on top
            std::make_heap(heap_.begin(), heap_.begin() + size_, later);
        }
    }
    return insert(en);
}

bool Writer::pushAt(std::int64_t deadlineNs, std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.empty() || bytes.size() > 3)
        return false;
    Entry en {deadlineNs, seq_++, static_cast<std::uint8_t>(engine::midi_rt::classOf(bytes[0])),
              engine::midi_rt::orderOf(bytes[0]), static_cast<std::uint8_t>(bytes.size()), {}};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        en.bytes[i] = bytes[i];
    return insert(en);
}

bool Writer::pushMerged(std::int64_t arrivalNs, std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.empty() || bytes.size() > 3)
        return false;
    Entry en {arrivalNs, seq_++, static_cast<std::uint8_t>(engine::midi_rt::classOf(bytes[0])), kMergedOrder,
              static_cast<std::uint8_t>(bytes.size()), {}};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        en.bytes[i] = bytes[i];
    return insert(en);
}

bool Writer::pushSysex(std::span<const std::uint8_t> chunk, bool last, bool aborted) noexcept
{
    const std::size_t extra = aborted && (chunk.empty() || chunk.back() != 0xF7) ? 1 : 0;
    if (sysexLen_ + chunk.size() + extra > kSysexBytes)
    {
        ++dropped_;
        return false;
    }
    for (const std::uint8_t b : chunk)
        sysex_[(sysexHead_ + sysexLen_++) % kSysexBytes] = b;
    if (extra != 0)
        sysex_[(sysexHead_ + sysexLen_++) % kSysexBytes] = 0xF7; // close an aborted SysEx on the wire
    // Atomic forwarding: a SysEx is written once it is complete, or streamed when it is too long to hold.
    if (last || sysexLen_ > kSysexBytes / 2)
        sysexEnd_ = sysexLen_;
    return true;
}

bool Writer::writeBytes(std::span<const std::uint8_t> b, std::int64_t now, hal::MidiPort& port) noexcept
{
    const int n = port.write(b);
    if (n <= 0)
    {
        for (std::size_t i = 0; i < b.size() && i < partial_.size(); ++i)
            partial_[i] = b[i];
        partialLen_ = n < 0 ? 0 : std::min(b.size(), partial_.size()); // a lost port drops it
        stuck_ = true;
        return false;
    }
    budget_.wrote(now, n);
    bytes_ += static_cast<std::uint64_t>(n);
    if (static_cast<std::size_t>(n) < b.size())
    {
        stuck_ = true;
        // Channel and system messages are at most 3 bytes; the clamp keeps a longer write from overrunning.
        partialLen_ = std::min(b.size() - static_cast<std::size_t>(n), partial_.size());
        for (std::size_t i = 0; i < partialLen_; ++i)
            partial_[i] = b[static_cast<std::size_t>(n) + i];
        return false;
    }
    return true;
}

bool Writer::writeSysex(std::int64_t now, hal::MidiPort& port) noexcept
{
    while (sysexEnd_ > 0)
    {
        // The contiguous part of the ring up to the ready end.
        const std::size_t run = sysexHead_ + sysexEnd_ <= kSysexBytes ? sysexEnd_ : kSysexBytes - sysexHead_;
        const std::span<const std::uint8_t> bytes {sysex_.data() + sysexHead_, run};
        const int n = port.write(bytes);
        if (n <= 0)
        {
            stuck_ = true;
            return false;
        }
        for (int i = 0; i < n; ++i)
        {
            const std::uint8_t b = bytes[static_cast<std::size_t>(i)];
            sysexOpen_ = b == 0xF0 ? true : (b == 0xF7 ? false : sysexOpen_);
        }
        budget_.wrote(now, n);
        bytes_ += static_cast<std::uint64_t>(n);
        sysexHead_ = (sysexHead_ + static_cast<std::size_t>(n)) % kSysexBytes;
        sysexLen_ -= static_cast<std::size_t>(n);
        sysexEnd_ -= static_cast<std::size_t>(n);
        running_ = 0;
        if (static_cast<std::size_t>(n) < run)
        {
            stuck_ = true;
            return false;
        }
    }
    return true;
}

std::int64_t Writer::service(std::int64_t now, hal::MidiPort& port) noexcept
{
    if (partialLen_ > 0 && hasRefused_ && tooLate(refused_, now))
    {
        // The message the port refused, none of it taken, is too late now: dropped (its status never went out).
        ++(refused_.bytes[0] == 0xF8 ? stale_ : staleNotes_);
        --written_; // counted when it was tried
        partialLen_ = 0;
        hasRefused_ = false;
        running_ = 0;
    }
    if (partialLen_ > 0)
    {
        std::array<std::uint8_t, 4> rest = partial_;
        const std::size_t len = partialLen_;
        partialLen_ = 0;
        if (! writeBytes({rest.data(), len}, now, port))
        {
            hasRefused_ = hasRefused_ && partialLen_ == len; // still none of it taken
            return now;                                      // still full: POLLOUT
        }
        if (hasRefused_ && now - refused_.deadline <= config_.staleClockNs)
            stuck_ = false; // taking data in time again
        hasRefused_ = false;
    }
    for (;;)
    {
        // Merged SysEx first (it arrived "now"); while one is open on the wire, only realtime may cut in.
        if (sysexEnd_ > 0 && ! writeSysex(now, port))
            return now;
        if (size_ == 0)
            return kNever;
        const Entry& top = heap_[static_cast<std::size_t>(0)];
        const bool realtime = top.cls == static_cast<std::uint8_t>(OutClass::Realtime);
        if (sysexOpen_ && ! realtime)
            return now + budget_.byteNs() + 1'000'000; // waits for the rest of the SysEx
        if (top.deadline - now > budget_.prerollNs(top.size))
            return budget_.writeAt(top.deadline, top.size); // not due yet
        if (budget_.limited() && ! realtime && budget_.backlogNs(now) > config_.maxBacklogNs)
            return now + (budget_.backlogNs(now) - config_.maxBacklogNs);
        const Entry e = top;
        popTop();
        if (tooLate(e, now))
        {
            ++(e.bytes[0] == 0xF8 ? stale_ : staleNotes_);
            continue;
        }
        const std::int64_t lateness = budget_.doneAt(now, e.size) - e.deadline;
        if (lateness > config_.lateNs)
            ++late_;
        worstLate_ = lateness > worstLate_ ? lateness : worstLate_;
        ++written_;
        const bool inTime = lateness <= config_.staleClockNs; // a port that took this in time is not stuck
        if (realtime && e.size == 1 && config_.realtimeQueue)
        {
            if (port.writeRealtime(e.bytes[0]))
            {
                budget_.wrote(now, 1);
                ++bytes_;
                stuck_ = stuck_ && ! inTime;
            }
            continue;
        }
        // Running status: a channel message with the status just sent omits it (realtime keeps it, system clears).
        std::size_t from = 0;
        if (e.bytes[0] < 0xF0)
        {
            if (config_.runningStatus && e.bytes[0] == running_)
                from = 1;
            running_ = e.bytes[0];
        }
        else if (e.bytes[0] < 0xF8)
            running_ = 0;
        const std::size_t len = e.size - from;
        if (! writeBytes({e.bytes.data() + from, len}, now, port))
        {
            refused_ = e;
            hasRefused_ = partialLen_ == len; // none of it taken: it may still be dropped as too late
            return now;
        }
        stuck_ = stuck_ && ! inTime;
    }
}
} // namespace midi
