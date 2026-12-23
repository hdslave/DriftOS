// Song mode on the audio thread (ported from v1 engine/scene/SectionSequencer; ARR-001…008, UI-300…306). Runs in
// step 5 between the pattern chain and the scene switcher (engine/seq/ScenePatternSwitcher.h), and drives the switcher
// through its boundary contract — it never computes a boundary of its own: the pass end comes from
// ChainPlayer::patternEndInBlock (the same arithmetic as the switcher's advance), and a request made in that block lands
// exactly on it for every PATTERN QUANTIZE unit.
//
//   process(ctx, timing, switcher, transport, plan)   before ScenePatternSwitcher::process
//     stopped at the top   cue the start row: its scene/pattern now (a stopped switch is immediate, SCN-024) and its
//                          fixed BPM, so PLAY starts the song on its first sample at its tempo
//     start edge           the cued row plays (pass start = the switcher's, read in afterSwitch)
//     pattern end (B)      onPatternEnd: count the pass; when the row's repeats are done, queue the next row's
//                          scene/pattern for B (same scene/pattern: nothing to queue, the pattern wraps on B); after
//                          the last row stop (Stop to 0, default) or loop to row 1 (ARR-005)
//   afterSwitch(ctx, timing, transport, tempoBefore)  after ScenePatternSwitcher::process
//     a row began this block → SetTempo(the row's fixed BPM, or the tempo in force before it for "--": the scene BPM
//     the switcher may have applied does not govern in song mode, ARR-002, our choice)
//
// Rules (our choices):
//   - The BPM step lands at the next block start after the row's first sample (≤ 63 frames, 1.4 ms: the transport has
//     one tempo per block, as for the scene BPM, SCN-004) — except the first row, whose BPM is set while stopped.
//   - Song mode is "on" when project.playArrangement is set and the installed plan has rows. Then manual scene/pattern requests
//     are refused (refusesSwitch, ARR-007), the pattern chain is suspended, and the stopped switcher shows the cued
//     row. Turning it on while playing enters the cued row at the next pattern end; turning it off leaves the current
//     pattern playing.
//   - startFrom(row, playing) (SHIFT + push, ARR-004): stopped / paused → cue that row for a transport start;
//     playing → jump to it after the current row's repeats. STOP returns the cue to row 1.
//   - locate16th(pos) (incoming SPP in song mode, ARR-008): the row and pass that contain pos are cued (stopped) or
//     jumped to at the next pattern end (playing); the position snaps to that pass's start.
//   - A new plan keeps the playing row and the passes played: what is left follows from the row's new repeats, at least
//     the current pass. Its edits say where the row went when others came, went or moved. A deleted playing row plays
//     its pass to the end; then the row now in its place starts (none: the song ends), unless UNDO brought it back.
//   - A cued or queued row is followed in the same way: once deleted, the row in its place is cued or queued (none: the
//     top of the song is cued, nothing is queued), unless UNDO brings it back. The cue at the top stays at the top.
//   - A plan without rows ends the song but not the transport: the pattern loops, and new rows start from row 1.
//   - While switching is blocked (SCN-023) a row that needs a switch holds; those passes count as played.
//   - Song end with stop: the transport stops at the block after the end boundary (≤ 63 frames of the wrapped pass).
//
// Song position (SPP out, ARR-008): startPpq16[row] + passes done × pass length + sixteenths into the pass, so at every
// row start it equals the arrangement plan's start table entry.
//
// Real-time: noexcept, no allocation; per block O(1) (a few compares, one boundary computation while the song plays,
// one request per row change). The row lookup of locate16th is a binary search (≤ 10 steps, only on a locate); a new
// plan costs a few compares for each of its edits (one, or those of an UNDO that takes back several).
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/ScenePatternSwitcher.h"

#include <cstdint>

namespace engine::seq
{
struct RowState
{
    std::int16_t row = -1;        // the playing row, −1 = the song does not play or this row was deleted
    std::uint8_t remaining = 0;   // passes left in it, the current one included; 0 = the song does not play
    std::uint8_t repeats = 0;
    std::int16_t cued = 0;        // the row PLAY starts from while the song does not play
};

class Arranger
{
public:
    Arranger() noexcept { reset(); }
    void reset() noexcept; // no plan, song mode off, stop at the end, cue row 1

    // ---- step 1 (the bridge drain) ----
    bool refusesSwitch(float queueValue) const noexcept;      // a manual switch request while song mode is on
    void install(const ArrangementPlan*) noexcept;            // a new plan, once each: it follows the plan's edits
    void setSongMode(bool) noexcept;                          // project.playArrangement (ARR-004)
    void setLoop(bool) noexcept;                              // 0 stop / 1 loop at the end (preference, ARR-005)
    double startFrom(int row, bool playing) noexcept;          // returns the cued row's BPM (0 = keep tempo or jump queued)
    void locate16th(std::int64_t pos) noexcept;               // incoming SPP in song mode (ARR-008)

    // ---- step 5 ----
    // Transport: command(const TransportCmd&), bpm() (the stored tempo). Templates so tests can pass fakes.
    template <class Transport>
    void process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ScenePatternSwitcher& sw,
                 Transport& transport, const ArrangementPlan* plan) noexcept
    {
        if (plan != plan_)
            install(plan);
        if (advance(ctx, timing, sw))
            transport.command(TransportCmd {TransportCmd::Stop, 1.0}); // the end of the song (ARR-005 stop)
    }
    // ARR-006: the switcher's pass ended at `at` (this block): count it, queue the next row for that boundary.
    // Returns true when the song ended (stop). Called by process(); public for tests.
    bool onPatternEnd(ScenePatternSwitcher& sw, double at) noexcept;
    template <class Transport>
    void afterSwitch(const BlockContext& ctx, const BlockBuffers::Timing& timing, Transport& transport,
                     double tempoBefore) noexcept
    {
        double tempo = 0.0;
        if (settle(ctx, timing, tempoBefore, transport.bpm(), tempo))
            transport.setArrangementTempo(tempo);
    }

    // ---- reads (audio thread; tests after the device stopped) ----
    bool songMode() const noexcept { return songMode_; }
    bool engaged() const noexcept { return songMode_ && plan_ != nullptr && plan_->count > 0; } // song mode is on
    bool suspendsChain() const noexcept { return engaged(); } // the chain waits while song mode is on
    bool active() const noexcept { return active_; }          // the song plays (a row is entered)
    bool loops() const noexcept { return loop_; }
    const ArrangementPlan* plan() const noexcept { return plan_; }
    RowState playing() const noexcept;                         // ARR-007
    std::int64_t songPosition16th() const noexcept { return songPositionAt(lastPpq_); } // at the next block start
    std::int64_t songPositionAt(double ppq) const noexcept;    // SPP out (ARR-008), any PPQ of this block
    std::uint32_t rowChanges() const noexcept { return rowChanges_; } // rows entered so far (diagnostics, tests)

private:
    // A row the song holds on to while the list is edited: the playing, the queued or the cued one.
    struct HeldRow
    {
        int row = -1;               // −1 = none; deleted: the place it left, where the next row stands (or no row)
        int done = 0;               // the passes played in it (may exceed its repeats)
        bool deleted = false;
        std::uint32_t deletion = 0; // by this deletion (RowEdit::deletion): its UNDO brings the row back
        std::uint32_t above = 0;    // the later deletions that took a row above that place, a bit each (number % 32)

        void follow(const model::RowEdit&) noexcept;
        int passes() const noexcept { return deleted ? 0 : done; } // the row in its place starts with its first pass
    };
    bool advance(const BlockContext& ctx, const BlockBuffers::Timing& timing, ScenePatternSwitcher& sw) noexcept;
    bool settle(const BlockContext& ctx, const BlockBuffers::Timing& timing, double tempoBefore,
                double tempoNow, double& tempo) noexcept;
    void cue(ScenePatternSwitcher& sw) noexcept;              // stopped: the cued row's scene/pattern now
    void enterRow(ScenePatternSwitcher& sw, int row, int done, double at) noexcept;
    bool needsSwitch(const ScenePatternSwitcher& sw, int row) const noexcept;
    int repeatsOf(int row) const noexcept;
    int passAfter(const HeldRow&) const noexcept;             // the pass (0-based) that plays after those done
    HeldRow cued() const noexcept;                            // the row and pass PLAY starts from

    const ArrangementPlan* plan_ = nullptr; // the installed plan last seen (owned by the swap table)
    bool songMode_ = false, loop_ = false, active_ = false;
    bool playing_ = false;                   // the transport played the last block (SPP: jump or cue)
    HeldRow now_ {};                         // the playing row (while active_)
    HeldRow jump_ {};                        // startFrom / locate while playing
    HeldRow cue_ {};                         // startFrom / locate while stopped (none = the top of the song)
    bool jumpAtRowEnd_ = false;              // SHIFT + push waits for all repeats, SPP waits for the current pass
    double passStart_ = 0.0;                 // PPQ where the current pass of the row began
    double lastPpq_ = 0.0;                   // the next block's p0 (songPosition16th)
    bool rowBegan_ = false;                  // a row began this block (afterSwitch sets its tempo)
    bool startEdge_ = false;                 // the song started this block (afterSwitch reads the pass start)
    bool passEnded_ = false;                 // a pass end was handled this block
    std::uint32_t rowChanges_ = 0;
};
} // namespace engine::seq
