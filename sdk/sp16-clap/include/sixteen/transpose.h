/*
 * SPDX-License-Identifier: MIT
 * The host's track transpose, for instruments whose keys select something. See SPEC 4.10.
 * Notes still travel through clap_process_t; a host that uses this leaves its transpose out of every key.
 */
#ifndef SIXTEEN_TRANSPOSE_H
#define SIXTEEN_TRANSPOSE_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_TRANSPOSE "org.sixteen.transpose/1"
#define SIXTEEN_TRANSPOSE_VERSION 1u

/* Offering this plug-in extension asks the host to pass its track transpose here instead of adding it to the
 * keys it sends, live keys (pads, MIDI input) included. The host stores a recorded key exactly as it sent it,
 * neither adding nor subtracting the transpose. The plug-in adds the value to the pitch of every note, chord or
 * step it starts from then on, including live notes and those of its own sequence. The host calls it after each
 * activation and reset, and on a change. The value is 0 until the first call and is never saved. */
typedef struct sixteen_plugin_transpose
{
    uint32_t struct_size;
    uint32_t version;
    /* semitones: the track transpose, usually -24..24. The plug-in limits the pitches that result to what it can play.
     * Notes already sounding keep their pitch, and an off or choke still names the key its note-on had.
     * The value applies from frame 0 of the next process(). When the transpose changes inside a block, the host
     * should split the block there, so that each note gets the value of its own frame.
     * [active ? audio-thread : main-thread], never at the same time as process(). */
    void(CLAP_ABI *set_transpose)(const clap_plugin_t* plugin, int32_t semitones);
} sixteen_plugin_transpose_t;

#ifdef __cplusplus
}
#endif
#endif
