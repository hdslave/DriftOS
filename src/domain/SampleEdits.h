// The sample a track plays (BROWSE load / unload, LIB-012/013; v1 core/commands loadSample / unloadSample): one undo
// step each. A load adds the file's SampleRef to the project's pool when its id is new and points the track's
// playback at it with the whole file as the region (start 0, length = the file's frames; the file's own loop when it
// has one). BROWSE resets the grid for a new sample or an explicit LOAD TO SLICES. Unload clears the track's sample id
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
#include <vector>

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
    bool resetSlices = false;              // new material or an explicit grid reset
    bool keepRegion = false;               // an edit of the same sample (NORMALIZE, FADE): START / LOOP START /
                                           // LENGTH stay (clamped to the new length)
    std::optional<model::playback::RegionFrames> region {}; // audible selection inside a padded file
    std::optional<bool> loop {};                            // LOOP for the track (a live take lands looped)
    std::optional<model::StretchMode> stretch {};           // TIME STRETCH for the track (a live take's)
    std::optional<double> sourceBpm {};                     // SOURCE BPM for the track (0: found as for any new sample)
};

// False: nothing to do (an empty id, or the track already plays exactly this).
bool assignSample(edit::CommandBus&, int scene, int track, const SampleLoad&);
struct TrackSampleLoad
{
    int track;
    SampleLoad sample;
    std::optional<model::SliceSettings> slices; // an exact manual grid for a joined chain
    // The same material cut anew: the slice each of the track's slices went to (−1: none, its steps keep their number).
    // The slice step locks and the colors go along, and AREA stays. Of several that became one, the first gives its color.
    std::vector<int> follow {};
};

// Prepared files onto sample tracks in one undoable project edit. No partial kit on a refused edit.
// The label must outlive the undo history (a string literal): the edits keep a view of it.
bool assignTrackSamples(edit::CommandBus&, int scene, std::span<const TrackSampleLoad>, std::string_view label);
// Replace a sample with a copy of [start, start + load.frames), rebasing its slices and region locks in one undo.
bool assignTrimmedSample(edit::CommandBus&, int scene, int track, const SampleLoad&, std::int64_t start,
                         std::int64_t sourceFrames);
// Frames [start, start + length) of track `from`'s sample on other tracks, without a copy: each plays the same pool
// sample through its own region, with `from`'s pitch, direction and TIME STRETCH, as a one-shot on its own effects and
// envelope. Tracks that are not SAMPLE tracks, and `from` itself, are refused. One undo step for them all.
struct RegionSend
{
    int track = 0;
    std::int64_t start = 0, length = 0;
    // A slice's own sound (none: a plain selection). REVERSE and PITCH go into the track's PLAYBACK, and AMP ENVELOPE
    // VELOCITY makes it as loud as the slice is on `from`, whatever an earlier slice left there.
    std::optional<model::SliceSound> sound {};
};
// True when they play them, also if they did already.
bool sendRegions(edit::CommandBus&, int scene, int from, std::span<const RegionSend>, std::string_view label);
// Whether a slice with this LEVEL is as loud on track `to` as on `from`. Not when it plays louder than full velocity, or
// when the envelope of `to` is bypassed and the slice is not at full level: sendRegions leaves the LEVEL out then.
bool levelFits(const model::Project&, int scene, int from, int to, int levelTenths) noexcept;
// Project the source selection into the stretched copy, including its loop, slice map and step locks.
bool assignStretchedSample(edit::CommandBus&, int scene, int track, const SampleLoad&, std::int64_t start,
                           std::int64_t length, std::int64_t sourceFrames);
bool unloadSample(edit::CommandBus&, int scene, int track);
// The song a DECK track plays (BROWSE), one undo step: its entry joins the pool, the track names it. An empty id takes
// the song off the deck. Its cues come along (`cues`: only cue and hotCues count), those of the song before go. A song
// the project has from another place (`song.path`) is looked for in the new one from now on. False: nothing to do, or
// not a DECK track.
bool assignSong(edit::CommandBus&, int scene, int track, const model::SampleRef& song,
                const model::DeckTrack& cues = {});
// Everything else of a DECK track (its cues, its pad), one undo step; edits in a row with the same `control` are one
// (0: never). The label must outlive the undo history. False: nothing to do, or not a DECK track.
bool setDeck(edit::CommandBus&, int scene, int track, model::DeckTrack deck, std::string_view label,
             std::uint64_t control = 0);
// Set a track's source tempo and enable tempo-following if needed. Zero restores automatic BPM.
bool setSampleBpm(edit::CommandBus&, int scene, int track, double bpm);
// DISCARD of an unsaved take (SMP-010): the track's playback and slices back to what they were before the take
// (one undo step, `label`). False when they already are.
bool restoreSample(edit::CommandBus&, int scene, int track, const model::Playback&, const model::SliceSettings&,
                   std::string_view label);
} // namespace domain
