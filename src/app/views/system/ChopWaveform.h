#pragma once

#include "gui/core/Popup.h"

#include <cstddef>
#include <functional>
#include <memory>

namespace app::chop
{
struct SlicePlan;

// What the editor asks of its owner. Empty ones hide or grey their tool.
struct WaveformActions
{
    std::function<void()> back;
    std::function<void(std::size_t slice)> edit;
    std::function<void(std::size_t slice)> audition;
    std::function<void()> stop;
    // ZERO SNAP: line `line` (slice `line`'s start; the slice count = the end) goes to the zero crossing nearest to it
    // (`direction` 0, a touch) or to the first one at or past it that way (−1, 1: a knob's turn). The file is read on a
    // worker; the plan's line moves when the answer comes, unless it was moved again meanwhile.
    std::function<void(std::size_t line, int direction)> snap;
    std::function<void(std::size_t slice, int track0)> toPad;
};
std::unique_ptr<gui::PopupWidget> waveformPopup(std::shared_ptr<SlicePlan>, WaveformActions);
}
