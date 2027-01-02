#include "services/decks/SongCodec.h"

#include "base/simd/F32x4.h"
#include "services/library/StreamCursor.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numbers>
#include <utility>
#include <vector>

// This file's own copies of the decoders: the library's are built without their vector code.
#define DRFLAC_API static
#define DRMP3_API static
#define DR_FLAC_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#include <dr_flac.h> // lint-ok: vendored FLAC decoder
#include <dr_mp3.h> // lint-ok: vendored MP3 decoder

namespace services::decks
{
// Just offsets. A browser preview never has to keep the decoder or the file open.
class Mp3Index
{
public:
    std::vector<drmp3_seek_point> places;
};

namespace
{
namespace lib = services::library;
using base::simd::F32x4;
using lib::StreamCursor;

// n mono frames at the end of a stereo buffer's first 2n places, spread over all of them.
void spread(std::int16_t* stereo, std::int64_t n) noexcept
{
    for (std::int64_t i = 0; i < n; ++i)
        stereo[2 * i] = stereo[2 * i + 1] = stereo[n + i];
}

class Flac final : public SongCodec
{
public:
    Flac(lib::ByteSource& source, const lib::AudioFileInfo& info) : cursor_ {source, info.dataOffset}
    {
        cursor_.remaining = StreamCursor::kFlacBlock;
        stream_ = drflac_open(StreamCursor::read, StreamCursor::seek<drflac_seek_origin, DRFLAC_SEEK_CUR, DRFLAC_SEEK_END>,
                              StreamCursor::tell<drflac_int64>, &cursor_,
                              StreamCursor::allocations<drflac_allocation_callbacks, StreamCursor::kFlacBlock>());
        // A file that does not say how long it is was counted when it was opened. Without its length the decoder looks
        // for a place from the start on.
        if (stream_ != nullptr)
            stream_->totalPCMFrameCount = static_cast<drflac_uint64>(info.frames);
    }
    ~Flac() override { drflac_close(stream_); }
    int channels() const noexcept { return stream_ != nullptr ? stream_->channels : 0; }
    double rate() const noexcept { return stream_ != nullptr ? stream_->sampleRate : 0; }
    bool seek(std::int64_t frame) noexcept override
    {
        cursor_.remaining = StreamCursor::kSeek;
        return drflac_seek_to_pcm_frame(stream_, static_cast<drflac_uint64>(frame)) != 0 && ! cursor_.broken;
    }
    std::int64_t read(std::int64_t n, std::int16_t* stereo) noexcept override
    {
        if (cursor_.broken)
            return 0;
        cursor_.remaining = StreamCursor::kFlacBlock;
        if (channels() == 2)
            return static_cast<std::int64_t>(drflac_read_pcm_frames_s16(stream_, static_cast<drflac_uint64>(n), stereo));
        const auto got = static_cast<std::int64_t>(
            drflac_read_pcm_frames_s16(stream_, static_cast<drflac_uint64>(n), stereo + n));
        if (got < n)
            std::memmove(stereo + got, stereo + n, static_cast<std::size_t>(got) * sizeof(std::int16_t));
        spread(stereo, got);
        return got;
    }
    bool broken() const noexcept override { return cursor_.broken; }

private:
    StreamCursor cursor_;
    drflac* stream_ = nullptr;
};

bool openMp3(drmp3& stream, StreamCursor& cursor, Mp3Listener::Range range = Mp3Listener::Range::Song) noexcept
{
    // dr_mp3 checks for trailing tags via seek + tell. An excerpt only needs
    // forward decoding and has already been probed by the browser.
    return drmp3_init(&stream, StreamCursor::read, StreamCursor::seek<drmp3_seek_origin, DRMP3_SEEK_CUR, DRMP3_SEEK_END>,
                      range == Mp3Listener::Range::Song ? StreamCursor::tell<drmp3_int64> : nullptr, nullptr, &cursor,
                      StreamCursor::allocations<drmp3_allocation_callbacks, StreamCursor::kMp3Block>()) != 0;
}

class Mp3 final : public SongCodec
{
public:
    Mp3(lib::ByteSource& source, const lib::AudioFileInfo& info)
        : cursor_ {source, info.dataOffset}, expected_(static_cast<drmp3_uint64>(info.frames)),
          every_(std::max<drmp3_uint64>(static_cast<drmp3_uint64>(info.sampleRate), expected_ / kMostPlaces + 1))
    {
        // Reserve first so an allocation failure cannot orphan an open decoder.
        places_.reserve(static_cast<std::size_t>(expected_ / every_ + 1));
        ready_ = openMp3(stream_, cursor_);
    }
    ~Mp3() override
    {
        if (ready_)
            drmp3_uninit(&stream_);
    }
    int channels() const noexcept { return ready_ ? static_cast<int>(stream_.channels) : 0; }
    double rate() const noexcept { return stream_.sampleRate; }
    bool seek(std::int64_t frame) noexcept override
    {
        if (! indexed_ && ! index())
            return false;
        cursor_.remaining = StreamCursor::kSeek;
        return drmp3_seek_to_pcm_frame(&stream_, static_cast<drmp3_uint64>(frame)) != 0 && ! cursor_.broken;
    }
    bool copyMp3Index(const SongCodec& primary) override
    {
        const auto* from = dynamic_cast<const Mp3*>(&primary);
        if (! from || ! from->indexed_ || from->places_.size() > places_.capacity())
            return false;
        places_ = from->places_; // bounded by kMostPlaces, independent of the primary decoder's lifetime
        return bindIndex();
    }
    std::shared_ptr<const Mp3Index> mp3Index() const override
    {
        if (! indexed_ || cursor_.broken)
            return {};
        auto result = std::make_shared<Mp3Index>();
        result->places = places_;
        return result;
    }
    bool restoreMp3Index(const Mp3Index& saved) override
    {
        if (indexed_ || saved.places.size() > places_.capacity())
            return false;
        places_ = saved.places;
        return bindIndex();
    }
    std::int64_t read(std::int64_t n, std::int16_t* stereo) noexcept override
    {
        if (cursor_.broken)
            return 0;
        cursor_.remaining = StreamCursor::kMp3Block;
        const bool mono = channels() == 1;
        const auto got = static_cast<std::int64_t>(
            drmp3_read_pcm_frames_s16(&stream_, static_cast<drmp3_uint64>(n), mono ? stereo + n : stereo));
        if (got && (stream_.mp3FrameChannels != stream_.channels || stream_.mp3FrameSampleRate != stream_.sampleRate))
        {
            cursor_.broken = true;
            return 0;
        }
        if (! mono)
            return got;
        if (got < n)
            std::memmove(stereo + got, stereo + n, static_cast<std::size_t>(got) * sizeof(std::int16_t));
        spread(stereo, got);
        return got;
    }
    bool broken() const noexcept override { return cursor_.broken; }

private:
    static constexpr drmp3_uint64 kMostPlaces = 16384; // four and a half hours at one a second

    // The places to start from. The decoder's own function goes through the file twice, and does not expect that it
    // cannot be read the second time.
    bool index() noexcept
    {
        struct Frame
        {
            drmp3_uint64 byte, pcm, number;
        };
        std::array<Frame, DRMP3_SEEK_LEADING_MP3_FRAMES + 1> last {}; // a frame may need the bits of some before it
        std::size_t seen = 0;
        drmp3_uint64 pcm = 0, number = 0, next = every_;
        if (! drmp3_seek_to_start_of_stream(&stream_))
            return false;
        while (places_.size() < places_.capacity())
        {
            const Frame frame {stream_.streamCursor - stream_.dataSize, pcm, number};
            cursor_.remaining = StreamCursor::kMp3Block;
            const auto n = drmp3_decode_next_frame_ex(&stream_, nullptr, nullptr, nullptr);
            if (n == 0)
                break;
            // VBR is fine. Each frame must advance in the same PCM layout.
            if (stream_.streamCursor - stream_.dataSize <= frame.byte ||
                stream_.mp3FrameChannels != stream_.channels || stream_.mp3FrameSampleRate != stream_.sampleRate)
                return false;
            last[seen++ % last.size()] = frame;
            number += 1 + stream_.mp3FramesSkipped;
            pcm += n;
            for (; next < pcm && places_.size() < places_.capacity(); next += every_)
            {
                const auto& from = last[seen < last.size() ? 0 : seen % last.size()]; // the oldest
                places_.push_back({from.byte, next, static_cast<drmp3_uint16>(frame.number - from.number),
                                   static_cast<drmp3_uint16>(next - frame.pcm)}); // rt-ok: reserved
            }
            store::Pace::step();
        }
        // The index already passed every frame. Allow for encoder padding, but
        // reject a copy that ended well before its duration tag, before handover.
        if (! seen || cursor_.broken || pcm + stream_.sampleRate < expected_ ||
            ! drmp3_seek_to_start_of_stream(&stream_))
            return false;
        return bindIndex();
    }
    bool bindIndex() noexcept
    {
        indexed_ = places_.empty() ||
                   drmp3_bind_seek_table(&stream_, static_cast<drmp3_uint32>(places_.size()), places_.data()) != 0;
        return indexed_;
    }

    StreamCursor cursor_;
    drmp3 stream_ {};
    bool ready_ = false, indexed_ = false;
    const drmp3_uint64 expected_, every_; // frames
    std::vector<drmp3_seek_point> places_;
};
} // namespace

std::unique_ptr<SongCodec> SongCodec::open(lib::ByteSource& source, const lib::AudioFileInfo& info)
{
    const auto usable = [&info](const auto& codec) {
        return ! codec->broken() && codec->channels() == info.channels && codec->rate() == info.sampleRate &&
               (info.channels == 1 || info.channels == 2);
    };
    if (info.container == lib::AudioContainer::Flac)
    {
        auto flac = std::make_unique<Flac>(source, info);
        if (usable(flac))
            return flac;
    }
    if (info.container == lib::AudioContainer::Mp3)
    {
        auto mp3 = std::make_unique<Mp3>(source, info);
        if (usable(mp3))
            return mp3;
    }
    return nullptr;
}

// An MP3 frame is two granules of 576 frames. A granule holds the spectra of 32 bands of 18 values; each becomes 18
// samples of its band (the inverse transform), and the 32 bands' samples of one time become 32 frames (a cosine
// transform over the bands, then a window over the last 16 times).
struct Mp3Listener::State
{
    static constexpr int kBands = 16, kTimes = 18, kGranules = 2, kFrameTimes = kGranules * kTimes; // the lower bands
    static constexpr int kAll = 576; // a granule's values
    static constexpr int kOut = kBands * kFrameTimes; // samples from an MP3 frame
    // Of the window's 16 taps the middle eight: the others are below a hundredth of the largest.
    static constexpr int kFirstTap = 4, kTaps = 8, kPast = kFirstTap + kTaps - 1;

    State(lib::ByteSource& source, std::int64_t start, Range range)
        : cursor {source, start}, ready(openMp3(stream, cursor, range))
    {
        if (! ready)
            return;
        // The first frame is decoded by now, unless it was only a header. Its pieces are still there.
        waiting = stream.pcmFramesRemainingInMP3Frame > 0;
        skip = stream.delayInPCMFrames / 2;
        constexpr int kLevel = 6; // of a slope of nine
        for (int i = 0; i < 9; ++i)
        {
            const auto turn = [](int k, double parts) { return (2 * k + 1) * std::numbers::pi / parts; };
            const auto n = static_cast<std::size_t>(i);
            slopes[0][n] = static_cast<float>(std::cos(turn(i, 72)));
            slopes[0][9 + n] = static_cast<float>(std::sin(turn(i, 72)));
            slopes[1][n] = i < kLevel ? 1.0f : static_cast<float>(std::cos(turn(i - kLevel, 24)));
            slopes[1][9 + n] = i < kLevel ? 0.0f : static_cast<float>(std::sin(turn(i - kLevel, 24)));
        }
    }
    ~State()
    {
        if (ready)
            drmp3_uninit(&stream);
    }
    State(const State&) = delete;
    State& operator= (const State&) = delete;

    bool layer3() const noexcept
    {
        const auto* h = stream.decoder.header; // (0: the first frame was a header, which only layer 3 has)
        return h[0] == 0 || DRMP3_HDR_GET_LAYER(h) == 1;
    }
    bool nextFrame() noexcept;                                                        // fills `out`
    void granule(const drmp3_L3_gr_info* gr, int channels, float* times) noexcept;    // [kBands][kFrameTimes], a half
    void transform(float* spectrum, float* overlap, const drmp3_L3_gr_info& gr) noexcept;
    void synthesize() noexcept;

    StreamCursor cursor;
    drmp3 stream {};
    const bool ready;
    bool waiting = false; // a frame is there, not listened to yet
    bool apart = false;   // the channels' overlaps are not added up
    std::int64_t skip = 0;
    int at = kOut; // in `out`
    std::array<std::array<float, 18>, 2> slopes {}; // of the inverse transform's window: long, and after short blocks
    alignas(16) std::array<std::array<float, 9 * kBands>, 2> overlaps {};
    alignas(16) std::array<std::array<float, kFrameTimes>, kBands> bands {};
    alignas(16) std::array<std::array<float, kPast + kFrameTimes>, kBands> waves {}; // the bands' cosine transform
    alignas(16) std::array<float, kOut> out {};
};

namespace
{
// The first values of a granule's spectrum that reach into the lower half: short blocks come band by band, three
// blocks to each.
int lowerHalf(const drmp3_L3_gr_info& gr) noexcept
{
    constexpr int kHalf = 288;
    if (gr.n_short_sfb == 0)
        return kHalf;
    int end = 0, i = 0;
    for (; i < gr.n_long_sfb && end < kHalf; ++i)
        end += gr.sfbtab[i];
    for (; gr.sfbtab[i] != 0 && end < kHalf; i += 3)
        end += 3 * gr.sfbtab[i];
    return end;
}

void add(float* to, const float* from, int n) noexcept // n: a multiple of four
{
    for (int i = 0; i < n; i += 4)
        (F32x4::load(to + i) + F32x4::load(from + i)).store(to + i);
}
void scale(float* v, float by, int n) noexcept
{
    for (int i = 0; i < n; i += 4)
        (F32x4::load(v + i) * by).store(v + i);
}

// X[p] = sum of x[k] cos(p (2k + 1) pi / 2N), four at a time (Lee's way: halves of sums and of differences).
template <int N> struct Cosines
{
    std::array<float, static_cast<std::size_t>(N / 2)> secants {};
    Cosines<N / 2> half {};
    Cosines()
    {
        for (int k = 0; k < N / 2; ++k)
            secants[static_cast<std::size_t>(k)] =
                static_cast<float>(0.5 / std::cos((2 * k + 1) * std::numbers::pi / (2 * N)));
    }
    APP_ALWAYS_INLINE void operator() (F32x4* x) const noexcept
    {
        F32x4 sums[N / 2], differences[N / 2];
        for (int k = 0; k < N / 2; ++k)
        {
            sums[k] = x[k] + x[N - 1 - k];
            differences[k] = (x[k] - x[N - 1 - k]) * secants[static_cast<std::size_t>(k)];
        }
        half(sums);
        half(differences);
        for (int k = 0; k < N / 2; ++k)
        {
            x[2 * k] = sums[k];
            x[2 * k + 1] = k + 1 < N / 2 ? differences[k] + differences[k + 1] : differences[k];
        }
    }
};
template <> struct Cosines<1>
{
    APP_ALWAYS_INLINE void operator() (F32x4*) const noexcept {}
};

// The standard's synthesis window at every second frame, its taps 4 to 11, for samples of 16 bits.
constexpr std::array<std::array<float, 16>, 8> kWindow {{
    {2037, 1952, 1822, 1644, 1414, 1131, 794, 402, 0, -545, -1095, -1692, -2330, -3004, -3705, -4425},
    {-5153, -5879, -6589, -7271, -7910, -8491, -8998, -9416, -9727, -9916, -9966, -9863, -9592, -9139, -8492, -7640},
    {6574, 5288, 3776, 2037, 70, -2122, -4533, -7154, 0, -12980, -16155, -19478, -22929, -26482, -30112, -33791},
    {-37489, -41176, -44821, -48390, -51853, -55178, -58333, -61289, -64019, -66494, -68692, -70590, -72169, -73415, -74313,
     -74856},
    {75038, 74856, 74313, 73415, 72169, 70590, 68692, 66494, 0, 61289, 58333, 55178, 51853, 48390, 44821, 41176},
    {37489, 33791, 30112, 26482, 22929, 19478, 16155, 12980, 9975, 7154, 4533, 2122, -70, -2037, -3776, -5288},
    {6574, 7640, 8492, 9139, 9592, 9863, 9966, 9916, 0, 9416, 8998, 8491, 7910, 7271, 6589, 5879},
    {5153, 4425, 3705, 3004, 2330, 1692, 1095, 545, 45, -402, -794, -1131, -1414, -1644, -1822, -1952},
}};
} // namespace

void Mp3Listener::State::transform(float* spectrum, float* overlap, const drmp3_L3_gr_info& gr) noexcept
{
    const int whole = (gr.mixed_block_flag != 0 ? 2 : 0) << (DRMP3_HDR_GET_MY_SAMPLE_RATE(stream.decoder.header) == 2 ? 1 : 0);
    int joints = kBands - 1;
    if (gr.n_short_sfb != 0)
    {
        joints = whole - 1;
        drmp3_L3_reorder(spectrum + whole * kTimes, stream.decoder.scratch.syn[0], gr.sfbtab + gr.n_long_sfb);
    }
    drmp3_L3_antialias(spectrum, joints);
    if (whole != 0)
        drmp3_L3_imdct36(spectrum, overlap, slopes[0].data(), whole);
    spectrum += whole * kTimes;
    overlap += whole * 9;
    if (gr.block_type == DRMP3_SHORT_BLOCK_TYPE)
        drmp3_L3_imdct_short(spectrum, overlap, kBands - whole);
    else
        drmp3_L3_imdct36(spectrum, overlap, slopes[gr.block_type == DRMP3_STOP_BLOCK_TYPE ? 1 : 0].data(), kBands - whole);
}

void Mp3Listener::State::granule(const drmp3_L3_gr_info* gr, int channels, float* times) noexcept
{
    auto& s = stream.decoder.scratch;
    const auto* header = stream.decoder.header;
    const bool panned = channels == 2 && DRMP3_HDR_TEST_I_STEREO(header) != 0;
    const bool middle = channels == 2 && ! panned && DRMP3_HDR_IS_MS_STEREO(header);
    int heard = channels == 1 || middle ? 1 : 2;
    std::memset(s.grbuf, 0, sizeof(float) * kAll * static_cast<std::size_t>(heard));
    for (int c = 0; c < channels; ++c)
    {
        const int end = s.bs.pos + gr[c].part_23_length;
        if (c < heard)
        {
            drmp3_L3_decode_scalefactors(header, s.ist_pos[c], &s.bs, gr + c, s.scf, c);
            auto info = gr[c];
            const int most = panned ? kAll / 2 : lowerHalf(info) / 2; // pairs
            const bool cut = info.big_values > most;
            if (cut)
                info.big_values = static_cast<drmp3_uint16>(most);
            drmp3_L3_huffman(s.grbuf[c], &s.bs, &info, s.scf, cut ? 0 : end); // 0: nothing after those pairs
        }
        s.bs.pos = end;
    }
    if (panned)
        drmp3_L3_intensity_stereo(s.grbuf[0], s.ist_pos[1], gr, header);
    if (heard == 2)
    {
        const bool alike = gr[0].block_type == gr[1].block_type && gr[0].mixed_block_flag == gr[1].mixed_block_flag;
        const int n = std::max((lowerHalf(gr[0]) + 3) & ~3, kBands * kTimes);
        if (alike)
        {
            add(s.grbuf[0], s.grbuf[1], n);
            heard = 1;
        }
        else
            scale(s.grbuf[1], 0.5f, kAll);
        scale(s.grbuf[0], 0.5f, alike ? n : kAll);
    }
    if (heard == 1 && apart)
    {
        add(overlaps[0].data(), overlaps[1].data(), 9 * kBands);
        overlaps[1].fill(0.0f);
        apart = false;
    }
    apart = apart || heard == 2;
    for (int c = 0; c < heard; ++c)
        transform(s.grbuf[c], overlaps[static_cast<std::size_t>(c)].data(), gr[c]);
    if (heard == 2)
        add(s.grbuf[0], s.grbuf[1], kBands * kTimes);
    for (int b = 0; b < kBands; ++b)
        std::memcpy(times + b * kFrameTimes, s.grbuf[0] + b * kTimes, sizeof(float) * kTimes);
}

void Mp3Listener::State::synthesize() noexcept
{
    static const Cosines<kBands> cosines;
    const auto turned = F32x4::set(1, -1, 1, -1); // every second band runs backwards
    for (int t = 0; t < kFrameTimes; t += 4)
    {
        F32x4 x[kBands];
        for (int b = 0; b < kBands; b += 2)
        {
            x[b] = F32x4::load(bands[static_cast<std::size_t>(b)].data() + t);
            x[b + 1] = F32x4::load(bands[static_cast<std::size_t>(b + 1)].data() + t) * turned;
        }
        cosines(x);
        for (int b = 0; b < kBands; ++b)
            x[b].store(waves[static_cast<std::size_t>(b)].data() + kPast + t);
    }
    // Which of the 16 cosine values a sample's even and odd taps take, and with which sign: the others are their mirror.
    struct Tap
    {
        int wave;
        float sign;
    };
    const auto tapOf = [](int m, bool odd) -> Tap {
        if (odd)
            return {m <= 8 ? 8 - m : m - 8, -1.0f};
        return m <= 8 ? Tap {(8 + m) % kBands, m == 8 ? 0.0f : 1.0f} : Tap {24 - m, -1.0f};
    };
    constexpr float kScale = 1.0f / 32768.0f;
    for (int m = 0; m < kBands; m += 4)
    {
        std::array<std::array<F32x4, 4>, kTaps> weights;
        std::array<std::array<const float*, 4>, 2> from;
        for (int k = 0; k < 4; ++k)
        {
            for (int odd = 0; odd < 2; ++odd)
                from[static_cast<std::size_t>(odd)][static_cast<std::size_t>(k)] =
                    waves[static_cast<std::size_t>(tapOf(m + k, odd != 0).wave)].data() + kPast;
            for (int i = 0; i < kTaps; ++i)
                weights[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] =
                    F32x4::splat(kWindow[static_cast<std::size_t>(i)][static_cast<std::size_t>(m + k)] *
                                 tapOf(m + k, i % 2 != 0).sign * kScale);
        }
        for (int t = 0; t < kFrameTimes; t += 4)
        {
            F32x4 y[4];
            for (int k = 0; k < 4; ++k)
            {
                const auto* even = from[0][static_cast<std::size_t>(k)] + t - kFirstTap;
                const auto* odd = from[1][static_cast<std::size_t>(k)] + t - kFirstTap - 1;
                auto sum = F32x4::load(even) * weights[0][static_cast<std::size_t>(k)] +
                           F32x4::load(odd) * weights[1][static_cast<std::size_t>(k)];
                for (int i = 2; i < kTaps; i += 2)
                    sum = sum + F32x4::load(even - i) * weights[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] +
                          F32x4::load(odd - i) * weights[static_cast<std::size_t>(i + 1)][static_cast<std::size_t>(k)];
                y[k] = sum;
            }
            base::simd::transpose4(y[0], y[1], y[2], y[3]);
            for (int k = 0; k < 4; ++k)
                y[k].store(out.data() + (t + k) * kBands + m);
        }
    }
    for (auto& wave : waves)
        std::memmove(wave.data(), wave.data() + kFrameTimes, sizeof(float) * kPast);
    // A damaged frame can hold numbers without end, and what looks back would never be rid of them (a sum has them all,
    // and no order with anything): it is silent, and the next one starts afresh.
    auto power = F32x4::zero();
    for (int i = 0; i < kOut; i += 4)
        power = power + F32x4::load(out.data() + i) * F32x4::load(out.data() + i);
    constexpr float kLoudest = 16.0f * kOut; // four times full scale all through
    if (! (horizontalSum(power) < kLoudest))
    {
        out.fill(0.0f);
        for (auto& overlap : overlaps)
            overlap.fill(0.0f);
        for (auto& wave : waves)
            wave.fill(0.0f);
    }
}

bool Mp3Listener::State::nextFrame() noexcept
{
    if (! std::exchange(waiting, false))
    {
        cursor.remaining = StreamCursor::kMp3Block;
        drmp3dec_frame_info info {};
        // Without a place for the sound the decoder only takes the frame apart.
        if (drmp3_decode_next_frame_ex(&stream, nullptr, &info, nullptr) == 0)
            return false;
    }
    if (cursor.broken || stream.mp3FrameChannels != stream.channels || stream.mp3FrameSampleRate != stream.sampleRate)
    {
        cursor.broken = true;
        return false;
    }
    const auto* header = stream.decoder.header;
    auto& s = stream.decoder.scratch;
    if (DRMP3_HDR_GET_LAYER(header) != 1 || ! DRMP3_HDR_TEST_MPEG1(header))
        std::memset(bands.data(), 0, sizeof bands); // another kind of stream in between: silence
    else
    {
        const int channels = DRMP3_HDR_IS_MONO(header) ? 1 : 2;
        s.bs.pos = 0;
        std::memset(s.ist_pos, 0, sizeof s.ist_pos);
        for (int g = 0; g < kGranules; ++g)
            granule(s.gr_info + g * channels, channels, bands[0].data() + g * kTimes);
    }
    synthesize();
    at = 0;
    return true;
}

Mp3Listener::Mp3Listener(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Mp3Listener::~Mp3Listener() = default;
bool Mp3Listener::broken() const noexcept { return state_->cursor.broken; }

std::unique_ptr<Mp3Listener> Mp3Listener::open(lib::ByteSource& source, const lib::AudioFileInfo& info, Range range)
{
    if (info.container != lib::AudioContainer::Mp3 || info.sampleRate < 44100.0)
        return nullptr;
    auto state = std::make_unique<State>(source, info.dataOffset, range);
    if (! state->ready || state->cursor.broken || ! state->layer3() ||
        static_cast<int>(state->stream.channels) != info.channels || state->stream.sampleRate != info.sampleRate)
        return nullptr;
    return std::unique_ptr<Mp3Listener>(new Mp3Listener(std::move(state)));
}

std::int64_t Mp3Listener::read(std::int64_t n, float* mono) noexcept
{
    auto& s = *state_;
    std::int64_t done = 0;
    while (done < n)
    {
        if (s.at == State::kOut && ! s.nextFrame())
            break;
        const auto there = static_cast<std::int64_t>(State::kOut - s.at);
        if (s.skip > 0)
        {
            const auto over = std::min(s.skip, there);
            s.skip -= over;
            s.at += static_cast<int>(over);
            continue;
        }
        const auto part = std::min(there, n - done);
        std::memcpy(mono + done, s.out.data() + s.at, static_cast<std::size_t>(part) * sizeof(float));
        s.at += static_cast<int>(part);
        done += part;
    }
    return done;
}
} // namespace services::decks
