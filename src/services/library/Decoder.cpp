// File → SampleBuffer at the engine rate (Decoder.h).
#include "services/library/Decoder.h"

#include "services/library/CompressedAudio.h"
#include "services/library/Hash.h"
#include "services/library/Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace services::library
{
namespace
{
using base::Result;
constexpr std::size_t kChunkBytes = 256 * 1024;

struct HashSeed // the format the PCM bytes are read with, and the rate the buffer is made for
{
    std::uint32_t encoding, bigEndian, channels, pad;
    std::uint64_t sourceRateMilliHz, engineRateMilliHz, frames;
};

std::int64_t framesWanted(const AudioFileInfo& info, double maxSeconds) noexcept
{
    if (maxSeconds <= 0)
        return info.frames;
    return std::min(info.frames, static_cast<std::int64_t>(std::ceil(maxSeconds * info.sampleRate)));
}

bool sameRate(double a, double b) noexcept { return std::fabs(a - b) < 1e-6; }

// 16-bit little-endian PCM (one or two channels, as stored) into int16 channels: the very values convertPcm's 16-bit
// path reads (and scales by 1 / 32768), so the buffer reads back as the float decode, bit for bit.
void s16leToInt16(const unsigned char* src, int channels, std::int64_t frames, std::int16_t* l, std::int16_t* r) noexcept
{
    if (channels == 1)
    {
        std::memcpy(l, src, static_cast<std::size_t>(frames) * sizeof(std::int16_t));
        return;
    }
    for (std::int64_t i = 0; i < frames; ++i)
    {
        std::int16_t v[2];
        std::memcpy(v, src + 4 * i, sizeof v);
        l[i] = v[0];
        r[i] = v[1];
    }
}


bool cancelled(const DecodeOptions& o) noexcept { return o.cancel != nullptr && o.cancel->load(std::memory_order_relaxed); }

void notesFor(DecodeReport& report, const AudioFileInfo& info, std::int64_t frames, double engineRate,
              std::size_t bytes)
{
    if (report.mixedDown)
        report.notes.push_back(std::to_string(info.channels) + " channels mixed down to stereo");
    char buf[160];
    if (report.resampled)
    {
        std::snprintf(buf, sizeof buf, "Resampled from %.0f Hz to %.0f Hz", info.sampleRate, engineRate);
        report.notes.push_back(buf);
    }
    if (report.truncated)
        report.notes.push_back("The file is shorter than its header says: the available audio was loaded");
    if (report.longSample)
    {
        std::snprintf(buf, sizeof buf, "Long sample (%.1f min): it uses %.0f MB of memory",
                      static_cast<double>(frames) / info.sampleRate / 60.0,
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
        report.notes.push_back(buf);
    }
}
} // namespace

dsp::SampleFormat Decoder::storageFor(const AudioFileInfo& info, double engineRate, bool keepFloat) noexcept
{
    if (keepFloat || info.channels < 1 || info.channels > 2 || ! sameRate(info.sampleRate, engineRate))
        return dsp::SampleFormat::Float32; // mixdowns and resampled audio are not 16- or 24-bit values any more
    switch (info.container)
    {
    case AudioContainer::Wav:
    case AudioContainer::Aiff:
        if (info.encoding == PcmEncoding::U8 || info.encoding == PcmEncoding::S8 || info.encoding == PcmEncoding::S16)
            return dsp::SampleFormat::Int16;
        return info.encoding == PcmEncoding::S24 ? dsp::SampleFormat::Int24 : dsp::SampleFormat::Float32;
    case AudioContainer::Flac:
        if (info.bitsPerSample > 0 && info.bitsPerSample <= 16) // lint-ok: PCM bit depth
            return dsp::SampleFormat::Int16;
        return info.bitsPerSample > 16 && info.bitsPerSample <= 24 ? dsp::SampleFormat::Int24 // lint-ok: PCM bit depth
                                                                   : dsp::SampleFormat::Float32;
    case AudioContainer::Mp3: break;
    }
    return dsp::SampleFormat::Float32;
}

std::size_t Decoder::decodedBytes(const AudioFileInfo& info, double engineRate, double maxSeconds,
                                  bool keepFloat) noexcept
{
    const std::int64_t frames = framesWanted(info, maxSeconds);
    const double out = sameRate(info.sampleRate, engineRate)
                           ? static_cast<double>(frames)
                           : std::ceil(static_cast<double>(frames) * engineRate / info.sampleRate);
    return dsp::sampleBufferBytesFor(static_cast<std::int64_t>(out), std::min(info.channels, 2),
                                     storageFor(info, engineRate, keepFloat));
}

Result<DecodedAudio> Decoder::decode(const std::filesystem::path& file, double engineRate, DecodeReport& report,
                                     const DecodeOptions& options)
{
    auto source = FileSource::open(file);
    if (! source)
        return source.error();
    return decode(*source.value(), engineRate, report, options);
}

Result<DecodedAudio> Decoder::decode(ByteSource& stream, double engineRate, DecodeReport& report,
                                     const DecodeOptions& options)
{
    auto probed = probeAudio(stream);
    if (! probed)
        return probed.error();
    const AudioFileInfo info = probed.value();
    report.source = info;
    if (! (engineRate >= kMinEngineRate && engineRate <= kMaxEngineRate))
        return Result<DecodedAudio>::failure("Cannot load the sample", "engine rate out of range");

    const std::int64_t frames = framesWanted(info, options.maxSeconds);
    const int srcChannels = info.channels;
    const int channels = std::min(srcChannels, 2);
    const bool resample = ! sameRate(info.sampleRate, engineRate) && frames > 0;
    // Bound before anything is built from the header's numbers (the resampler table is small; the buffers are not).
    const double estimate = static_cast<double>(decodedBytes(info, engineRate, options.maxSeconds, options.keepFloat)) +
                            (resample ? static_cast<double>(frames) * sizeof(float) * channels : 0.0);
    if (options.limitBytes > 0 && estimate > static_cast<double>(options.limitBytes))
        return Result<DecodedAudio>::failure(kNoMemory, std::to_string(static_cast<std::int64_t>(estimate)) +
                                                            " bytes needed");
    std::optional<Resampler> rs;
    if (resample)
        rs.emplace(info.sampleRate, engineRate);
    const std::int64_t outFrames = rs ? rs->outputFrames(frames) : frames;
    const auto format = rs ? dsp::SampleFormat::Float32 : storageFor(info, engineRate, options.keepFloat);
    const std::size_t bytes = dsp::sampleBufferBytesFor(outFrames, channels, format);
    const std::size_t scratch = resample ? static_cast<std::size_t>(frames) * sizeof(float) * channels : 0;
    if (bytes == 0 || (options.limitBytes > 0 && bytes + scratch > static_cast<std::size_t>(options.limitBytes)))
        return Result<DecodedAudio>::failure(kNoMemory, std::to_string(bytes + scratch) + " bytes needed");

    report.partial = frames < info.frames;
    report.truncated = info.truncated;
    report.mixedDown = srcChannels > 2;
    report.resampled = resample;
    report.longSample = static_cast<double>(frames) / info.sampleRate > kLongSampleSeconds;

    SampleBufferPtr buffer(dsp::allocateSampleBuffer(outFrames, channels, engineRate, format));
    if (buffer == nullptr)
        return Result<DecodedAudio>::failure(kNoMemory, "allocation failed");
    // int16 storage: 16-bit little-endian PCM is copied as it is (the values convertPcm reads as v / 32768); any
    // other source, and every 24-bit one, is converted to float first, then packed (and checked) into the buffer.
    bool packing = format != dsp::SampleFormat::Float32;
    const bool s16Direct = packing && info.container != AudioContainer::Flac && info.container != AudioContainer::Mp3 &&
                           info.encoding == PcmEncoding::S16 && ! info.bigEndian && srcChannels == channels;

    std::vector<float> native[2], staging[2];
    float* dst[2] = {nullptr, nullptr};
    std::vector<unsigned char> chunk;
    std::vector<float> compressedPcm;
    std::unique_ptr<CompressedAudio> compressed;
    if (info.container == AudioContainer::Flac || info.container == AudioContainer::Mp3)
    {
        auto reader = CompressedAudio::open(stream, info.container, false, info.dataOffset);
        if (! reader)
            return reader.error();
        compressed = std::move(reader.value());
    }
    const int frameBytes = info.bytesPerFrame;
    const std::int64_t chunkFrames = std::max<std::int64_t>(1, static_cast<std::int64_t>(kChunkBytes) / frameBytes);
    try
    {
        for (int c = 0; c < channels; ++c)
        {
            if (resample)
            {
                native[c].assign(static_cast<std::size_t>(frames), 0.0f);
                dst[c] = native[c].data();
            }
            else if (packing && ! s16Direct)
                staging[c].assign(static_cast<std::size_t>(chunkFrames), 0.0f);
            else
                dst[c] = dsp::writableChannel(buffer.get(), c);
        }
        if (compressed)
            compressedPcm.resize(static_cast<std::size_t>(chunkFrames * srcChannels));
        else
            chunk.resize(static_cast<std::size_t>(chunkFrames * frameBytes));
    }
    catch (const std::bad_alloc&)
    {
        return Result<DecodedAudio>::failure(kNoMemory, "scratch allocation failed");
    }

    const HashSeed seedFields {static_cast<std::uint32_t>(info.encoding),
                               info.bigEndian ? 1u : 0u,
                               static_cast<std::uint32_t>(srcChannels),
                               compressed ? static_cast<std::uint32_t>(info.container) : 0u,
                               static_cast<std::uint64_t>(std::llround(info.sampleRate * 1000)),
                               static_cast<std::uint64_t>(std::llround(engineRate * 1000)),
                               static_cast<std::uint64_t>(frames)};
    Xxh64 hash(Xxh64::of(&seedFields, sizeof seedFields));

    std::int64_t done = 0, at = info.dataOffset;
    while (done < frames)
    {
        if (cancelled(options))
            return Result<DecodedAudio>::failure(kCancelled);
        const std::int64_t want = std::min(chunkFrames, frames - done);
        const auto gotFrames = compressed
                                   ? compressed->read(want, compressedPcm.data())
                                   : static_cast<std::int64_t>(
                                         stream.read(at, chunk.data(), static_cast<std::size_t>(want * frameBytes))) /
                                         frameBytes;
        if (gotFrames <= 0)
        {
            report.truncated = true; // the rest stays silent (the buffer is zero-filled)
            break;
        }
        at += gotFrames * frameBytes;
        const auto* pcm = compressed ? reinterpret_cast<const unsigned char*>(compressedPcm.data()) : chunk.data();
        hash.update(pcm, static_cast<std::size_t>(gotFrames * frameBytes));
        if (packing && s16Direct)
            s16leToInt16(pcm, channels, gotFrames, dsp::writableInt16(buffer.get(), 0) + done,
                         channels > 1 ? dsp::writableInt16(buffer.get(), 1) + done : nullptr);
        else if (packing)
        {
            float* out[2] = {staging[0].data(), channels > 1 ? staging[1].data() : nullptr};
            convertPcm(pcm, info.encoding, info.bigEndian, srcChannels, gotFrames, out, channels);
            for (int c = 0; c < channels && packing; ++c)
                packing = format == dsp::SampleFormat::Int16
                              ? dsp::packInt16(out[c], dsp::writableInt16(buffer.get(), c) + done, gotFrames)
                              : dsp::packInt24(out[c], dsp::writableInt24(buffer.get(), c) + done, gotFrames);
            if (! packing) // not 16- / 24-bit values after all: float from here on, the frames so far widened exactly
            {
                if (options.limitBytes > 0 && dsp::sampleBufferBytesFor(outFrames, channels) + bytes >
                                                  static_cast<std::size_t>(options.limitBytes))
                    return Result<DecodedAudio>::failure(kNoMemory, "float storage needed");
                SampleBufferPtr wide(dsp::allocateSampleBuffer(outFrames, channels, engineRate));
                if (wide == nullptr)
                    return Result<DecodedAudio>::failure(kNoMemory, "allocation failed");
                for (int c = 0; c < channels; ++c)
                {
                    dst[c] = dsp::writableChannel(wide.get(), c);
                    for (std::int64_t from = 0; from < done; from += chunkFrames)
                        dsp::readFrames(*buffer, c, from, static_cast<int>(std::min(chunkFrames, done - from)),
                                        dst[c] + from);
                    std::copy_n(out[c], gotFrames, dst[c] + done);
                }
                buffer = std::move(wide);
            }
        }
        else
        {
            float* out[2] = {dst[0] + done, channels > 1 ? dst[1] + done : nullptr};
            convertPcm(pcm, info.encoding, info.bigEndian, srcChannels, gotFrames, out, channels);
        }
        done += gotFrames;
        if (options.progress != nullptr)
            options.progress->store(static_cast<float>(static_cast<double>(done) / static_cast<double>(frames) *
                                                       (resample ? 0.5 : 1.0)),
                                    std::memory_order_relaxed);
    }

    if (rs)
        for (int c = 0; c < channels; ++c)
        {
            if (cancelled(options))
                return Result<DecodedAudio>::failure(kCancelled);
            rs->process(native[c].data(), frames, dsp::writableChannel(buffer.get(), c), outFrames);
            if (options.progress != nullptr)
                options.progress->store(0.5f + 0.5f * static_cast<float>(c + 1) / static_cast<float>(channels),
                                        std::memory_order_relaxed);
        }
    if (options.progress != nullptr)
        options.progress->store(1.0f, std::memory_order_relaxed);
    notesFor(report, info, frames, engineRate, dsp::sampleBufferBytes(buffer.get()));

    buffer->contentId = hash.digest();
    DecodedAudio result;
    const double scale = engineRate / info.sampleRate;
    if (info.loopStart && info.loopEnd && *info.loopEnd <= frames)
    {
        result.loopStart = std::llround(static_cast<double>(*info.loopStart) * scale);
        result.loopEnd = std::min<std::int64_t>(outFrames, std::llround(static_cast<double>(*info.loopEnd) * scale));
    }
    result.buffer = std::move(buffer);
    return result;
}
} // namespace services::library
