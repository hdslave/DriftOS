#include "services/library/LongSamples.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "services/library/PcmReader.h"
#include "services/library/Resampler.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <utility>

namespace services::library
{
namespace fs = std::filesystem;
namespace
{
using base::Result;
constexpr const char* kExtension = ".wav";
constexpr std::uint32_t kVersion = 1;             // of what a copy holds: a change makes new ones
constexpr std::int64_t kSyncBytes = 4 << 20;      // written out this often: a backlog would hold up what is playing
constexpr std::size_t kHeaderBytes = 44;          // RIFF, fmt and data headers
constexpr std::int64_t kOutputFrames = 16384;     // resampled at a time

bool cancelled(const DecodeOptions& o) noexcept { return o.cancel != nullptr && o.cancel->load(std::memory_order_relaxed); }
void progress(const DecodeOptions& o, double part) noexcept
{
    if (o.progress != nullptr)
        o.progress->store(static_cast<float>(part), std::memory_order_relaxed);
}
base::Error cancelledError() { return {Decoder::kCancelled}; }

std::string hex(std::uint64_t v)
{
    std::array<char, 17> text {};
    std::snprintf(text.data(), text.size(), "%016llx", static_cast<unsigned long long>(v));
    return text.data();
}

dsp::SampleFormat fileFormat(dsp::SampleFormat loaded) noexcept
{
    switch (loaded)
    {
        case dsp::SampleFormat::Int16:
        case dsp::SampleFormat::FileInt16: return dsp::SampleFormat::FileInt16;
        case dsp::SampleFormat::Int24:
        case dsp::SampleFormat::FileInt24: return dsp::SampleFormat::FileInt24;
        case dsp::SampleFormat::Float32:
        case dsp::SampleFormat::FileFloat32: break;
    }
    return dsp::SampleFormat::FileFloat32;
}

std::array<unsigned char, kHeaderBytes> wavHeader(dsp::SampleFormat format, int channels, double rate, std::uint32_t bytes)
{
    std::array<unsigned char, kHeaderBytes> h {};
    std::size_t at = 0;
    const auto text = [&](const char* s) {
        std::memcpy(h.data() + at, s, 4);
        at += 4;
    };
    const auto number = [&](std::uint32_t v, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i)
            h[at++] = static_cast<unsigned char>(v >> (8 * i));
    };
    const auto value = static_cast<std::uint32_t>(dsp::bytesPerSample(format));
    const auto frame = value * static_cast<std::uint32_t>(channels);
    const auto hz = static_cast<std::uint32_t>(std::llround(rate));
    text("RIFF");
    number(static_cast<std::uint32_t>(kHeaderBytes) - 8 + bytes + bytes % 2, 4);
    text("WAVE");
    text("fmt ");
    number(16, 4); // lint-ok: the size of a PCM format chunk
    number(format == dsp::SampleFormat::FileFloat32 ? 3 : 1, 2);
    number(static_cast<std::uint32_t>(channels), 2);
    number(hz, 4);
    number(hz * frame, 4);
    number(frame, 2);
    number(value * 8, 2);
    text("data");
    number(bytes, 4);
    return h;
}

// Writes planar floats as the interleaved values of a WAV, through one buffer. A value that a 16- or 24-bit format does not
// hold bit for bit is refused.
class WavWriter
{
public:
    WavWriter(base::os::OutputFile& file, dsp::SampleFormat format, int channels)
        : file_(file), format_(format), channels_(channels), value_(dsp::bytesPerSample(format))
    {
    }

    std::int64_t bytes() const noexcept { return at_ - static_cast<std::int64_t>(kHeaderBytes); }
    bool exact() const noexcept { return exact_; }

    Result<void> write(const float* const* in, std::int64_t frames)
    {
        const auto count = static_cast<std::size_t>(frames);
        const auto channels = static_cast<std::size_t>(channels_);
        out_.resize(count * channels * value_);
        one_.resize(count * value_);
        for (std::size_t c = 0; c < channels; ++c)
        {
            if (format_ == dsp::SampleFormat::FileInt16)
            {
                shorts_.resize(count);
                exact_ = dsp::packInt16(in[c], shorts_.data(), frames) && exact_;
                std::memcpy(one_.data(), shorts_.data(), one_.size());
            }
            else if (format_ == dsp::SampleFormat::FileInt24)
                exact_ = dsp::packInt24(in[c], reinterpret_cast<dsp::Int24*>(one_.data()), frames) && exact_;
            else
                std::memcpy(one_.data(), in[c], one_.size());
            for (std::size_t i = 0; i < count; ++i)
                std::memcpy(out_.data() + (i * channels + c) * value_, one_.data() + i * value_, value_);
        }
        if (! exact_)
            return Result<void>::failure("The values do not fit", "");
        return put();
    }
    Result<void> silence(std::int64_t frames)
    {
        out_.assign(static_cast<std::size_t>(frames * channels_) * value_, std::byte {0});
        return put();
    }

private:
    Result<void> put()
    {
        if (auto r = file_.write(at_, out_); ! r)
            return r;
        at_ += static_cast<std::int64_t>(out_.size());
        if (at_ - synced_ < kSyncBytes)
            return {};
        synced_ = at_;
        return file_.sync();
    }

    base::os::OutputFile& file_;
    dsp::SampleFormat format_;
    int channels_;
    std::size_t value_;
    std::vector<std::byte> out_, one_;
    std::vector<std::int16_t> shorts_;
    std::int64_t at_ = static_cast<std::int64_t>(kHeaderBytes), synced_ = 0;
    bool exact_ = true;
};
} // namespace

LongSamples::LongSamples(SampleStreamer& streamer, Config config) : streamer_(streamer), config_(std::move(config)) {}

void LongSamples::setOwnFolders(const std::vector<fs::path>& folders)
{
    std::vector<std::uint64_t> drives;
    for (const auto& folder : folders)
        if (! folder.empty())
            if (const auto drive = base::os::deviceOf(folder.string()))
                drives.push_back(drive.value());
    const std::lock_guard lock(foldersMutex_);
    drives_ = std::move(drives);
}

bool LongSamples::stays(const fs::path& file) const
{
    const auto drive = base::os::deviceOf(file.string());
    const std::lock_guard lock(foldersMutex_);
    return drive && std::find(drives_.begin(), drives_.end(), drive.value()) != drives_.end();
}

std::optional<dsp::SampleFormat> LongSamples::playable(const AudioFileInfo& info, double engineRate) noexcept
{
    if (info.container != AudioContainer::Wav || info.bigEndian || info.channels < 1 || info.channels > 2 ||
        std::fabs(info.sampleRate - engineRate) >= 1e-6)
        return std::nullopt;
    const auto as = [&](dsp::SampleFormat format, int alignment) -> std::optional<dsp::SampleFormat> {
        const auto frame = static_cast<int>(dsp::bytesPerSample(format)) * info.channels;
        if (info.bytesPerFrame != frame || info.dataOffset % alignment != 0)
            return std::nullopt;
        return format;
    };
    if (info.encoding == PcmEncoding::S16)
        return as(dsp::SampleFormat::FileInt16, 2);
    if (info.encoding == PcmEncoding::S24)
        return as(dsp::SampleFormat::FileInt24, 1);
    if (info.encoding == PcmEncoding::F32)
        return as(dsp::SampleFormat::FileFloat32, 1);
    return std::nullopt;
}

std::optional<Result<DecodedAudio>> LongSamples::open(const fs::path& file, double engineRate, DecodeReport& report,
                                                      const DecodeOptions& options)
{
    if (options.maxSeconds > 0 || options.keepFloat || ! (engineRate >= Decoder::kMinEngineRate) ||
        engineRate > Decoder::kMaxEngineRate)
        return std::nullopt;
    AudioFileInfo info;
    {
        auto source = FileSource::open(file);
        if (! source)
            return std::nullopt; // loading it says what is wrong
        auto probed = probeAudio(*source.value());
        if (! probed)
            return std::nullopt;
        info = probed.value();
    }
    if (info.frames <= 0 || info.seconds() <= config_.loadSeconds)
        return std::nullopt;
    Decoder::describe(report, info, info.frames, engineRate);

    const auto finish = [&](Result<DecodedAudio> played, std::uint64_t contentId) {
        played.value().buffer->contentId = contentId;
        Decoder::addNotes(report, info.frames, engineRate, 0);
        progress(options, 1.0);
        return played;
    };
    const auto tooMany = [&]() -> std::optional<Result<DecodedAudio>> {
        report.tooManyOpen = true;
        return std::nullopt;
    };
    if (const auto format = playable(info, engineRate); format && stays(file))
    {
        std::error_code ec;
        if (const auto size = fs::file_size(file, ec); ! ec && ! streamer_.hasRoom(size))
            return tooMany();
        const auto id = check(file, info, engineRate, *format == dsp::SampleFormat::FileFloat32, options);
        if (cancelled(options))
            return Result<DecodedAudio>(cancelledError());
        if (id)
        {
            auto played = play(file, info, *format, engineRate);
            if (played)
                return finish(std::move(played), id.value());
            if (SampleStreamer::tooManyOpen(played.error()))
                return tooMany();
        }
    }
    if (config_.cache.empty())
        return std::nullopt;
    auto copy = copyOf(file, info, engineRate, report, options);
    if (cancelled(options))
        return Result<DecodedAudio>(cancelledError());
    if (copy)
        if (auto source = FileSource::open(copy.value().file); source)
            if (auto probed = probeAudio(*source.value()); probed)
                if (const auto format = playable(probed.value(), engineRate))
                {
                    auto played = play(copy.value().file, probed.value(), *format, engineRate);
                    if (played)
                    {
                        auto audio = Decoder::finish(std::move(played.value().buffer), info, info.frames, engineRate);
                        return finish(std::move(audio), copy.value().contentId);
                    }
                    if (SampleStreamer::tooManyOpen(played.error()))
                        return tooMany();
                }
    if (! copy && SampleStreamer::tooManyOpen(copy.error()))
        return tooMany();
    if (! copy)
        APP_LOG_WARN("samples", "%s cannot play from the drive: %s (%s)", file.filename().string().c_str(),
                     copy.error().message.c_str(), copy.error().detail.c_str());
    return std::nullopt;
}

Result<DecodedAudio> LongSamples::play(const fs::path& wav, const AudioFileInfo& info, dsp::SampleFormat format,
                                       double engineRate)
{
    auto stream = streamer_.open(wav, info.sampleRate * info.bytesPerFrame);
    if (! stream)
        return stream.error();
    SampleBufferPtr buffer(dsp::streamedSampleBuffer(stream.value(), static_cast<std::size_t>(info.dataOffset), info.frames,
                                                     info.channels, engineRate, format));
    if (buffer == nullptr)
        return Result<DecodedAudio>::failure("The sample cannot play from the drive", "its size changed");
    if (wav.parent_path() == config_.cache)
    {
        const std::lock_guard lock(copyMutex_);
        playing_[wav.filename().string()] = stream.value();
    }
    return Decoder::finish(std::move(buffer), info, info.frames, engineRate);
}

// The content id of a file that plays as it is; an error when it cannot (a float that loading would change).
Result<std::uint64_t> LongSamples::check(const fs::path& file, const AudioFileInfo& info, double engineRate, bool floats,
                                         const DecodeOptions& options) const
{
    auto source = FileSource::open(file);
    if (! source)
        return source.error();
    auto reader = PcmReader::open(*source.value(), info, engineRate, info.frames);
    if (! reader)
        return reader.error();
    auto& pcm = reader.value();
    while (const auto frames = pcm.next())
    {
        if (cancelled(options))
            return cancelledError();
        if (floats)
            for (std::int64_t i = 0; i < frames * info.channels; ++i)
            {
                float v;
                std::memcpy(&v, pcm.data() + i * static_cast<std::int64_t>(sizeof v), sizeof v);
                if (! (std::fabs(v) <= 16.0f)) // lint-ok: convertPcm's limit; also refuses what is no number
                    return Result<std::uint64_t>::failure("The sample needs a copy", "a value out of range");
            }
        progress(options, static_cast<double>(pcm.done()) / static_cast<double>(info.frames));
    }
    if (pcm.done() < info.frames)
        return Result<std::uint64_t>::failure("Could not read a file", file.string());
    return pcm.contentId();
}

Result<LongSamples::Copy> LongSamples::copyOf(const fs::path& file, const AudioFileInfo& info, double engineRate,
                                              DecodeReport& report, const DecodeOptions& options)
{
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    const auto modified = static_cast<long long>(fs::last_write_time(file, ec).time_since_epoch().count());
    if (ec)
        return Result<Copy>::failure("Could not read a file", file.string());
    const auto name = file.lexically_normal().string() + "\n" + std::to_string(size) + "\n" + std::to_string(modified) +
                      "\n" + std::to_string(std::llround(engineRate * 1000)) + "\n" + std::to_string(kVersion);
    const auto key = hex(Xxh64::of(name.data(), name.size()));

    const std::lock_guard lock(copyMutex_);
    fs::create_directories(config_.cache, ec);
    if (! std::exchange(swept_, true))
        store::StagedFile::removeLeftovers(config_.cache, kExtension);
    for (const auto& entry : fs::directory_iterator(config_.cache, ec))
    {
        const auto found = entry.path().stem().string();
        if (entry.path().extension() != kExtension || found.size() != 2 * key.size() + 1 || ! found.starts_with(key))
            continue;
        std::uint64_t id = 0;
        const auto* first = found.data() + key.size() + 1;
        if (std::from_chars(first, found.data() + found.size(), id, 16).ec != std::errc {}) // lint-ok: hexadecimal
            continue;
        fs::last_write_time(entry.path(), fs::file_time_type::clock::now(), ec); // used now: the last to go
        return Copy {entry.path(), id};
    }
    const auto kept = fileFormat(Decoder::storageFor(info, engineRate));
    auto made = convert(file, info, engineRate, kept, key, report, options);
    if (! made && ! cancelled(options) && kept != dsp::SampleFormat::FileFloat32 && made.error().message == "The values do not fit")
        made = convert(file, info, engineRate, dsp::SampleFormat::FileFloat32, key, report, options);
    return made;
}

Result<LongSamples::Copy> LongSamples::convert(const fs::path& file, const AudioFileInfo& info, double engineRate,
                                               dsp::SampleFormat format, const std::string& key, DecodeReport& report,
                                               const DecodeOptions& options)
{
    auto source = FileSource::open(file);
    if (! source)
        return source.error();
    auto reader = PcmReader::open(*source.value(), info, engineRate, info.frames);
    if (! reader)
        return reader.error();
    auto& pcm = reader.value();
    const int channels = std::min(info.channels, 2);
    std::optional<Resampler> resampler;
    if (std::fabs(info.sampleRate - engineRate) >= 1e-6)
        resampler.emplace(info.sampleRate, engineRate);
    const auto outFrames = resampler ? resampler->outputFrames(info.frames) : info.frames;
    const auto frameBytes = static_cast<std::int64_t>(dsp::bytesPerSample(format)) * channels;
    const auto bytes = static_cast<std::uint64_t>(outFrames) * static_cast<std::uint64_t>(frameBytes);
    if (bytes > 0x7fffffffull) // one file of a 32-bit program's address space, and well inside what a WAV can say
        return Result<Copy>::failure("The sample is too long", std::to_string(bytes) + " bytes");
    if (! streamer_.hasRoom(bytes + kHeaderBytes)) // before the work, not after it
        return base::Error {"Too many long samples are open", std::to_string(bytes) + " bytes needed", ENOMEM};
    if (! makeRoom(bytes + kHeaderBytes))
        return Result<Copy>::failure("No room for a copy", std::to_string(bytes) + " bytes needed");
    auto staged = store::StagedFile::create(config_.cache / (key + kExtension));
    if (! staged)
        return staged.error();
    auto& out = staged.value().file();
    const auto header = wavHeader(format, channels, engineRate, static_cast<std::uint32_t>(bytes));
    if (auto r = out.write(0, std::as_bytes(std::span(header))); ! r)
        return r.error();
    WavWriter writer(out, format, channels);

    // The source's floats from frame `held` on: all of a piece, and with a resampler what its next output still needs.
    std::array<std::vector<float>, 2> in, part;
    std::int64_t held = 0, written = 0, read = 0;
    const auto drain = [&](bool last) -> Result<void> {
        if (! resampler)
        {
            const std::array<const float*, 2> planes {in[0].data(), in[1].data()};
            auto r = writer.write(planes.data(), static_cast<std::int64_t>(in[0].size()));
            written += static_cast<std::int64_t>(in[0].size());
            for (auto& plane : in)
                plane.clear();
            return r;
        }
        while (written < outFrames)
        {
            const auto count = std::min(kOutputFrames, outFrames - written);
            const auto needs = resampler->partNeeds(written, count, info.frames);
            if (needs.end > read && ! last)
                break;
            for (auto& plane : in) // what the file does not hold any more reads as silence
                if (const auto want = static_cast<std::size_t>(std::max<std::int64_t>(0, needs.end - held));
                    plane.size() < want && &plane - in.data() < channels)
                    plane.resize(want, 0.0f);
            std::array<const float*, 2> planes {};
            for (std::size_t c = 0; c < static_cast<std::size_t>(channels); ++c)
            {
                part[c].resize(static_cast<std::size_t>(count));
                resampler->processPart(in[c].data(), held, info.frames, part[c].data(), written, count);
                planes[c] = part[c].data();
            }
            if (auto r = writer.write(planes.data(), count); ! r)
                return r;
            written += count;
            if (written >= outFrames)
                break;
            const auto next = std::min(resampler->partNeeds(written, 1, info.frames).first, held + static_cast<std::int64_t>(in[0].size()));
            for (std::size_t c = 0; c < static_cast<std::size_t>(channels) && next > held; ++c)
                in[c].erase(in[c].begin(), in[c].begin() + static_cast<std::ptrdiff_t>(next - held));
            held = std::max(held, next);
        }
        return {};
    };
    while (const auto frames = pcm.next())
    {
        if (cancelled(options))
            return cancelledError();
        std::array<float*, 2> to {};
        for (std::size_t c = 0; c < static_cast<std::size_t>(channels); ++c)
        {
            const auto before = in[c].size();
            in[c].resize(before + static_cast<std::size_t>(frames));
            to[c] = in[c].data() + before;
        }
        convertPcm(pcm.data(), info.encoding, info.bigEndian, info.channels, frames, to.data(), channels);
        read += frames;
        if (auto r = drain(false); ! r)
            return r.error();
        progress(options, static_cast<double>(read) / static_cast<double>(info.frames));
    }
    if (source.value()->broken()) // the copy would be found again when the file can be read
        return Result<Copy>::failure(kCannotRead, file.string());
    if (read < info.frames)
        report.truncated = true;
    if (resampler)
        if (auto r = drain(true); ! r)
            return r.error();
    while (written < outFrames)
    {
        const auto count = std::min(kOutputFrames, outFrames - written);
        if (auto r = writer.silence(count); ! r)
            return r.error();
        written += count;
    }
    Copy copy {config_.cache / (key + "-" + hex(pcm.contentId()) + kExtension), pcm.contentId()};
    if (auto r = staged.value().commit(copy.file); ! r)
        return r.error();
    return copy;
}

// Room for one more copy, within the budget and with the drive's reserve left. Copies that are playing stay.
bool LongSamples::makeRoom(std::uint64_t bytes)
{
    if (bytes > config_.cacheBytes)
        return false;
    struct Old
    {
        fs::path file;
        fs::file_time_type used;
        std::uint64_t bytes;
    };
    std::vector<Old> copies;
    std::uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(config_.cache, ec))
    {
        if (entry.path().extension() != kExtension || ! entry.is_regular_file(ec))
            continue;
        const auto size = entry.file_size(ec);
        if (ec)
            continue;
        total += size;
        const auto playing = playing_.find(entry.path().filename().string());
        if (playing != playing_.end() && ! playing->second.expired())
            continue;
        copies.push_back({entry.path(), entry.last_write_time(ec), size});
    }
    std::sort(copies.begin(), copies.end(), [](const Old& a, const Old& b) { return a.used < b.used; });
    const auto fits = [&] {
        const auto free = base::os::freeBytes(config_.cache.string());
        return total + bytes <= config_.cacheBytes && free && free.value() >= bytes + config_.keepFree;
    };
    for (const auto& old : copies)
    {
        if (fits())
            return true;
        if (fs::remove(old.file, ec))
            total -= old.bytes;
    }
    return fits();
}
} // namespace services::library
