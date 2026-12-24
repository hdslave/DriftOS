// GENERATE on a PLUGIN track whose plug-in has a sequencer of its own (plugin/clap/OwnSequencer.h). Turning GENERATE
// on hands the plug-in the track's notes; turning it off gives back the pattern it played, unless the track has steps
// for it to play. Both follow the project's own value, so UNDO, REDO and a mapped control do the same as the key.
// Message thread.
#pragma once

#include "app/views/track/TrackShared.h"
#include "base/Limits.h"
#include "plugin/clap/OwnSequencer.h"

#include <array>
#include <string>
#include <string_view>

namespace edit
{
class ChangeSet;
}

namespace app::track
{
class PluginNotes
{
public:
    explicit PluginNotes(Shared& s) : sh_(s) {}

    // The name of the selected track's plug-in while it plays its own pattern, so the track's notes are lost.
    std::string_view playsItself();
    bool playNotes(int scene, int track); // hands it the notes. False: nothing to do
    void changed(const edit::ChangeSet&);

private:
    // The control of the plug-in in the slot, looked up once per plug-in: its texts come from the plug-in.
    plugin::clap::Instance* plugin(int scene, int track, plugin::clap::OwnSequencer& own);

    Shared& sh_;
    const void* seen_ = nullptr; // the parameter list `own_` was read from
    std::string seenId_;
    plugin::clap::OwnSequencer own_;
    std::array<std::array<std::string, base::kTracks>, base::kScenes> handed_; // the plug-in GENERATE switched, by slot
};
} // namespace app::track
