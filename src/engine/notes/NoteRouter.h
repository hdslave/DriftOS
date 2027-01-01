// Step 6 of the engine block (plan §5.1, §5.3; ported from v1 engine/trigger/TriggerRouter): every note that reaches
// a track this block — live pads and MIDI notes (pushLive, frame 0: one block of latency), sequencer steps, perf
// ratchets, retrigger and the strip's REPEAT (push) — merged, stably sorted by frame and applied in frame order. The
// rules live here once, whatever the track type:
//
//   note ids      every On carries a noteId (push assigns one when the producer did not); a pad's lift and a MIDI
//                 note off send the Off of the note their press started (pads: per pad; MIDI: a polyphonic map
//                 (port, channel, key) → note), so a late Off never cuts a newer note
//   pad routing   PLAY / TRACK = the pad's track, MUTE = the surface's mute buttons, SLICE = the selected track
//                 playing the pad's slice (a slice-number lock, voice/SlicePadLocks.h; silent on note
//                 tracks), SCALE = the selected track at the pad's degree (SET SCALE, or SET SCALE (MIDI) on note
//                 tracks, PAD-020). SHIFT + pad (not MUTE mode) pauses that track: its sounding note stops (Choke;
//                 note tracks turn it into note offs) — A p.89. A pad's release goes to the track its press played.
//   trigger mode  GATE: live notes are gated (released by their Off); TOGGLE: the first press starts a gated note,
//                 the next press on that track releases it, lifts leave it latched (a held pad's REPEAT takes the note
//                 over and ends with the lift); a step's TRIGGER MODE lock overrides for its note. Sequencer notes are
//                 ONE SHOT unless the producer gated them (SEQ-015).
//   choke         an On stops every other track of its choke group in the current scene with the voice's 2 ms fade
//                 (TRK-020) — except that a muted track never chokes (MUTE MODE STOP SOUND and STOP STEPS, A p.23)
//   mute          MUTE MODE STOP STEPS: a muted track's sequencer steps become lock-only events without locks
//   transpose     seq.transpose adds to the semitones of the track's sequencer and retrigger notes, except on a PLUGIN
//                 track whose plug-in adds it itself (setOwnTranspose)
//   locks         the mixer's volume / pan / send / mute lock slots per note (Mixer::applyLocks, null = revert)
//   ducks         On / Half from any source on an unmuted track (SEQ-027): duckMask() / duckFrame(t)
//   live hits     On from pads, MIDI and REPEAT also go to the LiveHitSink (the sequencer records them, PAD-005);
//                 MIDI notes, SCALE pads and the REPEAT hits of a held SCALE pad are "pitched"; a MIDI note's and a
//                 pad's Off go to it too (onLiveRelease: a recorded key's or pad's length)
//   keyboard      a MIDI note on a MIDI / AS-1 / PLUGIN track is a keyboard's: always gated (TOGGLE does not latch
//                 it), and played only when its Off can be paired (a free held slot), so it never hangs
//
// blockEvents() lists the block's applied events; hits(t) counts track t's On / Half for the pad flashes.
// Real-time: fixed arrays, a counting sort, no allocation; one virtual call per applied event (the sinks).
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/TrackSettings.h"
#include "engine/notes/Strum.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mix
{
class Mixer;
}
namespace engine::voice
{
class SlicePadLocks;
}

namespace engine::notes
{
// A live note from the surface (pad ≥ 0) or the MIDI-in stage (pad < 0, track already mapped). velocity 0 = release.
// timeNs: when the pad was hit (monotonic; 0 = unknown: when the engine takes it). recordFrames: where a recording
// places it, in frames from the block's start (≤ 0: the frame that was being heard at the hit, Engine::heardOffset;
// the engine fills it as it takes the note).
struct LiveNote
{
    static constexpr std::uint8_t kAuditionPort = 255; // internal, outside the MIDI input port range
    std::int8_t pad = -1;
    std::uint8_t track = 0, velocity = 0, key = 60, channel = 0, port = 0;
    std::int32_t recordFrames = 0;
    std::int64_t timeNs = 0;
    bool pressure = false; // velocity holds the pad pressure, including zero
    std::int8_t auditionScene = -1; // touchscreen audition: reject a press aimed at a different scene
    std::int8_t auditionSemitones = 0; // sample SCALE pitch, relative to the sample
    std::int8_t auditionSlice = -1;    // ≥ 0: a SAMPLE track plays this slice, as a SLICE pad does
    std::int8_t deckCueScene = -1; // a touch on the DECK screen, independent of pad mode, and its lift
    bool auditionHeld = false;         // the release ends it in ONE SHOT too: a loop would play on for good
};

// The tracks' sinks as the router drives them (engine/sources/SourceBank, test rigs).
class TrackSinks
{
public:
    virtual ~TrackSinks() = default;
    virtual void push(const NoteEvent&) noexcept = 0;              // in frame order, after the rules
    virtual void setType(int track, TrackType) noexcept = 0;       // TRK-002: the old source fades out
    virtual void setInput(int track, int inputCode) noexcept = 0;  // THRU SOURCE
    virtual void setSynthInput(int track, int mode) noexcept = 0;  // EXTERNAL MIDI AUDIO IN (model/InputCodes.h)
};

class LiveHitSink
{
public:
    virtual ~LiveHitSink() = default;
    // The sequencer records (PAD-005). `pitched`: a MIDI note, a SCALE pad or a REPEAT hit in SCALE pad mode, whose
    // semitones are the note played.
    virtual void onLiveHit(const NoteEvent&, bool pitched) noexcept = 0;
    // The Off of a held MIDI note or pad (its noteId is the On's): the sequencer records how long it was held.
    virtual void onLiveRelease(const NoteEvent&) noexcept {}
};

class NoteRouter
{
public:
    static constexpr int kMaxEvents = 64;     // per block; further events of a block are refused
    static constexpr int kMaxLiveEvents = 48; // live notes per block; the other 16 are kept for producers
    static constexpr int kMaxHeldMidi = 64;   // MIDI notes held at once (further note-ons play unpaired: one shot)

    NoteRouter() noexcept;
    NoteRouter(const NoteRouter&) = delete;
    NoteRouter& operator= (const NoteRouter&) = delete;

    // ---- message thread ----
    void prepare();
    void attach(TrackSinks* sinks, mix::Mixer* mixer) noexcept; // either may be null (tests)
    void setLiveHitSink(LiveHitSink* sink) noexcept { liveHits_ = sink; }
    void setSlicePads(voice::SlicePadLocks* pads) noexcept { slicePads_ = pads; } // null: SLICE plays the region

    // ---- audio thread ----
    bool push(const NoteEvent&) noexcept;    // producers; false = this block is full
    bool pushLive(const LiveNote&) noexcept; // false = this block's live share is full (the caller keeps it)
    std::array<std::uint8_t, kTracks> padPressure() const noexcept;
    // MIDI in (engine/midi_rt, plan §9.4): a note On of the MIDI stage at its frame with the semitones it plays
    // (A.3: notes 0–15 → 0, notes 24–72 → note − 48), paired by (port, channel, key) like pushLive's MIDI notes;
    // midiOff releases every track the note plays (several tracks can share a channel, 1.60). False if the block's
    // live share is full or a gated note has no slot for its key-up (the note is not played).
    bool pushMidi(int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port, std::uint8_t velocity,
                  int semitones) noexcept;
    // Where a recording places this block's MIDI IN keys and key-ups, in frames back from their frame (≤ 0): the MIDI
    // stage sets it every block to its input latency plus the output lead, so a key is recorded where the player heard
    // the pattern when they pressed it, as a pad is (Engine::heardOffset). 0 = no device clock (tests, offline).
    void setMidiRecordFrames(std::int32_t frames) noexcept { midiRecordFrames_ = frames < 0 ? frames : 0; }
    std::int32_t midiRecordFrames() const noexcept { return midiRecordFrames_; }
    // `velocity` is the key-up's release velocity. A PLUGIN track that holds the same key more than once (overlapping
    // strikes) gets one Off per key-up, the oldest strike first; other tracks release every strike of the key. An Off
    // the full block refuses is sent in the next block (the slot stays held until then).
    void midiOff(int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                 std::uint8_t velocity = 0) noexcept;
    void forgetMidiChannel(std::uint8_t port, std::uint8_t channel) noexcept;
    // ALL NOTES / SOUND OFF of a port and channel: the MIDI notes it holds on MIDI / AS-1 / PLUGIN tracks get their Off
    // now (a keyboard note on such a track sounds until its Off), the others stay for forgetMidiChannel.
    void releaseMidiChannel(int frame, std::uint8_t port, std::uint8_t channel) noexcept;
    void midiPressure(std::uint8_t port, std::uint8_t channel, int key, std::uint8_t value) noexcept; // key −1: channel
    void releaseMidi(int track, int port = -1) noexcept; // the Off of every MIDI note the track holds (from `port`)
    void forgetMidi(int track) noexcept; // the track's AllOff / Choke is queued: no Offs, its slots are freed
    // A continuous controller's message of MIDI in (Cc, Bend, Pressure, PolyPressure): true = it replaced the same
    // controller's earlier message of this block (same track, port and channel), false = none is queued.
    bool replaceMidi(const NoteEvent& e) noexcept;
    std::int32_t newNoteId() noexcept;       // for producers that pair their own On / Off
    // Another router whose notes end up here counts on from this one's ids, and this one from its (DrumMachine.h).
    std::int32_t lastNoteId() const noexcept { return nextId_; }
    void countNoteIdsFrom(std::int32_t id) noexcept { nextId_ = id; }

    bool muted(int track) const noexcept;
    bool stepsMuted(int track) const noexcept; // MUTE MODE = STOP STEPS, and muted: its steps do nothing
    bool stepAudible(int track, const LockSet* locks) const noexcept;
    void setChoke(int scene, int track, int group) noexcept; // 0 = none, 1–8 (TRK-020)
    // Parameter changes of the [scene][track] settings; type and input changes of the current scene reach the sinks.
    void setTrackParam(int scene, int track, TrackField, float value) noexcept;
    void setDrumNote(int scene, int track, int pad, std::uint8_t note) noexcept;
    // padsToStep: a held step takes what the SLICE or SCALE pads pressed from now on play, so the live hit sink does not
    // see those presses, nor their REPEAT hits (NoteEvent::toStep), however late they play.
    void setPadMode(PadMode, bool suppressPresses = false, bool padsToStep = false) noexcept;
    void setSelected(int track) noexcept { pads_.selected = static_cast<std::uint8_t>(track & (kTracks - 1)); }
    void setShift(bool held) noexcept { pads_.shift = held; }
    // The PLUGIN tracks whose plug-in adds TRANSPOSE itself in this block (SourceBank::ownTranspose).
    void setOwnTranspose(std::uint16_t tracks) noexcept { ownTranspose_ = tracks; }
    std::uint16_t ownTranspose() const noexcept { return ownTranspose_; }
    void setScene(int scene) noexcept; // the same scene again (its image re-installed) keeps the TOGGLE latches
    // Track exchange (Engine::exchangeTracks): the scene's settings and choke groups of tracks a and b, and, when
    // `live`, what is held or pending on them: held pads and MIDI notes release the track they started, TOGGLE latches,
    // this block's queued events and per-track marks follow their tracks (the hit counters stay with the slot).
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;
    void trackSilent(int track) noexcept; // the track's sound ended (sample end, choke): its TOGGLE latch clears
    void cancelAttacks() noexcept { strum_.reset(); preview({}); }
    void preview(const Preview& p) noexcept
    {
        if (p.gate == Preview::Gate::Lift)
        {
            preview_.gate = Preview::Gate::Timed; // also works when down and up arrive in the same block
            return;
        }
        preview_ = p;
        changedPreview_ = true;
    }
    void setAttacks(const AttackSource* source, double rate) noexcept { attacks_ = source; rate_ = rate; }
    // How long after its step the last note of a chord sounds: the step's gate lasts that much longer.
    struct LastNote
    {
        int frames = 0;     // a STRUM's
        float steps = 0.0f; // or, in 1/16 notes, the latest start of its own (model::kNoteDelaySlots)
    };
    LastNote lastNote(int scene, const NoteEvent& e) const noexcept;
    void process(class TouchArp* arp = nullptr, double bpm = 120.0) noexcept; // sort by frame, apply the rules, drive the sinks
    // Before process: drops the pending events `take(e)` claims (the strip's REPEAT quantising pad presses); the
    // others keep their order. Returns how many were taken.
    template <class Take>
    int takePending(Take&& take) noexcept
    {
        int kept = 0;
        for (int i = 0; i < numEvents_; ++i)
        {
            const auto& e = events_[static_cast<std::size_t>(i)];
            if (take(e))
                continue;
            if (kept != i) // nothing moves until the first event is taken
                events_[static_cast<std::size_t>(kept)] = e;
            ++kept;
        }
        const int taken = numEvents_ - kept;
        numEvents_ = kept;
        return taken;
    }

    std::span<const NoteEvent> blockEvents() const noexcept
    {
        return {applied_.data(), static_cast<std::size_t>(numApplied_)};
    }
    // MIDI and instruments consume timed attacks. Recording, retrigger, sidechains and the
    // panel still see a single musical gesture through blockEvents().
    std::span<const NoteEvent> performanceEvents() const noexcept
    {
        return {performance_.data(), performanceCount_};
    }
    std::uint16_t duckMask() const noexcept { return duckMask_; }
    int duckFrame(int track) const noexcept { return duckFrame_[static_cast<std::size_t>(track & (kTracks - 1))]; }
    const TrackSettings& settings(int scene, int track) const noexcept
    {
        return settings_[scene & (kScenes - 1)][track & (kTracks - 1)];
    }
    // MIDI FX needs only the two type masks, including the lanes of a scene about to take over.
    struct MidiFxTracks
    {
        std::uint16_t notes = 0, plugins = 0;
    };
    MidiFxTracks midiFxTracks(int scene) const noexcept { return midiFxTracks_[scene & (kScenes - 1)]; }
    const PadState& padState() const noexcept { return pads_; }
    // The current scene's tracks whose pads sound until they are lifted: TRIGGER MODE GATE or TOGGLE. Note tracks
    // are left out, because their LENGTH ends a note.
    std::uint16_t gatedTracks() const noexcept
    {
        unsigned tracks = 0;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto& s = settings(scene_, t);
            if (! isNoteTrack(s.type) && s.triggerMode != TriggerMode::OneShot)
                tracks |= 1u << t;
        }
        return static_cast<std::uint16_t>(tracks);
    }
    int scene() const noexcept { return scene_; }
    std::uint16_t chokeMask(int scene, int group) const noexcept
    {
        return group >= 1 && group <= kChokeGroups ? groups_[static_cast<std::size_t>(scene & (kScenes - 1))][static_cast<std::size_t>(group - 1)] : 0;
    }
    std::int32_t latched(int track) const noexcept { return latch_[static_cast<std::size_t>(track & (kTracks - 1))]; }
    int pending() const noexcept { return numEvents_; }
    std::span<const NoteEvent> pendingEvents() const noexcept
    {
        return {events_.data(), static_cast<std::size_t>(numEvents_)};
    }
    std::uint64_t dropped() const noexcept { return dropped_; }
    std::uint16_t hits(int track) const noexcept { return hits_[static_cast<std::size_t>(track & (kTracks - 1))]; }

private:
    // A sequencer Off carries the id, so recover the pitch used for its On.
    struct StepNote
    {
        std::int32_t id = kNoNote;
        std::int8_t semitones = 0;
    };
    static constexpr std::size_t kHeldStepNotes = kTracks * 16; // the sequencer's pending Off capacity
    std::array<StepNote, kHeldStepNotes> stepNotes_{};
    std::size_t nextStepNote_ = 0, numStepNotes_ = 0;
    std::uint16_t ownTranspose_ = 0;

    struct HeldMidi
    {
        std::int32_t noteId = kNoNote; // kNoNote = free
        std::uint8_t port = 0, channel = 0, key = 0, track = 0;
        std::int8_t semitones = 0;
        std::uint8_t pressure = 0;
        bool acceptsPressure = true;
        int releaseVelocity = -1; // ≥ 0: its Off waits for the next block (this block was full)
    };

    void releaseMidiNote(HeldMidi&, int frame, std::uint8_t velocity) noexcept;
    bool pushLiveNote(NoteEvent e, int pad) noexcept; // TOGGLE latching, then push
    void releaseLatch(int track, int frame) noexcept;

    TrackSinks* sinks_ = nullptr;
    mix::Mixer* mixer_ = nullptr;
    LiveHitSink* liveHits_ = nullptr;
    voice::SlicePadLocks* slicePads_ = nullptr;
    int scene_ = 0;
    std::int32_t nextId_ = 0;
    // Keep the state read every block together, ahead of the large scene and event arrays.
    PadState pads_ {};
    bool suppressPadPresses_ = false;
    bool padsToStep_ = false;
    bool changedPreview_ = false;
    bool retryMidiOffs_ = false;
    int numEvents_ = 0, numApplied_ = 0;
    std::size_t performanceCount_ = 0;
    std::uint16_t duckMask_ = 0;
    std::uint32_t mixerLocked_ = 0; // bit t = the last note of track t locked a mixer slot (its revert is due)
    MidiFxTracks midiFxTracks_[kScenes] {}; // tracks start as samples
    TrackSettings settings_[kScenes][kTracks];
    std::array<std::array<std::uint16_t, kChokeGroups>, kScenes> groups_ {}; // bit t = track t is in group g+1
    struct HeldPad
    {
        std::int8_t track = -1; // −1: the pad has not started a note
        std::int8_t semitones = 0;
        std::int32_t noteId = kNoNote;
        std::uint8_t pressure = 0;
        bool toggle = false;
        bool deckCue = false; // a DECK track's hot cue: no note, only its release counts
    };
    std::array<HeldPad, base::kPads> heldPads_ {};
    std::array<HeldMidi, kMaxHeldMidi> heldMidi_ {};
    static_assert(kMaxHeldMidi <= 64);
    std::uint64_t pressuredMidi_ = 0; // bit per held MIDI note with nonzero pressure
    std::int32_t midiRecordFrames_ = 0; // setMidiRecordFrames
    std::array<std::int32_t, kTracks> latch_ {}; // TOGGLE: the latched note per track
    void collectPreview(double bpm) noexcept;
    Preview preview_{};
    NoteEvent previewOff_{};
    int previewFrames_ = 0;
    std::array<float, model::kLockSlotCount> previewValues_{};
    LockSet previewLocks_{};
    const AttackSource* attacks_ = nullptr;
    double rate_ = base::kEngineRate;
    Strum strum_;
    // A 5 ms, eight-note sweep at 44.1 kHz has 31.5 frames between attacks.
    // Three delayed keys can land in a 64-frame block alongside the original events.
    std::array<NoteEvent, kMaxEvents + 3 * Strum::kGroups> performance_{};
    std::array<NoteEvent, kMaxEvents> events_, applied_;
    std::uint64_t dropped_ = 0;
    std::array<std::uint16_t, kTracks> hits_ {};
    std::array<std::int8_t, kTracks> chokedAt_ {}, startedAt_ {}; // this block's choke / On frame per track (−1 none)
    std::array<std::int8_t, kTracks> duckFrame_ {};
};
} // namespace engine::notes
