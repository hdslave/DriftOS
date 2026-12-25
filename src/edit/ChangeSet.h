// What an edit touched (plan §4.3): parameter changes as (ParamId, Scope) and structural changes as (kind, scope,
// pattern) — no strings. The bus hands every command's set to the engine hook at once, and the batch of a UI-loop
// iteration (normalised: sorted, each change once) to the observers; the bundle saver reads the dirty chunks.
// Message thread only. The vectors keep their capacity across clear(), so a steady stream of edits allocates nothing.
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "model/RowEdit.h"
#include "params/Params.h"

#include <bitset>
#include <compare>
#include <cstdint>
#include <span>
#include <vector>

namespace edit
{
struct ParamChange
{
    params::ParamId id {};
    base::Scope scope {};
    friend auto operator<=> (const ParamChange&, const ParamChange&) = default;
};

// A change no single parameter describes.
enum class Structure : std::uint8_t
{
    Project,      // the whole document (open, new, import)
    Scene,        // a whole scene (paste, clear, load)
    Track,        // a whole track of a scene (copy, load, type change)
    Pattern,      // a whole pattern of a scene
    Cells,        // step cells of a pattern
    Locks,        // step locks of a pattern
    Name,         // a scene or track name
    Sample,       // the sample a track plays, or the pool
    Effect,       // an FX slot's type or settings
    PluginXy,     // per-device touch assignments, stored without reinstalling the audio scene
    LfoTarget,    // an LFO destination
    Motion,       // motion lanes of a track
    Arrangement,  // the arranger
    Ribbon,       // touch strip user sets
    MidiSettings, // MIDI channels and filters
    MidiControls, // one track's CC assignments and synth profile
    MidiLearn,    // learnt controls
    Masks,        // a pattern's track mute / solo masks only (MUTE / SOLO MEMORY): set without installing the scene
    PatternMidiProgram, // bank / program overrides: install only the pattern
    SamplePoolAppend, // new library entries used only by the accompanying track assignments
    Slices,       // only the selected track's slice map
    MidiFx,       // MIDI effect chain on one track
    InsertOrder,  // the order one track's inserts run in; without a track, the scene's SEND and MASTER devices
    AnalogFilter, // routing of the analog slot for this scene
    PluginState,  // instrument, state or preset identity
    PluginHome,   // the two HOME knob assignments, stored without reinstalling the audio scene
    DeckSong,     // the song of a DECK track: the app's deck host follows the model, the audio scene stays
};

struct StructuralChange
{
    Structure kind = Structure::Project;
    base::Scope scope {};             // project, a scene, or a track of a scene
    base::PatternIndex pattern {};    // Pattern / Cells / Locks
    int effectSlot = -1;              // Effect: base::FxSlot address, -1 means a general scene change
    friend auto operator<=> (const StructuralChange&, const StructuralChange&) = default;
};

// Two tracks of a scene that exchanged lanes (TRACK SETTING's swap, domain::scenes::exchangeTracks): besides the
// Track / Pattern changes of the slots, the record says the tracks moved, so the engine and the hosts move what they
// hold for them (samples, instruments, what is sounding) instead of rebuilding both lanes.
struct TrackExchange
{
    base::SceneIndex scene {};
    base::TrackIndex a {}, b {};
    friend bool operator== (const TrackExchange&, const TrackExchange&) = default;
};

// The bundle chunks a change dirties: project.cbor (everything but the scenes) and scene-NN.cbor.
struct DirtyChunks
{
    bool project = false;
    std::bitset<base::kScenes> scenes {};

    bool any() const noexcept { return project || scenes.any(); }
    void merge(const DirtyChunks& o) noexcept
    {
        project = project || o.project;
        scenes |= o.scenes;
    }
    static DirtyChunks all() noexcept
    {
        DirtyChunks d;
        d.project = true;
        d.scenes.set();
        return d;
    }
    friend bool operator== (const DirtyChunks&, const DirtyChunks&) = default;
};

class ChangeSet
{
public:
    void add(ParamChange c) { params_.push_back(c); }
    void add(StructuralChange c) { structural_.push_back(c); }
    void add(TrackExchange x) { exchanges_.push_back(x); }
    void add(model::RowEdit e) { rowEdits_.push_back(e); }
    void merge(const ChangeSet& other);
    void clear() noexcept;
    bool empty() const noexcept
    {
        return params_.empty() && structural_.empty() && exchanges_.empty() && rowEdits_.empty();
    }
    std::size_t size() const noexcept
    {
        return params_.size() + structural_.size() + exchanges_.size() + rowEdits_.size();
    }
    // Sorted, each change once. The exchanges keep their order and their repeats (two exchanges compose in order; the
    // same one twice is none), and so do the row edits.
    void normalise();

    std::span<const ParamChange> params() const noexcept { return params_; }
    std::span<const StructuralChange> structural() const noexcept { return structural_; }
    std::span<const TrackExchange> exchanges() const noexcept { return exchanges_; }
    // The arrangement's rows that came, went or moved (besides Structure::Arrangement), in order.
    std::span<const model::RowEdit> rowEdits() const noexcept { return rowEdits_; }

    bool touches(params::ParamId id) const noexcept;
    bool touches(Structure kind) const noexcept;
    DirtyChunks dirty() const noexcept;

private:
    std::vector<ParamChange> params_;
    std::vector<StructuralChange> structural_;
    std::vector<TrackExchange> exchanges_;
    std::vector<model::RowEdit> rowEdits_;
};
} // namespace edit
