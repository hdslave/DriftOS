#include "services/library/CompressedAudio.h"

#include <dr_flac.h> // lint-ok: vendored FLAC decoder
#include <dr_mp3.h> // lint-ok: vendored MP3 decoder

#include <array>
#include <limits>

namespace services::library
{
namespace
{
struct Cursor
{
    ByteSource& source;
    std::int64_t start;
    std::int64_t position = 0;

    std::int64_t size() const noexcept { return source.size() - start; }

    static std::size_t read(void* user, void* dst, std::size_t bytes) noexcept
    {
        auto& c = *static_cast<Cursor*>(user);
        const auto actual = c.source.read(c.start + c.position, dst, bytes);
        c.position += static_cast<std::int64_t>(actual);
        return actual;
    }

    static bool seek(Cursor& c, int offset, std::int64_t base) noexcept
    {
        if (static_cast<std::int64_t>(offset) < -base || static_cast<std::int64_t>(offset) > c.size() - base)
            return false;
        c.position = base + offset;
        return true;
    }

    static drflac_bool32 seekFlac(void* user, int offset, drflac_seek_origin origin) noexcept
    {
        auto& c = *static_cast<Cursor*>(user);
        return seek(c, offset, origin == DRFLAC_SEEK_CUR ? c.position : (origin == DRFLAC_SEEK_END ? c.size() : 0));
    }

    static drmp3_bool32 seekMp3(void* user, int offset, drmp3_seek_origin origin) noexcept
    {
        auto& c = *static_cast<Cursor*>(user);
        return seek(c, offset, origin == DRMP3_SEEK_CUR ? c.position : (origin == DRMP3_SEEK_END ? c.size() : 0));
    }

    template <typename Int>
    static unsigned tell(void* user, Int* out) noexcept
    {
        *out = static_cast<Int>(static_cast<Cursor*>(user)->position);
        return 1;
    }
};

constexpr int kCountBlockFrames = 4096;

class Flac final : public CompressedAudio
{
public:
    Flac(ByteSource& source, std::int64_t start) : cursor_{source, start}
    {
        stream_ = drflac_open(Cursor::read, Cursor::seekFlac, Cursor::tell<drflac_int64>, &cursor_, nullptr);
    }
    bool seek(std::int64_t frame) noexcept override
    {
        return frame >= 0 && drflac_seek_to_pcm_frame(stream_, static_cast<drflac_uint64>(frame));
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
        info_.frames = static_cast<std::int64_t>(stream_->totalPCMFrameCount);
        if (countFrames && info_.frames == 0)
        {
            while (const auto got = read(kCountBlockFrames, nullptr))
                info_.frames += got;
        }
        return ! countFrames || info_.frames > 0;
    }
    std::int64_t read(std::int64_t frames, float* interleaved) noexcept override
    {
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
        ready_ = drmp3_init(&stream_, Cursor::read, Cursor::seekMp3, Cursor::tell<drmp3_int64>, nullptr, &cursor_, nullptr) != 0;
    }
    bool seek(std::int64_t frame) noexcept override
    {
        if (frame < 0)
            return false;
        if (! indexed_)
        {
            // Reverse walks backwards in blocks. Avoid decoding from the start for each block.
            auto count = static_cast<drmp3_uint32>(points_.size());
            if (! drmp3_calculate_seek_points(&stream_, &count, points_.data()) ||
                ! drmp3_bind_seek_table(&stream_, count, points_.data()))
                return false;
            indexed_ = true;
        }
        return drmp3_seek_to_pcm_frame(&stream_, static_cast<drmp3_uint64>(frame));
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
        const auto frames = countFrames ? drmp3_get_pcm_frame_count(&stream_) : 0;
        if (frames > static_cast<drmp3_uint64>(std::numeric_limits<std::int64_t>::max()))
            return false;
        info_.frames = static_cast<std::int64_t>(frames);
        return ! countFrames || info_.frames > 0;
    }
    std::int64_t read(std::int64_t frames, float* interleaved) noexcept override
    {
        return static_cast<std::int64_t>(drmp3_read_pcm_frames_f32(&stream_, static_cast<drmp3_uint64>(frames), interleaved));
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
                                                                    bool countFrames, std::int64_t dataOffset)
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
