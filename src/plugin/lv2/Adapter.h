// Presents an LV2 instance through the host lifecycle already used by CLAP.
// The adapter owns the LV2 library, port buffers and worker until the engine retires the instance.
#pragma once

#include "base/Result.h"

#include <clap/host.h>
#include <clap/plugin.h>

#include <string>

namespace plugin::lv2
{
struct Description;
struct AdaptedPlugin
{
    const clap_plugin_t* plugin;
    bool receivesTransport;
    const Description* description; // immutable port metadata, owned by plugin
};

base::Result<AdaptedPlugin> create(const std::string& bundle, const std::string& id, const clap_host_t& host);
} // namespace plugin::lv2
