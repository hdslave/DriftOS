#include "services/library/CompressedAudio.h"

#include "services/library/StreamCursor.h"

#include <dr_flac.h> // lint-ok: vendored FLAC decoder
#include <dr_mp3.h> // lint-ok: vendored MP3 decoder

#include <array>
#include <limits>

namespace services::library
{
namespace
{
using Cursor = StreamCursor;
constexpr auto seekFlac = Cursor::seek<drflac_seek_origin, DRFLAC_SEEK_CUR, DRFLAC_SEEK_END>;
constexpr auto seekMp3 = Cursor::seek<drmp3_seek_origin, DRMP3_SEEK_CUR, DRMP3_SEEK_END>;

constexpr int kCountBlockFrames = 4096;

class Flac final : public CompressedAudio
{
public:
    Flac(ByteSource& source, std::int64_t start) : cursor_{source, start}
    {
        cursor_.remaining = Cursor::kFlacBlock;
        stream_ = drflac_open(Cursor::read, seekFlac, Cursor::tell<drflac_int64>, &cursor_,
                              Cursor::allocations<drflac_allocation_callbacks, Cursor::kFlacBlock>());
    }
    bool broken() const noexcept override { return cursor_.broken; }
    bool seek(std::int64_t frame) noexcept override
    {
        cursor_.remaining = Cursor::kSeek;
        return frame >= 0 && drflac_seek_to_pcm_frame(stream_, static_cast<drflac_uint64>(frame)) && ! cursor_.broken;
    }
    ~Flac() override
    {
        if (stream_ != nullptr)
            drflac_close(stream_);
    }
    bool inspect(bool countFrames)
    {
        if (stream_ == nullptr || stream_->channels == 0 || stream_->channels > kMaxFileChannels ||
            stream_->sampleRate < 1000 || stream_->sampleRate > 768000)
            return false;
        info_.container = AudioContainer::Flac;
        info_.encoding = PcmEncoding::F32;
        info_.sampleRate = stream_->sampleRate;
        info_.channels = stream_->channels;
        info_.bitsPerSample = stream_->bitsPerSample;
        info_.bytesPerFrame = static_cast<int>(sizeof(float)) * info_.channels;
        // A damaged header may promise more than a file of this size could hold as silence. Then the frames are counted.
        constexpr drflac_uint64 kMostPerByte = 8192; // 65535 of them in 14 bytes
        if (stream_->totalPCMFrameCount / kMostPerByte > static_cast<drflac_uint64>(cursor_.source.size()))
            stream_->totalPCMFrameCount = 0;
        info_.frames = static_cast<std::int64_t>(stream_->totalPCMFrameCount);
        if (countFrames && info_.frames == 0)
        {
            while (const auto got = read(kCountBlockFrames, nullptr))
                info_.frames += got;
        }
        return ! cursor_.broken && (! countFrames || info_.frames > 0);
    }
    std::int64_t read(std::int64_t frames, float* interleaved) noexcept override
    {
        if (frames <= 0 || cursor_.broken)
            return 0;
        cursor_.remaining = Cursor::kFlacBlock;
        return static_cast<std::int64_t>(drflac_read_pcm_frames_f32(stream_, static_cast<drflac_uint64>(frames), interleaved));
    }

private:
    Cursor cursor_;
    drflac* stream_ = nullptr;
};

class Mp3 final : public CompressedAudio
{
public:
    Mp3(ByteSource& source, std::int64_t start) : cursor_{source, start}
    {
        ready_ = drmp3_init(&stream_, Cursor::read, seekMp3, Cursor::tell<drmp3_int64>, nullptr, &cursor_,
                            Cursor::allocations<drmp3_allocation_callbacks, Cursor::kMp3Block>()) != 0;
    }
    bool broken() const noexcept override { return cursor_.broken; }
    bool seek(std::int64_t frame) noexcept override
    {
        if (frame < 0 || cursor_.broken)
            return false;
        if (! indexed_)
        {
            cursor_.remaining = 2 * static_cast<std::uint64_t>(cursor_.size()) + Cursor::kMp3Block;
            // Reverse walks backwards in blocks. Avoid decoding from the start for each block.
            auto count = static_cast<drmp3_uint32>(points_.size());
            if (! drmp3_calculate_seek_points(&stream_, &count, points_.data()) ||
                ! drmp3_bind_seek_table(&stream_, count, points_.data()))
                return false;
            indexed_ = true;
        }
        cursor_.remaining = Cursor::kSeek;
        return drmp3_seek_to_pcm_frame(&stream_, static_cast<drmp3_uint64>(frame)) && ! cursor_.broken;
    }
    ~Mp3() override
    {
        if (ready_)
            drmp3_uninit(&stream_);
    }
    bool inspect(bool countFrames)
    {
        if (! ready_ || stream_.channels == 0 || stream_.channels > 2 || stream_.sampleRate < 1000)
            return false;
        info_.container = AudioContainer::Mp3;
        info_.encoding = PcmEncoding::F32;
        info_.sampleRate = stream_.sampleRate;
        info_.channels = static_cast<int>(stream_.channels);
        info_.bitsPerSample = 32;
        info_.bytesPerFrame = static_cast<int>(sizeof(float)) * info_.channels;
        // A damaged header may promise more than the smallest frames there are could hold in the file. Then they are counted.
        constexpr drmp3_uint64 kMostPerByte = 24; // 576 of them in 24 bytes
        if (stream_.totalPCMFrameCount != DRMP3_UINT64_MAX &&
            stream_.totalPCMFrameCount / kMostPerByte > static_cast<drmp3_uint64>(cursor_.source.size()))
            stream_.totalPCMFrameCount = DRMP3_UINT64_MAX;
        // A song without a duration tag needs one linear pass.
        cursor_.remaining = static_cast<std::uint64_t>(cursor_.size()) + Cursor::kMp3Block;
        // A tagged length is already in memory. Preview can check for an early
        // end without the full scan that an untagged song would need.
        const auto frames = countFrames || stream_.totalPCMFrameCount != DRMP3_UINT64_MAX
                                ? drmp3_get_pcm_frame_count(&stream_) : 0;
        if (frames > static_cast<drmp3_uint64>(std::numeric_limits<std::int64_t>::max()))
            return false;
        info_.frames = static_cast<std::int64_t>(frames);
        return ! cursor_.broken && (! countFrames || info_.frames > 0);
    }
    std::int64_t read(std::int64_t frames, float* interleaved) noexcept override
    {
        if (frames <= 0 || cursor_.broken)
            return 0;
        cursor_.remaining = Cursor::kMp3Block;
        const auto got = drmp3_read_pcm_frames_f32(&stream_, static_cast<drmp3_uint64>(frames), interleaved);
        if (got && (stream_.mp3FrameChannels != stream_.channels || stream_.mp3FrameSampleRate != stream_.sampleRate))
        {
            cursor_.broken = true;
            return 0;
        }
        return static_cast<std::int64_t>(got);
    }

private:
    Cursor cursor_;
    drmp3 stream_ {};
    std::array<drmp3_seek_point, 256> points_ {};
    bool indexed_ = false;
    bool ready_ = false;
};
} // namespace

base::Result<std::unique_ptr<CompressedAudio>> CompressedAudio::open(ByteSource& source, AudioContainer type,
                                                                    bool countFrames, std::int64_t dataOffset,
                                                                    const AudioFileInfo* /*known*/)
{
    if (dataOffset < 0 || dataOffset >= source.size())
        return base::Result<std::unique_ptr<CompressedAudio>>::failure("Invalid audio offset");
    if (type == AudioContainer::Flac)
    {
        auto reader = std::make_unique<Flac>(source, dataOffset);
        if (reader->inspect(countFrames))
            return std::unique_ptr<CompressedAudio>(std::move(reader));
    }
    if (type == AudioContainer::Mp3)
    {
        auto reader = std::make_unique<Mp3>(source, dataOffset);
        if (reader->inspect(countFrames))
            return std::unique_ptr<CompressedAudio>(std::move(reader));
    }
    return base::Result<std::unique_ptr<CompressedAudio>>::failure("Cannot read compressed audio",
                                                                   type == AudioContainer::Flac ? "FLAC" : "MP3");
}
} // namespace services::library
