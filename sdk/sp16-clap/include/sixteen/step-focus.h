/*
 * SPDX-License-Identifier: MIT
 * Optional companion to steps.h. A plug-in page can focus the host's step keys on one part of its instrument.
 * Main thread only. No plug-in state, pattern or audio changes as a result of this query.
 */
#ifndef SIXTEEN_STEP_FOCUS_H
#define SIXTEEN_STEP_FOCUS_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_STEP_FOCUS "org.sixteen.step-focus/1"
#define SIXTEEN_STEP_FOCUS_VERSION 1u

typedef struct sixteen_step_focus
{
    uint32_t struct_size; /* set by the host */
    uint32_t colour;      /* pad colour index, 0 to 15 */
    uint32_t key;         /* preferred input key for a new hit, also in keys */
    uint64_t keys[2];     /* input key k belongs to this part if bit k % 64 of keys[k / 64] is set */
} sixteen_step_focus_t;

typedef struct sixteen_plugin_step_focus
{
    uint32_t struct_size;
    uint32_t version;
    /* The host asks while the page is open. False restores the ordinary whole-track view. Keys are the MIDI keys
     * the plug-in receives, after any pitch changes the host applies to them. Include every alias of the part. */
    bool(CLAP_ABI *get)(const clap_plugin_t* plugin, sixteen_step_focus_t* focus);
} sixteen_plugin_step_focus_t;

#ifdef __cplusplus
}
#endif
#endif
