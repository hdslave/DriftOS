// How PluginTracks and PluginFxSlots bring a slot's plug-in up (create, state, activate, warm-up, install).
#pragma once

namespace plugin::host
{
struct BringUp
{
    // Silent blocks the message thread runs before the engine gets the instance (clap::Instance::warmUp), so what a
    // plug-in does on its first blocks does not land on the audio thread. 0 = none.
    int warmUpBlocks = 0;
};
} // namespace plugin::host
