// Optional Ethernet track output. The audio callback owns only TrackTap's producer.
#pragma once

#include "audio/bridge/DriftController.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/rt/TimingHistogram.h"
#include "base/threads/ThreadMap.h"
#include "dsp/Asrc.h"
#include "engine/taps/TrackTap.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace app::driftnet
{
constexpr int kFrames = 48;
constexpr int kChannels = 8;
// Flow f goes to UDP kPort + 2f, 8 channels unless noted. A mono session
// sends (L+R)/2 of tracks 1-8 and 9-16 on flows 0 and 1, and optionally
// the 6 bus channels on flow 2, all payload type 96 (the original profile).
// A stereo session sends the L and R of tracks 1-4, 5-8, 9-12 and 13-16 on
// flows 0, 1, 3 and 4, and optionally the buses plus the dry INPUT L/R on
// flow 2, all payload type 97. A native session has the stereo layout too,
// but its packets and RTP clock count the engine's own 44.1 kHz samples,
// payload type 98.
enum class Layout
{
    Mono,
    Stereo,
    Native,
};
constexpr unsigned kTrackFlows = base::kTracks / kChannels;
constexpr unsigned kBusFlow = kTrackFlows;
constexpr unsigned kStereoFlow = kBusFlow + 1; // tracks 9-12, then 13-16
constexpr unsigned kFlows = kStereoFlow + kTrackFlows;
constexpr int kBusChannels = engine::TrackTap::kBusChannels;
constexpr int kTotal = engine::TrackTap::kChannels;
constexpr int width(unsigned flow, bool stereo = false) noexcept
{
    return flow == kBusFlow && ! stereo ? kBusChannels : kChannels;
}
// The first tap row a flow carries. The rows of each flow are contiguous.
constexpr int firstChannel(unsigned flow) noexcept
{
    return flow == kBusFlow ? engine::TrackTap::kBusBase
                            : static_cast<int>(flow < kBusFlow ? flow : flow - 1) * kChannels;
}
constexpr std::size_t packetBytes(unsigned flow, bool stereo = false) noexcept
{
    return 12 + kFrames * width(flow, stereo) * 3;
}
constexpr unsigned payloadType(Layout layout) noexcept { return 96 + static_cast<unsigned>(layout); }
// Bits flipped in the lower track SSRC for each flow.
constexpr std::uint32_t kSsrcTag[kFlows] = {0, 0x80000000u, 0x40000000u, 0x20000000u, 0xA0000000u};
constexpr int kRate = 48000;
constexpr std::uint16_t kPort = 5004;
using Audio = std::array<std::array<float, kFrames>, kTotal>;
using Packet = std::array<std::byte, 12 + kFrames * kChannels * 3>;

// The optional flows leave before flow 0 so the Mac has them before a tick
// can commit: buses, flows 3 and 4 (stereo), flow 0, flow 1. Only flow 1 can
// have a later slot (staggered multicast or external clock).
struct SendOrder
{
    std::array<unsigned, kFlows> flow {};
    unsigned count = 0;
};
constexpr SendOrder sendOrder(bool buses, bool stereo) noexcept
{
    SendOrder order;
    if (buses)
        order.flow[order.count++] = kBusFlow;
    for (unsigned f = 0; stereo && f < kTrackFlows; ++f)
        order.flow[order.count++] = kStereoFlow + f;
    for (unsigned f = 0; f < kTrackFlows; ++f)
        order.flow[order.count++] = f;
    return order;
}

// One more packet per native tick, on request: which flows it covers, then
// the XOR of their payloads. The Mac rebuilds any one lost packet of the tick
// from it, bit for bit. It leaves last, so a complete tick never waits.
constexpr unsigned kRepairFlow = kFlows;
constexpr unsigned kRepairPayloadType = 99;
constexpr std::uint32_t kRepairSsrcTag = 0x60000000u;
constexpr std::size_t kRepairHeader = 16;
using RepairPacket = std::array<std::byte, kRepairHeader + kFrames * kChannels * 3>;
// The first four or five packets of tick are in native send order.
void repairPacket(RepairPacket& out, const std::array<Packet, kFlows>& tick, bool buses) noexcept;

void encode(Packet& pkt, const Audio& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp,
            std::uint32_t ssrc, bool first, Layout layout = Layout::Mono) noexcept;
enum class Transport { DriftNet, Vban };
constexpr std::uint16_t kVbanPort = 6980;
constexpr std::size_t kVbanHeader = 28;
constexpr std::size_t kVbanStreams = 6;
using VbanTick = std::array<std::array<std::byte, kVbanHeader + kFrames * kChannels * 3>, kVbanStreams>;

// One packet's frames where they lie in the engine's blocks: 48 frames touch
// one block or two.
struct Slice
{
    const engine::TrackTap::Block* block = nullptr;
    int offset = 0, frames = 0;
};
using Slices = std::array<Slice, 2>; // the second may be empty
void encode(Packet& pkt, const Slices& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp,
            std::uint32_t ssrc, bool first) noexcept; // native
void encodeVban(VbanTick& packets, std::array<base::os::Outgoing, kVbanStreams>& batch,
                const Slices& audio, std::uint32_t frame) noexcept;
std::optional<base::os::Ipv4> destination(std::string_view text) noexcept;

// The direct media timeline counts samples. Rescheduling an empty producer
// can move its next deadline without inventing a hole in either RTP stream.
// The externally disciplined mode always uses its absolute 48 kHz grid.
class PacketClock
{
public:
    static constexpr std::int64_t kPeriod = 1'000'000;
    static constexpr std::int64_t kStale = 20 * kPeriod;
    explicit PacketClock(bool external, bool multicast = false) noexcept
        : external_(external), stagger_(external || multicast) {}
    void anchor(std::int64_t now) noexcept { tick_ = now / kPeriod + 1; }
    std::int64_t deadline() const noexcept { return tick_ * kPeriod; }
    // Direct unicast releases the complete 16-channel tick in one wake.
    // Keep the existing two wire slots for multicast and external clocks.
    std::int64_t firstSend() const noexcept { return deadline() - (stagger_ ? kPeriod / 2 : 0); }
    std::int64_t prepareAt() const noexcept { return firstSend() - (stagger_ ? 150'000 : 350'000); }
    std::uint32_t timestamp(bool first) const noexcept
    {
        return first || external_ ? static_cast<std::uint32_t>((tick_ - 1) * kFrames) : next_;
    }
    void sent(std::uint32_t timestamp) noexcept
    {
        next_ = timestamp + kFrames;
        ++tick_;
        due_ = deadline();
    }
    // Moving a send slot cannot make a partial block fresh again. Measure
    // starvation from the original deadline until a pair actually leaves.
    std::int64_t remaining(std::int64_t now, bool first) const noexcept
    {
        return (first ? deadline() : due_) - now;
    }
    bool empty(std::int64_t now, bool first) noexcept
    {
        if (first)
            ++tick_;
        else if (! external_ && now - deadline() >= 3 * kPeriod)
        {
            anchor(now);
            return true;
        }
        return false;
    }

private:
    std::int64_t tick_ = 0, due_ = 0;
    std::uint32_t next_ = 0;
    bool external_, stagger_;
};

// How many frames the audio engine has produced at any time, between its
// blocks too. Blocks arrive in whole device periods and the worker looks for
// them about once a millisecond, so counting what has arrived gives a
// sawtooth. Fed to the drift loop, that becomes pitch modulation. Here the
// arrivals only place a straight line at the engine's nominal rate: no block
// is seen before it was made, so the earliest arrivals place it best. The
// line uses the last quarter to half second, so it follows the real rate and
// recovers when the audio device lost time.
class SourceClock
{
public:
    void reset() noexcept { *this = {}; }
    // `produced` frames had been made by `nowNs`, read after they were seen.
    void arrived(std::int64_t produced, std::int64_t nowNs) noexcept
    {
        if (! primed_)
        {
            primed_ = true;
            originNs_ = sinceNs_ = nowNs;
            originFrames_ = produced;
        }
        const double lead = static_cast<double>(produced - originFrames_) - line(nowNs);
        if (nowNs - sinceNs_ >= kWindowNs && seen_ >= kArrivals)
        {
            before_ = current_;
            current_ = lead;
            sinceNs_ = nowNs;
            seen_ = 1;
            return;
        }
        current_ = seen_ == 0 ? lead : std::max(current_, lead);
        ++seen_;
    }
    static constexpr double nsFor(double frames) noexcept { return frames * 1e9 / base::kEngineRate; }
    // The first window has passed, so the line is in its final place.
    bool settled() const noexcept { return before_ > kNone; }
    // Frames made by `atNs` beyond the first `consumed`.
    double ahead(std::int64_t consumed, std::int64_t atNs) const noexcept
    {
        return line(atNs) + std::max(before_, current_) - static_cast<double>(consumed - originFrames_);
    }

private:
    static constexpr std::int64_t kWindowNs = 250'000'000;
    static constexpr int kArrivals = 8;
    static constexpr double kNone = -1e18;
    double line(std::int64_t ns) const noexcept { return static_cast<double>(ns - originNs_) * (base::kEngineRate * 1e-9); }
    std::int64_t originNs_ = 0, originFrames_ = 0, sinceNs_ = 0;
    double before_ = kNone, current_ = kNone;
    int seen_ = 0;
    bool primed_ = false;
};

// One phase accumulator for all flows. Only the network worker touches this FIFO.
class Converter
{
public:
    explicit Converter(int period, bool buses = false, bool stereo = false);
    int channels() const noexcept { return channels_; }
    void reset() noexcept;
    void append(const engine::TrackTap::Block& block) noexcept;
    // Call after append with a time read afterwards.
    void observe(std::int64_t nowNs) noexcept;
    // One millisecond of every channel. `tickNs` is the packet's place on the
    // sender's clock, not the time of this call: a late or early call must
    // not look like clock drift. False: wait for more audio and try again.
    bool render(Audio& out, std::int64_t tickNs) noexcept;
    bool hasBlock() const noexcept { return haveBlock_; }
    std::uint32_t primeBlocks() const noexcept { return (prime_ + base::kBlockFrames - 1) / base::kBlockFrames; }
    unsigned trimmed() const noexcept { return trimmed_; }
    unsigned resets() const noexcept { return resets_; }
    double clockPpm() const noexcept { return drift_.ppm(); } // the engine's clock against the sender's

    // 32 taps with the passband to 0.49 of 44.1 kHz (flat to 18 kHz). An
    // image of content above 18.15 kHz folds to 22.05 kHz or higher in the
    // 48 kHz stream, above audio, so the passband can reach further than
    // the usual 0.45. Twice the lookahead of the 16-tap table: 8 more input
    // frames (0.18 ms) of the queue's underrun margin, the same delay.
    static constexpr dsp::AsrcQuality kQuality = dsp::AsrcQuality::High;
    static constexpr double kCutoff = 0.49;
    static constexpr double kStep = base::kEngineRate / kRate;

private:
    static constexpr int kArrivalSlack = 16;            // frames, 0.36 ms
    static constexpr double kGlide = 100e-6 * kFrames; // per millisecond
    static constexpr double kFastest = 1.0 + 1000e-6 + 100e-6 + 1e-6; // the drift loop's limit and the glide
    static constexpr int kCapacity = 2 * base::kMaxDevicePeriod + 512;
    dsp::AsrcTable table_;
    dsp::Asrc asrc_;
    audio::bridge::DriftController drift_;
    std::array<std::array<float, kCapacity>, kTotal> fifo_{};
    std::array<std::uint8_t, kTotal> used_{}; // the session's tap rows: tracks, then buses
    int channels_ = 0;
    SourceClock source_;
    double target_ = 0.0, offset_ = 0.0; // of the queue, in 48 kHz frames
    std::int64_t appended_ = 0, observed_ = 0; // frames
    bool placed_ = false;                // offset_ is known
    int begin_ = 0, fill_ = 0, prime_ = 0;
    unsigned resets_ = 0, trimmed_ = 0;
    std::uint32_t next_ = 0;
    bool started_ = false, haveBlock_ = false;
};

// The engine's samples in 48-frame packets, unconverted and not copied: it
// keeps the tap's blocks until their last frame has been sent. A packet is due as
// soon as its last block has arrived. There is no second clock here, so no
// queue to regulate and no deadline to miss: the receiver follows this one.
// Periods over 64 frames arrive in bursts; their packets are spread out over
// the period instead of arriving all at once.
class Packer
{
public:
    explicit Packer(int period) noexcept;
    void reset() noexcept;
    // The block must stay as it is until release() has counted it.
    void append(const engine::TrackTap::Block& block) noexcept;
    // How many of the oldest blocks are done with since the last call.
    std::uint32_t release() noexcept { return std::exchange(done_, 0u); }
    // Call after append with a time read afterwards.
    void observe(std::int64_t nowNs) noexcept;
    // The next packet's frames. False: nothing is due yet.
    bool next(Slices& out, std::int64_t nowNs) noexcept;
    // When to look again.
    std::int64_t wakeAt(std::int64_t nowNs) const noexcept;
    // The worker lost so much time that sending the backlog would only add
    // delay. Start a new session instead.
    bool stale() const noexcept { return fill_ > spread_ + kStaleFrames; }
    unsigned resets() const noexcept { return resets_; }

private:
    static constexpr int kStaleFrames = 20 * 44 + base::kBlockFrames; // 20 ms
    static constexpr std::uint32_t kHeld = engine::TrackTap::kCapacity;
    std::array<const engine::TrackTap::Block*, kHeld> held_{};
    std::uint32_t oldest_ = 0, count_ = 0, done_ = 0;
    SourceClock source_;
    const int spread_; // frames a packet waits after its block was made
    std::int64_t appended_ = 0, observed_ = 0; // frames
    std::int64_t arrivedNs_ = std::numeric_limits<std::int64_t>::min() / 2; // the newest block
    int begin_ = 0, fill_ = 0; // frames: into the oldest block, and left in all
    unsigned resets_ = 0;
    std::uint32_t next_ = 0;
    bool haveBlock_ = false;
};

// A single local UDP queue overflow must not take down a healthy
// session. Publish only transitions, with one writer and a slow reader.
class SendHealth
{
public:
    void observe(bool sent) noexcept
    {
        if (sent)
        {
            if (failures_ == kLimit)
                down_.store(false, std::memory_order_relaxed);
            failures_ = 0;
        }
        else if (failures_ < kLimit && ++failures_ == kLimit)
            down_.store(true, std::memory_order_relaxed);
    }
    bool failed() const noexcept { return down_.load(std::memory_order_relaxed); }

private:
    static constexpr unsigned kLimit = 64; // every packet failing for 32 ms or less
    unsigned failures_ = 0;
    std::atomic<bool> down_{false};
};

class Sender
{
public:
    Sender(int period, engine::TrackTap& source, bool buses = false, Layout layout = Layout::Mono,
           bool repair = false, Transport transport = Transport::DriftNet)
        : tap(source), transport_(transport), buses_(buses || transport == Transport::Vban),
          layout_(transport == Transport::Vban ? Layout::Native : layout),
          repair_(repair && transport == Transport::DriftNet), droppedAtStart_(tap.dropped())
    {
        // Only the one this session needs: both are large, and the engine shares the cache.
        if (layout_ == Layout::Native)
            packer_ = std::make_unique<Packer>(period);
        else
            converter_ = std::make_unique<Converter>(period, buses, layout != Layout::Mono);
    }
    ~Sender();
    base::Result<void> start(const base::threads::ThreadMap& map, std::string_view to, std::string_view interfaceName,
                             std::string_view taiOffset);
    bool sendFailed() const noexcept { return health_.failed(); }
    // Any time, from the control worker: the Mac takes repair packets from any tick on.
    void setRepair(bool on) noexcept { repair_.store(on, std::memory_order_relaxed); }

private:
    void run() noexcept;
    template <bool Vban> void runNative() noexcept;
    unsigned send(std::span<const base::os::Outgoing> batch) noexcept;
    engine::TrackTap& tap;
    std::unique_ptr<Converter> converter_;
    std::unique_ptr<Packer> packer_; // native
    const Transport transport_;
    const bool buses_;
    const Layout layout_;
    std::atomic<bool> repair_; // native only
    const std::uint32_t droppedAtStart_;
    SendHealth health_;
    base::os::UdpSocket socket_;
    base::os::Ipv4 dest_;
    std::optional<int> taiOffset_;
    std::atomic<bool> stop_{false};
    base::os::Thread thread_;
    base::rt::TimingHistogram lateness_;
    bool rawClock_ = false; // written by worker, read only after join
    base::os::Applied applied_;
    std::uint64_t pairs_ = 0, packets_ = 0, batches_ = 0, errors_ = 0, trimmed_ = 0, rebases_ = 0, preparedEarly_ = 0;
};
} // namespace app::driftnet
