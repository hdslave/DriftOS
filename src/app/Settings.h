// Program settings: key=value pairs from the command line, the environment and a config file, in that order of
// precedence. The same map is handed to the platform (hal::PlatformSettings).
//
//   driftos [--config=<file>] [--<key>=<value> | <key>=<value>] …
//
// Environment: DRIFTOS_<KEY>=value is the setting <key> (DRIFTOS_AUDIO_DEVICE → audio_device). A custom stick file
// name selects its matching prefix first (BOOTMENU_APP_ID). The boot menu exports the key=value lines of
// <stick>/<id>.conf with that prefix. HDSLAVEOS_SP16_ is also supported for existing installations.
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
// ("driftos" → "DRIFTOS_").
std::string environmentPrefix(std::string_view appId);
// Merges the `prefix`ed (name, value) pairs under `out` as lower-case keys (existing keys are kept).
void mergeEnvironment(std::span<const std::pair<std::string, std::string>> vars, std::string_view prefix,
                      hal::PlatformSettings& out);
// Merges the process environment, with the custom boot id first and the old app prefix as a fallback.
void mergeSettingsEnvironment(hal::PlatformSettings& out);

// UTILITY › AUDIO › SP-16 AUDIO › BUFFER SIZE: what the SP-16's codecs are asked for, in the setting's order. The
// first is the default. The engine renders 64 frames at a time, so there is no smaller period.
struct CodecBuffer
{
    int frames = 64, periods = 2;
};
inline constexpr CodecBuffer kCodecBuffers[] = {{64, 2}, {64, 3}, {128, 2}, {128, 3}};
CodecBuffer codecBuffer(float setting) noexcept; // an unknown value: the default

// Check before looking for the film or starting its decoder.
bool previewBootFilm(const hal::PlatformSettings& settings, bool unit);

const char* usage() noexcept;
} // namespace app
