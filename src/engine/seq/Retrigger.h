// Ratchets (SEQ-030, OQ-09; ported from v1 engine/sequencer/perf/Retrigger): a sequencer step with RETRIGGER CNT
// n ≥ 2 re-fires its sound n − 1 more times, RETRIGGER SPD apart.
//
//   timing     repeat k (1 … n − 1) of a step at integer frame t0 fires at frame t0 + round(k · f · stepSamples)
//              (round half up, computed as k · stepSamples / divisor):
//              f = the speed's step fraction (base::retrig::kRates),
//              stepSamples = the unswung step length at the step's tempo (15 · rate / BPM), t0 = the step's swung and
//              offset frame as the sequencer emitted it. Rounded per repeat from t0 (no accumulated drift). The
//              tempo and swing are latched when the step fires. With RETRIGGER SWING on, odd repeats are delayed
//              by the swing fraction of one repeat interval. Triplet rates and explicitly shaped rolls keep their timing.
//   events     each repeat is a NoteEvent of the step's kind (On: envelope + sample restart; Half: envelope only,
//              OQ-09 "ratchets follow the step's kind"), source Retrigger, the step's velocity and note offset. The
//              step's locks are copied into this scheduler (the pattern object may be retired while repeats are still
//              pending, threading.md): each repeat sounds with the step's locked values, and SEQ-021's revert happens
//              at the track's next step, not at the first repeat — "locks are not re-applied" as a new step would.
//              The amp envelope answers source Retrigger by ENV-007 (AmpEnvelopeBank): an On repeat restarts it, as
//              a FULL step does, and a Half one with the envelope's RETRIGGER on (2000 MODE: so do both).
//   gate       (new in v2) a step of a gated track (the sequencer's LENGTH) arms its repeats with that gate: every
//              repeat carries a new noteId and is paired with an Off min(gate, repeat interval) later (the sink's
//              scheduleOff: the sequencer's pending-Off heap), so a ratchet never overlaps itself on one key.
//   pending    fixed per-track state (one start frame + an index per track): nothing
//              allocates. A new step of the track (onStep), cancel(track) (choke, panic) and cancelAll() (STOP) drop
//              what is pending.
//   carry on   a FULL's repeats go on past the track's HALF and PARAM steps, as measured on stock 1.60 (carryOn): the
//              step sets the number of repeats still to come to its own count, from the next one on they have its
//              locks and its speed, and that next one keeps its time. A repeat due on the step itself is the first of
//              them, the run's last one included; once a run is over, such a step does not start it again. Runs with a
//              gate (notes) and shaped rolls do not carry on: a HALF ends them and a PARAM leaves them alone.
//   latches    a switch to another pattern ends LATCH there (Engine): endLatchesAt makes the repeats from that frame
//              on, of steps before it, play without the given slots' LATCH (or GLIDE) locks, so those slots are back
//              on their own values as after a step without the ratchet; each step keeps the first switch after it.
//   clock      a 64-bit frame counter advanced by endBlock(); emitUntil / emitBlock are relative to the current block.
//
// Real-time: every member is noexcept and allocation-free; no virtual call (the sink is a template: the perf stage's
// router adapter, or a test's recorder).
#pragma once

#include "base/RetriggerRates.h"
#include "engine/Block.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/OwnNotes.h"
#include "model/Enums.h"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>

namespace engine::seq
{
// Where the scheduler sends its repeats: the router (push, newNoteId) and the sequencer's pending Offs (scheduleOff,
// absolute frame; dry = the step's NoteEvent::dry, which its repeats and their Offs keep).
template <class S>
concept RepeatSink = requires(S& s, const notes::NoteEvent& e, int track, std::int32_t id, std::int64_t at, bool dry) {
    { s.push(e) } -> std::convertible_to<bool>;
    { s.newNoteId() } -> std::convertible_to<std::int32_t>;
    s.scheduleOff(track, id, at, dry);
};

struct RetrigSpec
{
    std::uint8_t count = 1;      // 1–16 (1 = a single trigger, no repeat)
    std::uint8_t speedIndex = 2; // index in base::retrig::kRates
};

constexpr int kRetrigSpeeds = base::retrig::kCount;
constexpr int kMaxRetrigCount = 16;  // lint-ok: RETRIGGER CNT 1–16
constexpr std::uint8_t kDefaultRetrigSpeed = 2; // 1/4 step (SEQ-030, M p.40)
constexpr int kLockSlotRetrigCount = static_cast<int>(model::LockSlot::RetriggerCount);
constexpr int kLockSlotRetrigSpeed = static_cast<int>(model::LockSlot::RetriggerSpeed);
constexpr int kRetrigLockSlots = model::kLockSlotCount;

// The speed index's interval as 1/divisor step, and as a fraction. Repeat offsets are computed as k · stepSamples / divisor — one correctly rounded division of exact
// operands — so a repeat that falls exactly on half a frame (e.g. 1/6 of 2205 frames) always rounds up.
constexpr double retrigDivisor(int speedIndex) noexcept { return base::retrig::divisor(speedIndex); }
constexpr double retrigFraction(int speedIndex) noexcept { return 1.0 / retrigDivisor(speedIndex); }
// The unswung step length in frames at `bpm` (a step = 1/16 note = 0.25 PPQ).
constexpr double stepSamplesAt(double sampleRate, double bpm) noexcept
{
    return bpm > 0.0 ? 15.0 * sampleRate / bpm : 15.0 * sampleRate / 120.0;
}

class RetriggerScheduler
{
public:
    static constexpr int kTracks = engine::kTracks;
    static constexpr int kMaxRepeats = kMaxRetrigCount - 1;

    // Drops everything pending and restarts the clock, at another scheduler's to run beside it (message thread or audio
    // thread).
    void reset(std::int64_t clock = 0) noexcept
    {
        cancelAll();
        blockStart_ = clock;
        unlatchAt_ = kNever;
    }

    // A step of `track` at `offsetInBlock` of the current block: cancels the track's pending repeats and, with a
    // count ≥ 2, schedules the new ones. The short form: an On step without locks or gate.
    void onStep(int track, int offsetInBlock, std::uint8_t velocity, RetrigSpec spec, double stepSamples) noexcept
    {
        notes::NoteEvent e {};
        e.track = static_cast<std::uint8_t>(track & kTrackMask);
        e.velocity = velocity;
        e.kind = notes::NoteKind::On;
        e.source = notes::NoteSource::Sequencer;
        e.frame = static_cast<std::uint8_t>(offsetInBlock < 0 ? 0 : (offsetInBlock > kBlockFrames - 1 ? kBlockFrames - 1 : offsetInBlock));
        e.locks = nullptr;
        onStep(e, spec, stepSamples, 0);
    }
    // The sequencer's step event itself (kind, velocity, note offset, frame; its locks are copied). gateFrames > 0:
    // the track is gated (each repeat gets a noteId and an Off). Returns the absolute frame of the first repeat, or −1
    // when nothing was scheduled.
    std::int64_t onStep(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples, std::int64_t gateFrames,
                        double swing = 0.0) noexcept;

    bool shaped(int track) const noexcept { return pending_[static_cast<std::size_t>(track & kTrackMask)].rollShape != 0; }
    void cancel(int track) noexcept
    {
        const auto others = static_cast<std::uint16_t>(~(1u << (track & kTrackMask)));
        active_ &= others;
        ended_ &= others;
    }
    void cancelAll() noexcept { active_ = ended_ = 0; }

    // ---- a FULL's repeats past a HALF or PARAM step ----
    // The track has repeats that such a step may take over: pending, or just played to the last (carryOn looks when).
    bool carries(int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        const Pending& p = pending_[t];
        return ((active_ | ended_) >> t & 1u) != 0 && p.kind == notes::NoteKind::On && p.rollShape == 0 && p.gate == 0;
    }
    // A repeat this many frames before a step, or fewer, is the one that falls on the step: the two are rounded, and
    // follow a changing tempo, on their own.
    int onStepFrames(int track) const noexcept
    {
        const Pending& p = pending_[static_cast<std::size_t>(track & kTrackMask)];
        return static_cast<int>(std::min(static_cast<double>(kOnStepFrames), p.step / p.divisor / 4.0));
    }
    // A HALF or PARAM step of a track that carries(), after emitUntil(its frame − onStepFrames): the repeats go on with
    // the step's count, speed and locks, and with a HALF's velocity and note (a PARAM step has none). False when the
    // run was over before the step.
    bool carryOn(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples, double swing) noexcept;
    // A switch to another pattern at `frame` of the current block: the repeats due from there on, of the steps before
    // it (those pending now and those the old pattern still steps in this block), play without their LATCH or GLIDE
    // locks of `slots` (lock slots below 64). A later switch does not move a pending step's frame.
    void endLatchesAt(int frame, std::uint64_t slots) noexcept
    {
        unlatchAt_ = blockStart_ + frame;
        unlatchSlots_ = slots;
        for (std::uint32_t m = active_; m != 0; m &= m - 1)
        {
            Pending& p = pending_[static_cast<std::size_t>(__builtin_ctz(m))];
            if (p.stepAt < unlatchAt_ && unlatchAt_ < p.unlatchAt)
                p.unlatchAt = unlatchAt_;
        }
    }
    // Track exchange (Engine::exchangeTracks, current scene): the pending repeats of tracks a and b, with their copied
    // locks, follow their tracks.
    void exchangeTracks(int a, int b) noexcept;

    // Pushes the repeats of `track` due before `frameEnd` (0 … kBlockFrames) of the current block into `sink` (a
    // RepeatSink; a refused push drops that repeat). Returns the number emitted.
    template <RepeatSink Sink> int emitUntil(int track, int frameEnd, Sink& sink) noexcept
    {
        const int t = track & kTrackMask;
        if ((active_ >> t & 1u) == 0)
            return 0;
        Pending& p = pending_[static_cast<std::size_t>(t)];
        const std::int64_t end = blockStart_ + frameEnd;
        int n = 0;
        while (p.nextAt < end)
        {
            const std::int64_t rel = p.nextAt - blockStart_;
            notes::NoteEvent e {};
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = p.velocity;
            if (p.rollShape != 0)
            {
                const int gain = base::retrig::stroke(p.rollShape, p.next).velocity;
                e.velocity = static_cast<std::uint8_t>(std::clamp((p.velocity * gain + 50) / 100, 1, 127));
            }
            e.semitones = p.semitones;
            e.key = p.key;
            e.restNotes = p.rests;
            e.swung = p.swung;
            e.kind = p.kind;
            e.source = notes::NoteSource::Retrigger;
            e.frame = static_cast<std::uint8_t>(rel < 0 ? 0 : rel);
            e.ducks = true;
            e.dry = p.dry;
            const std::int64_t at = p.lastAt = p.nextAt;
            if (p.hasLocks && at >= p.unlatchAt)
            {
                Locks& l = locksOf(t);
                for (std::uint64_t m = unlatchSlots_ & l.set.mask; m != 0; m &= m - 1)
                    if (l.change[static_cast<std::size_t>(__builtin_ctzll(m))] != 0)
                        l.set.mask &= ~(std::uint64_t {1} << __builtin_ctzll(m));
            }
            e.locks = p.hasLocks ? &locksOf(t).set : nullptr;
            const bool last = p.next + 1 >= p.count;
            const std::int64_t following = last ? 0 : p.origin + offsetOf(p, p.next + 1);
            if (p.gate > 0)
            {
                e.noteId = sink.newNoteId();
                if (notes::hasOwnStarts(e.locks)) // the gate of the note that starts last: the others end before it
                    e.gateFrames = static_cast<std::int32_t>(p.gate);
            }
            if (sink.push(e) && p.gate > 0)
            {
                // The repeat's Off: its gate, but never past the next repeat (one key, no overlap).
                std::int64_t off = at + p.gate;
                if (! last && off > following)
                    off = following;
                sink.scheduleOff(t, e.noteId, off > at ? off : at + 1, p.dry);
            }
            ++n;
            if (last)
            {
                ++p.next;
                active_ = static_cast<std::uint16_t>(active_ & ~(1u << t));
                ended_ = static_cast<std::uint16_t>(ended_ | 1u << t);
                break;
            }
            ++p.next;
            p.nextAt = following;
        }
        return n;
    }
    // Every track's repeats due in this block, then endBlock(). Returns the number emitted.
    template <RepeatSink Sink> int emitBlock(Sink& sink) noexcept
    {
        int n = 0;
        for (std::uint32_t m = active_; m != 0; m &= m - 1)
            n += emitUntil(__builtin_ctz(m), kBlockFrames, sink);
        endBlock();
        return n;
    }
    void endBlock() noexcept { blockStart_ += kBlockFrames; }

    // ---- state ----
    std::uint16_t pendingMask() const noexcept { return active_; }
    // The tracks a choke has to stop: those pending and those a step may still take over at their last repeat.
    std::uint16_t runMask() const noexcept { return static_cast<std::uint16_t>(active_ | ended_); }
    bool pending(int track) const noexcept { return (active_ >> (track & kTrackMask) & 1u) != 0; }
    int remaining(int track) const noexcept // repeats still to fire
    {
        const auto& p = pending_[static_cast<std::size_t>(track & kTrackMask)];
        return pending(track) ? p.count - p.next : 0;
    }
    // Frame of the next repeat relative to the current block's start (meaningful while pending()).
    std::int64_t nextFrame(int track) const noexcept
    {
        return pending_[static_cast<std::size_t>(track & kTrackMask)].nextAt - blockStart_;
    }
    std::int64_t clock() const noexcept { return blockStart_; }

private:
    static constexpr int kTrackMask = kTracks - 1;
    static constexpr std::int64_t kNever = INT64_MAX;
    static constexpr int kOnStepFrames = 44; // 1 ms
    struct Pending
    {
        std::int64_t origin = 0, nextAt = 0; // absolute frames: where the grid starts (the step), the next repeat
        std::int64_t stepAt = 0;             // the step the locks are from
        std::int64_t lastAt = kNever;        // the repeat played last
        double step = 0.0, divisor = 1.0, swing = 0.0;
        std::int32_t next = 0, count = 0;    // index of the next repeat (1 …), the step's count (a run can carry on)
        std::uint8_t velocity = 0, rollShape = 0, rests = 0, swung = 0; // NoteEvent::restNotes and swung of the step
        std::int8_t semitones = 0;
        std::uint8_t key = 60;
        notes::NoteKind kind = notes::NoteKind::On;
        bool hasLocks = false;
        std::uint8_t copy = 0; // which of the track's two lock copies is in use
        bool dry = false;      // NoteEvent::dry of the step
        std::int64_t gate = 0; // frames, 0 = ungated
        std::int64_t unlatchAt = kNever; // the first switch after the step (endLatchesAt): its LATCH ends there
    };
    // The step's lock values, owned here while its repeats are pending. A track has two copies: a repeat pushed earlier
    // in the block still points at the one before.
    struct Locks
    {
        notes::LockSet set {};
        std::array<float, kRetrigLockSlots> values;        // written before read (onStep)
        std::array<std::uint8_t, kRetrigLockSlots> change; // idem
    };

    Locks& locksOf(int track) noexcept
    {
        const auto t = static_cast<std::size_t>(track);
        return locks_[t][pending_[t].copy];
    }
    static void setRate(Pending& p, int speedIndex, double stepSamples, double swing) noexcept;
    void copyLocks(int track, const notes::NoteEvent& step) noexcept;
    static std::int64_t offsetOf(const Pending& p, int k) noexcept
    {
        if (p.rollShape != 0)
        {
            const int time = base::retrig::stroke(p.rollShape, k).time;
            return static_cast<std::int64_t>(time * p.step / (100.0 * p.divisor) + 0.5);
        }
        const double interval = static_cast<double>(k) + base::retrig::swingDelay(k, p.swing);
        return static_cast<std::int64_t>(interval * p.step / p.divisor + 0.5);
    }

    std::array<Pending, kTracks> pending_;
    std::array<std::array<Locks, 2>, kTracks> locks_;
    std::int64_t blockStart_ = 0;
    std::int64_t unlatchAt_ = kNever; // endLatchesAt's absolute frame
    std::uint64_t unlatchSlots_ = 0;
    std::uint16_t active_ = 0;
    std::uint16_t ended_ = 0; // the last step's repeats have all played (not cancelled)
    static_assert(kTracks <= 16, "active_ holds one bit per track"); // lint-ok: the mask width
};
} // namespace engine::seq
