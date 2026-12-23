// The SEQUENCE screen's pattern data (view "sequence"): the selected track's cells of the current scene / pattern and
// the playing step. The domain layer keeps it current (v1 read m2::Session::patternLength / cell and the playhead
// feed). Null: an empty 16-step pattern, nothing playing.
#pragma once

#include "gui/widgets/PianoRoll.h"
#include "gui/widgets/StepGrid.h"

#include "base/Limits.h"
#include "base/StepMask.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
// "sequence.controls" supplies the strip between draws without rebuilding the generated grid.
// The stored offsets and counts are fallbacks when the step has no explicit lock.
struct SequenceControls
{
    std::uint64_t projectGeneration = 0;
    int length = kStepsPerBar;          // pattern length in steps (4–128)
    int maxBars = base::kBarsPerPattern; // BAR MODE: 4 in 4 BARS (SHIFT shows no BAR5–BAR8, LENGTH stops at 64)
    // POLYMETER: the selected track's loop (first step 0-based, steps), RATE (0 1/32 … 5 1/4, 2 = 1/16) and the
    // pattern's RESET (0 FREE, 1 PATTERN, 2–6 = 1, 2, 4, 8, 16 BARS). playStep follows the track's own loop.
    int loopStart = 0, loopLength = kStepsPerBar, rate = 2, reset = 0;
    std::array<std::int8_t, base::kStepsPerPattern> offsets {};
    std::array<std::uint8_t, base::kStepsPerPattern> counts {};
    bool hasBursts = false;
    bool noteTrack = false; // MIDI / AS-1 / PLUGIN: the SEQUENCE screen offers the piano roll
    int drumPadRoot = -1;  // when set, open the roll and fit at least these sixteen drum pitches
};

struct SequenceView : SequenceControls
{
    std::array<StepCellView, base::kStepsPerPattern> cells {}; // the selected track's steps (0-based)
    int playStep = 0;                                          // 1–128 while the transport plays this pattern, 0 = none
    double retriggerSwing = 0.0;
    float playFraction = 0;                                    // position inside the playing step 0–1
    // The recorded note held right now on the selected track while REC plays (the roll's growing rectangle):
    // 0-based track and pattern step, −1 = none; recHeldSteps grows while the pad or key is held (in steps).
    std::span<const RollNote> liveNotes {};
    int recTrack = -1, recStep = -1;
    float recHeldSteps = 0.0f;
    int sliceCount = 0;                                        // playable slices in the selected sample
    // GENERATE: the grid shows the rhythm the track will play. `programmed` is the stored triggers underneath it
    // (bit s = step s holds one), so CLEAR still counts those.
    bool generative = false;
    std::string_view genCell = "EUCLID";
    bool genGroove = false;
    int genHits = 4, genLength = 16, genPart = 0, genRoute = 0, genWoggle = 0, genBurst = 0;
    base::StepMask programmed {};
    base::StepMask stepOffsets{}; // QUANTIZE clears step offsets, never the track default
    std::span<const gui::RollNote> notes {}; // the track's sounding notes when noteTrack (derived from its steps)
};
} // namespace gui::screens
