// The capture ring and the sampler's status (ported from v1 core/util/sampling/CaptureHub.h), shared by the engine
// (one writer: the audio thread, engine/taps/SamplingStage) and the sampling services (readers: the recorder thread,
// the take builder's workers, the message thread; services/sampling). It lives in base because both halves include it
// and neither may include the other (tools/lint/check-deps.py).
//
// The hub is created by the services' sampling session (message thread: it allocates the ring) and handed to the
// engine through the bridge's ObjectSwap. Lifetime: an intrusive count (the session holds one reference, the installed
// slot one); the last release() deletes it, never on the audio thread (the swap's retire path runs on the message
// thread).
//
//   CaptureRing   float planar stereo, `capacity` frames, written once per engine block by the audio thread, read by
//                 absolute frame index ("frames written since allocate()"). head() is the release-published write
//                 position; read(from, n) copies [from, from + n) and re-validates the head afterwards (seqlock style):
//                 false when any of it was or may have been overwritten meanwhile (the writer may be one unpublished
//                 write of kMaxWrite frames ahead), or is not written yet.
//   CaptureStatus the sampler's state for the services and the UI: relaxed / release atomics, 32- or 64-bit (lock-free
//                 on the Cortex-A9: ldrexd/strexd, no libatomic). A take is published as {seq, start, end}: the audio
//                 thread writes start / end before it stores the state with release; readers load the state with
//                 acquire.
//   LiveLaneStatus one track's live take (LIVE SAMPLING): each track has its own (CaptureStatus::lane), so takes on
//                 several tracks record, finish and loop at the same time.
//   FinishedTake  the finished live takes, kept apart from the live state so that arming the next take (REC again
//                 before this one is built, in its trailing beat) cannot lose it: the last kFinishedSlots of them, in
//                 slots taken in turn, so takes that finish between two of the reader's frames are all there. Each
//                 slot is a seqlock: writeFinished() (the audio thread, the one writer) makes the slot's count odd
//                 while it writes; readFinished() returns false when it overlapped a write (the reader tries again).
#pragma once

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new> // rt-ok: allocate() runs on the message thread (std::nothrow)

namespace base::capture
{
// Sampler states (SMP-002): Standby = REC flashing (waiting for the threshold / PLAY / the quantize boundary);
// Recording = REC lit; Done = the take's end is known (the ring may still be filling up to it); Cancelled = REC left
// before the start, or the take dropped — the recorder deletes its part file.
enum class RecState : std::int32_t { Idle, Standby, Recording, Done, Cancelled };
// Live sampling (SMP-020…023): Armed = waits for the next pattern-quantize boundary; Recording; Done = the window is
// complete in the ring (end ≤ head); LoopPending = the take buffer is installed, waits for the next boundary; Looping.
enum class LiveState : std::int32_t { Idle, Armed, Recording, Done, LoopPending, Looping };
enum class OverdubState : std::int32_t { Idle, Armed, Recording, Done };

class CaptureRing
{
public:
    static constexpr int kMaxWrite = 4096; // the longest single write (frames): the validation guard of read()

    CaptureRing() = default;
    CaptureRing(const CaptureRing&) = delete;
    CaptureRing& operator= (const CaptureRing&) = delete;

    // Message thread, before the hub is handed to the engine. false = out of memory.
    bool allocate(std::int64_t frames)
    {
        if (frames <= kMaxWrite)
            frames = 2 * kMaxWrite;
        l_.reset(new (std::nothrow) float[static_cast<std::size_t>(frames)]); // rt-ok: message thread
        r_.reset(new (std::nothrow) float[static_cast<std::size_t>(frames)]); // rt-ok: message thread
        if (! l_ || ! r_)
        {
            l_.reset();
            r_.reset();
            capacity_ = 0;
            return false;
        }
        std::memset(l_.get(), 0, sizeof(float) * static_cast<std::size_t>(frames));
        std::memset(r_.get(), 0, sizeof(float) * static_cast<std::size_t>(frames));
        capacity_ = frames;
        head_.store(0, std::memory_order_relaxed);
        return true;
    }

    // Audio thread: appends `frames` (≤ kMaxWrite) frames; r null = mono (l on both sides).
    void write(const float* l, const float* r, int frames) noexcept
    {
        if (capacity_ == 0 || frames <= 0 || frames > kMaxWrite)
            return;
        const std::int64_t h = head_.load(std::memory_order_relaxed);
        const auto pos = static_cast<std::size_t>(h % capacity_);
        const auto n = static_cast<std::size_t>(frames);
        const std::size_t first = std::min(n, static_cast<std::size_t>(capacity_) - pos);
        if (r == nullptr)
            r = l;
        copyIn(l_.get(), l, pos, first, n);
        copyIn(r_.get(), r, pos, first, n);
        head_.store(h + frames, std::memory_order_release);
    }

    // Frames written since allocate() (the next write's absolute index).
    std::int64_t head() const noexcept { return head_.load(std::memory_order_acquire); }
    std::int64_t capacity() const noexcept { return capacity_; }
    // The oldest frame read() still accepts (with the guard for an unpublished write).
    std::int64_t oldest() const noexcept
    {
        const std::int64_t o = head() + kMaxWrite - capacity_;
        return o > 0 ? o : 0;
    }

    // Any thread: copies [from, from + frames) into l / r (either may be null). false = not written yet, or overwritten.
    bool read(std::int64_t from, int frames, float* l, float* r) const noexcept
    {
        if (capacity_ == 0 || frames < 0 || from < 0)
            return false;
        if (frames == 0)
            return true;
        const std::int64_t h = head();
        if (from + frames > h || from < h + kMaxWrite - capacity_)
            return false;
        const auto pos = static_cast<std::size_t>(from % capacity_);
        const auto n = static_cast<std::size_t>(frames);
        const std::size_t first = std::min(n, static_cast<std::size_t>(capacity_) - pos);
        if (l != nullptr)
            copyOut(l, l_.get(), pos, first, n);
        if (r != nullptr)
            copyOut(r, r_.get(), pos, first, n);
        std::atomic_thread_fence(std::memory_order_acquire);
        return from >= head() + kMaxWrite - capacity_; // still valid after the copy
    }

private:
    static void copyIn(float* dst, const float* src, std::size_t pos, std::size_t first, std::size_t n) noexcept
    {
        std::memcpy(dst + pos, src, sizeof(float) * first);
        if (first < n)
            std::memcpy(dst, src + first, sizeof(float) * (n - first));
    }
    static void copyOut(float* dst, const float* src, std::size_t pos, std::size_t first, std::size_t n) noexcept
    {
        std::memcpy(dst, src + pos, sizeof(float) * first);
        if (first < n)
            std::memcpy(dst + first, src, sizeof(float) * (n - first));
    }

    std::unique_ptr<float[]> l_, r_;
    std::int64_t capacity_ = 0;
    alignas(64) std::atomic<std::int64_t> head_ {0};
};

struct FinishedTake
{
    std::uint32_t seq = 0;               // the take's liveSeq (0 = none yet)
    std::int64_t start = -1, length = 0; // ring window (latency compensated, no nudge; start may be < 0: RETRO)
    std::int32_t margin = 0;             // one beat at the take's tempo (frames)
    std::int32_t track = 0, scene = 0;
    std::int32_t channels = 2;           // the take's input: 1 = mono (one channel of the ring, `side`), 2 = stereo
    std::int64_t sourceStart = 0;        // first frame of the current uninterrupted SOURCE
    std::int32_t nudge = 0;              // audible window at completion, even if another take is armed
    float bpm = 0.0f;                    // the take's tempo (its bars' at the start): the sample's BPM, its name's
    float beats = 0.0f;                  // the beats it ran for (REC LENGTH, or whole ones to a stop on the grid);
                                         // 0 = ended off the grid (its name)
    std::int32_t side = 0;               // a mono take's ring channel: 0 = left, 1 = right (model::input::sideOf)
};
inline constexpr int kFinishedSlots = 16; // every track's take can finish between two of the reader's frames

inline constexpr int kLiveTrackCycle = 9; // REC LENGTH enum, appended after MANUAL

enum class LiveStart : int { Follow, Free, Beat, Bar, Bar1 }; // Bar1 through kLiveLastStart select a numbered bar
inline constexpr int kLiveLastStart = static_cast<int>(LiveStart::Bar1) + base::kBarsPerPattern - 1;

struct LiveWindow
{
    static constexpr std::int64_t kMissingBar = -2; // REC START targets a bar that the playing pattern does not have
    std::atomic<std::int64_t> at {-1}, length {0};
    std::atomic<bool> completed {false};
    std::atomic<float> bars {0.0f};
};

// One track's live take (engine/taps/LiveSampler, one per track). The state, window and loop of the take recording or
// last recorded on the track, and its OVERDUB.
struct LiveLaneStatus
{
    LiveWindow next; // the next window for an armed take, or a track-specific cycle preview
    std::atomic<std::uint32_t> liveSeq {0};          // the take's liveSeq (CaptureStatus::lastLiveSeq when it started)
    std::atomic<std::int32_t> liveState {0};         // LiveState
    std::atomic<std::uint32_t> liveArmAck {0};       // the id of the last LIVE ARM of this track the engine processed,
                                                     // taken or refused (stored after the state: read it first)
    std::atomic<std::int64_t> liveStart {-1};        // ring frame of the take window (latency compensated, no nudge)
    std::atomic<std::int64_t> liveLength {0};        // frames (exactly the record length)
    std::atomic<std::int32_t> liveTrack {0}, liveScene {0};
    std::atomic<std::int32_t> liveNudge {0};         // frames, clamped to ±liveMargin (SMP-024)
    std::atomic<std::int32_t> liveMargin {0};        // one beat at the take's tempo (frames)
    std::atomic<std::int32_t> liveInput {0};         // the take's input code (model/InputCodes.h)
    std::atomic<std::int32_t> liveStopping {0};      // 1: ended by hand, it records on to its PATTERN QUANTIZE boundary
    std::atomic<float> liveBpm {120.0f};
    std::atomic<std::int32_t> liveStretched {0}; // 1: the loop plays at another tempo than the take's (TIME
                                                 // STRETCH); OVERDUB waits until it is back
    std::atomic<float> liveBars {1.0f};              // the record length in bars (1/4 … 8, or MANUAL's measure)
    std::atomic<std::int64_t> loopStartFrame {-1};   // ring frame (transport) of the last loop-after-rec trigger
    std::atomic<std::int32_t> overdubState {0};
    std::atomic<std::uint32_t> overdubSeq {0};
    std::atomic<std::int64_t> overdubStart {-1};
    std::atomic<std::int32_t> overdubNudge {0};
    std::atomic<std::int32_t> overdubChannels {2};   // as FinishedTake channels / side: the input it recorded
    std::atomic<std::int32_t> overdubSide {0};
};

struct CaptureStatus
{
    // ---- sampling (SMP-001…005) ----
    std::atomic<std::uint32_t> takeSeq {0};          // +1 at every REC press that enters standby
    std::atomic<std::int32_t> state {0};             // RecState
    std::atomic<std::int64_t> takeStart {-1};        // ring frame of the take's first frame (−1 = not started)
    std::atomic<std::int64_t> takeEnd {-1};          // exclusive end (−1 = still open)
    std::atomic<std::int32_t> takeChannels {2};      // 1 = mono source (LINE IN L or R), 2 = stereo
    std::atomic<std::int32_t> takeSide {0};          // a mono take's ring channel: 0 = left, 1 = right
    std::atomic<std::int32_t> takeTrack {0};         // the target track
    std::atomic<std::int32_t> takeScene {0};
    std::atomic<float> takeBpm {120.0f};             // the sequencer BPM at the start (SMP-007; barTempo())
    std::atomic<std::int32_t> takeBars {0};          // REC LENGTH bars (0 = OFF: not synced)
    std::atomic<std::int32_t> takeQuantize {0};      // REC QUANTIZE of the take in beats (0 = OFF)
    std::atomic<float> startInBeats {-1.0f};         // standby with REC QUANTIZE: beats to the start (−1 = stopped)
    // ---- live sampling (SMP-020…027): each track's take in its lane ----
    std::array<LiveLaneStatus, kTracks> lanes {};
    LiveLaneStatus& lane(int track) noexcept { return lanes[static_cast<std::size_t>(track & (kTracks - 1))]; }
    const LiveLaneStatus& lane(int track) const noexcept
    {
        return lanes[static_cast<std::size_t>(track & (kTracks - 1))];
    }
    std::atomic<std::uint32_t> lastLiveSeq {0};      // +1 at every take that starts recording, on any track
    std::atomic<std::int64_t> liveNextAt {-1};     // the boundary for the next take (latency compensated)
    std::atomic<std::int64_t> liveNextLength {0};    // … and the frames a take armed now records (0 = MANUAL)
    std::atomic<bool> liveNextCompleted{false};      // the short RETRO window ends at an already completed grid point
    std::atomic<float> liveNextBars {0.0f};          // … in bars (REC LENGTH, halved past the 64 s take limit)
    // ---- input meter (SMP-003): what is recorded: the input after its limiter, clip = raw input ≥ full scale;
    // RESAMPLE: the master's tap, clip = over what a 16-bit take holds ----
    // The highest peak since the UI took it (takePeaks), so that no block between two UI frames is lost.
    mutable std::atomic<float> peakL {0.0f}, peakR {0.0f};
    void addPeaks(float l, float r) noexcept // audio thread
    {
        peakL.store(std::max(l, peakL.load(std::memory_order_relaxed)), std::memory_order_relaxed);
        peakR.store(std::max(r, peakR.load(std::memory_order_relaxed)), std::memory_order_relaxed);
    }
    std::array<float, 2> takePeaks() const noexcept // UI thread; one taken while a block adds its own shows twice
    {
        return {peakL.exchange(0.0f, std::memory_order_relaxed), peakR.exchange(0.0f, std::memory_order_relaxed)};
    }
    std::atomic<std::uint32_t> clips {0};            // blocks with a clipped input since the hub was installed
    std::atomic<std::int32_t> latency {0};           // what the ring's source lags the transport (frames)
    std::atomic<std::int32_t> ringChannels {2};      // 1 = the ring holds a mono source on both sides (SAMPLING/EDIT;
                                                     // LIVE SAMPLING's ring holds the source's whole pair)
    std::atomic<std::uint64_t> blocks {0};           // engine blocks captured (liveness)
    // The ring is continuous even across SOURCE changes. Each take remembers the first valid frame. Retain
    // recent changes too, since another source can start during the trailing beat kept for NUDGE.
    std::atomic<std::int64_t> sourceStart {0};
    std::array<std::atomic<std::int64_t>, 16> sourceChanges {};
    unsigned changeIndex = 0; // writer only

    void changeSource(std::int64_t head) noexcept
    {
        sourceChanges[changeIndex++ % sourceChanges.size()].store(head, std::memory_order_relaxed);
        sourceStart.store(head, std::memory_order_release);
    }

    // Reader, after the trailing beat has been written. The source was locked until the take ended.
    // If even the change history wrapped, omit the uncertain tail and preserve the entire recorded window.
    std::int64_t validUntil(const FinishedTake& take) const noexcept
    {
        const auto end = take.start + take.length;
        auto limit = end + take.margin;
        const auto latest = sourceStart.load(std::memory_order_acquire);
        if (latest == take.sourceStart)
            return limit;
        bool found = false;
        for (const auto& change : sourceChanges)
        {
            const auto frame = change.load(std::memory_order_relaxed);
            if (frame > latest)
                return end; // a concurrent SOURCE change could have wrapped the history during this scan
            found |= frame == take.sourceStart;
            if (frame > take.sourceStart)
                limit = std::min(limit, frame);
        }
        return found ? limit : end;
    }

    // ---- the finished live takes (FinishedTake; read and write them through the two functions below) ----
    struct FinishedSlot
    {
        std::atomic<std::uint32_t> writes {0}; // odd while the audio thread writes the slot
        std::atomic<std::uint32_t> seq {0};
        std::atomic<std::int64_t> start {-1}, length {0};
        std::atomic<std::int32_t> margin {0}, track {0}, scene {0}, channels {2}, side {0}, nudge {0};
        std::atomic<std::int64_t> sourceStart {0};
        std::atomic<float> bpm {0.0f}, beats {0.0f};
    };
    std::array<FinishedSlot, kFinishedSlots> finished {};
    std::atomic<std::uint32_t> finishedCount {0}; // records written; the next goes to slot finishedCount % slots

    // The audio thread (the one writer), when a live take is complete: the slot after the last one written.
    void writeFinished(const FinishedTake& t) noexcept
    {
        constexpr auto rx = std::memory_order_relaxed;
        const auto n = finishedCount.load(rx);
        auto& f = finished[n % kFinishedSlots];
        const auto w = f.writes.load(rx);
        f.writes.store(w + 1, rx);
        std::atomic_thread_fence(std::memory_order_release);
        f.seq.store(t.seq, rx);
        f.start.store(t.start, rx);
        f.length.store(t.length, rx);
        f.margin.store(t.margin, rx);
        f.track.store(t.track, rx);
        f.scene.store(t.scene, rx);
        f.channels.store(t.channels, rx);
        f.side.store(t.side, rx);
        f.sourceStart.store(t.sourceStart, rx);
        f.nudge.store(t.nudge, rx);
        f.bpm.store(t.bpm, rx);
        f.beats.store(t.beats, rx);
        f.writes.store(w + 2, std::memory_order_release);
        finishedCount.store(n + 1, std::memory_order_release);
    }
    // Any thread: slot `slot` (0 … kFinishedSlots − 1) whole, or false when a write overlapped the read. seq 0 =
    // never written.
    bool readFinished(int slot, FinishedTake& t) const noexcept
    {
        constexpr auto rx = std::memory_order_relaxed;
        const auto& f = finished[static_cast<std::size_t>(slot) % kFinishedSlots];
        const auto w = f.writes.load(std::memory_order_acquire);
        if ((w & 1u) != 0)
            return false;
        t.seq = f.seq.load(rx);
        t.start = f.start.load(rx);
        t.length = f.length.load(rx);
        t.margin = f.margin.load(rx);
        t.track = f.track.load(rx);
        t.scene = f.scene.load(rx);
        t.channels = f.channels.load(rx);
        t.side = f.side.load(rx);
        t.sourceStart = f.sourceStart.load(rx);
        t.nudge = f.nudge.load(rx);
        t.bpm = f.bpm.load(rx);
        t.beats = f.beats.load(rx);
        std::atomic_thread_fence(std::memory_order_acquire);
        return f.writes.load(rx) == w;
    }
};
static_assert(std::atomic<std::int64_t>::is_always_lock_free && std::atomic<float>::is_always_lock_free,
              "the capture status must not need libatomic");

struct CaptureHub
{
    CaptureRing ring;
    CaptureStatus status;
    double sampleRate = 44100.0;
    mutable std::atomic<std::uint32_t> refs {1}; // the creator's reference

    void retain() const noexcept { refs.fetch_add(1, std::memory_order_relaxed); }
    // Non-real-time threads only: the last release deletes the hub.
    void release() const noexcept
    {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this; // rt-ok: never on the audio thread (the swap's retire path runs on the message thread)
    }
};

// The swap's destroy function (message thread): gives back the engine's reference.
inline void releaseCaptureHub(const void* hub) noexcept
{
    if (hub != nullptr)
        static_cast<const CaptureHub*>(hub)->release();
}
} // namespace base::capture
