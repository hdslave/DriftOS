// The ROLL's QUANTIZE dialog (SEQUENCE, note tracks): a modal popup with the quantize grid, a swing amount and
// ORIGINAL / APPLY / CANCEL. Command `seq.quantizeNotes` applies it to the screen's edit scope (the selected note's step, the
// targets, else all played bars).
#pragma once

#include <cstdint>

namespace gui
{
class ScreenHost;
}

namespace gui::screens
{
void openQuantizePopup(ScreenHost& host, int track, int bar, std::uint16_t mask);
} // namespace gui::screens
