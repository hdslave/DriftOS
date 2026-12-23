// The motion lanes in the engine (freesp16 extra, plan §5.5): recorded parameter automation of a pattern played back
// as ModMatrix Overrides (ModSource::Motion), on the same ParamId space as the LFOs and the strip.
//
//   data       model::Track::motion — lanes {param key, pattern, points (position in steps, native value)} — are
//              compiled off the audio thread (buildMotion) into one immutable MotionSet per (scene, pattern): every
//              lane of the pattern with a known key, its points sorted by position and normalised to the ParamSpec
//              range. The engine installs it like a PatternData (swap protocol: the old one retired after ≥ 2 blocks).
//   playback   at each block start while the transport plays: the playhead in steps of the current pattern
//              ((p0 − timing.patternStartPpq) / 0.25, wrapped to the pattern's length) evaluates every lane — linear
//              between points (our choice), held before the first and after the last point; Enum / Bool destinations
//              step (no interpolation; a plug-in's: pluginMotionAt). Block rate, like the LFO; the destination ramps
//              where it is continuous.
//   priority   Motion Overrides sit under the strip's (ModSource order): touching the strip beats the recording.
//   release    transport stopped or paused, another pattern or scene, a lane removed: its contribution is cleared
//              and the destination returns to its stored or locked value (our choice: motion plays only while the
//              pattern runs).
//   live       a lane being recorded (MOTION RECORD's move, domain::Recorder; ported from tristantinus's SP-16 APP,
//              its own design) does not play while the move goes on: the knob, controller or strip is heard
//              (setLive, the bridge's ControlId::MotionLive), in the scene it records in. Released like a removed
//              lane.
//   MIDI rows a lane of a MIDI / AS-1 track's PITCH BEND, AFTER TOUCH or CC1–CC4 value (MOTION RECORD records them while
//              ACTIVE) is not a modulation destination: the lane's value at the block is kept per track (midiValue,
//              midiRows) for the MIDI stage, which sends it with each trigger in place of the stored value (a step
//              lock wins on its note) and, while the pattern plays, whenever it changes (MidiStage::laneOut). Only
//              lanes do this (an LFO or the strip on those rows still changes nothing).
//   plug-ins   a lane of a plug-in's parameter (model/PluginMotion.h) is no modulation destination either: its value at
//              the block, in the parameter's units, goes to the instance with the block's step locks and matrix offsets
//              (pluginLanes, base::ClipBlock::motion), which plays it above the held lock and gives the parameter its
//              own value back when the lane is gone (plugin::clap::Instance::syncClips). At most base::kPluginLanes a
//              track. The instance also knows which of its parameters are being recorded, taken over or held on the
//              plug-in's own screen (Instance::setMotionRest), so setLive and setTaken do not concern these lanes.
//   take-over  REC off, a parameter moved while its lane plays (domain::Recorder::takeOver; ported from
//              tristantinus's SP-16 APP, its own design) takes the lane over until the pass ends: the lane rests,
//              the control is heard, and from the next pass (or another pattern, or STOP) it plays again (setTaken,
//              the bridge's ControlId::MotionTakeOver).
//
// Real-time: process() reads the installed set and a fixed table of what it published; nothing allocates.
#pragma once

#include "base/Limits.h"
#include "base/PluginClips.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/mod/ModMatrix.h"
#include "model/Scene.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mod
{
struct MotionPoint
{
    float step = 0.0f;    // steps from the pattern start
    float value01 = 0.0f; // normalised to the destination's range
};
struct MotionLaneData
{
    std::uint8_t track = 0;
    params::ParamId dest = kNoDest;
    bool stepped = false; // Enum / Bool destinations: no interpolation
    std::int8_t midiRow = -1; // midiMotionRow(dest), set by buildMotion: a MIDI row the MIDI stage sends, or −1
    bool seams = false;       // a MIDI row with two points at one step (FREEZE TO PATTERN's passes), set by buildMotion
    std::span<const MotionPoint> points;
};
// A lane of a plug-in's parameter.
struct PluginMotionLane
{
    base::RouteTarget target;
    bool stepped = false;
    std::span<const MotionPoint> points;
};
struct MotionSet
{
    int length = 16; // lint-ok: the pattern's steps (model::Pattern::length)
    std::span<const MotionLaneData> lanes;
    std::span<const PluginMotionLane> plugins {};               // track by track
    std::array<std::uint16_t, base::kTracks + 1> pluginFirst {}; // track t's are [pluginFirst[t], pluginFirst[t + 1])
};

// Message thread: the set of `pattern` in `scene` (null when it has no playable lane); destroyMotion frees it.
// maxSteps: BAR MODE's longest pattern (model/BarMode.h).
const MotionSet* buildMotion(const model::Scene& scene, int pattern, int maxSteps = base::kStepsPerPattern);
void destroyMotion(const MotionSet* set) noexcept;
// A lane's value at `step` (exposed for the tests and the MOTION screen's preview).
float motionValueAt(std::span<const MotionPoint> points, bool stepped, double step) noexcept;
// The same for a lane of a plug-in's parameter: a stepped one holds its last value until its first point, as the pass
// before left it. A button of the plug-in that springs back so plays where it was pressed, not at the pattern's start.
float pluginMotionAt(std::span<const MotionPoint> points, bool stepped, double step) noexcept;
inline float motionValueAt(const MotionLaneData& lane, double step) noexcept
{
    return motionValueAt(lane.points, lane.stepped, step);
}
// The MIDI rows a lane plays through the MIDI stage: PITCH BEND, AFTER TOUCH, CC1 P3–P6, CC2 P1–P6, CC3 / CC4 P1–P6
// (in that order); −1 = not one.
inline constexpr int kMidiMotionRows = 2 + 4 + 3 * base::kKnobs;
int midiMotionRow(params::ParamId) noexcept;

class MotionPlayer
{
public:
    static constexpr int kMaxPublished = kTracks * kModDestsPerTrack;

    // ---- audio thread ----
    void install(int scene, int pattern, const MotionSet* set) noexcept
    {
        sets_[static_cast<std::size_t>(scene & (kScenes - 1))][static_cast<std::size_t>(pattern & (base::kPatterns - 1))] = set;
    }
    const MotionSet* installed(int scene, int pattern) const noexcept
    {
        return sets_[static_cast<std::size_t>(scene & (kScenes - 1))][static_cast<std::size_t>(pattern & (base::kPatterns - 1))];
    }
    // Before ModMatrix::applyBlock.
    void process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix) noexcept;
    void releaseAll(ModMatrix& matrix) noexcept;
    // `dest` of `track` in `scene` is being recorded (on) or not any more: its lane is not played meanwhile. At most
    // kMaxLive per track (a further one plays on).
    static constexpr int kMaxLive = 12;
    void setLive(int track, params::ParamId dest, bool on, int scene) noexcept;
    bool live(int track, params::ParamId dest, int scene) const noexcept;
    // The value a lane gives MIDI row `dest` of `track` in this block (the parameter's units, rounded); false = none.
    bool midiValue(int track, params::ParamId dest, int& value) const noexcept;
    // The MIDI rows (midiMotionRow order) of `track` with a lane value this block, and the value of one of them.
    std::uint32_t midiRows(int track) const noexcept { return midiMask_[static_cast<std::size_t>(track & (kTracks - 1))]; }
    int midiRowValue(int track, int row) const noexcept
    {
        return midi_[static_cast<std::size_t>(track & (kTracks - 1))][static_cast<std::size_t>(row % kMidiMotionRows)];
    }
    // The tracks whose plug-ins have a lane value in this block, or had one in the last (it is given back now), and a
    // track's values. Until the next process().
    std::uint32_t pluginMask() const noexcept { return pluginTracks_ | pluginBefore_; }
    std::span<const base::PluginMotion> pluginLanes(int track) const noexcept;
    // The lane slot (1/8 step of the pattern, as MOTION RECORD writes them) the block starts in; −1 = none playing.
    static constexpr int kSlotsPerStep = 8;
    int slot() const noexcept { return slot_; }
    // REC-off take-over: `dest` of `track` rests until the pass it was taken in ends (on), or at once (off). At most
    // kMaxTaken at a time (a further one plays on).
    static constexpr int kMaxTaken = 16;
    void setTaken(int track, params::ParamId dest, bool on) noexcept;
    bool taken(int track, params::ParamId dest) const noexcept;

    // ---- inspection ----
    int published() const noexcept { return count_; }
    double playheadSteps() const noexcept { return playhead_; }
    std::uint64_t refused() const noexcept { return refused_; }
    // Track exchange (Engine::exchangeStageTracks, every scene): the lanes of `scene` being recorded (live) are theirs
    // on the other lane; in the current scene (`current`) also what was published for tracks a and b, their
    // taken-over lanes and their MIDI row values (the matrix moves the contributions; the scene's new motion sets carry
    // the lanes).
    void exchangeTracks(int scene, int a, int b, bool current) noexcept;

private:
    struct Published
    {
        std::uint8_t track = 0;
        params::ParamId dest = kNoDest;
    };
    std::array<std::array<const MotionSet*, base::kPatterns>, kScenes> sets_ {};
    struct Live
    {
        params::ParamId dest = kNoDest; // kNoDest = a free entry
        std::uint8_t scene = 0;
    };
    std::array<std::array<Live, kMaxLive>, kTracks> live_ {};
    std::array<std::uint8_t, kTracks> liveCount_ {};
    std::array<std::array<std::int16_t, kMidiMotionRows>, kTracks> midi_ {};
    std::array<std::uint32_t, kTracks> midiMask_ {}; // bit r = row r of the track has a lane value this block
    bool hasMidi_ = false;
    int slot_ = -1;
    struct Taken
    {
        std::uint8_t track = 0, scene = 0, pattern = 0;
        params::ParamId dest = kNoDest; // kNoDest = a free entry
        bool placed = false;            // pass known (the first block after setTaken)
        double pass = 0.0;              // the PPQ the pass it was taken in began at
    };
    std::array<Taken, kMaxTaken> taken_ {};
    int takenCount_ = 0;
    std::array<base::PluginMotion, kTracks * base::kPluginLanes> pluginValues_ {}; // as the set's lanes
    std::array<std::uint16_t, kTracks + 1> pluginFirst_ {};
    std::uint32_t pluginTracks_ = 0, pluginBefore_ = 0;
    void playPlugins(const MotionSet* set, double steps) noexcept;
    void endTakeOvers(const MotionSet* set, const BlockContext&, const BlockBuffers::Timing&) noexcept;
    std::array<Published, kMaxPublished> pub_ {};
    std::array<Published, kMaxPublished> next_ {};
    int count_ = 0;
    double playhead_ = 0.0;
    std::uint64_t refused_ = 0;
};
} // namespace engine::mod
