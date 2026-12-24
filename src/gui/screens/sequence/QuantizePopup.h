// The QUANTIZE dialog of a note track (SEQUENCE, STEP and ROLL): a modal popup with the quantize grid, a swing amount,
// ORIGINAL (the notes as they were played) and CANCEL / APPLY. Command `seq.quantizeNotes` applies it to `steps` (the
// selected note's step or the targets), or to every bar without any.
#pragma once

#include "base/StepMask.h"

namespace gui
{
class ScreenHost;
}

namespace gui::screens
{
void openQuantizePopup(ScreenHost& host, int track, const base::StepMask& steps);
} // namespace gui::screens
