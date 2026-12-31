// Offline render (REN-001…021; v1 services/render ported onto the v2 engine): a private Engine, its bridge and its own
// EngineSync are fed a copy of the project, the document's decoded samples, the slices the tracks cut them into and the
// tables TIME STRETCH WAVE plays them from, then run block by block as fast as the caller lets them — the live engine's
// code, never a device, nothing shared with the live audio thread but the samples and tables, which both only read.
//
//   Pattern      scene / pattern for repeats × its length (tempo: the scene's BPM, else the project's)
//   Track        the same with only that track audible, through its insert FX, without the send / master FX
//                (the other tracks silent, its send at 0, the bus slots off), in stereo whatever output it plays on
//   Arrangement  the song in song mode from row 1 until the arranger stops the transport (ARR-005)
//   SongTrack    the same song with only that track audible, through its insert FX. The song's mutes and solos hold,
//                and the other tracks still choke and duck it: it is what the track adds to the mix before the send /
//                master FX. CUT makes it as long as the mix, LEAVE keeps its own tail
//
// Every stretched note starts on time and at the normal quality: the limits that keep the live engine within its
// deadline do not apply, so a stem and the mix play it alike however many tracks stretch.
//
// Remainder (REN-002): CUT = the nominal length; LEAVE = the transport pauses at the block holding the end and the
// output runs on until its last 50 ms peak below −90 dBFS (at most 10 s), trimmed after the last sample above it;
// WRAP = that tail added onto the start, length nominal (a loop that continues seamlessly).
//
// CLAP plug-ins (Plugins): the job's own instances of every PLUGIN track's instrument and PLUGIN FX slot's effect of
// the scenes it plays (a stem: its track's), from the states the job's copy names (app/PluginHost::forRender: the live
// ones as the user hears them), hosted on the private engine by plugin::host::OfflinePlugins, their main-thread work
// done between blocks, all released once the job ends or is cancelled. One that cannot be loaded renders as missing,
// as live (Rendered::missing, and the log, say which).
//
// TIME STRETCH WAVE: the job plays the tables the live host has built for the tracks and scenes it plays
// (domain/WaveSource.h) and builds only those that are missing, one for all the tracks that play the same region of the
// same sample. It lets go of them when it ends. A job without WAVE needs none.
//
// Memory: the engine holds the effects of the scenes the job plays, not one of every type. With a Sink the audio leaves
// as soon as nothing later can change it, so a song takes no more memory than a bar; only a tail that WRAP puts on the
// start keeps the job's audio until the end.
//
// Message thread: step() runs a bounded number of blocks so a UI frame stays responsive (the RENDER screen's
// progress); a missing table is built in a call of its own, which can take longer than a UI frame. Deterministic for a
// given project, samples and job. The thread that constructs the render and steps it is its plug-ins' main thread and,
// inside the engine's blocks (marked real-time), their audio thread.
#pragma once

#include "base/Limits.h"
#include "base/Result.h"
#include "edit/Command.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"

#include <span>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dsp
{
struct SampleBuffer;
}
namespace engine::voice::wave
{
struct WaveTable;
}
namespace domain::wave
{
struct Source;
}
namespace plugin::clap
{
class DsoRegistry;
}
namespace plugin::host
{
struct PluginRef;
}

namespace domain::render
{
enum class Source : std::uint8_t
{
    Pattern,
    Track,
    Arrangement,
    SongTrack
};
constexpr bool isStem(Source s) noexcept { return s == Source::Track || s == Source::SongTrack; }
constexpr bool playsSong(Source s) noexcept { return s == Source::Arrangement || s == Source::SongTrack; }
enum class Output : std::uint8_t { Main, Out34, Out56, Out78, Count };
enum class Remainder : std::uint8_t
{
    Cut,
    Wrap, // onto the start, for a pattern that loops; a song does not, so its tail stays at its end (LEAVE)
    Leave
};

// A Freeze needs the printed pass and its seam, but still plays the warm-up and measures the release.
struct PrintWindow
{
    std::int64_t first = 0, end = 0; // absolute frames, end excluded
};

struct Job
{
    Source source = Source::Pattern;
    int scene = 0, pattern = 0, track = 0; // 0-based
    int repeats = 1;                       // Pattern / Track: passes of the pattern
    Remainder remainder = Remainder::Cut;
    int bitDepth = 24;                     // 16 / 24 / 32 (= 32-bit float)
    bool normalize = false;                // REN-010: peak to −1 dBFS
    bool instrumentOnly = false;           // print the selected instrument before the channel strip
    Output output = Output::Main;          // physical stereo pair for a mix render
    int maxSteps = base::kStepsPerPattern; // BAR MODE (model/BarMode.h): the patterns play at most this many steps
    bool ignoreSceneBpm = false;           // at the project's tempo whatever the scenes' own is (SCENE BPM = IGNORE)
    std::optional<PrintWindow> printWindow; // instrument-only track with LEAVE, otherwise keep the full render
    std::string stretchBackend = "wsola"; // snapshot of STRETCH ENGINE for all jobs in a batch
};

struct Rendered
{
    std::vector<float> left, right;
    double sampleRate = 44100.0;
    std::int64_t nominalFrames = 0; // entire timeline, even when left/right hold only printWindow
    std::int64_t tailFrames = 0;    // audible release after the nominal end, independent of the captured window
    double sixteenths = 0; // the musical length (bars = sixteenths / 16)
    double bpm = 0;        // REN-021: from the bars and the nominal length
    bool cancelled = false;
    std::vector<std::string> missing; // plug-ins rendered as missing: "<where> <plug-in id>: <why>"
};

// A sample and its file-specific tempo travel together, just as on the live engine.
struct RenderSample
{
    RenderSample(const dsp::SampleBuffer* b, float sourceBpm = 0.0f) : buffer(b), bpm(sourceBpm) {}
    const dsp::SampleBuffer* buffer;
    float bpm;
};
using SampleLookup = std::function<RenderSample(int scene, int track)>;

// The tracks of the job whose audio is a sample's (or a Freeze's): the lookup has to have it when the render is made,
// and one it does not have is silent in the file.
struct SampleTrack
{
    int scene = 0, track = 0; // 0-based
    bool heard = true;        // a step of the job plays it: without its sample something is missing in the file
    friend bool operator== (const SampleTrack&, const SampleTrack&) = default;
};
std::vector<SampleTrack> sampleTracksOf(const model::Project&, const Job&);
// The job's length without a tail, in frames at the engine's rate.
std::int64_t nominalFrames(const model::Project&, const Job&);
// The tracks with something on them in any scene the song plays (bit t = track t): a sample, or a type that needs none.
std::uint16_t songTracks(const model::Project&) noexcept;

// What the render needs to host the job's CLAP plug-ins (app/PluginHost::forRender). Without a registry every PLUGIN
// slot renders as missing: a PLUGIN track silent, an insert or MASTER slot passing its input, a SEND slot silent. The
// lookups are called while the render is constructed, never later.
struct Plugins
{
    plugin::clap::DsoRegistry* registry = nullptr; // the live host's (one init per library); outlives the render
    std::function<base::Result<std::string>(const plugin::host::PluginRef&)> binary;       // the file to load
    std::function<base::Result<std::vector<std::byte>>(const std::string& stateId)> state; // a state's bytes
};

// The TIME STRETCH WAVE table the live host has already built from a source, null when it has none
// (app/WaveTables::find). A table never changes, so the render plays the same one. Called while the render is
// constructed, never later.
using WaveLookup = std::function<std::shared_ptr<const engine::voice::wave::WaveTable>(const wave::Source&)>;

// The same rounded, bounded BPM the pattern transport plays, for both the print and its loop metadata.
double printTempo(const model::Project& project, int scene, bool ignoreSceneBpm = false) noexcept;

// Takes the job's frames in order while they are made; Rendered then holds none. False ends the job as cancelled.
using Sink = std::function<bool(std::vector<float> left, std::vector<float> right)>;

class OfflineRender
{
public:
    static constexpr double kMaxSeconds = 30.0 * 60.0; // an arrangement that never stops (looping rows) ends here
    static constexpr double kMaxTailSeconds = 10.0;

    OfflineRender(const model::Project&, const Job&, const SampleLookup& samples, const Plugins& plugins = {},
                  const WaveLookup& waves = {}, Sink sink = {});
    ~OfflineRender();
    OfflineRender(const OfflineRender&) = delete;
    OfflineRender& operator= (const OfflineRender&) = delete;

    // Runs up to `blocks` engine blocks, or first builds the next missing WAVE table; false once the render is
    // complete (or cancelled): the engine, its plug-ins and its tables are released then.
    bool step(int blocks);
    void cancel() noexcept { cancelled_ = true; }
    bool done() const noexcept { return done_; }
    float fraction() const noexcept;
    int waveTables() const noexcept; // WAVE tables still to build (tests)
    // The result (once done()).
    Rendered take();

private:
    struct Rig;
    void listWaves(const model::Project& project, const SampleLookup& samples, const WaveLookup& live);
    void buildWave();
    void hostPlugins(const model::Project& project, const Plugins& plugins);
    void finish();
    bool deliver();

    std::unique_ptr<Rig> rig_;
    Sink sink_;
    std::int64_t sent_ = 0; // the frames sink_ has: out_ holds those after them
    Job job_;
    Rendered out_;
    std::int64_t nominal_ = 0; // 0 = until the transport stops (a song)
    std::int64_t frames_ = 0;
    bool started_ = false, tail_ = false, done_ = false, cancelled_ = false;
    int settle_ = 0;
};

// Encodes the render as RIFF WAVE (16 / 24-bit PCM or 32-bit float; stereo) after normalising it when asked; `peakDb`
// is the peak of what was to be written, after normalising: over 0 dBFS an integer file is clipped by that much (32-bit
// float keeps it). Pure.
std::vector<std::byte> encodeWav(std::span<const float> left, std::span<const float> right, double sampleRate,
                                 int bitDepth, bool normalize, double& peakDb); // right empty: mono
std::vector<std::byte> encodeWav(const Rendered&, int bitDepth, bool normalize, double& peakDb);
// What stands before the samples in such a file.
std::vector<std::byte> wavHeader(std::size_t frames, unsigned channels, double sampleRate, int bitDepth);
// Each unique print includes a millisecond before its downbeat. The writer consumes these buffers in order.
inline constexpr std::size_t kPrintSeamFrames = static_cast<std::size_t>(base::kEngineRate / 1000);
base::Result<std::vector<std::byte>> encodePrintWav(std::vector<Rendered> passes);
// The same file, byte for byte, written while its audio is made, so that its length takes no memory. It has its name once
// it is whole and on the medium (services::store::StagedFile); one that is not committed is removed. NORMALIZE needs the
// loudest sample first: the file is written as 32-bit float and then scaled in place.
class WavStream
{
public:
    WavStream(const std::filesystem::path& file, int bitDepth, bool normalize); // makes the folder and the staged file
    bool add(std::span<const float> left, std::span<const float> right);        // stereo; false once the disk refused
    bool settle(); // after the last frame: scales the next piece of the file; false when there is nothing (more) to do
    float settled() const noexcept; // 0…1 of settle()'s work
    // The rest of settle(), the header, and all of it on the medium.
    base::Result<void> seal(double sampleRate);
    // Sealed if it is not yet, and under its name (in the folder it was opened in).
    base::Result<void> commit(const std::filesystem::path& file, double sampleRate, double& peakDb);
    const std::optional<base::Error>& error() const noexcept { return error_; } // the first refusal

    // The bytes of a file of `frames`, and the room it takes on the disk until it is committed.
    static std::uint64_t bytesFor(std::int64_t frames, int bitDepth) noexcept;
    static std::uint64_t roomFor(std::int64_t frames, int bitDepth, bool normalize) noexcept;

private:
    bool check(const base::Result<void>& r);
    double gain() const noexcept;

    int bitDepth_;
    bool normalize_;
    std::optional<services::store::StagedFile> staged_;
    std::optional<base::Error> error_;
    std::int64_t frames_ = 0, scaled_ = 0;
    float peak_ = 0;
    bool sealed_ = false;
    std::vector<std::byte> bytes_; // the piece on its way
};
// REN-003 names in `dir`: "<project>_<scene>_<pattern>_<n>.wav" (1-based, stems add "_T<track>"), the song
// "<project>_ARR_<n>.wav", a track of it "<project>_ARR_T<track>_<n>.wav"; n = the first free number from 1.
std::filesystem::path fileFor(const std::filesystem::path& dir, std::string_view project, const Job&);

// REN-004 TO TRACK: the tracks of `scene` a rendered file may go to — SAMPLE tracks without a sample that nothing
// plays: no steps in any pattern, no GENERATE. Steps on a track without a sample have a use, they cut its CHOKE GROUP
// off. With the file on that track they would play it into the song, and into every later render of the song.
std::vector<int> freeTracks(const model::Project&, int scene);
// The pool gains `refs` (an id it already lists is reused) and the free tracks of `scene` play them in that order,
// one undo step ("RENDER TO TRACK"); null when `refs` is empty or there are fewer free tracks than refs.
std::unique_ptr<edit::Command> placeOnTracks(const model::Project&, int scene, const std::vector<model::SampleRef>& refs);
} // namespace domain::render
