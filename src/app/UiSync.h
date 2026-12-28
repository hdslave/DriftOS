// The GUI's view state from the document and the engine (plan §12.2; v1 ModelParamAccess fillTrackSummaries and the
// shell's pollFeeds): once per frame, before Shell::frame, the track summaries of the current scene (type badge, name,
// stretch badge, loop glyph, mute / solo, a THRU track's missing SOURCE), the context bar's BPM / SCENE / PATTERN / position, the playing flag, the
// master fader, and the engine's meter / playhead snapshots for the shell's EngineFeeds.
//
// The summaries' names point into the project or plug-in scan: valid for the same UI-thread iteration.
// Message thread only, no allocation.
#pragma once

#include "engine/Engine.h"

namespace model
{
struct Project;
struct TrackLoops;
}

namespace plugin::scan
{
class Scanner;
}

namespace gui
{
struct UiState;
class EngineFeeds;
namespace popups
{
struct InputSourcesView;
}
} // namespace gui

namespace app
{
// The UI state of the project (the engine's feed may be null: no engine, e.g. a GUI test or no audio device). `inputs`:
// the audio inputs the running devices deliver (view "audio.inputs"); a THRU track whose SOURCE they lack is marked
// missing (the HOME tile's ⚠, UID-504). The scanner supplies names for plug-in assignments saved without one.
void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs = nullptr,
                 const plugin::scan::Scanner* scanner = nullptr) noexcept;
// The 0-based step being heard, wrapping across passes of the same run. Returns -1 before a run is audible.
int heardPatternStep(const engine::UiFeed& feed, int length, float* fraction = nullptr) noexcept;
// The selected track's cursor, on its own grid when it has one. The global transport stays on pattern time.
int heardTrackStep(const engine::UiFeed&, int length, const model::TrackLoops&, int track,
                   float* fraction = nullptr) noexcept;
// The engine's feed into the shell's EngineFeeds (meters, play positions).
void supplyFeeds(gui::EngineFeeds& feeds, const engine::UiFeed& feed) noexcept;
} // namespace app
