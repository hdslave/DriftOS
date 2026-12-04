// Dynamic recording into the document (plan §3 domain/Recording; v1 StepController's recording part, spec SEQ-013/041/
// 046, EDT-U3): the engine's sequencer records while REC is armed and the transport runs, and reports each recorded
// hit (EngineEvent::RecordedHit: track, step, velocity, micro-timing, a pitched hit's semitones) and each step ERASE
// removed (ErasedStep). This class writes them into the current pattern as step edits, all of one recording pass in
// one CommandGroup labelled "RECORD" — one undo step (EDT-U3), the one SHIFT + REC undoes (A p.23, p.89). The pass
// closes when the transport stops or REC goes off (update()).
//
//   RecordedHit   the step's cell: FULL, the hit's velocity, its offset (−23…+23 of 1/24 step); a pitched hit on a
//                 sample track also locks PITCH to the track's pitch + the semitones played (SEQ-041: the step replays
//                 what was heard)
//   ErasedStep    the step's trigger is removed (its locks stay)
//   MIDI IN keys  (origin kOriginMidi) on a MIDI / AS-1 track: the keys that land on one step during the pass form
//                 its chord (the rule follows tristantinus's SP-16 APP, its own design; how a chord is kept is this
//                 recorder's): the first key on a step in the pass replaces what the step played (its notes and
//                 LENGTH), each later one adds to it. NOTE = the lowest key as heard (the track's NOTE + the key's
//                 semitones, less the track's TRANSPOSE, which playback adds again), NOTE2–4 = the others above it
//                 (0 = OFF); a MIDI track keeps four keys (a fifth replaces the softest when louder), an AS-1 track
//                 the latest one. VELOCITY = the loudest key (cell and lock). RecordedLength sets LENGTH to the
//                 longest key's hold, in quarter steps (0.25–64); a key held past the pass's end keeps the track's
//                 LENGTH.
//
// Message thread only.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <map>
#include <string_view>
#include <tuple>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
}

namespace domain
{
class Recorder
{
public:
    explicit Recorder(edit::CommandBus& bus) noexcept : bus_(bus) {}

    // True when the event was a recording event (written into scene / pattern, the engine's current ones).
    bool onEvent(const engine::EngineEvent& e, int scene, int pattern);
    bool recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value);
    // Once per UI frame: the pass ends when REC is off or the transport is not running.
    void update(bool armed, bool running);

    bool passOpen() const noexcept { return open_; }
    std::uint64_t recorded() const noexcept { return recorded_; }
    std::uint64_t erased() const noexcept { return erased_; }

private:
    void begin();
    bool recordKey(const engine::EngineEvent& e, int scene, int pattern);
    bool recordLength(const engine::EngineEvent& e);

    // The chord a step collects during the open pass (MIDI IN keys of MIDI / AS-1 tracks).
    using StepKey = std::tuple<int, int, int, int>; // scene, pattern, track, step
    struct Chord
    {
        std::array<int, base::kMidiNotesPerStep> keys {}, velocities {}; // NOTE + NOTE2–4
        int count = 0;
        float length = 0.0f; // steps, the longest key's hold so far (0 = none released yet)
    };
    std::map<StepKey, Chord> chords_;

    edit::CommandBus& bus_;
    bool open_ = false;
    std::uint64_t recorded_ = 0, erased_ = 0;
};
} // namespace domain
