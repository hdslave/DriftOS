// Compressed streams over the library's existing random-access byte source.
#pragma once

#include "services/library/AudioFile.h"

namespace services::library
{
class CompressedAudio
{
public:
    virtual ~CompressedAudio() = default;

    // countFrames is needed for probing. A subsequent decode already knows the
    // count and can open a fresh reader without scanning the stream again.
    // dataOffset skips leading metadata. All seeks and decoder byte positions are relative to it.
    static base::Result<std::unique_ptr<CompressedAudio>> open(ByteSource&, AudioContainer, bool countFrames,
                                                               std::int64_t dataOffset, const AudioFileInfo* known = nullptr);

    const AudioFileInfo& info() const noexcept { return info_; }
    virtual bool broken() const noexcept = 0;
    virtual bool seek(std::int64_t frame) noexcept = 0;
    virtual std::int64_t read(std::int64_t frames, float* interleaved) noexcept = 0;

protected:
    AudioFileInfo info_ {};
};
} // namespace services::library
