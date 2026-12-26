#include "services/library/PcmReader.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace services::library
{
namespace
{
constexpr std::int64_t kChunkBytes = 256 * 1024;

struct HashSeed // the format the PCM bytes are read with, and the rate the buffer is made for
{
    std::uint32_t encoding, bigEndian, channels, pad;
    std::uint64_t sourceRateMilliHz, engineRateMilliHz, frames;
};
} // namespace

base::Result<PcmReader> PcmReader::open(ByteSource& source, const AudioFileInfo& info, double engineRate,
                                        std::int64_t frames)
{
    PcmReader r;
    r.source_ = &source;
    r.frames_ = frames;
    r.at_ = info.dataOffset;
    r.frameBytes_ = info.bytesPerFrame;
    r.chunkFrames_ = std::max<std::int64_t>(1, kChunkBytes / info.bytesPerFrame);
    if (info.container == AudioContainer::Flac || info.container == AudioContainer::Mp3)
    {
        auto reader = CompressedAudio::open(source, info.container, false, info.dataOffset);
        if (! reader)
            return reader.error();
        r.compressed_ = std::move(reader.value());
    }
    try
    {
        if (r.compressed_)
            r.floats_.resize(static_cast<std::size_t>(r.chunkFrames_ * info.channels));
        else
            r.bytes_.resize(static_cast<std::size_t>(r.chunkFrames_ * r.frameBytes_));
    }
    catch (const std::bad_alloc&)
    {
        return base::Error {"Not enough memory for this sample", "scratch allocation failed"};
    }
    const HashSeed seed {static_cast<std::uint32_t>(info.encoding),
                         info.bigEndian ? 1u : 0u,
                         static_cast<std::uint32_t>(info.channels),
                         r.compressed_ ? static_cast<std::uint32_t>(info.container) : 0u,
                         static_cast<std::uint64_t>(std::llround(info.sampleRate * 1000)),
                         static_cast<std::uint64_t>(std::llround(engineRate * 1000)),
                         static_cast<std::uint64_t>(frames)};
    r.hash_ = Xxh64(Xxh64::of(&seed, sizeof seed));
    return r;
}

const unsigned char* PcmReader::data() const noexcept
{
    return compressed_ ? reinterpret_cast<const unsigned char*>(floats_.data()) : bytes_.data();
}

std::int64_t PcmReader::next()
{
    const auto want = std::min(chunkFrames_, frames_ - done_);
    if (want <= 0)
        return 0;
    const auto got = compressed_ ? compressed_->read(want, floats_.data())
                                 : static_cast<std::int64_t>(source_->read(
                                       at_, bytes_.data(), static_cast<std::size_t>(want * frameBytes_))) /
                                       frameBytes_;
    if (got <= 0)
        return 0;
    at_ += got * frameBytes_;
    done_ += got;
    hash_.update(data(), static_cast<std::size_t>(got * frameBytes_));
    return got;
}
} // namespace services::library
