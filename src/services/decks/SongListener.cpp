#include "services/decks/SongListener.h"

#include "services/decks/SongScan.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace services::decks
{
std::unique_ptr<SongListener> SongListener::open(std::unique_ptr<library::ByteSource> source,
                                                 const library::AudioFileInfo& info)
{
    std::unique_ptr<SongListener> song(new SongListener(info));
    if (SongScan::framesPerSample(info.sampleRate) == 2)
        song->mp3_ = Mp3Listener::open(*source, info);
    if (song->mp3_ != nullptr)
    {
        song->source_ = std::move(source);
        song->samples_.resize(static_cast<std::size_t>(kChunkFrames / 2));
        return song;
    }
    auto reader = SongReader::openAgain(std::move(source), info);
    if (! reader)
        return nullptr;
    song->reader_ = std::move(reader).value();
    song->frames_.resize(static_cast<std::size_t>(2 * kChunkFrames));
    return song;
}

SongListener::~SongListener() = default;

bool SongListener::next(SongScan& scan) noexcept
{
    std::int64_t n = 0;
    if (mp3_ != nullptr)
    {
        const auto want = std::min(kChunkFrames, info_.frames - at_);
        const auto samples = mp3_->read((want + 1) / 2, samples_.data());
        scan.hear(at_ / 2, samples_.data(), samples);
        n = std::min(2 * samples, want);
    }
    else
    {
        n = reader_->read(kChunkFrames, frames_.data());
        scan.take(at_, frames_.data(), n);
    }
    at_ += n;
    if (n == kChunkFrames)
        return true;
    scan.finish();
    return false;
}
} // namespace services::decks
