// LIVE QUANTIZE (BPM/QUANTIZE's LIVE QNT): live pad hits play on the transport's grid while it runs, as the stock
// firmware quantises pad playing. The grid is the QUANTIZE row's (the record quantise grid in 1/48 steps: OFF = 1,
// 1/32 = 24, 1/16T = 32, 1/16 = 48, 1/8T = 64, 1/8 = 96).
//
// Step 6, before the router sorts the block: takePresses() removes this block's live pad On events (source Pad) from
// the router's pending events, the same way the strip's REPEAT takes its presses (Ribbon::quantizePadHits). Each press
// waits for its grid line: the next line after where the press was heard, or the line just before it when the press
// was heard at most kLateMs (≤ 1/4 grid) late. The line's block pushes the note at its frame with the press's own
// noteId: the router already holds the pad (heldPads_), so the physical lift's Off pairs with it as it does for an
// unquantised press. A press that lands on a line already rendered plays at once (recordFrames = its offset on the
// line, so a recording places it there).
//
// A press lifted before its line still plays: collect() takes the lift's Off (or a TOGGLE's release of the press's
// latch) out of the block and plays it after the note, as long after the line as the tap lasted, so a short tap
// sounds and every Off follows its On (the strip's held-pad count and the TOGGLE latch stay paired). A new press of
// the same pad that waits for the same line replaces a lifted press there (neither of its events is played). When the
// transport stops or a pre-count begins, the waiting presses play at once, with their lifts after them.
//
// Real-time: fixed arrays, no allocation, no locks.
#pragma once

#include "base/Limits.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/PatternGrid.h"
#include "model/Enums.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace engine::seq
{
// The QUANTIZE row's grid in 1/48 steps: index 0 OFF, 1 1/32, 2 1/16T, 3 1/16, 4 1/8T, 5 1/8.
inline constexpr int kLiveQuantGrids = 6;
inline constexpr int liveQuantGrid48(int index) noexcept
{
    constexpr int kGrids[kLiveQuantGrids] = {1, 24, 32, 48, 64, 96}; // lint-ok: the six grids in 1/48 steps
    if (index <= 0)
        return 1;
    return kGrids[index >= kLiveQuantGrids ? kLiveQuantGrids - 1 : index];
}

class LiveQuant
{
public:
    static constexpr int kMaxPending = 2 * base::kPads; // a lifted press and its pad's next press can both wait
    static constexpr double kLateMs = 25.0; // a press heard this late after a line is that line's (≤ 1/4 grid)

    void prepare() noexcept
    {
        pending_ = {};
        count_ = 0;
        numFired_ = 0;
    }
    // The BPM/QUANTIZE panel's LIVE QNT switch and the QUANTIZE row's grid index (0 OFF … 5 1/8).
    void set(bool on, int gridIndex) noexcept
    {
        on_ = on;
        grid48_ = liveQuantGrid48(gridIndex);
    }
    void setEnabled(bool on) noexcept { on_ = on; } // the grid stays as it is
    bool enabled() const noexcept { return on_ && grid48_ > 1; }
    int grid48() const noexcept { return grid48_; }

    // Step 6, before the router sorts the block (after Ribbon::quantizePadHits: REPEAT's presses are its own).
    template <class Router>
    void takePresses(const BlockContext& ctx, Router& router) noexcept
    {
        if (! enabled() || ! ctx.playing || ctx.ppqEnd <= ctx.ppqStart || grid_.preCount())
            return;
        // Only a pad On can start a catch-up. collect() still pairs lifts of earlier presses.
        bool anyPress = false;
        for (const auto& e : router.pendingEvents())
            if (e.source == notes::NoteSource::Pad && e.kind == notes::NoteKind::On)
            {
                anyPress = true;
                break;
            }
        if (! anyPress)
            return;
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        const double ppf = (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames);
        const double q = quarters();
        const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
        const double late = std::fmin(0.25 * q, kLateMs / 1000.0 * bpm / 60.0);
        // A press already past its line plays at once, recorded on its line: it and a lift of it in this block are
        // pushed after takePending, the press first (pushing inside the callback would grow the router's pending list
        // under its loop, and the frame-0 press must not follow its own lift).
        std::array<notes::NoteEvent, base::kPads> catchUps {}, catchLifts {};
        int numCatch = 0, numCatchLifts = 0;
        router.takePending([&](const notes::NoteEvent& e) {
            if (e.source != notes::NoteSource::Pad)
                return false;
            if (e.kind == notes::NoteKind::Off) // by note ID: a TOGGLE latch's release names no pad
            {
                for (int i = 0; i < numCatch; ++i)
                    if (catchUps[static_cast<std::size_t>(i)].noteId == e.noteId && numCatchLifts < base::kPads)
                    {
                        catchLifts[static_cast<std::size_t>(numCatchLifts++)] = e;
                        return true;
                    }
                return false; // a waiting press's lift: collect() takes it
            }
            if (e.kind != notes::NoteKind::On || e.pad < 0 || e.pad >= base::kPads)
                return false;
            const double heard = p0 + (static_cast<double>(e.frame) + static_cast<double>(e.recordFrames)) * ppf;
            const double last = grid_.before(heard, q);
            const double line = heard - last <= late ? last : grid_.after(heard, q);
            if (line < p0 - kGridEpsPpq) // already rendered: plays now, recorded on its line
            {
                if (numCatch == base::kPads)
                    return false; // left to the router: it plays now, unquantised
                notes::NoteEvent hit = e;
                hit.recordFrames = static_cast<std::int32_t>(std::lround((line - p0) / ppf));
                hit.frame = 0;
                catchUps[static_cast<std::size_t>(numCatch++)] = hit;
                return true;
            }
            return remember(e, line, heard); // false (no room): left to the router, it plays now
        });
        for (int i = 0; i < numCatch; ++i)
            router.push(catchUps[static_cast<std::size_t>(i)]);
        for (int i = 0; i < numCatchLifts; ++i)
            router.push(catchLifts[static_cast<std::size_t>(i)]);
    }

    // Step 6, before the router sorts the block and before PerfStage reads its pad presses (a choke group's RETRIG
    // cut): the presses whose line is in this block play at its frame, and their deferred lifts after them.
    template <class Router>
    void collect(const BlockContext& ctx, Router& router) noexcept
    {
        numFired_ = 0;
        if (count_ == 0)
            return;
        const bool running = ctx.playing && ctx.ppqEnd > ctx.ppqStart && ! grid_.preCount();
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        const double ppf = running ? (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames) : 0.0;
        // The lift of a press still waiting (its pad's Off, or a TOGGLE's release of the press's latch) follows the
        // note instead of coming first: the tap's length is kept from where the press was heard.
        router.takePending([&](const notes::NoteEvent& e) {
            if (e.source != notes::NoteSource::Pad || e.kind != notes::NoteKind::Off || e.noteId == notes::kNoNote)
                return false;
            for (int i = 0; i < count_; ++i) // by note ID: a TOGGLE latch's release names no pad
            {
                Pending& p = pending_[static_cast<std::size_t>(i)];
                if (p.fired || p.released || p.event.noteId != e.noteId)
                    continue;
                p.released = true;
                p.off = e;
                const double lift = running ? p0 + static_cast<double>(e.frame) * ppf : p.heard;
                p.gate = lift > p.heard ? lift - p.heard : 0.0;
                return true;
            }
            return false;
        });
        int kept = 0;
        for (int i = 0; i < count_; ++i)
        {
            Pending p = pending_[static_cast<std::size_t>(i)];
            // On STOP, in a count-in or after a full block, play what is due at the first available frame.
            int onFrame = 0;
            if (! p.fired)
            {
                std::int32_t recordFrames = 0;
                if (running && ! p.retry)
                {
                    if (p.line >= p1 - kGridEpsPpq)
                    {
                        pending_[static_cast<std::size_t>(kept++)] = p;
                        continue;
                    }
                    const double f = (p.line - p0) / ppf;
                    if (p.line < p0 - kGridEpsPpq) // already rendered: plays now, recorded on its line
                        recordFrames = static_cast<std::int32_t>(std::lround(f));
                    else
                        onFrame = frameInBlock(f);
                }
                if (! fire(router, p, onFrame, recordFrames))
                {
                    p.retry = true;
                    pending_[static_cast<std::size_t>(kept++)] = p;
                    continue;
                }
                if (! p.released)
                    continue; // held: the physical lift pairs with it later
                p.fired = true;
                p.offAt = (p.retry ? p0 : std::fmax(p.line, p0)) + p.gate;
                p.retry = false;
            }
            int offFrame = 0;
            if (running && ! p.retry)
            {
                if (p.offAt >= p1 - kGridEpsPpq) // the tap's length runs into a later block
                {
                    pending_[static_cast<std::size_t>(kept++)] = p;
                    continue;
                }
                offFrame = frameInBlock((p.offAt - p0) / ppf);
            }
            if (! lift(router, p, offFrame < onFrame ? onFrame : offFrame))
            {
                p.retry = true; // keep only the lift due, even if the transport restarts
                pending_[static_cast<std::size_t>(kept++)] = p;
            }
        }
        count_ = kept;
    }

    void setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept
    {
        grid_.set(patternStartPpq, lengthQuarters, boundary, boundaryPpq, preCount);
    }

    int waiting() const noexcept { return count_; } // tests

private:
    struct Pending
    {
        notes::NoteEvent event {};
        double line = 0.0;  // the grid line it plays on
        double heard = 0.0; // where the press was heard
        bool hasSlice = false;
        float slice = 0.0f;
        bool released = false; // its lift came before the note played: `off` plays after it
        bool fired = false;    // the note played; `off` waits for offAt
        bool retry = false;    // the router refused the next event (On until fired, then Off)
        double gate = 0.0, offAt = 0.0;
        notes::NoteEvent off {};
    };
    // A fired press's SLICE lock, held until the router has applied this block (the events point at it).
    struct FiredLock
    {
        std::array<float, model::kLockSlotCount> values {};
        notes::LockSet lock {};
    };
    static constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);

    static int frameInBlock(double f) noexcept
    {
        return f < 0.0 ? 0 : (f > kBlockFrames - 1 ? kBlockFrames - 1 : static_cast<int>(f + 1e-6));
    }

    template <class Router>
    bool fire(Router& router, const Pending& p, int frame, std::int32_t recordFrames) noexcept
    {
        notes::NoteEvent e = p.event;
        e.frame = static_cast<std::uint8_t>(frame);
        e.recordFrames = recordFrames;
        e.locks = nullptr;
        if (p.hasSlice && numFired_ < kMaxPending)
        {
            FiredLock& f = fired_[static_cast<std::size_t>(numFired_++)];
            f.values[static_cast<std::size_t>(kSliceSlot)] = p.slice;
            f.lock = notes::LockSet {std::uint64_t {1} << kSliceSlot, f.values.data(), nullptr, 0};
            e.locks = &f.lock;
        }
        return router.push(e);
    }
    template <class Router> static bool lift(Router& router, const Pending& p, int frame) noexcept
    {
        notes::NoteEvent o = p.off;
        o.frame = static_cast<std::uint8_t>(frame);
        o.recordFrames = 0;
        return router.push(o);
    }

    // 1/48 of a 1/16 step = 1/48 of a 0.25-quarter step: a step is 48 units, a quarter 192.
    double quarters() const noexcept { return static_cast<double>(grid48_) / 192.0; }
    // False: no room (the press is left to the router).
    bool remember(const notes::NoteEvent& e, double line, double heard) noexcept
    {
        Pending* p = nullptr;
        for (int i = 0; i < count_; ++i)
        {
            Pending& o = pending_[static_cast<std::size_t>(i)];
            if (o.event.pad == e.pad && o.released && ! o.fired && std::fabs(o.line - line) <= kGridEpsPpq)
                p = &o; // a lifted press of this pad on the same line: the new press replaces it
        }
        if (p == nullptr)
        {
            if (count_ == kMaxPending)
                return false;
            p = &pending_[static_cast<std::size_t>(count_++)];
        }
        *p = Pending {};
        p->event = e;
        p->event.locks = nullptr;
        p->line = line;
        p->heard = heard;
        float slice = 0.0f;
        if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kSliceSlot, slice))
        {
            p->slice = slice;
            p->hasSlice = true;
        }
        return true;
    }

    bool on_ = false;
    int grid48_ = 48;
    PatternCursor grid_;
    std::array<Pending, kMaxPending> pending_ {};
    int count_ = 0;
    std::array<FiredLock, kMaxPending> fired_ {};
    int numFired_ = 0;
};
} // namespace engine::seq
