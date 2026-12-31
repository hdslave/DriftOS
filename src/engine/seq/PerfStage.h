// The sequencer's ratchets in the engine block (SEQ-030; ported from v1 engine/sequencer/perf/PerfStage), between
// step 6 (Sequencer::collect) and the router.
//
//   values        per scene and track: RETRIGGER CNT 1–16 and RETRIGGER SPD 0–12 (seq.retriggerCount / Speed, set
//                 by the engine from the model); a step's RetriggerCount / RetriggerSpeed locks override them.
//                 TRANSPOSE is not here: the router adds it to every Sequencer / Retrigger note (v2).
//   process()     after the sequencer pushed this block's steps into the router, before router.process(): walks the
//                 block's pending events in frame order — a sequencer On / Half step of track t emits t's repeats due
//                 before it, then re-arms t (count 1 = cancel); a Half or PARAM (LockOnly) step inside the repeats of
//                 an On step hands them on instead (RetriggerScheduler::carryOn); an On hit (any source) of a track in
//                 a choke group cancels the other members' repeats from its frame on (TRK-020); a Choke event cancels
//                 its track — then pushes the rest of the block's repeats. Transport stopped (STOP, pause) or a start edge:
//                 everything pending is dropped; a scene switch drops the old scene's ratchets at the switch frame
//                 (our choice; a pattern switch inside the scene keeps them).
//   gate          (v2) with the sequencer given, a step of a gated track arms its repeats with the step's gate
//                 (Sequencer::gateFrames): every repeat gets its own noteId and an Off at min(gate, next repeat),
//                 and the step's own Off is moved to the first repeat at the latest (Sequencer::clampOff).
//   afterRouter() a repeat is itself an On hit: one that chokes another track cancels that track's later repeats (from
//                 the next block on, our choice: repeats of two tracks of one choke group within one block are not
//                 cut inside that block).
//
// Real-time: fixed arrays, ≤ one scan of the ≤ 64 pending events per block.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/Retrigger.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
class Sequencer;

class PerfStage
{
public:
    RetriggerScheduler retrig;

    PerfStage() noexcept { resetValues(); }

    // ---- message thread (set-up) ----
    void prepare(double sampleRate) noexcept
    {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
        retrig.reset();
    }
    void setSequencer(Sequencer* s) noexcept { seq_ = s; } // the Off pairing of gated tracks (null = no Offs)

    // ---- audio thread ----
    void setRetrig(int scene, int track, int count, int speedIndex) noexcept;
    void setRetriggerSwing(bool on) noexcept { retriggerSwing_ = on; }
    // DRUM MACHINE (Sequencer::followTrack): the rolls of one of `main`'s tracks on every track here.
    void followTrack(const PerfStage& main, int track, int scene, bool join) noexcept
    {
        const auto s = static_cast<std::size_t>(scene & kSceneMask);
        retriggerSwing_ = main.retriggerSwing_;
        tracks_[s].fill(main.tracks_[s][static_cast<std::size_t>(track & kTrackMask)]);
        if (! join)
            return;
        sampleRate_ = main.sampleRate_;
        scene_ = main.scene_;
        retrig.reset(main.retrig.clock());
    }

    void process(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept;
    void afterRouter(const notes::NoteRouter& router) noexcept;

    // ---- state (audio thread; tests after the block) ----
    RetrigSpec trackRetrig(int scene, int track) const noexcept
    {
        return tracks_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    RetrigSpec specOf(int scene, const notes::NoteEvent& step) const noexcept; // the track's values, then the locks
    int repeatsThisBlock() const noexcept { return emitted_; }
    // Track exchange (Engine::exchangeTracks): the scene's RETRIG values of tracks a and b, and, when `live`, their
    // pending repeats.
    void exchangeTracks(int scene, int a, int b, bool live) noexcept
    {
        auto& sc = tracks_[static_cast<std::size_t>(scene & kSceneMask)];
        std::swap(sc[static_cast<std::size_t>(a & kTrackMask)], sc[static_cast<std::size_t>(b & kTrackMask)]);
        if (! live)
            return;
        std::swap(armedAt_[static_cast<std::size_t>(a & kTrackMask)], armedAt_[static_cast<std::size_t>(b & kTrackMask)]);
        retrig.exchangeTracks(a, b);
    }
    int scene() const noexcept { return scene_; }

private:
    static constexpr int kSceneMask = kScenes - 1, kTrackMask = kTracks - 1;

    void resetValues() noexcept
    {
        for (auto& sc : tracks_)
            sc.fill(RetrigSpec {1, kDefaultRetrigSpeed});
    }
    void cutGroup(const notes::NoteRouter& router, int scene, const notes::NoteEvent& e) noexcept;

    std::array<std::array<RetrigSpec, kTracks>, kScenes> tracks_ {};
    std::array<std::int8_t, kTracks> armedAt_ {}; // frame this block's step re-armed the track, −1 = not
    Sequencer* seq_ = nullptr;
    double sampleRate_ = base::kEngineRate;
    int scene_ = 0, emitted_ = 0;
    bool retriggerSwing_ = false;
};
} // namespace engine::seq
