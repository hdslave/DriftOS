// The user presets of plug-ins, in the shared standard (folders named after no app; the same files in every app that
// hosts the plug-in, freesp16 PR #16's format):
//
//   <root>/<sha256 hex of the plug-in id>/p-<name>.preset      root = <shared>/Presets/Plugins
//
// A preset is a JSON object, written byte for byte as PR #16 (JUCE's JSON::toString of the object: CR LF line ends,
// two-space indent, no newline at the end) and read as PR #16 read it, so a preset saved by either host loads in the
// other:
//
//   {
//     "version": 1,
//     "pluginId": "<the plug-in id>",
//     "state": "<the clap.state bytes in base64, or the params-v1 text (ParamsState.h) as is>"
//   }
//
// Names follow the project-name rule (base/Names.h) and have at most kMaxNameBytes bytes (room on a FAT stick for the
// prefix, the extension and the temporary file's suffix); they are matched with ASCII letters' case ignored, as FAT
// matches them: saving a name that exists in another case replaces that file (its name keeps its case). A save writes
// a temporary file, syncs it and renames it over the old one (StateFiles writeFileAtomically) while it holds a lock
// on the plug-in's folder (base/os FolderLock: no lock file). A file that is not such an object, whose version is not
// 1, that names another plug-in or has no state is refused. Main thread (or a file worker); never real-time.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
class UserPresets
{
public:
    static constexpr std::size_t kMaxNameBytes = 220;
    static constexpr std::size_t kMaxFileBytes = std::size_t {96} << 20; // a 64 MiB state in base64, and the rest
    static constexpr std::string_view kPrefix = "p-", kExtension = ".preset";

    struct State
    {
        enum class Format { Native, Parameters };
        Format format = Format::Native;
        std::vector<std::byte> bytes;
    };

    explicit UserPresets(std::string root) : root_(std::move(root)) {}
    const std::string& root() const noexcept { return root_; }

    // Why `name` cannot be a preset name ("" = it can).
    static std::string nameError(std::string_view name);
    // The plug-in's folder: <root>/<sha256 hex of the id>.
    std::string folderOf(const std::string& pluginId) const;
    // The names of the plug-in's presets, sorted (byte order); files whose name breaks the rule are left out.
    std::vector<std::string> names(const std::string& pluginId) const;
    // The file of `name`: the existing one (same name first, else case ignored), else the one a save would create.
    std::string pathOf(const std::string& pluginId, const std::string& name) const;
    bool exists(const std::string& pluginId, const std::string& name) const;
    // The preset's bytes and their format as declared in the file.
    base::Result<State> read(const std::string& pluginId, const std::string& name) const;
    // Saves `state` (Instance::saveState's bytes) as `name`. False: a preset of that name exists (case ignored) and
    // `replace` is false, nothing was written (the caller asks REPLACE PRESET).
    base::Result<bool> save(const std::string& pluginId, const std::string& name, std::span<const std::byte> state,
                            bool replace, bool nativeState = false) const;

    // The file's text for `state` / the state in a file's text (refused: not a preset of `pluginId`).
    static std::string encode(const std::string& pluginId, std::span<const std::byte> state, bool nativeState = false);
    static base::Result<State> decode(std::string_view text, const std::string& pluginId);

private:
    std::string root_;
};
} // namespace plugin::clap
