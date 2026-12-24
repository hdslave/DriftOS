// Lossless audio → message-thread events (plan §5.1 step 14): recorded steps, erased steps, switch done,
// live-sampling marks, overloads. Trivially copyable; an SPSC queue carries them, drained once per UI frame.
#pragma once

#include <cstdint>
#include <type_traits>

namespace engine
{
struct EngineEvent
{
    enum class Kind : std::uint8_t
    {
        RecordedHit,
        ErasedStep,
        SwitchDone,
        LiveSampleMark,
        Overload,
        // The MIDI stage (engine/midi_rt, plan §9.4): what MIDI IN changed, for the model and the display.
        MidiParam,  // a received CC set a parameter: value = params::ParamId, step = scene, track; amount = the value
                    // in parameter units (already applied in the engine: the domain updates the model, no repost)
        SyncTempo,  // the followed tempo (MIDI clock / PRO DJ LINK) for BPM/QUANTIZE: amount = BPM (0 = none/lost)
        MidiActivity, // input on port `track` (at most every 50 ms per port): the MIDI indicator
        // Mute latch (freesp16, engine/seq/ScenePatternSwitcher.h): origin kLatchLanded = the armed mutes landed in
        // (scene, pattern) at frame `step` of the block, value = the muted track bits (as std::uint16_t), unmuted =
        // the unmuted ones (already applied in the engine: the domain writes them into the model, one undo step).
        // kLatchCanceled: the transport stopped with tracks armed, nothing changed.
        MuteLatch,
        // A recorded MIDI IN key (origin kOriginMidi) or pad (kOriginLive) on a note track was released: step, scene,
        // pattern = where its RecordedHit went, semitones and pitched as there, amount = how long it was held, in steps
        // (the recorder sets the note's and the step's LENGTH from it).
        RecordedLength
    } kind = Kind::RecordedHit;
    std::uint8_t track = 0, step = 0;
    std::int16_t value = 0;   // velocity, scene × kPatterns + pattern, mark index … per kind
    std::int8_t offset48 = 0; // micro-timing of a recorded hit, −47…+47 in 1/48 step (SEQ-005)
    // RecordedHit, in 1/16 notes after the step's (swung) grid point, as offset48 but exact: where the hit plays, and
    // where it was played before PAD QUANTIZE moved it.
    float plays = 0.0f, played = 0.0f;
    std::uint8_t origin = 0;  // RecordedHit: kOriginLive (a pad), kOriginRepeat (strip REPEAT), kOriginMidi (MIDI IN)
    static constexpr std::uint8_t kOriginLive = 0, kOriginRepeat = 1, kOriginMidi = 2;
    static constexpr std::uint8_t kLatchLanded = 0, kLatchCanceled = 1; // MuteLatch's origin
    // RecordedHit: a pitched hit (a MIDI note, a SCALE pad) and the semitones it played at (NoteEvent::semitones);
    // the recorder stores them as the step's PITCH lock (SEQ-041: the step replays what was heard).
    std::int8_t semitones = 0;
    bool pitched = false;
    // RecordedHit, RecordedLength: the track's plug-in adds TRANSPOSE itself, to this live note as to the step that
    // will replay it.
    bool ownTranspose = false;
    // RecordedHit: the slice a SLICE-mode pad played (0 = slice 1; −1 = none); the recorder stores it as the step's
    // SLICE lock, so that the step replays the slice that was heard.
    std::int8_t slice = -1;
    // RecordedHit / ErasedStep: the pattern the engine recorded into (−1 = not said: the UI's current one). A hit heard
    // before a pattern switch goes to the pattern that was playing.
    std::int8_t scene = -1, pattern = -1;
    float amount = 0.0f; // MidiParam / SyncTempo / RecordedLength
    std::uint16_t unmuted = 0; // MuteLatch: the tracks the latch unmuted
    // The track exchanges the engine had applied when it pushed this (EventQueue): an event that predates an exchange
    // names its tracks as they were (domain::EventExchange).
    std::uint32_t exchanges = 0;
};
static_assert(std::is_trivially_copyable_v<EngineEvent>);

// Where the engine's stages push events (the bridge's queue; tests use a vector). False = the queue is full (the
// event is dropped and counted by the queue).
class EventSink
{
public:
    virtual bool pushEvent(const EngineEvent&) noexcept = 0;

protected:
    ~EventSink() = default;
};
} // namespace engine
