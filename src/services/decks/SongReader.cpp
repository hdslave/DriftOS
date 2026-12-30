#include "services/decks/SongReader.h"

#include "base/Sha256.h"
#include "services/decks/SongCodec.h"
#include "services/library/CompressedAudio.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>

namespace services::decks
{
using base::Result;
namespace lib = services::library;

namespace
{
bool isCompressed(lib::AudioContainer c) noexcept
{
    return c == lib::AudioContainer::Flac || c == lib::AudioContainer::Mp3;
}

std::int16_t toInt16(float v) noexcept // (added first, the half is there for all: a conversion cuts towards zero)
{
    return static_cast<std::int16_t>(static_cast<int>(std::clamp(v * 32768.0f, -32768.0f, 32767.0f) + 32768.5f) - 32768);
}
} // namespace

SongReader::~SongReader() = default;

Result<std::unique_ptr<SongReader>> SongReader::open(const std::filesystem::path& file)
{
    auto source = lib::FileSource::open(file);
    if (! source)
        return source.error();
    return open(std::unique_ptr<lib::ByteSource>(std::move(source.value())));
}

Result<std::unique_ptr<SongReader>> SongReader::open(std::unique_ptr<lib::ByteSource> source)
{
    using R = Result<std::unique_ptr<SongReader>>;
    auto probed = lib::probeAudio(*source);
    if (! probed)
        return probed.error();
    const auto& info = probed.value();
    if (info.frames <= 0 || info.channels < 1)
        return R::failure("The file has no audio");
    if (! (info.sampleRate >= 1000.0 && info.sampleRate <= kMaxRate))
        return R::failure("Its sample rate is not supported", "a deck plays files up to 192 kHz");
    return make(std::move(source), info, true);
}

Result<std::unique_ptr<SongReader>> SongReader::openAgain(std::unique_ptr<lib::ByteSource> source,
                                                          const lib::AudioFileInfo& info)
{
    return make(std::move(source), info, false);
}

std::unique_ptr<SongReader> SongReader::cueReader() const
{
    auto opened = make(source_, info_, false);
    if (! opened)
        return {};
    auto cursor = std::move(opened).value();
    if (info_.container == lib::AudioContainer::Mp3 &&
        (! codec_ || ! cursor->codec_ || ! cursor->codec_->copyMp3Index(*codec_)))
        return {}; // optional optimisation: leave the playback reader alone
    return cursor;
}

Result<std::unique_ptr<SongReader>> SongReader::make(std::shared_ptr<lib::ByteSource> source,
                                                     const lib::AudioFileInfo& info, bool seeks)
{
    using R = Result<std::unique_ptr<SongReader>>;
    std::unique_ptr<SongReader> song(new SongReader);
    song->info_ = info;
    song->source_ = std::move(source);
    if (isCompressed(info.container) && (song->codec_ = SongCodec::open(*song->source_, info)) != nullptr)
    {
        if (seeks && ! song->codec_->seek(0)) // an MP3's seek table is built here
            return R::failure("Cannot read compressed audio");
        return song;
    }
    song->plain_ = ! isCompressed(info.container) && info.encoding == lib::PcmEncoding::S16 && ! info.bigEndian &&
                   info.channels <= 2;
    if (song->plain_)
        return song;
    if (isCompressed(info.container))
    {
        auto reader = lib::CompressedAudio::open(*song->source_, info.container, false, info.dataOffset);
        if (! reader)
            return reader.error();
        song->compressed_ = std::move(reader.value());
        if (seeks && ! song->compressed_->seek(0))
            return R::failure("Cannot read compressed audio");
    }
    song->raw_.resize(static_cast<std::size_t>(kPieceFrames * info.bytesPerFrame) / sizeof(float) + 1);
    song->left_.resize(static_cast<std::size_t>(kPieceFrames));
    song->right_.resize(static_cast<std::size_t>(kPieceFrames));
    return song;
}

bool SongReader::seek(std::int64_t frame) noexcept
{
    frame = std::clamp<std::int64_t>(frame, 0, info_.frames);
    // At the very end there is nothing to read: the decoder may stay where it is.
    if (frame < info_.frames && ((codec_ != nullptr && ! codec_->seek(frame)) ||
                                 (compressed_ != nullptr && ! compressed_->seek(frame))))
        return false;
    at_ = frame;
    return true;
}

std::int64_t SongReader::read(std::int64_t n, std::int16_t* stereo) noexcept
{
    std::int64_t done = 0;
    n = std::min(n, info_.frames - at_);
    while (done < n)
    {
        const auto want = std::min(kPieceFrames, n - done);
        const auto got = codec_ != nullptr ? codec_->read(want, stereo + 2 * done)
                         : plain_          ? readPlain(want, stereo + 2 * done)
                                           : readConverted(want, stereo + 2 * done);
        if (got <= 0)
            break;
        done += got;
        at_ += got;
        store::Pace::point(static_cast<std::size_t>(got) * 2 * sizeof(std::int16_t));
    }
    return done;
}

bool SongReader::broken() const noexcept
{
    if (codec_ != nullptr)
        return codec_->broken();
    // (of more than two channels: it may as well be damaged)
    return compressed_ != nullptr ? static_cast<double>(info_.frames - at_) > info_.sampleRate : short_;
}

std::int64_t SongReader::readFrames(std::int64_t n, void* to) noexcept
{
    const auto from = info_.dataOffset + at_ * info_.bytesPerFrame, bytes = n * info_.bytesPerFrame;
    const auto got = static_cast<std::int64_t>(source_->read(from, to, static_cast<std::size_t>(bytes)));
    short_ = got < std::min(bytes, source_->size() - from);
    return got / info_.bytesPerFrame;
}

std::int64_t SongReader::readPlain(std::int64_t n, std::int16_t* stereo) noexcept
{
    const bool mono = info_.channels == 1;
    auto* const to = mono ? stereo + n : stereo;
    const auto got = readFrames(n, to);
    for (std::int64_t i = 0; mono && i < got; ++i)
        stereo[2 * i] = stereo[2 * i + 1] = to[i];
    return got;
}

std::int64_t SongReader::readConverted(std::int64_t n, std::int16_t* stereo) noexcept
{
    const int channels = std::min(info_.channels, 2);
    auto* const bytes = reinterpret_cast<unsigned char*>(raw_.data());
    const auto got = compressed_ != nullptr ? compressed_->read(n, raw_.data()) : readFrames(n, bytes);
    if (got <= 0)
        return got;
    float* const out[2] = {left_.data(), right_.data()};
    lib::convertPcm(bytes, info_.encoding, info_.bigEndian, info_.channels, got, out, channels);
    const float* r = channels > 1 ? right_.data() : left_.data();
    for (std::int64_t i = 0; i < got; ++i)
    {
        stereo[2 * i] = toInt16(left_[static_cast<std::size_t>(i)]);
        stereo[2 * i + 1] = toInt16(r[i]);
    }
    return got;
}

Result<std::string> songIdOf(lib::ByteSource& source)
{
    constexpr std::int64_t kPiece = 64 * 1024;
    const auto size = source.size();
    if (size <= 0)
        return Result<std::string>::failure("The file is empty");
    std::vector<std::byte> bytes;
    for (int k = 0; k < 8; ++k)
        bytes.push_back(static_cast<std::byte>(size >> (8 * k)));
    const std::array<std::int64_t, 3> starts {0, std::max<std::int64_t>(0, size / 2 - kPiece / 2),
                                              std::max<std::int64_t>(0, size - kPiece)};
    for (const auto at : starts)
    {
        const auto n = static_cast<std::size_t>(std::min(kPiece, size - at));
        const auto old = bytes.size();
        bytes.resize(old + n);
        if (source.read(at, bytes.data() + old, n) != n)
            return Result<std::string>::failure("The file cannot be read");
    }
    const auto id = base::Sha256::contentId(bytes); // "sha256:<hex>"
    return "song:" + id.substr(id.find(':') + 1);
}
} // namespace services::decks
