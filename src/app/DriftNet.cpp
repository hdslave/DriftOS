#include "app/DriftNet.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/simd/Packed24.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <utility>

namespace app::driftnet
{
namespace
{
bool number(std::string_view text, int& value, int maximum) noexcept
{
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto r = std::from_chars(text.data(), end, value);
    return r.ec == std::errc{} && r.ptr == end && value >= 0 && value <= maximum;
}
} // namespace

std::optional<base::os::Ipv4> destination(std::string_view text) noexcept
{
    base::os::Ipv4 ip;
    for (std::size_t i = 0; i < ip.octets.size(); ++i)
    {
        const auto dot = text.find('.');
        int n = 0;
        if (! number(text.substr(0, dot), n, 255) || (dot == text.npos) != (i + 1 == ip.octets.size()))
            return {};
        ip.octets[i] = static_cast<std::uint8_t>(n);
        if (dot != text.npos)
            text.remove_prefix(dot + 1);
    }
    // Unicast or administratively scoped multicast only.
    if (ip.octets[0] == 0 || (ip.octets[0] >= 224 && ip.octets[0] != 239))
        return {};
    return ip;
}

namespace
{
void header(Packet& pkt, unsigned type, std::uint16_t seq, std::uint32_t timestamp, std::uint32_t ssrc, bool first) noexcept
{
    std::size_t pos = 0;
    const auto put = [&](std::uint32_t value, int bytes)
    {
        while (bytes > 0)
            pkt[pos++] = static_cast<std::byte>((value >> (8 * --bytes)) & 255u);
    };
    put(0x80, 1);
    put((first ? 0x80u : 0u) | type, 1);
    put(seq, 2);
    put(timestamp, 4);
    put(ssrc, 4);
}

// Encode four channels at a time to keep the transpose in registers on
// 32-bit NEON. A missing stereo pair contributes two constant zero columns.
template <bool LittleEndian, int Begin = 0, int End = 4, int Columns = 4, typename Rows>
APP_NOINLINE void encodeColumns(std::byte* out, Rows rows, int channels, int frames, int offset = 0) noexcept
{
    using namespace base::simd;
    static_assert(kFrames % 4 == 0 && base::kBlockFrames % 16 == 0 && kChannels % 4 == 0);
    static_assert(Begin >= 0 && End <= 4 && Begin < End && (Columns == 4 || Columns == 8));
    const auto one = F32x4::splat(1.0f);
    const auto zero = I32x4::splat(0);
    const auto lo = F32x4::splat(-1.0f);
    const auto hi = F32x4::splat(1.0f - 0x1p-23f);
    // Four successive samples from the same strip. In [1,2] a binary32
    // step is one L24 unit. Adding 1 rounds the magnitude to nearest even,
    // then subtracting the bit pattern of 1 gives the integer magnitude.
    // Keep the sign separate so that -1 maps to -8388608 exactly.
    // The two four-column stores overlap on the same middle pair in the
    // six-channel compatibility layout. Neither extends past the packet.
    for (int group = 0; group < Columns / 4; ++group)
    {
        const int c = group * (channels - 4);
        for (int i = 0; i < frames; i += 4)
        {
            I32x4 cols[4] {};
            for (int k = Begin; k < End; ++k)
            {
                const auto x = F32x4::load(rows[c + k] + offset + i);
                const auto finite = lessThan(bitsOf(abs(x)), I32x4::splat(0x7f800000));
                const auto safe = select(finite, clamp(x, lo, hi), F32x4::zero());
                const auto magnitude = bitsOf(abs(safe) + one) - bitsOf(one);
                cols[k] = select(lessThan(bitsOf(safe), zero), zero - magnitude, magnitude);
            }
            storeS24Transposed<LittleEndian>(out + (i * channels + c) * 3, channels * 3, cols);
        }
    }
}

template <std::size_t Frames>
struct FullRows
{
    const std::array<float, Frames>* first;
    const float* operator[](int c) const noexcept { return first[c].data(); }
};
} // namespace

void encode(Packet& pkt, const Audio& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp,
            std::uint32_t ssrc, bool first, Layout layout) noexcept
{
    const bool stereo = layout != Layout::Mono;
    header(pkt, payloadType(layout), seq, timestamp, ssrc, first);
    const int channels = width(flow, stereo);
    const FullRows rows {audio.data() + firstChannel(flow)};
    encodeColumns<false, 0, 4, kChannels>(pkt.data() + 12, rows, channels, kFrames);
    if (channels < kChannels)
        std::fill(pkt.begin() + packetBytes(flow, stereo), pkt.end(), std::byte{});
}

template <bool LittleEndian>
static APP_NOINLINE void encodeSparse(std::byte* out, const Slice& part, int row, unsigned present) noexcept
{
    // A bus can lack one channel of a stereo pair. In that case the
    // tap supplies silence for every absent channel, even inside a pair.
    if (((present ^ (present >> 1)) & 0x55u) != 0)
    {
        const float* channels[kChannels];
        for (int c = 0; c < kChannels; ++c)
            channels[c] = part.block->row(row + c) + part.offset;
        encodeColumns<LittleEndian, 0, 4, kChannels>(out, channels, kChannels, part.frames);
        return;
    }
    // Both bits of each pair now agree. Finish the two groups of
    // four separately so an absent pair needs no loads or conversion.
    const auto quad = [&](int c)
    {
        auto* dst = out + c * 3;
        const auto mask = (present >> c) & 0xfu;
        if (mask == 0)
        {
            for (int i = 0; i < part.frames; ++i)
                std::fill_n(dst + i * kChannels * 3, 12, std::byte{});
            return;
        }
        const FullRows rows {part.block->samples.data() + row + c};
        if (mask == 0x3)
            encodeColumns<LittleEndian, 0, 2>(dst, rows, kChannels, part.frames, part.offset);
        else if (mask == 0xc)
            encodeColumns<LittleEndian, 2, 4>(dst, rows, kChannels, part.frames, part.offset);
        else
            encodeColumns<LittleEndian>(dst, rows, kChannels, part.frames, part.offset);
    };
    quad(0);
    quad(4);
}

template <bool LittleEndian>
static void encodeSlices(std::byte* out, const Slices& audio, unsigned flow) noexcept
{
    const int row = firstChannel(flow);
    // A note or mute can change between the two parts of one packet.
    for (const auto& part : audio)
    {
        if (part.frames == 0)
            continue;
        constexpr std::uint64_t kAll = (1u << kChannels) - 1;
        const auto bytes = static_cast<std::size_t>(part.frames) * kChannels * 3;
        const auto present = static_cast<unsigned>((part.block->present >> row) & kAll);
        if (present == 0)
            std::fill_n(out, bytes, std::byte{});
        else if (present == kAll)
        {
            // All eight rows are valid in this slice. Avoid testing each
            // bit of the 64-bit tap mask a second time on the 32-bit sender.
            const FullRows rows {part.block->samples.data() + row};
            encodeColumns<LittleEndian, 0, 4, kChannels>(out, rows, kChannels, part.frames, part.offset);
        }
        else
        {
            encodeSparse<LittleEndian>(out, part, row, present);
        }
        out += bytes;
    }
}

void encode(Packet& pkt, const Slices& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp,
            std::uint32_t ssrc, bool first) noexcept
{
    header(pkt, payloadType(Layout::Native), seq, timestamp, ssrc, first);
    encodeSlices<false>(pkt.data() + 12, audio, flow);
}

// Emberline TRACKS profile. One shared frame counter per set of six streams.
// Keep the sender's stream order. Receivers can assign channel numbers
// in order of first arrival, even when all names and counters match.
void encodeVban(VbanTick& packets, std::array<base::os::Outgoing, kVbanStreams>& batch,
                const Slices& audio, std::uint32_t frame) noexcept
{
    static_assert(kFrames == 48 && kChannels == 8 && base::kEngineRate == 44100);
    static constexpr std::array<std::uint8_t, kVbanStreams> widths {2, 8, 8, 8, 8, 6};
    static constexpr auto headers = [] {
        constexpr std::array<std::string_view, kVbanStreams> names {
            "SP16-MASTER", "SP16-T01-04", "SP16-T05-08", "SP16-T09-12", "SP16-T13-16", "SP16-BUSES"};
        std::array<std::array<std::uint8_t, kVbanHeader - 4>, kVbanStreams> result {};
        for (std::size_t i = 0; i < result.size(); ++i)
        {
            // 44.1 kHz, sample count and channel count minus one, signed PCM24.
            const auto count = static_cast<std::uint8_t>(widths[i] - 1);
            result[i] = {'V', 'B', 'A', 'N', 16, kFrames - 1, count, 2};
            std::copy(names[i].begin(), names[i].end(), result[i].begin() + 8);
        }
        return result;
    }();
    constexpr unsigned tracks[] {0, 1, 3, 4};
    for (std::size_t i = 0; i < packets.size(); ++i)
    {
        auto* p = packets[i].data();
        std::memcpy(p, headers[i].data(), headers[i].size());
        for (unsigned b = 0; b < 4; ++b)
            p[24 + b] = static_cast<std::byte>(frame >> (8 * b));
        if (i > 0 && i <= std::size(tracks))
            encodeSlices<true>(p + kVbanHeader, audio, tracks[i - 1]);
        const auto channels = widths[i];
        batch[i] = {kVbanPort, std::span(p, kVbanHeader + kFrames * channels * 3)};
    }

    // The master packet has room for all eight buses. Split off the six
    // others before compacting each row in place. Row zero is already final.
    auto* master = packets.front().data() + kVbanHeader;
    auto* buses = packets.back().data() + kVbanHeader;
    encodeSlices<true>(master, audio, kBusFlow);
    std::size_t start = 0;
    for (const auto& part : audio)
    {
        if (part.frames == 0)
            continue;
        const auto frames = static_cast<std::size_t>(part.frames);
        if ((part.block->present >> engine::TrackTap::kBusBase & 0xffu) == 0)
        {
            std::fill_n(master + 6 * start, 6 * frames, std::byte{});
            std::fill_n(buses + 18 * start, 18 * frames, std::byte{});
        }
        else
        {
            for (std::size_t i = start; i < start + frames; ++i)
            {
                std::memcpy(buses + 18 * i, master + 24 * i + 6, 18);
                if (i != 0)
                    std::memcpy(master + 6 * i, master + 24 * i, 6);
            }
        }
        start += frames;
    }
}

void repairPacket(RepairPacket& out, const std::array<Packet, kFlows>& tick, bool buses) noexcept
{
    // Native send order puts the lower track packet second to last with or without buses.
    constexpr std::size_t kHeader = 12;
    static_assert(kFlows == 5 && std::tuple_size_v<RepairPacket> - kRepairHeader == std::tuple_size_v<Packet> - kHeader);
    constexpr auto tracks = sendOrder(false, true), all = sendOrder(true, true);
    static_assert(tracks.count == 4 && all.count == 5);
    static_assert(tracks.flow[tracks.count - 2] == 0 && all.flow[all.count - 2] == 0);
    const auto count = buses ? all.count : tracks.count;
    std::memcpy(out.data(), tick[count - 2].data(), kHeader);
    out[1] = (out[1] & std::byte {0x80}) | static_cast<std::byte>(kRepairPayloadType);
    out[8] ^= static_cast<std::byte>(kRepairSsrcTag >> 24);
    constexpr unsigned kAll = (1u << kFlows) - 1;
    out[12] = static_cast<std::byte>(buses ? kAll : kAll & ~(1u << kBusFlow));
    out[13] = out[14] = out[15] = std::byte {};

    // A single pass over the payloads. Keep the XOR in registers and write
    // each byte once, directly into the packet handed to the socket.
    for (std::size_t i = kHeader; i < tick[0].size(); ++i)
    {
        auto x = tick[0][i] ^ tick[1][i] ^ tick[2][i] ^ tick[3][i];
        if (buses)
            x ^= tick[4][i];
        out[kRepairHeader + i - kHeader] = x;
    }
}

Converter::Converter(int period, bool buses, bool stereo)
{
    // Only the session's rows: 16 + 6 mono, 32 + 8 stereo.
    const auto use = [this](int first, int count)
    {
        for (int c = first; c < first + count; ++c)
            used_[channels_++] = static_cast<std::uint8_t>(c);
    };
    use(0, stereo ? engine::TrackTap::kTrackRows : base::kTracks);
    if (buses)
        use(engine::TrackTap::kBusBase, kBusChannels + (stereo ? engine::TrackTap::kInputChannels : 0));
    table_.build(kQuality, kCutoff); // see kQuality
    asrc_.prepare(table_, kStep);
    // One device burst plus a block of scheduling margin. SourceClock
    // counts the audio made since the last arrival, so the loop holds the
    // queue at its high-water mark and needs no allowance for bursts. The margin
    // was set with the 16-tap table, which reads 9 frames ahead. A longer
    // filter keeps that margin and adds its extra lookahead as delay
    // (32 taps: 8 frames, 0.18 ms).
    constexpr int kTunedLookahead = 9;
    const int burst = std::clamp(period, base::kBlockFrames, base::kMaxDevicePeriod);
    prime_ = burst + base::kBlockFrames + table_.lookahead() - kTunedLookahead;
    audio::bridge::DriftTuning tuning;
    // The line ignores how late blocks arrive and are seen. Leave room for it.
    target_ = (prime_ + kArrivalSlack) / kStep;
    tuning.minBurst = target_ - kFrames;
    tuning.jitterSeconds = 0;
    tuning.alpha = 1.0 / 256.0; // the line moves in small steps, a few times a second
    drift_.reset(kFrames, kRate, false, 0.0, tuning);
}

void Converter::reset() noexcept
{
    asrc_.reset(kStep);
    drift_.rearm(); // keeps the clock offset it has found
    source_.reset();
    placed_ = false;
    begin_ = fill_ = 0;
    started_ = haveBlock_ = false;
    ++resets_;
    for (auto& channel : fifo_)
        std::fill_n(channel.data(), table_.history(), 0.0f);
}

void Converter::append(const engine::TrackTap::Block& block) noexcept
{
    if ((haveBlock_ && next_ != block.index) || fill_ + base::kBlockFrames + table_.history() > kCapacity)
        reset(); // never splice opposite sides of an overrun through the filter
    haveBlock_ = true;
    next_ = block.index + 1;
    appended_ += base::kBlockFrames;
    // Slide the window only when the next append reaches the physical end.
    // Keep the filter history contiguous with the remaining unread frames.
    const int live = table_.history() + fill_;
    if (begin_ + live + base::kBlockFrames > kCapacity)
    {
        for (int i = 0; i < channels_; ++i)
        {
            auto& row = fifo_[used_[i]];
            std::memmove(row.data(), row.data() + begin_, static_cast<std::size_t>(live) * sizeof(float));
        }
        begin_ = 0;
    }
    for (int i = 0; i < channels_; ++i)
        std::copy_n(block.row(used_[i]), base::kBlockFrames, fifo_[used_[i]].data() + begin_ + live);
    fill_ += base::kBlockFrames;
}

void Converter::observe(std::int64_t nowNs) noexcept
{
    if (appended_ != observed_)
        source_.arrived(appended_, nowNs);
    observed_ = appended_;
}

bool Converter::render(Audio& out, std::int64_t tickNs) noexcept
{
    if (! started_ && fill_ < prime_)
        return false;
    // If the worker started late, do not ask a ppm drift servo to drain
    // several milliseconds of old audio. Preserve the FIR's real history.
    if (! started_ && fill_ > prime_)
    {
        const int excess = (fill_ - prime_) / base::kBlockFrames;
        begin_ += excess * base::kBlockFrames;
        fill_ -= excess * base::kBlockFrames;
        trimmed_ += static_cast<unsigned>(excess);
    }
    if (fill_ < asrc_.framesNeeded(kFrames, kStep * kFastest))
        return false;
    // Play at the last known rate until the source's timeline is settled.
    // The queue then starts up to a millisecond or a block over its target.
    // Let that go at 100 ppm, far too slowly to hear, instead of handing the
    // loop an error it would answer with a pitch bend.
    double glide = 0.0;
    if (source_.settled())
    {
        const double queued = source_.ahead(appended_ - fill_, tickNs) / kStep;
        if (! placed_)
            offset_ = queued - target_;
        placed_ = true;
        // Take the same step in the rate and in the expected queue, so the
        // loop sees no error and does not mistake the glide for clock drift.
        glide = std::clamp(offset_, -kGlide, kGlide);
        offset_ -= glide;
        (void) drift_.update(queued - offset_);
    }
    const double step = kStep * (1.0 + drift_.correction() + glide / kFrames);
    started_ = true;
    std::array<const float*, kTotal> in;
    std::array<float*, kTotal> dst;
    for (int i = 0; i < channels_; ++i)
    {
        in[i] = fifo_[used_[i]].data() + begin_ + table_.history();
        dst[i] = out[used_[i]].data();
    }
    const int used = asrc_.process(in.data(), dst.data(), channels_, kFrames, step);
    begin_ += used;
    fill_ -= used;
    return true;
}

Packer::Packer(int period) noexcept
    : spread_(std::clamp(period, base::kBlockFrames, base::kMaxDevicePeriod) - base::kBlockFrames)
{
}

void Packer::reset() noexcept
{
    source_.reset();
    done_ += std::exchange(count_, 0u);
    begin_ = fill_ = 0;
    haveBlock_ = false;
    ++resets_;
}

void Packer::append(const engine::TrackTap::Block& block) noexcept
{
    if ((haveBlock_ && next_ != block.index) || count_ == kHeld)
        reset(); // never join the two sides of a lost block
    haveBlock_ = true;
    next_ = block.index + 1;
    if (count_ == 0)
        oldest_ = 0;
    held_[(oldest_ + count_++) % kHeld] = &block;
    fill_ += base::kBlockFrames;
    appended_ += base::kBlockFrames;
}

void Packer::observe(std::int64_t nowNs) noexcept
{
    if (appended_ != observed_)
    {
        source_.arrived(appended_, nowNs);
        arrivedNs_ = nowNs;
    }
    observed_ = appended_;
}

bool Packer::next(Slices& out, std::int64_t nowNs) noexcept
{
    if (fill_ < kFrames)
        return false;
    if (spread_ > 0 && source_.settled() && source_.ahead(appended_ - fill_ + kFrames, nowNs) < spread_)
        return false;
    static_assert(kFrames <= base::kBlockFrames);
    int left = kFrames;
    for (auto& part : out)
    {
        part = {left > 0 ? held_[oldest_] : nullptr, begin_, std::min(left, base::kBlockFrames - begin_)};
        if (left == 0)
            break;
        left -= part.frames;
        begin_ += part.frames;
        if (begin_ == base::kBlockFrames)
        {
            begin_ = 0;
            oldest_ = (oldest_ + 1) % kHeld;
            --count_;
            ++done_;
        }
    }
    fill_ -= kFrames;
    return true;
}

std::int64_t Packer::wakeAt(std::int64_t nowNs) const noexcept
{
    // A 64-frame block every 1.45 ms needs one wake, not two.
    constexpr std::int64_t kPoll = 150'000, kLongest = 2'000'000, kIdle = 1'000'000;
    // The engine has stopped. Do not poll fast for a block that may never come.
    const auto overdue = static_cast<std::int64_t>(SourceClock::nsFor(2.0 * (spread_ + base::kBlockFrames)));
    if (nowNs - arrivedNs_ > 20'000'000 + overdue)
        return nowNs + kIdle;
    if (! source_.settled())
        return nowNs + kPoll;
    // Either the next packet is waiting for its turn, or for the next device
    // period. Both lie on the engine's timeline. A late block is polled for.
    const double frames = fill_ >= kFrames
                              ? spread_ - source_.ahead(appended_ - fill_ + kFrames, nowNs)
                              : spread_ + base::kBlockFrames - source_.ahead(appended_, nowNs);
    const auto ns = static_cast<std::int64_t>(SourceClock::nsFor(std::clamp(frames, 0.0, 1000.0))) + 30'000;
    return nowNs + std::clamp(ns, kPoll, kLongest);
}

base::Result<void> Sender::start(const base::threads::ThreadMap& map, std::string_view to,
                                 std::string_view interfaceName, std::string_view taiOffset)
{
    const auto ip = destination(to);
    if (! ip)
        return base::Error{"Expected a unicast or 239.x.x.x destination"};
    dest_ = *ip;
    if (! taiOffset.empty())
    {
        int offset = 0;
        if (! number(taiOffset, offset, 255))
            return base::Error{"Invalid TAI minus UTC offset"};
        taiOffset_ = offset;
    }
    auto local = base::os::Ipv4::any();
    if (! interfaceName.empty())
    {
        for (const auto& nic : base::os::networkInterfaces())
            if (nic.name == interfaceName && nic.up)
                local = nic.address;
        if (local == base::os::Ipv4::any())
            return base::Error{"No IPv4 address on the requested interface"};
    }
    auto socket = base::os::UdpSocket::bind(local, 0, false);
    if (! socket)
        return socket.error();
    if (! socket->configureAudio(dest_, local))
        return base::Error{"Could not configure the audio socket"};
    socket_ = std::move(socket.value());
    // Trim the tap only after the route is usable, before the sole
    // consumer starts. Failed address/port checks cost no audio copies.
    tap.activate(buses_, layout_ != Layout::Mono);
    auto thread = base::threads::spawn(
        map, base::threads::Role::DriftNet, [this] {
            if (transport_ == Transport::Vban)
                runNative<true>();
            else if (layout_ == Layout::Native)
                runNative<false>();
            else
                run();
        }, "driftnet",
        [this](const base::os::Applied& applied) { applied_ = applied; });
    if (! thread)
    {
        tap.deactivate();
        return thread.error();
    }
    thread_ = std::move(thread.value());
    if (transport_ == Transport::Vban)
    {
        APP_LOG_INFO("driftnet", "VBAN %s:6980, 40 channels, PCM24/44100, engine clock", dest_.text().c_str());
        return {};
    }
    const bool stereo = layout_ != Layout::Mono, native = layout_ == Layout::Native;
    APP_LOG_INFO("driftnet", "%s:5004/5006%s%s, L24/%d, %s tracks (PT %u), %s", dest_.text().c_str(),
                 stereo ? "/5010/5012" : "", buses_ ? "/5008" : "", native ? static_cast<int>(base::kEngineRate) : kRate,
                 stereo ? "stereo" : "mono", payloadType(layout_),
                 native       ? "engine clock"
                 : taiOffset_ ? "requires externally PTP-disciplined UTC" : "local clock");
    return {};
}

Sender::~Sender()
{
    stop_.store(true, std::memory_order_release);
    if (! thread_.joinable())
        return;
    thread_.join();
    APP_LOG_INFO("driftnet", "clock=%s prepared_early=%llu",
                 packer_ ? "audio engine" : taiOffset_ ? "external UTC" : rawClock_ ? "raw" : "monotonic fallback",
                 static_cast<unsigned long long>(preparedEarly_));
    APP_LOG_INFO("driftnet", "realtime=%d priority=%d pinned=%d send_late_us p99=%llu p999=%llu max=%llu",
                 applied_.realtime, applied_.priority, applied_.pinned,
                 static_cast<unsigned long long>(lateness_.percentileUs(990)),
                 static_cast<unsigned long long>(lateness_.percentileUs(999)),
                 static_cast<unsigned long long>(lateness_.maxUs()));
    APP_LOG_INFO("driftnet", "wire=%s payload type=%u buses=%s repair=%s ticks=%llu packets=%llu sends=%llu send errors=%llu",
                 transport_ == Transport::Vban ? "VBAN" : "RTP", transport_ == Transport::Vban ? 0u : payloadType(layout_),
                 buses_ ? "on" : "off", repair_.load(std::memory_order_relaxed) ? "on" : "off", static_cast<unsigned long long>(pairs_),
                 static_cast<unsigned long long>(packets_), static_cast<unsigned long long>(batches_),
                 static_cast<unsigned long long>(errors_));
    APP_LOG_INFO("driftnet", "dropped blocks=%u resets=%u trimmed=%llu rebases=%llu",
                 tap.dropped() - droppedAtStart_,
                 converter_ ? converter_->resets() : packer_->resets(),
                 static_cast<unsigned long long>(trimmed_ + (converter_ ? converter_->trimmed() : 0)),
                 static_cast<unsigned long long>(rebases_));
}

unsigned Sender::send(std::span<const base::os::Outgoing> batch) noexcept
{
    std::array<bool, kFlows + 1> ok {};
    socket_.sendBatch(dest_, batch, std::span(ok).first(batch.size()));
    unsigned failed = 0;
    for (std::size_t i = 0; i < batch.size(); ++i)
    {
        health_.observe(ok[i]);
        failed += ok[i] ? 0 : 1;
    }
    errors_ += failed;
    packets_ += batch.size();
    ++batches_;
    return failed;
}

// No clock of its own: a block leaves as soon as it is seen.
template <bool Vban>
void Sender::runNative() noexcept
{
    static_assert(kVbanStreams == kFlows + 1 && kVbanStreams <= base::os::UdpSocket::kMaxBatch);
    std::uint32_t vbanFrame = 0;
    const auto order = sendOrder(buses_, true);
    auto ssrc = static_cast<std::uint32_t>(base::os::monotonicNs()) ^ (socket_.localPort() * 65537u);
    auto seq = static_cast<std::uint16_t>(ssrc);
    std::uint32_t timestamp = 0;
    bool first = true;
    unsigned resets = 0;
    std::uint32_t held = 0; // blocks the packer reads in place
    while (! stop_.load(std::memory_order_acquire))
    {
        while (const auto* block = tap.peek(held))
        {
            packer_->append(*block);
            ++held;
        }
        auto now = base::os::monotonicNs();
        packer_->observe(now);
        if (packer_->stale())
        {
            packer_->reset();
            ++trimmed_;
        }
        if (resets != packer_->resets())
        {
            // Audio was lost. A new session restarts the Mac cleanly.
            resets = packer_->resets();
            ++ssrc;
            first = true;
        }
        const auto handBack = [&]
        {
            const auto done = packer_->release();
            if (done != 0)
            {
                held -= done;
                tap.release(done);
            }
        };
        Slices audio;
        while (packer_->next(audio, now))
        {
            if constexpr (Vban)
            {
                VbanTick packets;
                std::array<base::os::Outgoing, kVbanStreams> batch;
                encodeVban(packets, batch, audio, vbanFrame++);
                handBack();
                send(batch);
            }
            else
            {
                std::array<Packet, kFlows> packets;
                RepairPacket repair;
                std::array<base::os::Outgoing, kFlows + 1> batch;
                for (unsigned i = 0; i < order.count; ++i)
                {
                    const auto f = order.flow[i];
                    encode(packets[i], audio, f, seq, timestamp, ssrc ^ kSsrcTag[f], first);
                    batch[i] = {static_cast<std::uint16_t>(kPort + 2 * f),
                                std::span<const std::byte>(packets[i]).first(packetBytes(f, true))};
                }
                handBack(); // before the network: the engine may need the slot
                const bool covered = repair_.load(std::memory_order_relaxed);
                if (covered)
                {
                    repairPacket(repair, packets, buses_);
                    batch[order.count] = {static_cast<std::uint16_t>(kPort + 2 * kRepairFlow), repair};
                }
                send(std::span(batch).first(order.count + (covered ? 1 : 0)));
            }
            const auto sent = base::os::monotonicNs();
            lateness_.add(sent - now); // from seeing the block to handing its packet over
            first = false;
            timestamp += kFrames;
            ++seq;
            ++pairs_;
        }
        handBack(); // after a reset
        now = base::os::monotonicNs();
        base::os::sleepUntilNs(packer_->wakeAt(now));
    }
}

void Sender::run() noexcept
{
    const bool stereo = layout_ != Layout::Mono;
    constexpr auto ms = PacketClock::kPeriod;
    // A direct link follows the local oscillator. Linux may slew its
    // monotonic timer along with UTC, but the codec keeps sampling.
    rawClock_ = ! taiOffset_ && base::os::rawMonotonicNs() >= 0;
    const auto clock = [this]() -> std::int64_t
    {
        if (taiOffset_)
            return base::os::wallNs() + *taiOffset_ * 1'000'000'000LL;
        if (rawClock_)
        {
            const auto raw = base::os::rawMonotonicNs();
            if (raw >= 0)
                return raw;
            rawClock_ = false; // stay on the fallback if a read fails
        }
        return base::os::monotonicNs();
    };
    const auto sleepUntil = [&](std::int64_t slot)
    {
        // Never give a raw or TAI timestamp to the monotonic sleep API.
        // Translate just this wait, then recheck after an early wake.
        // Bound retries if a clock steps backwards or stops advancing.
        for (int retry = 0; retry < 3; ++retry)
        {
            const auto mono = base::os::monotonicNs();
            const auto now = (rawClock_ || taiOffset_) ? clock() : mono;
            const auto remaining = slot - now;
            if (remaining <= 0 || remaining > ms)
                return remaining;
            base::os::sleepUntilNs(mono + remaining);
        }
        return slot - clock();
    };
    // Convert and pack before the deadline. Never spin on an audio or network core.
    PacketClock schedule(taiOffset_.has_value(), dest_.octets[0] == 239);
    schedule.anchor(clock());
    auto ssrc = static_cast<std::uint32_t>(base::os::monotonicNs()) ^ (socket_.localPort() * 65537u);
    auto seq = static_cast<std::uint16_t>(ssrc);
    bool first = true;
    const auto restart = [&](std::int64_t remaining)
    {
        // A stale backlog would take seconds to drain through a ppm servo.
        lateness_.add(-remaining);
        trimmed_ += tap.trim(converter_->primeBlocks());
        converter_->reset();
        schedule.anchor(clock());
        ++ssrc;
        first = true;
    };
    const auto append = [this](const auto& b) { converter_->append(b); };
    const auto order = sendOrder(buses_, stereo);
    static_assert(kFlows <= base::os::UdpSocket::kMaxBatch);
    while (! stop_.load(std::memory_order_acquire))
    {
        const auto deadline = schedule.deadline();
        const auto firstSend = schedule.firstSend();
        const auto now = clock();
        const auto wait = deadline - now;
        const auto remainingAudio = schedule.remaining(now, first);
        if (remainingAudio <= -PacketClock::kStale || wait > ms)
        {
            restart(wait > ms ? wait : remainingAudio);
            continue;
        }
        const auto tick = schedule.prepareAt();
        const auto ahead = tick - now;
        if (first && ahead > 0)
        {
            sleepUntil(schedule.prepareAt());
            continue;
        }
        const auto resets = converter_->resets();
        // One bounded snapshot at startup so the converter can trim the full
        // backlog before the first send. Normal iterations service smaller bursts.
        for (unsigned n = 0; n < engine::TrackTap::kCapacity; ++n)
            if (! tap.consume(append))
                break;
        converter_->observe(clock()); // after the last block was seen
        if (resets != converter_->resets())
        {
            ++ssrc;
            first = true;
        }
        Audio audio;
        if (! converter_->render(audio, tick))
        {
            // A block can become ready during the preparation window. If a
            // running producer is late, retry the same timestamp without spinning.
            // With no source block at all we cannot prime this tick.
            // Check once per millisecond until the producer returns.
            if (first && ! converter_->hasBlock())
            {
                schedule.empty(now, true);
                sleepUntil(schedule.prepareAt());
            }
            else if (ahead > 0)
                sleepUntil(schedule.prepareAt());
            else if (now < firstSend)
                sleepUntil(firstSend);
            else if (wait > 0)
                sleepUntil(deadline);
            else if (schedule.empty(now, first))
                ++rebases_;
            else if (! first)
                base::os::sleepForNs(150'000);
            continue;
        }
        if (ahead > 0)
            ++preparedEarly_;
        const auto ts = schedule.timestamp(first);
        std::array<Packet, kFlows> packets;
        for (unsigned i = 0; i < order.count; ++i)
        {
            const auto f = order.flow[i];
            encode(packets[f], audio, f, seq, ts, ssrc ^ kSsrcTag[f], first, layout_);
        }
        // The Mac needs both halves. Everything that shares a slot leaves in
        // one batch, with one clock reading for its stall check and lateness.
        // The optional flows share the first wake, including in staggered mode.
        std::array<base::os::Outgoing, kFlows> batch;
        std::array<bool, kFlows> ok {};
        unsigned queued = 0;
        auto remaining = sleepUntil(firstSend);
        const auto flush = [&](std::int64_t slot)
        {
            if (remaining > 0 || remaining <= -PacketClock::kStale)
            {
                restart(remaining);
                return false;
            }
            socket_.sendBatch(dest_, std::span(batch).first(queued), std::span(ok).first(queued));
            remaining = slot - clock();
            for (unsigned i = 0; i < queued; ++i)
            {
                health_.observe(ok[i]);
                errors_ += ok[i] ? 0 : 1;
                lateness_.add(-remaining); // per packet: each had left by this reading
            }
            packets_ += queued;
            ++batches_;
            queued = 0;
            return true;
        };
        bool interrupted = false;
        for (unsigned i = 0; i < order.count; ++i)
        {
            const auto f = order.flow[i];
            if (f == 1 && firstSend != deadline)
            {
                if (! flush(firstSend))
                {
                    interrupted = true;
                    break;
                }
                remaining = sleepUntil(deadline);
            }
            batch[queued++] = {static_cast<std::uint16_t>(kPort + 2 * f),
                               std::span<const std::byte>(packets[f]).first(packetBytes(f, stereo))};
        }
        if (interrupted || ! flush(deadline))
            continue;
        ++seq;
        ++pairs_;
        first = false;
        schedule.sent(ts);
    }
}
} // namespace app::driftnet
