// One song file for a DECK track, read a piece at a time: PCM and compressed audio as 16-bit stereo at the file's own
// rate (mono on both sides, more channels mixed down as convertPcm does). A worker reads the headers and builds seek
// tables for MP3 and raw AAC where needed. Decoded audio stays bounded to the current blocks.
// DeckStreamer reads ahead of the playhead. One thread at a time uses the reader.
#pragma once

#include "base/Result.h"
#include "services/library/AudioFile.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace services::library
{
class CompressedAudio;
}

namespace services::decks
{
class SongCodec;
class Mp3Index;

class SongReader
{
public:
    static constexpr double kMaxRate = 192000.0;

    static base::Result<std::unique_ptr<SongReader>> open(const std::filesystem::path& file);
    static base::Result<std::unique_ptr<SongReader>> open(std::unique_ptr<library::ByteSource> source);
    // Another reader of a song that was opened before (`info`: that reader's), to read it once from its start to its end
    // (SongListener): nothing is counted and no seek table is built, so this is quick, and a seek in an MP3 is not.
    static base::Result<std::unique_ptr<SongReader>> openAgain(std::unique_ptr<library::ByteSource> source,
                                                               const library::AudioFileInfo& info);
    // A separate cursor on the same random-access source, driven serially with this one.
    // Cue preparation must never probe or re-index an entire file on the shared refill thread.
    std::unique_ptr<SongReader> cueReader() const;
    // Worker only. Restore only after the caller has verified the song identity.
    std::shared_ptr<const Mp3Index> mp3Index() const;
    bool restoreMp3Index(const Mp3Index& index);
    ~SongReader();
    SongReader(const SongReader&) = delete;
    SongReader& operator= (const SongReader&) = delete;

    std::int64_t frames() const noexcept { return info_.frames; }
    double sampleRate() const noexcept { return info_.sampleRate; }
    const library::AudioFileInfo& info() const noexcept { return info_; }
    // The next read starts at `frame` (0 … frames()). False: the file cannot be read there.
    bool seek(std::int64_t frame) noexcept;
    // Up to n interleaved stereo frames. Fewer than n: the end of the song, or the file cannot be read on (atEnd()
    // tells which).
    std::int64_t read(std::int64_t n, std::int16_t* stereo) noexcept;
    std::int64_t position() const noexcept { return at_; }
    bool atEnd() const noexcept { return at_ >= info_.frames; }
    // The file gave less than it holds: a pulled stick. (One that ends or is damaged before its song does is not.)
    bool broken() const noexcept;

private:
    SongReader() = default;
    static constexpr std::int64_t kPieceFrames = 1024;
    static base::Result<std::unique_ptr<SongReader>> make(std::shared_ptr<library::ByteSource> source,
                                                          const library::AudioFileInfo& info, bool seeks);

    // n is at most kPieceFrames.
    std::int64_t readFrames(std::int64_t n, void* to) noexcept; // uncompressed, as the file has them
    std::int64_t readPlain(std::int64_t n, std::int16_t* stereo) noexcept;
    std::int64_t readConverted(std::int64_t n, std::int16_t* stereo) noexcept;

    std::shared_ptr<library::ByteSource> source_;
    std::unique_ptr<SongCodec> codec_;                      // over source_: MP3 and FLAC of one or two channels …
    std::unique_ptr<library::CompressedAudio> compressed_; // … or of more
    bool plain_ = false;                                   // the file's bytes are 16-bit frames as they are
    library::AudioFileInfo info_ {};
    std::int64_t at_ = 0;
    bool short_ = false; // the last piece of uncompressed frames was
    std::vector<float> raw_; // a piece as the file has it (floats: what the decoders write, and aligned for every coding)
    std::vector<float> left_, right_;
};

// The id a song gets in a project's sample pool: "song:<hex>", a hash of the file's size and of pieces of its start,
// middle and end. It stays the same when the file moves, and an hour of WAV is not read through for it.
base::Result<std::string> songIdOf(library::ByteSource& source);
} // namespace services::decks
