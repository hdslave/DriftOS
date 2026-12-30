// What SELECT PLUGIN lists (freesp16 PR #16's plugin.select popup; plan §10.2): the usable CLAP and LV2 instruments the scan
// found, and what the selected track holds in the current scene. The scanner lives below the GUI (app/PluginHost), so
// the app keeps this view ("plugin.select") current. Opening the picker sends "plugin.scan", a no-op if discovery
// already ran at boot or on first use. Null: no plug-in host (plugins=0, tests).
//
// A choice is the command "plugin.select": a = scene (0-based), b = track (0-based), c = the index into `plugins`
// (−1 = NONE). One undo step. The picker opens on the plug-ins' categories (gui/popups/PluginSelect.cpp).
#pragma once

#include "gui/core/PluginCategory.h"

#include <span>
#include <string_view>

namespace gui::popups
{
struct PluginChoice
{
    std::string_view id, name, vendor;
    std::string_view version {}; // as the plug-in reports it; "" = it reports none
    std::string_view description {}; // what it is, in a few words (gui::pluginDescription); "" = it does not say
    PluginCategory category = PluginCategory::Other;
};

struct PluginSelectView
{
    std::span<const PluginChoice> plugins; // usable instruments, A→Z by name
    int current = -1;                      // the selected track's plug-in in `plugins`; −1 = none (or not installed)
    std::string_view currentName;          // the selected track's plug-in name ("" = none), also when not installed
    bool scanning = false;                 // the scan is still running: the list may grow
    std::string_view folder;               // where to put .clap files ("<shared>/Plugins")
};
} // namespace gui::popups
