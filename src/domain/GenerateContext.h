#pragma once

#include "base/StepMask.h"
#include "domain/StepEdits.h"
#include "engine/seq/DrumKit.h"
#include "engine/seq/GenNotes.h"
#include "engine/seq/Generative.h"
#include "engine/seq/KitWindow.h"

#include <array>
#include <optional>

namespace domain
{
// Resolve names and grid information once for a view or print operation, never per step.
// DRUM MACHINE: the voices are the track's drums, and beside each drum whoever else plays it, as the engine has them
// (engine/seq/DrumMachine.h). pick() a drum, then ask as for a track. Without `asKit` the voices stay the tracks.
struct GenerateContext
{
    // `maxSteps`: the longest pattern that plays (BAR MODE). `inspectSteps`: rolls() will be asked.
    GenerateContext(const model::Project&, TrackPattern, double bpm, int maxSteps = base::kStepsPerPattern,
                    bool inspectSteps = true, bool asKit = true);
    engine::seq::RollContext rolls(const engine::seq::GenPosition&, engine::seq::GenClock, int length,
                                   int phase, bool oddStart = false) const noexcept;
    const engine::seq::GenSpec& selected() const noexcept { return tracks[static_cast<std::size_t>(voice)]; }
    void pick(int drum) noexcept { voice = kit.on ? drum : at.track; }
    // The selected voice has a written note on this step, as its generator reads it.
    bool stored(int step) const noexcept;
    // ... or one that rests while DRUM MACHINE plays its own.
    bool written(int step) const noexcept;
    // What every drum does on grid point `phase` of the track's loop. A drum that is off rests.
    using DrumSteps = std::array<engine::seq::GenDecision, engine::seq::drums::kDrums>;
    DrumSteps drumsAt(const engine::seq::GenPosition&, engine::seq::GenClock, int length, int phase,
                      bool oddStart = false) const noexcept;
    // DRUM MACHINE: a written note sounds on this step beside what the drums do there.
    bool writtenPlays(int step, const DrumSteps&) const noexcept;

    const model::Project& project;
    TrackPattern at;
    std::array<engine::seq::GenSpec, base::kTracks> tracks{};
    engine::seq::KitSteps steps{}; // the strokes written in the pattern, filled while a generator reads them
    unsigned solo = 0, candidates = 0;
    int linked = 0;
    bool responding = false;
    bool directed = false; // the participating voices need their positions resolved by time
    int voice = 0; // the track, or a drum
    engine::seq::drums::Kit kit{};
    engine::seq::GenSpec machine{};                      // DRUM MACHINE: the track's own settings
    // How late SWING plays the point, in 1/300 of the track's step.
    int swing(int length, int phase, bool oddStart) const noexcept;
    // What the track has on a point of its cycle, or on one after its end (engine::seq::sungAt).
    engine::seq::GridStep stepAt(engine::seq::GenClock, int length, int point, bool oddStart) const noexcept;
    // What the line plays on a step that GENERATE decided as `d`, as the engine plays it.
    engine::seq::GenNotes line(const engine::seq::GenPosition&, const engine::seq::GenDecision& d, bool sliced,
                               engine::seq::GenClock, int length, int phase, bool oddStart) const noexcept;
    std::array<base::StepMask, base::kTracks> strokes{}; // ... and the written steps of each voice

private:
    void drums(int maxSteps);
    // Every voice of the step, and how late SWING plays it. A kit has one row for all its drums.
    engine::seq::RollRow row(const engine::seq::GenPosition&, engine::seq::GenClock, int length,
                             int phase) const noexcept;
    // One preview or WRITE STEPS pass can revisit the same RANDOM HALF
    // neighbours on every step. Only the deterministic draw parity is cached.
    mutable std::array<engine::seq::RandomHalf, base::kTracks> half_{}, drawn_{};
    // What the voices do on the steps around the last one asked for, as the engine keeps it. Made on first use.
    mutable std::optional<std::array<engine::seq::KitMemory, base::kTracks>> memory_{};
};
// A step of the pattern that sounds a note.
bool strikes(const model::Pattern&, int track, int step) noexcept;
} // namespace domain
