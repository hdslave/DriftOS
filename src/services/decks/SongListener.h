// Reads a DECK track's song once from its start to its end for its picture and its beats (SongScan). It decodes no more
// than those need: an MP3 as one channel at half the rate (Mp3Listener), other files as they are played.
//
// One thread at a time; no allocation after open().
#pragma once

#include "services/decks/SongCodec.h"
#include "services/decks/SongReader.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace services::decks
{
class SongScan;

class SongListener
{
public:
    static constexpr std::int64_t kChunkFrames = 2048;

    // Null: the file cannot be read. `info`: what the song's reader found out about it.
    static std::unique_ptr<SongListener> open(std::unique_ptr<library::ByteSource> source, const library::AudioFileInfo& info);
    ~SongListener();
    SongListener(const SongListener&) = delete;
    SongListener& operator= (const SongListener&) = delete;

    // The next chunk, into `scan`. False: that was the last one.
    bool next(SongScan& scan) noexcept;
    // It could not hear all there is: a pulled stick. A song may end before its header says so, or where its file is
    // damaged; to listen to that again would tell no more.
    bool broken() const noexcept { return mp3_ != nullptr ? mp3_->broken() : reader_->broken(); }

private:
    explicit SongListener(const library::AudioFileInfo& info) : info_(info) {}

    library::AudioFileInfo info_;
    std::int64_t at_ = 0;                          // frames
    std::unique_ptr<library::ByteSource> source_;  // mp3_'s
    std::unique_ptr<Mp3Listener> mp3_;             // either this …
    std::unique_ptr<SongReader> reader_;           // … or this
    std::vector<float> samples_;
    std::vector<std::int16_t> frames_;
};
} // namespace services::decks
