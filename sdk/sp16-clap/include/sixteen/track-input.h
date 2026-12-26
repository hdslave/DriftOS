/*
 * SPDX-License-Identifier: MIT
 * Optional sound of other tracks on a plug-in's auxiliary inputs. See SPEC 3.10.
 * The plug-in names the tracks. The audio travels through clap_process_t.
 */
#ifndef SIXTEEN_TRACK_INPUT_H
#define SIXTEEN_TRACK_INPUT_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_TRACK_INPUT "org.sixteen.track-input/1"
#define SIXTEEN_TRACK_INPUT_VERSION 1u

typedef struct sixteen_plugin_track_input
{
    uint32_t struct_size;
    uint32_t version;
    /* [main-thread, inactive] After init and before every activation.
     * count: the host's tracks, numbered 1..count. 0: it offers none.
     * own: the track this instance is on, or 0 for a send or master slot.
     * They belong to the instance, never its state. A host without this
     * extension never calls. */
    void(CLAP_ABI *set_tracks)(const clap_plugin_t* plugin, uint32_t count, uint32_t own);
    /* [audio-thread] Read before each process. The track the plug-in wants
     * on this input port, 1..count, or 0 for none. The main input is never
     * asked for. The host supplies that track after its own effects and pan
     * and before its fader, a fixed short delay late, and silence for 0, for
     * the instance's own track and for a track that makes no sound. */
    uint32_t(CLAP_ABI *wanted)(const clap_plugin_t* plugin, uint32_t input_port);
} sixteen_plugin_track_input_t;

#ifdef __cplusplus
}
#endif
#endif
