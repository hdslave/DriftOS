// Program settings: key=value pairs from the command line, the environment and a config file, in that order of
// precedence. The same map is handed to the platform (hal::PlatformSettings).
//
//   hdslaveos-sp16 [--config=<file>] [--<key>=<value> | <key>=<value>] …
//
// Environment: HDSLAVEOS_SP16_<KEY>=value is the setting <key> (HDSLAVEOS_SP16_AUDIO_DEVICE → audio_device). Started by the boot
// menu (github.com/freesp16/bootmenu, docs/apps.md), the prefix is the one the menu gives the app's id
// (BOOTMENU_APP_ID; a custom stick file name selects its matching prefix), and the menu exports the key=value lines
// of <stick>/<id>.conf with it.
// Config file: one key=value per line, '#' starts a comment.
#pragma once

#include "base/Result.h"
#include "hal/Platform.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace app
{
// Parses argv (without argv[0]). "--help" sets the key "help".
base::Result<hal::PlatformSettings> parseCommandLine(std::span<const char* const> args);
// Merges a key=value file under `settings` (existing keys are kept).
base::Result<void> mergeConfigFile(const std::string& path, hal::PlatformSettings& settings);
// Parses one key=value text (a config file's contents) into `out`, keeping keys already present.
void mergeConfigText(std::string_view text, hal::PlatformSettings& out);
// The environment prefix of an app id, as the boot menu makes it: upper case, every other character '_', then '_'
// ("hdslaveos-sp16" → "HDSLAVEOS_SP16_").
std::string environmentPrefix(std::string_view appId);
// Merges the `prefix`ed (name, value) pairs under `out` as lower-case keys (existing keys are kept).
void mergeEnvironment(std::span<const std::pair<std::string, std::string>> vars, std::string_view prefix,
                      hal::PlatformSettings& out);

const char* usage() noexcept;
} // namespace app
