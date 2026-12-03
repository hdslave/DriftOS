#pragma once

#include "gui/core/Popup.h"

#include <functional>
#include <memory>

namespace app::chop
{
struct SlicePlan;
std::unique_ptr<gui::PopupWidget> waveformPopup(std::shared_ptr<SlicePlan>, std::function<void()> back,
                                               std::function<void(std::size_t)> edit,
                                               std::function<void(std::size_t)> audition = {},
                                               std::function<void()> stop = {});
} // namespace app::chop
