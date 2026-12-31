// The sample pool (LIB-030/031, plan §5.4 "sample memory"; ported from v1 services/library/SamplePool without JUCE):
// every sample of the open project decoded into RAM once per engine rate, shared by every track that uses it, keyed
// by content (dsp::SampleBuffer::contentId, the XXH64 of the PCM data and both rates): the same file on 16 tracks —
// or two files with the same audio — is resident once.
//
// References (SampleBuffer::refs): whoever holds a SampleHandle holds one (the document's track slots, TrackSamples),
// the engine one per installed slot and per sounding voice. The pool itself holds none: a buffer nobody references
// stays cached (undo, preview → load and re-loads are instant) until the cached bytes exceed Config::cacheBytes or
// room is needed for a new one; collect() frees the oldest first. Freeing happens here, on the message thread — never
// on the audio thread, whose release() only decrements and bumps dsp::zeroReleaseCount().
//
// Memory meter = residentBytes() / limitBytes() (any thread). A sample that does not fit even after evicting every
// unreferenced buffer is refused with "Not enough memory for this sample".
// Reload (LIB-031): reloadIfChanged() compares mtime + size, re-decodes on a change and, when the audio differs,
// calls onReplaced(old, new) so every holder of `old` can move to `new`; `old` is freed once released.
//
// Message thread API; decoding, hashing and the waveform overview run on Workers.
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/AudioFile.h"
#include "services/library/LongSamples.h"
#include "services/library/Workers.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::library
{
// One retained reference to a buffer (released on destruction). Movable; copy = retain.
class SampleHandle
{
public:
    SampleHandle() noexcept = default;
    static SampleHandle retain(const dsp::SampleBuffer* b) noexcept
    {
        dsp::retain(b);
        return SampleHandle(b);
    }
    ~SampleHandle() { dsp::release(b_); }
    SampleHandle(const SampleHandle& o) noexcept : b_(o.b_) { dsp::retain(b_); }
    SampleHandle(SampleHandle&& o) noexcept : b_(std::exchange(o.b_, nullptr)) {}
    SampleHandle& operator= (SampleHandle o) noexcept
    {
        std::swap(b_, o.b_);
        return *this;
    }
    const dsp::SampleBuffer* get() const noexcept { return b_; }
    const dsp::SampleBuffer* operator->() const noexcept { return b_; }
    explicit operator bool() const noexcept { return b_ != nullptr; }
    void reset() noexcept { SampleHandle().swap(*this); }
    void swap(SampleHandle& o) noexcept { std::swap(b_, o.b_); }
    friend bool operator== (const SampleHandle& a, const SampleHandle& b) noexcept { return a.b_ == b.b_; }

private:
    explicit SampleHandle(const dsp::SampleBuffer* b) noexcept : b_(b) {}
    const dsp::SampleBuffer* b_ = nullptr;
};

// Tempo belongs to the file. Different files may share decoded audio but have different sidecars.
struct SidecarTempo
{
    double bpm = 0, bars = 0;
    friend bool operator== (const SidecarTempo&, const SidecarTempo&) = default;
};

// What tells a file from another one of its name without reading either.
struct FileStamp
{
    std::filesystem::file_time_type modified {};
    std::int64_t size = 0;
    static std::optional<FileStamp> of(const std::filesystem::path& file);
    // FAT keeps the time in steps of two seconds, and a file just written has the exact one until it is read again.
    bool same(const FileStamp& other) const noexcept;
};

struct LoadInfo
{
    std::filesystem::path file;
    std::string contentId; // "sha256:<hex>" of the file (a new SampleRef's id) when asked for, else ""
    AudioFileInfo source {};
    std::vector<std::string> notes; // decode notes (mixdown, resampling, truncation, long-sample warning)
    bool resampled = false, mixedDown = false, truncated = false, longSample = false;
    std::optional<std::int64_t> loopStart, loopEnd; // the file's loop, engine-rate frames
    double sidecarBpm = 0, sidecarBars = 0;         // the stock "<file>.dat" sidecar (0 = none / not set)
    bool cached = false;                            // served from RAM without decoding
};

// Min/max pyramid for waveform widgets: level 0 = kFinestBin frames per bin, each further level 4× coarser, down to one
// bin; values are the min/max over all channels of the bin, and its power: the mean square of the bin's samples over
// all channels (WAVEFORM STYLE TWO TONE's loudness band; ≈ 1/4 byte per frame in all). build(b, c) is channel c's alone.
// Of a sample that plays from the drive, level 0 is as coarse as it takes to keep to kMostBins: 4 MB however long it is.
struct Overview
{
    static constexpr std::int64_t kFinestBin = 64;
    static constexpr std::int64_t kMostBins = std::int64_t {1} << 18;
    struct Level
    {
        std::int64_t framesPerBin = 0;
        std::vector<float> min, max;
        std::vector<float> power;
    };
    std::vector<Level> levels;
    static Overview build(const dsp::SampleBuffer&, int channel = -1); // −1 = every channel
    std::size_t bytes() const noexcept;
};

class SamplePool
{
public:
    using RequestId = std::uint64_t;
    // On the message thread. The handle is the receiver's own reference (drop it and the buffer becomes cached).
    using Done = std::function<void(base::Result<SampleHandle>, const LoadInfo&)>;
    static constexpr const char* kNotFound = "Sample file not found";

    struct Config
    {
        std::int64_t limitBytes = defaultLimitBytes();
        std::int64_t cacheBytes = 64ll << 20; // unreferenced buffers kept for undo / preview / re-loads
        std::int64_t keepSystemBytes = defaultKeepSystemBytes(); // OS headroom reserve on 32-bit SP-16
        LongSamples* longSamples = nullptr;   // plays the samples that are too long to load from the drive
        // Unreferenced samples that play from the drive: the length of the files kept open. They count little above.
        std::int64_t cacheOpenBytes = sizeof(void*) < 8 ? (256ll << 20) : (4ll << 30);
    };
    // 512 MB on a 32-bit build (the unit), 4 GB elsewhere.
    static std::int64_t defaultLimitBytes() noexcept;
    // 96 MB reserve on a 32-bit build (the unit), 0 elsewhere (tests may override explicitly).
    static std::int64_t defaultKeepSystemBytes() noexcept;

    struct Request
    {
        std::filesystem::path file;
        double engineRate = 44100;
        bool needContentId = false; // also hash the file (LoadInfo::contentId) — for a new SampleRef
        bool fresh = false; // what is resident will not do when the file has changed: another stick can be in its place
    };

    SamplePool(Workers&, Config);
    explicit SamplePool(Workers& w) : SamplePool(w, Config {}) {}
    ~SamplePool(); // frees every unreferenced buffer; one still referenced is left to its holders (the engine owner
                   // releases its references before the pool goes)
    SamplePool(const SamplePool&) = delete;
    SamplePool& operator= (const SamplePool&) = delete;

    // Decodes (or finds) a file at an engine rate. `done` runs exactly once (also on cancel), never inside request().
    RequestId request(Request, Done);
    // Drops one request: its `done` gets kCancelled now; the decode itself stops when nobody else waits for it.
    void cancel(RequestId);
    // 0…1 of the decode serving the request (1 once delivered or unknown).
    float progress(RequestId) const;

    std::int64_t residentBytes() const noexcept { return resident_.load(std::memory_order_relaxed); }
    std::int64_t inFlightBytes() const noexcept { return inFlightBytes_->load(std::memory_order_relaxed); }
    std::int64_t limitBytes() const noexcept { return config_.limitBytes; }
    std::int64_t cachedBytes() const; // unreferenced (evictable) bytes
    std::int64_t availableBytes() const; // for new buffers (pool cap, in-flight, streamed held, and OS memory)
    void setConfig(Config c) noexcept { config_ = c; }

    // Move cached aliases for every rate without replacing the decoded audio. Empty target drops the alias.
    void moved(const std::filesystem::path& source, const std::filesystem::path& target);
    // `target` is a copy of `source`: what is loaded of the one is the other's too.
    void copied(const std::filesystem::path& source, const std::filesystem::path& target);
    void reloadIfChanged(const std::filesystem::path& file);
    void reloadAllIfChanged();
    // (old, new): a reload changed the audio of a file; every holder of `old` should move to `new`.
    std::function<void(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer)> onReplaced;

    const Overview& overview(const dsp::SampleBuffer*) const;
    // Channel c's own pyramid (0 left, 1 right) of a stereo buffer, for a view that draws the channels apart (LIVE
    // SAMPLING's waveform): null until built. The first ask builds both on a worker (holding the buffer); they stay
    // with the buffer. Null for a mono or unknown buffer.
    const Overview* channelOverview(const dsp::SampleBuffer*, int channel);
    const dsp::SampleBuffer* find(const std::filesystem::path& file, double engineRate) const;
    SidecarTempo tempo(const std::filesystem::path& file, double engineRate) const;
    // The file as it was when `buffer` was loaded from it. Nothing: `buffer` is not what the file last gave.
    std::optional<FileStamp> stamp(const std::filesystem::path& file, double engineRate, const dsp::SampleBuffer* buffer) const;
    bool uses(const std::filesystem::path& file) const; // referenced at any rate (BROWSE refuses to move it)

    // Frees unreferenced buffers above the cache budget (oldest first) and replaced ones; call once per frame (cheap
    // when no reference reached zero since the last call). Returns the number freed. Also gives the loads that found too
    // many long samples open their next try.
    std::size_t collect();
    // Frees every unreferenced buffer now (an engine-rate change, a project close).
    std::size_t purge();
    std::size_t bufferCount() const noexcept { return buffers_.size(); }
    std::size_t pendingCount() const noexcept { return inFlight_.size(); }
    // A worker is reading a file under this mount. A cached result awaiting delivery does not count.
    bool loadingFrom(std::string_view root) const noexcept;

private:
    struct Job;
    using Key = std::pair<std::string, std::int64_t>; // normalised path, engine rate in mHz
    struct FileEntry
    {
        const dsp::SampleBuffer* buffer = nullptr;
        std::filesystem::file_time_type modified {};
        std::int64_t size = 0;
        LoadInfo info;
    };
    struct BufferEntry
    {
        std::size_t bytes = 0;
        std::uint64_t lastUse = 0;
        bool replaced = false;
        std::shared_ptr<const Overview> overview;
        std::shared_ptr<const std::array<Overview, 2>> channels; // channelOverview's, once built
        bool channelsBuilding = false;
    };
    struct Waiter
    {
        RequestId id = 0;
        Done done;
        bool needContentId = false;
    };
    struct Flight
    {
        std::vector<Waiter> waiters;
        std::shared_ptr<Job> job;
    };

    static Key keyOf(const std::filesystem::path&, double rate);
    void enqueue(RequestId, const Request&, Done);
    void start(const Key&, const Request&, bool reload, bool idOnly, bool loadAnyway = false);
    void finish(const Key&, Job&);
    void deliver(const dsp::SampleBuffer*, const LoadInfo&, std::vector<Waiter>&, double rate);
    void later(std::function<void()>);
    bool makeRoom(std::size_t bytes);
    void freeBuffer(const dsp::SampleBuffer*);
    enum class Which
    {
        Any,
        Streamed // plays from the drive
    };
    const dsp::SampleBuffer* oldestUnreferenced(Which = Which::Any) const;
    void retryWaiting();

    Workers& workers_;
    Config config_;
    std::map<Key, FileEntry> files_;
    std::map<const dsp::SampleBuffer*, BufferEntry> buffers_;
    std::map<std::uint64_t, const dsp::SampleBuffer*> byContent_;
    std::map<Key, Flight> inFlight_;
    std::map<RequestId, Key> requests_; // waiting requests → their flight
    std::atomic<std::int64_t> resident_ {0};
    std::shared_ptr<std::atomic<std::int64_t>> inFlightBytes_ = std::make_shared<std::atomic<std::int64_t>>(0);
    std::uint64_t useClock_ = 0, lastZeroCount_ = ~std::uint64_t {0};
    int waitedFrames_ = 0; // retryWaiting
    RequestId nextId_ = 1;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
