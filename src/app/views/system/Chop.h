#pragma once

#include "base/Result.h"
#include "dsp/stretch/PaulStretcher.h"
#include "services/library/Decoder.h"

#include <atomic>
#include <filesystem>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace app::chop
{
inline constexpr std::size_t kMaxSlices = 999;
enum class Mode { Equal, BeatGrid, Transient, Manual };

struct Slice
{
    std::int64_t start = 0;
    bool marked = false, mono = false;
    bool reverse = false, trimSilence = false;
    int semitones = 0;
    double durationRatio = 1.0; // source BPM / project BPM
    int gainDb = 0, fadeInMs = 0, fadeOutMs = 0;
    bool paulStretch = false;
    dsp::stretch::PaulSettings paul {};
};

struct SlicePlan
{
    std::filesystem::path source;
    std::filesystem::file_time_type modified;
    std::uintmax_t bytes = 0;
    double rate = 0;
    std::int64_t frames = 0, end = 0;
    std::vector<Slice> slices;
    std::int64_t framesPerBin = 1;
    std::vector<float> low, high; // bounded waveform overview for the on-device editor
    std::vector<float> power;     // its bins' mean square (WAVEFORM STYLE TWO TONE's loudness band)

    std::int64_t boundary(std::size_t i) const { return i == slices.size() ? end : slices.at(i).start; }
    bool move(std::size_t boundaryIndex, std::int64_t frame);
    bool split(std::size_t slice, std::int64_t frame);
    bool mergePrevious(std::size_t slice);
    SlicePlan sourceOnly() const; // the file's identity without slices or overview: what a worker needs to read it
    bool processed() const;       // a slice has an edit that only an export carries out
};

enum class AfterExport { Files, LoadTrack, MakeKit };

struct Options
{
    Mode mode = Mode::Equal;
    int parts = 16;
    double bpm = 120.0;
    double beats = 1.0;
    double firstSeconds = 0.0;
    // AUTO SLICE in an edited plan: cut only [firstFrame, endFrame) (source frames; −1 = firstSeconds / the file end),
    // so a moved slice 1 start and a moved end stay where they are.
    std::int64_t firstFrame = -1, endFrame = -1;
    int sensitivity = 50;
    bool normalize = false;
    bool zeroSnap = false;
    AfterExport after = AfterExport::Files;
    int destinationTrack = 0;
    std::vector<double> cutsSeconds;
    std::shared_ptr<const SlicePlan> edited;
    bool markedOnly = false;
    int onlySlice = -1;
    std::string folderStem {};
};

struct Progress
{
    std::atomic<bool> cancelled {false};
    std::atomic<float> fraction {0.0f};
};

struct Output
{
    std::filesystem::path folder;
    int files = 0;
    int over64Seconds = 0;
    struct TrackFile { int offset; std::filesystem::path path; };
    std::vector<TrackFile> trackFiles; // prepared destination files, in kit order or a single chain
    std::vector<std::int64_t> chainStarts; // source-rate frames
    double rate = 0;
    std::string notice;
};

base::Result<SlicePlan> planSlices(const std::filesystem::path&, const Options&, Progress&, bool overview = false);
std::vector<std::int64_t> transientStarts(const dsp::SampleBuffer&, std::int64_t first, int sensitivity,
                                           std::size_t maxSlices);

// Worker thread. Stages and publishes one new folder of WAV slices, leaving the input file untouched.
base::Result<Output> exportSlices(const std::filesystem::path& input, const std::filesystem::path& directory,
                                  const Options&, Progress&);
base::Result<services::library::SampleBufferPtr> auditionSlice(const SlicePlan&, std::size_t slice, bool normalize,
                                                               Progress&);
// Worker thread: ZERO SNAP in a file (base/ZeroCrossing.h). The zero crossing nearest to `frame` (`direction` 0) or the
// first at or past it that way (−1, 1), inside [lo, hi]; `frame` itself when there is none. The plan names the file.
base::Result<std::int64_t> zeroFrame(const SlicePlan&, std::int64_t frame, int direction, std::int64_t lo, std::int64_t hi,
                                     Progress&);
base::Result<std::filesystem::path> normalizeCopy(const std::filesystem::path& input, Progress&, std::string_view name = {});
base::Result<std::vector<double>> parseCuts(std::string_view text);
} // namespace app::chop
