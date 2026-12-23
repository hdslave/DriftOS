/*
 * SPDX-License-Identifier: MIT
 * The host's own sample menu, opened by a plug-in that plays the player's files. See SPEC 9.10.
 * Every call is on the main thread. Strings are UTF-8 and valid during the call only.
 */
#ifndef SIXTEEN_SAMPLE_MENU_H
#define SIXTEEN_SAMPLE_MENU_H

#include <clap/plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIXTEEN_EXT_SAMPLE_MENU "org.sixteen.sample-menu/1"           /* the plug-in's side */
#define SIXTEEN_EXT_SAMPLE_MENU_HOST "org.sixteen.sample-menu-host/1" /* the host's side */
#define SIXTEEN_SAMPLE_MENU_VERSION 1u

typedef struct sixteen_sample_request
{
    uint32_t struct_size;
    uint32_t version;
    uint32_t target;     /* The plug-in's own number for what the file is for. Every answer carries it. */
    const char* label;   /* What the file is for, as the menu may show it, such as "KICK". NULL: nothing to show. */
    const char* current; /* The absolute path of the file the target has now, where the menu opens. NULL: none. */
    const char* types;   /* The file name endings the plug-in reads, as "wav" or "wav;aif;aiff". Each stands for itself
                          * only, upper and lower case alike. NULL: all the menu lists. */
} sixteen_sample_request_t;

typedef struct sixteen_host_sample_menu
{
    uint32_t struct_size;
    uint32_t version;
    /* Asks for the menu. True: it opens after this call, and closed() follows once, whatever happens in between.
     * False: it cannot open now, and nothing follows. A plug-in may ask while its page is open. */
    bool(CLAP_ABI *open)(const clap_host_t* host, const sixteen_sample_request_t* request);
} sixteen_host_sample_menu_t;

typedef struct sixteen_plugin_sample_menu
{
    uint32_t struct_size;
    uint32_t version;
    /* The player loads the file at `path`, an absolute path. The menu may stay open, so this can come several times.
     * False: the plug-in cannot use the file and keeps what it had. It may write a short reason of up to
     * reason_size bytes, its ending zero included, for the host to show. */
    bool(CLAP_ABI *load)(const clap_plugin_t* plugin, uint32_t target, const char* path, char* reason,
                         uint32_t reason_size);
    /* The menu has closed, or never opened. May be NULL. */
    void(CLAP_ABI *closed)(const clap_plugin_t* plugin, uint32_t target);
} sixteen_plugin_sample_menu_t;

#ifdef __cplusplus
}
#endif
#endif
