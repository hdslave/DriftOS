// What the files fixture (FilesFixture.cpp) plays, for the tests of the files that plug-ins name in their states.
#pragma once

#include <clap/plugin.h>

#include <cstdint>

#define FILES_EXT_INTROSPECT "test.files.introspect/1"

struct FilesIntrospect
{
    // What was in the file of `target` (a drum, or 0) when the plug-in read it. "": it has none, or it was not there.
    const char* (*heard)(const clap_plugin_t* plugin, std::uint32_t target);
    void (*pick)(const clap_plugin_t* plugin, std::uint32_t target, const char* path); // as its own screen does
    bool (*ask)(const clap_plugin_t* plugin, std::uint32_t target); // for the host's sample menu
    void (*reload)(const clap_plugin_t* plugin); // reads its files again, as for another program of a SoundFont
};
