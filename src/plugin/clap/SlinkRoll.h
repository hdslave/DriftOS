#pragma once
#include <clap/plugin.h>

// Optional private build. CV is measured in 1/128 semitones relative to MIDI key 36.
// readPitch is main-thread only. stage attaches the slide origin and tuning to an upcoming
// CLAP note by ID on the audio thread, for the current process block only.
inline constexpr char slinkRollId[] = "org.driftos.slink-roll/1";
struct SlinkRoll
{
    int (*readPitch)(const clap_plugin*, unsigned step);
    void (*stage)(const clap_plugin*, int noteId, int fine, int origin);
};
