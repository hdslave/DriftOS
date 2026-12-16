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
// line, so a recording places it there). A press lifted before its line is dropped (nothing sounds, as a GATE pad's
// short tap); a fresh press on the same pad replaces the waiting one. With the transport stopped, or during a
// pre-count, presses are left to the router and sound at once.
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
    static constexpr int kMaxPending = base::kPads;
    static constexpr double kLateMs = 25.0; // a press heard this late after a line is that line's (≤ 1/4 grid)

    void prepare() noexcept
    {
        pending_ = {};
        count_ = 0;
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
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        const double ppf = (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames);
        const double q = quarters();
        const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
        const double late = std::fmin(0.25 * q, kLateMs / 1000.0 * bpm / 60.0);
        std::array<Release, kMaxPending> releases {};
        const int numReleases = collectReleases(router.pendingEvents(), releases);
        // A press already past its line plays at once, recorded on the line; buffer it and push after takePending
        // (pushing inside the callback would grow the router's pending list under its loop).
        std::array<notes::NoteEvent, kMaxPending> catchUps {};
        int numCatch = 0;
        router.takePending([&](const notes::NoteEvent& e) {
            if (e.source != notes::NoteSource::Pad || e.kind != notes::NoteKind::On || e.pad < 0 || e.pad >= base::kPads)
                return false;
            if (lifted(e, releases, numReleases)) // a tap lifted in the block it was heard: before its line, no sound
                return true;
            const double heard = p0 + (static_cast<double>(e.frame) + static_cast<double>(e.recordFrames)) * ppf;
            const double last = grid_.before(heard, q);
            const double line = heard - last <= late ? last : grid_.after(heard, q);
            if (line < p0 - kGridEpsPpq) // already rendered: plays now, recorded on its line
            {
                notes::NoteEvent hit = e;
                hit.recordFrames = static_cast<std::int32_t>(std::lround((line - p0) / ppf));
                hit.frame = 0;
                if (numCatch < kMaxPending)
                    catchUps[static_cast<std::size_t>(numCatch++)] = hit;
                else
                    router.push(hit);
                return true;
            }
            remember(e, line);
            return true;
        });
        for (int i = 0; i < numCatch; ++i)
            router.push(catchUps[static_cast<std::size_t>(i)]);
    }

    // Step 6, before the router sorts the block: the presses whose line is in this block play at its frame.
    template <class Router>
    void collect(const BlockContext& ctx, Router& router, std::span<const notes::NoteEvent> pending = {}) noexcept
    {
        if (count_ == 0)
            return;
        if (! ctx.playing || ctx.ppqEnd <= ctx.ppqStart || grid_.preCount())
        {
            count_ = 0; // the transport stopped or a count-in began: the waiting presses are dropped
            return;
        }
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        const double ppf = (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames);
        std::array<Release, kMaxPending> releases {};
        const int numReleases = collectReleases(pending, releases);
        int kept = 0;
        for (int i = 0; i < count_; ++i)
        {
            Pending& p = pending_[static_cast<std::size_t>(i)];
            if (p.line >= p1 - kGridEpsPpq) // a later block: it keeps waiting
            {
                if (kept != i)
                {
                    pending_[static_cast<std::size_t>(kept)] = p;
                    pending_[static_cast<std::size_t>(kept)].sliceLock.values =
                        pending_[static_cast<std::size_t>(kept)].sliceValues.data();
                }
                ++kept;
                continue;
            }
            // Its line is in this block (or was already rendered): the press lifted in this block sounds nothing.
            if (lifted(p.event, releases, numReleases))
                continue;
            notes::NoteEvent e = p.event;
            const double f = (p.line - p0) / ppf;
            if (p.line < p0 - kGridEpsPpq) // already rendered: plays now, recorded on its line
            {
                e.recordFrames = static_cast<std::int32_t>(std::lround((p.line - p0) / ppf));
                e.frame = 0;
            }
            else
            {
                e.frame = static_cast<std::uint8_t>(
                    f < 0.0 ? 0 : (f > kBlockFrames - 1 ? kBlockFrames - 1 : static_cast<int>(f + 1e-6)));
                e.recordFrames = 0;
            }
            e.locks = p.hasSlice ? &p.sliceLock : nullptr;
            router.push(e);
        }
        count_ = kept;
    }

    // Step 6, after the router: a physical lift (Off, or a TOGGLE's pressure release) of a waiting press drops it:
    // a press lifted before its line sounds nothing.
    void observe(std::span<const notes::NoteEvent> events) noexcept
    {
        if (count_ == 0)
            return;
        for (const auto& e : events)
        {
            if (e.source != notes::NoteSource::Pad || e.pad < 0 || e.pad >= base::kPads)
                continue;
            if (! (e.kind == notes::NoteKind::Off || e.padReleased))
                continue;
            int kept = 0;
            for (int i = 0; i < count_; ++i)
            {
                Pending& p = pending_[static_cast<std::size_t>(i)];
                if (p.event.pad == e.pad && p.event.noteId == e.noteId)
                    continue;
                if (kept != i)
                {
                    pending_[static_cast<std::size_t>(kept)] = p;
                    pending_[static_cast<std::size_t>(kept)].sliceLock.values =
                        pending_[static_cast<std::size_t>(kept)].sliceValues.data();
                }
                ++kept;
            }
            count_ = kept;
        }
    }

    void setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept
    {
        grid_.set(patternStartPpq, lengthQuarters, boundary, boundaryPpq, preCount);
    }

    int waiting() const noexcept { return count_; } // tests

private:
    struct Release
    {
        std::int8_t pad = -1;
        std::int32_t noteId = notes::kNoNote;
    };
    static int collectReleases(std::span<const notes::NoteEvent> pending, std::array<Release, kMaxPending>& out) noexcept
    {
        int n = 0;
        for (const auto& e : pending)
            if (e.source == notes::NoteSource::Pad && e.pad >= 0 && e.pad < base::kPads &&
                (e.kind == notes::NoteKind::Off || e.padReleased) && n < kMaxPending)
                out[static_cast<std::size_t>(n++)] = Release {e.pad, e.noteId};
        return n;
    }
    static bool lifted(const notes::NoteEvent& e, const std::array<Release, kMaxPending>& releases, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
            if (releases[static_cast<std::size_t>(i)].pad == e.pad &&
                releases[static_cast<std::size_t>(i)].noteId == e.noteId)
                return true;
        return false;
    }
    struct Pending
    {
        notes::NoteEvent event {};
        double line = 0.0;
        bool hasSlice = false;
        std::array<float, model::kLockSlotCount> sliceValues {};
        notes::LockSet sliceLock {};
    };
    // 1/48 of a 1/16 step = 1/48 of a 0.25-quarter step: a step is 48 units, a quarter 192.
    double quarters() const noexcept { return static_cast<double>(grid48_) / 192.0; }
    void remember(const notes::NoteEvent& e, double line) noexcept
    {
        Pending* p = nullptr;
        for (int i = 0; i < count_; ++i)
            if (pending_[static_cast<std::size_t>(i)].event.pad == e.pad)
                p = &pending_[static_cast<std::size_t>(i)]; // a re-press replaces the waiting press on this pad
        if (p == nullptr)
        {
            if (count_ == kMaxPending)
                return;
            p = &pending_[static_cast<std::size_t>(count_++)];
        }
        p->event = e;
        p->event.locks = nullptr;
        p->line = line;
        p->hasSlice = false;
        constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);
        float slice = 0.0f;
        if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kSliceSlot, slice))
        {
            p->sliceValues[static_cast<std::size_t>(kSliceSlot)] = slice;
            p->sliceLock = notes::LockSet {std::uint64_t {1} << kSliceSlot, p->sliceValues.data(), nullptr, 0};
            p->hasSlice = true;
        }
    }

    bool on_ = false;
    int grid48_ = 48;
    PatternCursor grid_;
    std::array<Pending, kMaxPending> pending_ {};
    int count_ = 0;
};
} // namespace engine::seq
