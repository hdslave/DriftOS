/*
 * SPDX-License-Identifier: MIT
 * Optional live main input alongside CLAP or MIDI notes. See SPEC 3.9.
 * Audio and events still travel through clap_process_t.
 */
#ifndef SIXTEEN_AUDIO_INPUT_H
#define SIXTEEN_AUDIO_INPUT_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_AUDIO_INPUT "org.sixteen.audio-input/1"
#define SIXTEEN_AUDIO_INPUT_VERSION 1u

enum sixteen_input_source
{
    SIXTEEN_INPUT_NONE = 0,     /* No route. Instrument inputs stay silent. */
    SIXTEEN_INPUT_EXTERNAL = 1, /* Instrument main input from the live input pair. */
    SIXTEEN_INPUT_TRACK = 2     /* Effect main input from the enclosing audio chain. */
};

/* Offering this plug-in extension opts into live input as an instrument.
 * The host sets the route on the main thread after init, while inactive,
 * before activation. The route belongs to the instance, never its preset.
 * A connected route may still carry silence, including offline. */
typedef struct sixteen_plugin_audio_input
{
    uint32_t struct_size;
    uint32_t version;
    void(CLAP_ABI *set_source)(const clap_plugin_t* plugin, uint32_t source);
} sixteen_plugin_audio_input_t;

#ifdef __cplusplus
}
#endif
#endif
