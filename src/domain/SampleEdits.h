// The sample a track plays (BROWSE load / unload, LIB-012/013; v1 core/commands loadSample / unloadSample): one undo
// step each. A load adds the file's SampleRef to the project's pool when its id is new and points the track's
// playback at it with the whole file as the region (start 0, length = the file's frames; the file's own loop when it
// has one); LOAD TO SLICES also resets the slice grid to the default 16 slices. Unload clears the track's sample id
// (the pool keeps the entry: undo and other tracks still name it).
//
// The engine follows through domain::EngineSync (Structure::Sample → the app's sample hook). Message thread only.
#pragma once

#include "model/PlaybackGrid.h"
#include "model/Project.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace domain
{
struct SampleLoad
{
    model::SampleRef ref;                  // id = content hash, path = alias, name = file stem
    std::int64_t frames = 0;               // engine-rate frames of the decoded file
    std::optional<std::int64_t> loopStart; // the file's loop (engine-rate frames), if any
    bool resetSlices = false;              // LOAD TO SLICES
    bool keepRegion = false;               // an edit of the same sample (NORMALIZE, FADE): START / LOOP START /
                                           // LENGTH stay (clamped to the new length)
    std::optional<model::playback::RegionFrames> region {}; // audible selection inside a padded file
    std::optional<bool> loop {};                            // LOOP for the track (a live take lands looped)
    std::optional<model::StretchMode> stretch {};           // TIME STRETCH for the track (a live take's)
};

// False: nothing to do (an empty id, or the track already plays exactly this).
bool assignSample(edit::CommandBus&, int scene, int track, const SampleLoad&);
struct TrackSampleLoad
{
    int track;
    SampleLoad sample;
    std::optional<model::SliceSettings> slices; // an exact manual grid for a joined chain
};

// Prepared files onto sample tracks in one undoable project edit. No partial kit on a refused edit.
// The label must outlive the undo history (a string literal): the edits keep a view of it.
bool assignTrackSamples(edit::CommandBus&, int scene, std::span<const TrackSampleLoad>, std::string_view label);
// Replace a sample with a copy of [start, start + load.frames), rebasing its slices and region locks in one undo.
bool assignTrimmedSample(edit::CommandBus&, int scene, int track, const SampleLoad&, std::int64_t start,
                         std::int64_t sourceFrames);
bool unloadSample(edit::CommandBus&, int scene, int track);
// DISCARD of an unsaved take (SMP-010): the track's playback and slices back to what they were before the take
// (one undo step, `label`). False when they already are.
bool restoreSample(edit::CommandBus&, int scene, int track, const model::Playback&, const model::SliceSettings&,
                   std::string_view label);
} // namespace domain
