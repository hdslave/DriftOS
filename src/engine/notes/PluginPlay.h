// What a PLUGIN track's trigger plays: the track's NOTE … NOTE8 with the step's locks, as a MIDI track sends them.
// MidiStage resolves it (it holds the tracks' NOTE values); the tracks' sinks (engine/sources/SourceBank) and the MIDI
// FX stage's input (engine/EngineMidiFx.cpp) play it.
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/OwnNotes.h"

#include <array>

namespace engine::notes
{
struct PluginPlay
{
    std::array<int, base::kMidiNotesPerStep> keys {-1, -1, -1, -1, -1, -1, -1, -1}; // MIDI keys 0–127, −1 = none
    int velocity = 100;
    int strum = 0;
    bool sampleChord = false;
    OwnNotes own {}; // the keys that are softer or end sooner than the trigger (a SAMPLE chord is one voice: not read)
};

class PluginPlaySource
{
public:
    virtual ~PluginPlaySource() = default;
    // Audio thread. `on`: an On as the router applied it (its semitones: pad scale, MIDI key − 60, TRANSPOSE).
    virtual PluginPlay pluginPlay(const NoteEvent& on) const noexcept = 0;
    // Whether a SAMPLE track plays `on` as a chord: pluginPlay(on).sampleChord, without working out the keys.
    virtual bool playsSampleChord(const NoteEvent& on) const noexcept { return pluginPlay(on).sampleChord; }
};
} // namespace engine::notes
