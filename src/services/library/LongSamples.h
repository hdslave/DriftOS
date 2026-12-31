// Samples too long to load: they play from the drive (dsp/SampleStream.h, SampleStreamer.h) and take almost no memory,
// however long they are.
//
//   as it is     a WAV with 16-, 24-bit or float samples at the engine's rate, one or two channels, on a drive that stays
//   from a copy  anything else (another rate, AIFF, FLAC, MP3, more channels) and files on a stick that can be taken out:
//                converted once, a piece at a time, to a WAV in Config::cache. The copy is found again by the file's path,
//                size, date and rate. Copies of files not used for longest go when the folder is over its budget or the
//                drive runs low.
//
// Either way the voices read the very floats that a loaded sample gives, and the content id is the same. The file is read
// once for all of it: the check or the conversion, both ids (DecodeOptions::wantFileId) and the waveform. When neither way
// works (no room for the copy, no such folder, too many long samples open), the sample is loaded as a short one, if it
// fits.
#pragma once

#include "base/Result.h"
#include "services/library/Decoder.h"
#include "services/library/SampleStreamer.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace services::library
{
class LongSamples
{
public:
    static constexpr double kLoadSeconds = 40; // up to this long a sample is loaded
    struct Config
    {
        double loadSeconds = kLoadSeconds;
        std::filesystem::path cache;                // the folder for the copies; empty: none are made
        std::uint64_t cacheBytes = 2ull << 30;      // all copies together
        std::uint64_t keepFree = 256ull << 20;      // the drive keeps this much for the user's own files
    };

    LongSamples(SampleStreamer&, Config);

    // Files below these folders' drives stay where they are while the program runs. Message thread.
    void setOwnFolders(const std::vector<std::filesystem::path>& folders);

    // Worker threads. Nothing: load this file (it is short, or it cannot play from the drive). `options.limitBytes` does
    // not apply: what it limits is memory. DecodeReport::tooManyOpen: other long samples have to go first.
    std::optional<base::Result<DecodedAudio>> open(const std::filesystem::path& file, double engineRate, DecodeReport&,
                                                   const DecodeOptions&);

    // The format `info` plays in as it is; nothing when it needs a copy.
    static std::optional<dsp::SampleFormat> playable(const AudioFileInfo& info, double engineRate) noexcept;
    std::size_t heldBytes() const noexcept { return streamer_.heldBytes(); }

private:
    using Path = std::filesystem::path;
    base::Result<DecodedAudio> play(const Path& wav, const AudioFileInfo& info, dsp::SampleFormat, double engineRate);
    struct Checked
    {
        std::uint64_t contentId = 0;
        std::shared_ptr<const Overview> overview;
    };
    base::Result<Checked> check(ByteSource&, const AudioFileInfo& info, double engineRate, dsp::SampleFormat,
                                const DecodeOptions&) const;
    struct Copy
    {
        Path file;
        std::uint64_t contentId = 0;
        std::shared_ptr<const Overview> overview; // of one that was made just now
    };
    static std::string copyKey(const Path& file, double engineRate);
    base::Result<Copy> copyOf(const std::string& key, ByteSource&, const AudioFileInfo& info, double engineRate,
                              DecodeReport&, const DecodeOptions&);
    base::Result<Copy> convert(ByteSource&, const AudioFileInfo& info, double engineRate, dsp::SampleFormat,
                               const std::string& key, DecodeReport&, const DecodeOptions&);
    bool makeRoom(std::uint64_t bytes);
    bool stays(const Path& file) const;

    SampleStreamer& streamer_;
    const Config config_;
    mutable std::mutex foldersMutex_;
    std::vector<std::uint64_t> drives_; // the device numbers of the own folders
    std::mutex copyMutex_;              // one conversion at a time, and the folder's files
    std::map<std::string, std::weak_ptr<dsp::SampleStream>> playing_; // the copies in use
    bool swept_ = false;
};
} // namespace services::library
