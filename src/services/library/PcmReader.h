// A probed audio file's frames in the file's order, a piece at a time, and the content id they add up to: what the decoder
// (Decoder.h) and the samples that play from their files (LongSamples.h) read a file with. The same audio read for the same
// engine rate has the same id either way, so the pool sees one sample.
#pragma once

#include "base/Result.h"
#include "services/library/AudioFile.h"
#include "services/library/CompressedAudio.h"
#include "services/library/Hash.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace services::library
{
class PcmReader
{
public:
    // The first `frames` frames of the file `info` was probed from. The source must outlive the reader.
    static base::Result<PcmReader> open(ByteSource& source, const AudioFileInfo& info, double engineRate,
                                        std::int64_t frames);

    std::int64_t chunkFrames() const noexcept { return chunkFrames_; } // the most one next() gives
    std::int64_t done() const noexcept { return done_; }
    // The next piece: its frames (0 at the end, or where the file gives no more), as convertPcm reads them from data().
    std::int64_t next();
    const unsigned char* data() const noexcept;
    std::uint64_t contentId() const noexcept { return hash_.digest(); } // of what was read so far

private:
    PcmReader() = default;
    ByteSource* source_ = nullptr;
    std::unique_ptr<CompressedAudio> compressed_;
    std::vector<unsigned char> bytes_;
    std::vector<float> floats_;
    std::int64_t frames_ = 0, done_ = 0, at_ = 0, chunkFrames_ = 0;
    int frameBytes_ = 0;
    Xxh64 hash_;
};
} // namespace services::library
