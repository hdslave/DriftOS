/*
 * SPDX-License-Identifier: MIT
 * The host's own sequencer steps, read and written by the plug-in that they play. A plug-in with a step page of its
 * own can show and edit the notes the player also sees on the step keys and in the piano roll. See SPEC 9.11.
 * Every call is on the main thread.
 */
#ifndef SIXTEEN_STEPS_H
#define SIXTEEN_STEPS_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_STEPS "org.sixteen.steps/1"           /* the plug-in's side */
#define SIXTEEN_EXT_STEPS_HOST "org.sixteen.steps-host/1" /* the host's side */
#define SIXTEEN_STEPS_VERSION 1u
#define SIXTEEN_STEP_NOTES 8 /* the most notes a step holds */

typedef struct sixteen_step_note
{
    int32_t key;    /* 0 to 127, as the step holds it. The host's TRANSPOSE is not in it. */
    float velocity; /* above 0, up to 1 */
    float start;    /* in quarter notes after the step's own time. Negative: early. */
    float length;   /* in quarter notes */
} sixteen_step_note_t;

typedef struct sixteen_step
{
    uint32_t count;   /* The notes, 0 to SIXTEEN_STEP_NOTES, each of another key. 0: the step is empty or muted. */
    uint32_t repeats; /* How often the step strikes, 1 to 16. */
    float chance;     /* How likely it plays, 0 to 1. */
    sixteen_step_note_t notes[SIXTEEN_STEP_NOTES];
} sixteen_step_t;

typedef struct sixteen_steps_info
{
    uint32_t struct_size; /* set by the plug-in before the call */
    uint32_t serial;      /* Another number whenever read() may answer something else, or a value below changed,
                           * except `playing`. */
    uint32_t length;      /* The pattern's steps, from 0. */
    uint32_t first;       /* The first of the sixteen steps that the host's step keys show now. */
    uint32_t loop_first;  /* The steps the track plays of them: its loop. */
    uint32_t loop_length;
    int32_t playing;      /* The step that plays now, or -1. */
    double beats;         /* A step's length in quarter notes: 0.25 = a 1/16 note. */
} sixteen_steps_info_t;

typedef struct sixteen_host_steps
{
    uint32_t struct_size;
    uint32_t version;
    /* All three answer false while the plug-in's page is closed, when no steps play the plug-in, or for a step that is
     * not below `length`. */
    bool(CLAP_ABI *info)(const clap_host_t* host, sixteen_steps_info_t* info);
    bool(CLAP_ABI *read)(const clap_host_t* host, uint32_t step, sixteen_step_t* value);
    /* Writes `count` steps from `first`, all of them or none: false. A step written back as read() gave it stays exactly
     * as it was, also a muted one. Another step written without notes is cleared as its step key clears it. What else a
     * step holds stays. The player can undo it. Writes that follow each other with the same `edit` are one step to undo:
     * use one number for a whole drag, and another for the next. 0: the write is its own. False also when the steps have
     * become another pattern's since an earlier write of that drag. */
    bool(CLAP_ABI *write)(const clap_host_t* host, uint32_t first, uint32_t count, const sixteen_step_t* values,
                          uint32_t edit);
} sixteen_host_steps_t;

typedef struct sixteen_plugin_steps
{
    uint32_t struct_size;
    uint32_t version;
    /* info() has news: another serial, because the player or the plug-in itself changed the steps or the player looks at
     * other ones, or another step plays. Comes once after the page opened, at most once a frame, before render(). */
    void(CLAP_ABI *changed)(const clap_plugin_t* plugin);
    /* The player records the key `played` onto a step that holds `held` from before, or puts it there with the step key
     * down. True: `held` stays, as a drum does under a bass note. False, or no function (NULL): `held` makes room. Keys
     * are as in sixteen_step_note. Also asked while the page is closed. The keys and the plug-in's parameters decide,
     * and the call changes nothing. */
    bool(CLAP_ABI *keeps)(const clap_plugin_t* plugin, int32_t played, int32_t held);
} sixteen_plugin_steps_t;

#ifdef __cplusplus
}
#endif
#endif
