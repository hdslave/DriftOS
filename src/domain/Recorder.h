// Dynamic recording into the document (plan §3 domain/Recording; v1 StepController's recording part, spec SEQ-013/041/
// 046, EDT-U3): the engine's sequencer records while REC is armed and the transport runs, and reports each recorded
// hit (EngineEvent::RecordedHit: track, step, velocity, micro-timing, a pitched hit's semitones) and each step ERASE
// removed (ErasedStep). This class writes them into the current pattern as step edits, all of one recording pass in
// one CommandGroup labelled "RECORD" — one undo step (EDT-U3), the one SHIFT + REC undoes (A p.23, p.89). The pass
// closes when the transport stops or REC goes off (update()).
//
//   RecordedHit   the step's cell: FULL, the hit's velocity, its offset (−47…+47 of 1/48 step; a note track's notes
//                 hold what is finer than that, below, so they play when they were played); a pitched hit on a
//                 sample track also locks PITCH to the track's pitch + the semitones played (SEQ-041: the step replays
//                 what was heard); a SLICE-mode pad's hit also locks SLICE to the slice it played
//   ErasedStep    the step's trigger is removed (its locks stay)
//   MIDI IN keys  (origin kOriginMidi) on a MIDI / AS-1 track: the keys that land on one step during the pass form
//                 its chord (the rule follows tristantinus's SP-16 APP, its own design; how a chord is kept is this
//                 recorder's): the first key on a step in the pass replaces what the step played (its notes and
//                 LENGTH), each later one adds to it. NOTE = the lowest key as heard (the track's NOTE + the key's
//                 semitones, less the track's TRANSPOSE, which playback adds again, or as played for a plug-in that
//                 adds TRANSPOSE to live notes too), NOTE2–8 = the others above it (0 = OFF); a MIDI track keeps
//                 eight keys (a ninth replaces the softest when louder), an AS-1 track the latest one. VELOCITY =
//                 the loudest key (cell and lock). RecordedLength sets LENGTH to the longest key's hold, as played (up
//                 to 64 steps); a key held past the pass's end keeps the track's LENGTH. A softer key and one
//                 released sooner keep their own velocity and length (model::kNoteVelSlots, kNoteLenSlots).
//                 The step's OFF SET is its first key's start, rounded down; each key holds the rest and what it comes
//                 later (kNoteDelaySlots), so a chord plays as it was rolled. PAD QUANTIZE puts them all on its line,
//                 and each remembers where it was played (model::StepLock::takeAt), which the piano roll's ORIGINAL
//                 brings back (RollEdits.h).
//   SCALE pads    (pitched; a pad or the strip's REPEAT) on a MIDI / AS-1 / PLUGIN track: each pad is a key of its step's
//                 chord, as MIDI IN keys are (so a chord played on several pads records every pad, not the track's
//                 NOTE alone). Unlike a key: VELOCITY is not locked (a pad plays at the track's VELOCITY, its own when
//                 that is OFF, as the step does), the step's LENGTH stays until the pad lifts (issue #64: a pad's
//                 release sets LENGTH as a key's does), its own velocity is kept where the step plays it (not under a
//                 MIDI track's fixed VELOCITY), and a pad alone on its step leaves NOTE2–8
//                 unlocked (it sounded the track's NOTE2–8 too; a DRUM MAP pad sounded its drum note alone: OFF).
//   pads          (origin kOriginLive) a pad recorded on a note track (MIDI / AS-1 / PLUGIN) sets its step's LENGTH
//                 the same way: the longest hold on the step in the pass, so the step sounds as long as the pad was
//                 held (a plug-in's slow attack makes that its loudness too). Until the release, and for a pad held
//                 past the pass's end, the step keeps the LENGTH it had. Sample tracks have no LENGTH.
//
// MOTION RECORD moves (ported from tristantinus's SP-16 APP, its own design): a parameter moved while REC + PLAY (a
// knob, a controller, the touch strip) is one move of its track and parameter while it goes on: until kMotionHoldMs
// after the last motionMove(), or for as long as its caller keeps reporting it (the touch strip reports what it
// applies every frame). The move writes the lane's points (buckets of 1/8 step) at the position being heard, in the
// pass's undo step, so that the lane plays back what was heard:
//   - while the move goes on its value is held: each report and each frame samples it at the bucket being heard
//   - a bucket keeps the first value the move gave it (the value at the bucket's start), so the playback's line runs
//     from there to the next bucket's value and never runs ahead of the sweep; a later change inside the bucket lands
//     on the next one
//   - only a change writes: a value that stays is written once, at the last bucket it was seen at, when it changes or
//     the move ends (the playback holds, then moves)
//   - the old points of the buckets the move passed over go (a pass overwrites exactly where it moved; the rest of the
//     lane stays)
//   - the move ends kMotionHoldMs after its last report; a report within kMotionJoinMs of the last one continues it,
//     joined by a straight line when it is at most kMotionJoinBuckets further on (a slow turn stays one move)
//   - while a move goes on (until it is forgotten, kMotionJoinMs after its last report) its lane does not play: onLive
//     tells the engine, so the knob, controller or strip is heard instead of the lane being replaced
//   - a report made while the output still plays what came before the pattern's run (MotionClock::beforeRun: just
//     after a switch) waits: its move begins once the run is heard, unless its hold has ended by then
// A plug-in's parameter is recorded the same way, whatever moved it: an encoder, HOME's knobs, a mapped controller or
// the plug-in's own screen (app::PluginHost says what moved, its instrument's or an insert's). Its lane's key names the
// insert, the plug-in and the parameter (model/PluginMotion.h) and the move carries the parameter's name and range,
// which no catalogue has. While a finger rests on a control of the plug-in's screen the move goes on, as the strip's
// does. SEND and MASTER plug-ins belong to no track: not recorded.
// The strip's PITCH on a MIDI / AS-1 track records its PITCH BEND row: BIPOLAR centre 64 = 0, linear to 8191 at the
// top and to −8192 at the bottom; UP 0 at the bottom, linear to 8191 at the top (the strip's PITCH law; our choice).
//
// Take-over (ported from tristantinus's SP-16 APP, its own design): a parameter moved while the pattern plays and the
// move is not recorded (REC off, or MOTION RECORD off on the track) while its lane plays takes the lane over until the
// pass ends: the control is heard, nothing is recorded, then the lane plays again. onTakeOver tells the engine (which
// ends it with the pass too); takenOver() is the M badges' dim mark. The touch strip does not take over: on a SAMPLE /
// THRU track it already wins while touched (its USER items override the lane, PITCH bends on top of it), and on a
// MIDI / AS-1 track it sends nothing to the synth that could replace the lane.
//
// Message thread only.
#pragma once

#include "base/Limits.h"
#include "domain/NoteSteps.h"
#include "domain/StepChord.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace edit
{
struct StepAt;
class CommandBus;
}
namespace engine
{
struct EngineEvent;
}
namespace model
{
struct Pattern;
struct Project;
}
namespace model::pluginmotion
{
struct Target;
}

namespace domain
{
// A plug-in parameter that moves (null: one of the app's own, which the catalogue describes).
using PluginTarget = std::shared_ptr<const model::pluginmotion::Target>;

// Where the transport is, for MOTION RECORD: the engine's current scene / pattern, the position being heard and where
// the current pass of the pattern began (engine::UiFeed's heardPpq / patternStartPpq).
struct MotionClock
{
    int scene = 0, pattern = 0;
    double heardPpq = 0.0, patternStartPpq = 0.0;
    // Where the pattern's run began to play (the feed's runStartPpq: a switch's boundary, also under SWITCH MODE
    // CONTINUE, whose first pass began before it; a start; a locate off the run's passes). Heard before it = still
    // what played before (the output latency after a switch): no point of this pattern.
    double runStartPpq = 0.0;
    bool beforeRun() const noexcept { return heardPpq < runStartPpq - 1e-9; }
};

// The touch strip as the surface sees it in a UI frame (MOTION RECORD of PITCH / USER1 / USER2).
struct StripTake
{
    int mode = 0;              // model::ribbon::Mode
    int position = -1;         // touched, or latched under HOLD; −1 = none
    std::uint16_t targets = 0; // bit t = the strip's PITCH / USER act on track t now (the engine's)
    int pitchMode = 0;         // model::ribbon::PitchMode (PITCH MODE: BIPOLAR / UP)
};

// What MOTION RECORD records on a track (its knobs, controllers and the strip): VOLUME, PAN, SEND, PITCH, AMP
// ENVELOPE, GRAIN / WAVE and the insert FX knobs; on a MIDI / AS-1 track also its MIDI rows (PITCH BEND, AFTER TOUCH,
// the CC1–CC4 values), each only while it is ACTIVE and its page is not bypassed (what is not sent is not recorded).
// The parameters of the track's plug-ins, instrument and inserts, too.
bool motionRecordable(const model::Project&, int scene, int track, std::string_view key) noexcept;

class Recorder
{
public:
    static constexpr double kMotionHoldMs = 150.0;  // a move keeps its value this long after its last report
    static constexpr double kMotionJoinMs = 500.0;  // a change this soon after the last report continues the move
    static constexpr int kMotionBuckets = 8;        // lane buckets per step
    static constexpr int kMotionJoinBuckets = 4 * kMotionBuckets; // a continued move joins at most this far on

    explicit Recorder(edit::CommandBus& bus) noexcept : bus_(bus) {}

    // True when the event was a recording event (written into scene / pattern, the engine's current ones).
    bool onEvent(const engine::EngineEvent& e, int scene, int pattern);
    // One point of a lane at `step` (its bucket), no move: true when it was written. Nothing is written for a MIDI row
    // the track does not record now (motionRecordable: after a new TRACK TYPE, a row made inactive); the strip's USER
    // items write their other parameters (AMP ENV VELOCITY …) as before.
    bool recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value,
                      const PluginTarget& plugin = {});
    // UTILITY's REC INTO OFF LANE: a point recorded into a lane that is OFF turns it ON (true, the default) or leaves it
    // OFF with the point kept (scenes::recordMotionPoint).
    void setOffLaneTurnsOn(bool on) noexcept { offLaneOn_ = on; }
    bool offLaneTurnsOn() const noexcept { return offLaneOn_; }
    // UTILITY's BAR MODE (model/BarMode.h): MOTION RECORD places a move on the pattern as it plays (64 steps in 4 BARS).
    void setMaxPatternSteps(int steps) noexcept { maxSteps_ = steps; }
    int maxPatternSteps() const noexcept { return maxSteps_; }
    bool motionRecordable(int scene, int track, std::string_view key) const noexcept; // in the current document
    // MOTION RECORD: `key` of `track` stands at `value` now (a change, or the same value still applied). False when
    // nothing records (MOTION RECORD off on the track, an unknown key, no room for one more plug-in lane:
    // scenes::roomForPluginLane). A plug-in parameter's key comes with its `plugin`.
    bool motionMove(const MotionClock&, int track, std::string_view key, double value, double nowMs,
                    const PluginTarget& plugin = {});
    // MOTION RECORD of the touch strip, once per UI frame before motionFrame() (null = not recording): what the strip
    // applies to each target track with MOTION RECORD on is a move of that lane, reported every frame while the strip
    // acts (HOLD included): PITCH = the track's PITCH (its value + the strip's cents) on a sample track, USER1 / USER2 =
    // each item's parameter. When the strip stops acting on a lane (released without HOLD, HOLD off, another mode, the
    // track no longer a target) the lane gets the value the parameter returns to: its own.
    void stripFrame(const MotionClock*, const StripTake&, double nowMs);
    // Once per UI frame: holds end, moves are forgotten. Null = not recording (stopped, REC off): every move ends
    // where it is and its lane plays again.
    void motionFrame(const MotionClock*, double nowMs);
    int motionMoves() const noexcept { return static_cast<int>(moves_.size()); }
    // A move of (scene, pattern, track, key) records now (its hold has not ended; an empty key = any of the track's):
    // MOTION's and the M badges' RECORDING mark.
    bool moving(int scene, int pattern, int track, std::string_view key) const noexcept;
    // A move in `scene` began (true) or was forgotten (false): its lane is not played meanwhile.
    std::function<void(int scene, int track, std::string_view key, bool live)> onLive;
    // Take-over: `key` of `track` was moved and not recorded while the clock's pattern plays. True when a lane of it
    // plays there (ON, with points), which is then taken over until the pass ends.
    bool takeOver(const MotionClock&, int track, std::string_view key);
    // Once per UI frame: a take-over ends when the pass it was taken in ended (the clock's patternStartPpq changed,
    // another scene or pattern) or nothing plays (null).
    void takeOverFrame(const MotionClock* playing);
    bool takenOver(int scene, int pattern, int track, std::string_view key) const noexcept; // empty key = any of the track's
    std::function<void(int scene, int track, std::string_view key, bool on)> onTakeOver;
    NoteKeeper keepsNote; // which notes of a step stay when a later pass records another there
    // Tracks a and b of `scene` exchanged lanes (TRACK SETTING's swap, when the model swapped them; the engine moves
    // its lanes' state in the block that applies the exchange): a move still recording, a take-over, the strip's lanes
    // and a step's MIDI IN chord go on with the track they belong to. `engineMoved` false: the engine kept that state
    // on the old lanes (the exchange could not be posted), so the moves and take-overs of the two tracks are sent
    // again (onLive, onTakeOver: ended on the old lane, begun on the new one).
    void exchangeTracks(int scene, int a, int b, bool engineMoved = true);
    // Once per UI frame: the pass ends when REC is off or the transport is not running.
    void update(bool armed, bool running);

    bool passOpen() const noexcept { return open_; }
    std::uint64_t recorded() const noexcept { return recorded_; }
    std::uint64_t erased() const noexcept { return erased_; }

private:
    struct Move
    {
        int scene = 0, pattern = 0, track = 0;
        std::string key;
        PluginTarget plugin;    // a plug-in parameter's
        int buckets = 1;        // the pattern's buckets when the move began
        long long lastAbs = 0;  // the last point's bucket, counted from the transport's start
        int lastRel = 0;        // the same bucket in the pattern (0 … buckets − 1)
        double written = 0.0;   // the last point's value
        long long tailAbs = -1; // the last bucket the written value was seen still standing at, not written yet (−1 none)
        int tailRel = 0;
        double value = 0.0;     // the value standing now
        double seenMs = 0.0;    // the last report
        double sampleMs = 0.0;  // the last point or still sample
        bool ended = false;     // the hold ended (the move may still be joined)
    };
    struct Where
    {
        long long abs = 0;
        int rel = 0, buckets = 1; // the bucket in the pattern and the pattern's bucket count
    };
    void begin();
    // A MIDI IN key, or a SCALE pad (`pad`), into its step's chord. Nothing when no step could hold its note.
    void recordKey(const engine::EngineEvent& e, int scene, int pattern, bool pad);
    bool recordLength(const engine::EngineEvent& e);

    // The chord a step collects during the open pass (MIDI IN keys and SCALE pads of note tracks).
    using StepKey = std::tuple<int, int, int, int>; // scene, pattern, track, step
    struct Key
    {
        int note = 0, velocity = 0;
        float length = 0.0f; // steps, its longest hold so far (0 = not released yet)
        double at = 0.0;     // its start, in 1/16 notes after the step's grid point
        std::optional<Take> take {}; // where it was played, when a QUANTIZE moved it
        bool before = false;         // of the step as this pass found it
    };
    struct Chord
    {
        std::array<Key, base::kMidiNotesPerStep> keys {}; // NOTE + NOTE2–8, as they came
        int count = 0;
        bool locksVelocity = false; // a MIDI IN key set the step's VELOCITY lock
        double line = 0.0; // where its hits' grid point plays: at the track's OFF SET when the first is right on it
        Chord sorted() const;       // lowest first, as the step's NOTE … NOTE8
        // The step still holds these notes: nothing but this pass's keys has changed them.
        bool isOn(const model::Pattern&, int step, int track, bool mono) const;
    };
    void writeOwnValues(const StepKey&, const Chord&);
    void writeStarts(const edit::StepAt&, const Chord& sorted, int offset48);
    std::map<StepKey, Chord> chords_;
    // The steps this pass recorded a key or a pad on, on a note track: the longest hold so far, in steps (0 = none
    // released).
    std::map<StepKey, float> holds_;
    bool offLaneOn_ = true; // REC INTO OFF LANE: TURN ON
    int maxSteps_ = base::kStepsPerPattern; // BAR MODE

    bool where(const MotionClock&, Where&) const;
    void sample(Move&, const Where&, double nowMs);
    void put(Move&, long long abs, int rel, double value, double nowMs, bool still);
    void flushTail(Move&);
    void eraseBuckets(const Move&, int from, long long count);
    void forget(std::size_t index);
    void startWaiting(const MotionClock* c, double nowMs);

    struct Waiting // a report made before the run was heard (motionMove)
    {
        int scene = 0, pattern = 0, track = 0;
        std::string key;
        PluginTarget plugin;
        double value = 0.0, seenMs = 0.0;
    };
    std::vector<Waiting> waiting_;

    struct StripLane
    {
        int scene = 0, pattern = 0, track = 0;
        std::string key;
    };

    struct TakeOver
    {
        int scene = 0, pattern = 0, track = 0;
        std::string key;
        double pass = 0.0; // the clock's patternStartPpq when it was taken
    };

    edit::CommandBus& bus_;
    std::vector<Move> moves_;
    std::vector<TakeOver> takeOvers_;
    std::vector<StripLane> stripLanes_, stripNow_; // the strip's lanes in the last frame / this one
    bool open_ = false;
    std::uint64_t recorded_ = 0, erased_ = 0;
};
} // namespace domain
