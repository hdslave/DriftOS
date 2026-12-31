// Sample decoder (LIB-020/021/022), ported from v1 services/library/Decoder without JUCE: WAV/AIFF (AudioFile.h) →
// a dsp::SampleBuffer at the engine rate — mixed down to ≤ 2 channels, resampled (Resampler.h) when the file's rate
// differs, padded and 16-byte aligned (dsp/SampleBuffer.h), its contentId the XXH64 of the PCM bytes seeded with the
// format and both rates, computed while reading. Damaged or unsupported files are refused with a message, never a
// crash (fuzzed). Above 10 minutes the load proceeds with a warning; above DecodeOptions::limitBytes it is refused.
//
// 16- and 24-bit sample memory: an 8- or 16-bit PCM source (WAV, AIFF, FLAC) at the engine rate with ≤ 2 channels is
// kept as int16 (storageFor), half the bytes of float, and a 24-bit one (FLAC: 17–24 bits) as packed 24-bit values,
// three quarters of them. 16-bit little-endian PCM is copied as it is (the values the float decode scales by
// 1 / 32768); any other such source is converted to float and every chunk is checked to convert back bit for bit
// (dsp::packInt16 / packInt24); a chunk that does not (never seen for such a source) moves the whole buffer to float,
// so readers always see the floats a float decode gives. 32-bit, float and MP3 sources, resampled and mixed-down ones
// stay float.
//
// Worker threads only (never the audio thread; the message thread only for tiny files in tests).
// Budget on one A9 core: 16-bit stereo 44.1 kHz ≥ 100× real time, resampling ≥ 15× real time (bench_decode).
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/AudioFile.h"
#include "services/library/Overview.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace services::library
{
// A buffer not yet published (refs = 0): freed on destruction unless released to the pool.
using SampleBufferPtr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

struct DecodeOptions
{
    double maxSeconds = 0;                           // > 0: decode at most this much from the start (preview)
    std::int64_t limitBytes = 0;                     // > 0: refuse when the buffer (+ scratch) would be larger
    const std::atomic<bool>* cancel = nullptr;       // set → the decode stops with kCancelled
    std::atomic<float>* progress = nullptr;          // 0…1 while decoding
    bool keepFloat = false;                          // store float whatever the source (callers reading floats())
    bool wantFileId = false;                         // give DecodeReport::fileId too: taken from the same reading
};

struct DecodeReport
{
    AudioFileInfo source {};
    std::vector<std::string> notes; // user-facing notes: mixdown, resampling, truncation, length warning
    std::string fileId;             // when asked for: "sha256:<hex>" of the whole file (Locations.h's contentIdOfFile)
    bool mixedDown = false, resampled = false, truncated = false, longSample = false, partial = false;
    bool tooManyOpen = false; // LongSamples: it could play from the drive if fewer other long samples were open
};

struct DecodedAudio
{
    SampleBufferPtr buffer;                         // refs = 0; the pool publishes it
    std::optional<std::int64_t> loopStart, loopEnd; // the file's loop, in buffer (engine-rate) frames
    std::shared_ptr<const Overview> overview;       // its waveform, when reading the file has made it (LongSamples.h)
};

class Decoder
{
public:
    static constexpr double kLongSampleSeconds = 600; // LIB-022 warning threshold
    static constexpr double kMinEngineRate = 8000, kMaxEngineRate = 384000;
    static constexpr const char* kCancelled = "Cancelled";
    static constexpr const char* kNoMemory = "Not enough memory for this sample";

    static base::Result<DecodedAudio> decode(const std::filesystem::path&, double engineRate, DecodeReport&,
                                             const DecodeOptions& = {});
    static base::Result<DecodedAudio> decode(ByteSource&, double engineRate, DecodeReport&, const DecodeOptions& = {});

    // Bytes the decoded buffer of `info` takes at `engineRate` (limit checks before decoding).
    static std::size_t decodedBytes(const AudioFileInfo& info, double engineRate, double maxSeconds = 0,
                                    bool keepFloat = false) noexcept;
    // The storage a decode of `info` at `engineRate` starts with: Int16 for 8- / 16-bit PCM and Int24 for 24-bit PCM
    // at that rate with ≤ 2 channels (unless keepFloat), else Float32.
    static dsp::SampleFormat storageFor(const AudioFileInfo& info, double engineRate, bool keepFloat = false) noexcept;

    // What every way to load a file reports: the facts first, the notes for the user once it is loaded (`bytes`: the
    // memory it takes, 0 when it plays from the drive), and the file's loop in the buffer's frames.
    static void describe(DecodeReport&, const AudioFileInfo&, std::int64_t frames, double engineRate);
    static void addNotes(DecodeReport&, std::int64_t frames, double engineRate, std::size_t bytes);
    static DecodedAudio finish(SampleBufferPtr, const AudioFileInfo&, std::int64_t frames, double engineRate);
};
} // namespace services::library
