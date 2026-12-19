// SEND TO PAD: the sixteen pads in the order they stand on the unit, to put a slice or a selection on another track
// (CHOP, SAMPLING/EDIT, CHOP on a file). Hit the pad itself, tap it on the screen, or turn and push the rotary. Pads
// whose track is not a SAMPLE track, and the source's own, are greyed and refuse. BACK or a tap outside cancels.
#pragma once

#include "gui/core/Popup.h"

#include <functional>
#include <memory>
#include <string>

namespace gui::popups
{
struct PadPickRequest
{
    std::string title;
    int source = 0; // 1–16: the track the audio comes from; 0 = none (a file)
    std::function<void(int track0)> onPick;
};
std::unique_ptr<PopupWidget> padPicker(PadPickRequest);
} // namespace gui::popups
