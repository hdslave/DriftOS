#pragma once

namespace gui::screens
{
enum class PluginFreezeState
{
    Empty,
    Ready,
    Printing,
    Frozen,
    Missing
};

struct PluginFreezeView
{
    PluginFreezeState state = PluginFreezeState::Empty;
    int start = 0, length = 0; // region of the selected pattern in the printed WAV
};
} // namespace gui::screens
