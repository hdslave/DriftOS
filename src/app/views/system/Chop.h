#pragma once

#include "base/Result.h"
#include "dsp/stretch/PaulStretcher.h"
#include "model/Track.h"
#include "services/library/Decoder.h"

#include <atomic>
#include <filesystem>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace app::chop
{
inline constexpr std::size_t kMaxSlices = 999;
inline constexpr double kMinBpm = 20.0, kMaxBpm = 300.0; // SOURCE BPM and the BPM grid
enum class Mode { Equal, BeatGrid, Transient, Manual };

struct Slice
{
    std::int64_t start = 0;
    bool marked = false, mono = false;
    bool reverse = false, trimSilence = false;
    double semitones = 0;
    bool toProject = false;     // it follows the project's tempo …
    double durationRatio = 1.0; // … by this: source BPM / project BPM
    double gainDb = 0;
    int fadeInMs = 0, fadeOutMs = 0;
    bool paulStretch = false;
    dsp::stretch::PaulSettings paul {};
    int id = 0; // what the tracks that have it know it by (Cut::id); 0: made here, no track has it yet

    bool edited() const;       // it plays differently from the file
    bool exportOnly() const;   // … with something only an export carries out: more than sound() says
    model::SliceSound sound() const; // REVERSE, PITCH and GAIN as a track's slice has them of its own
    void take(const model::SliceSound&);
    std::string edits() const; // what, in short: "REV +12 -6 dB", empty when nothing
    friend bool operator== (const Slice&, const Slice&) = default;
};

// What one slice of a track plays of the source: frames [start, end), the Slice it is of (0: none that is known), and
// its sound.
struct Cut
{
    std::int64_t start = 0, end = 0;
    int id = 0;
    model::SliceSound sound {};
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
    std::vector<Cut> cuts() const;
    // The track's slices, which were `was`, became `now` elsewhere. The plan follows, but for what was changed in it since
    // `was`. `now` gets the ids, new ones counted on from `ids`. True when the plan's cuts are others by then, or `now`
    // has new ones where the plan has ended.
    bool catchUp(std::span<const Cut> was, std::span<Cut> now, std::int64_t near, int& ids);
};

enum class AfterExport { Files, LoadTrack, MakeKit };

struct Options
{
    Mode mode = Mode::Equal;
    int parts = 16;
    double bpm = 120.0;
    bool bpmKnown = false; // the source's own tempo or a typed one, not just the project's: a joined file is given it
    double beats = 1.0;
    double firstSeconds = 0.0;
    // AUTO SLICE in an edited plan: cut only [firstFrame, endFrame) (source frames; −1 = firstSeconds / the file end),
    // skipping any remaining leading silence in transient mode.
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
    std::vector<Cut> cuts;                 // … and the source behind each of them
    double rate = 0, bpm = 0;              // bpm: the joined file's tempo, 0 = not known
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
// The tempo written beside a file (BPM, or its length in bars), 0 = none. Worker thread.
double fileTempo(const std::filesystem::path&);
// For each cut of `a` the same one in `b`, −1 when it is gone: the nearest within `near` frames, and between two such pairs
// the ones that moved farther, where both have as many.
std::vector<int> pairCuts(std::span<const Cut> a, std::span<const Cut> b, std::int64_t near);
// A track's slices cut anew. For each one it had the slice it is now: the one of its id, else the one cut within `near`
// frames of it that is none of the others, else the one that plays its start, else -1.
std::vector<int> followCuts(std::span<const Cut> before, std::span<const Cut> now, std::int64_t near);
} // namespace app::chop
