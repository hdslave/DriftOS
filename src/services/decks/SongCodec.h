// The decoders of a DECK track's MP3 and FLAC songs. They are the sample library's (third_party/dr_libs), built once more
// with their vector code and read straight into 16-bit stereo: a song is decoded all the time it plays, a sample once.
//
// Mp3Listener is for the pass that only listens to a whole song (SongListener): both channels as one, at half the
// rate. It leaves out what that does not need: the difference of the channels where a song is stored as their middle
// and their difference, the upper half of the spectrum, and with those three quarters of the filter bank. A song takes
// it about a seventh of the work.
#pragma once

#include "services/library/AudioFile.h"

#include <cstdint>
#include <memory>

namespace services::decks
{
class Mp3Index;
class SongCodec
{
public:
    // Null: neither of the two, more than two channels, or it cannot be read.
    static std::unique_ptr<SongCodec> open(library::ByteSource& source, const library::AudioFileInfo& info);

    virtual ~SongCodec() = default;
    SongCodec(const SongCodec&) = delete;
    SongCodec& operator= (const SongCodec&) = delete;
    // The first time an MP3 is gone through for the places to start from, about one a second (open's thread: seek(0)).
    virtual bool seek(std::int64_t frame) noexcept = 0;
    // A second decoder on the very same source. Never build a new index on the streaming thread.
    virtual bool copyMp3Index(const SongCodec&) { return false; }
    virtual std::shared_ptr<const Mp3Index> mp3Index() const { return {}; }
    virtual bool restoreMp3Index(const Mp3Index&) { return false; }
    // Up to n frames; fewer: the end, or it cannot be read on.
    virtual std::int64_t read(std::int64_t n, std::int16_t* stereo) noexcept = 0;
    virtual bool broken() const noexcept = 0; // the file gave less than it holds: a pulled stick

protected:
    SongCodec() = default;
};

class Mp3Listener
{
public:
    // A bounded browser excerpt ends before the trailer. Avoid probing the end of the file again.
    enum class Range { Song, Excerpt };

    // Null: not an MP3 at 44.1 or 48 kHz, or it cannot be read.
    static std::unique_ptr<Mp3Listener> open(library::ByteSource& source, const library::AudioFileInfo& info,
                                             Range range = Range::Song);
    ~Mp3Listener();
    Mp3Listener(const Mp3Listener&) = delete;
    Mp3Listener& operator= (const Mp3Listener&) = delete;

    // The next n samples from the song's start on, full scale = 1: each stands for two frames, the mean of their four
    // values but for what is above a quarter of the rate. Fewer than n: the end, or it cannot be read on.
    std::int64_t read(std::int64_t n, float* mono) noexcept;
    bool broken() const noexcept; // as SongCodec's

private:
    struct State;
    explicit Mp3Listener(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};
} // namespace services::decks
