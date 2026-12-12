#pragma once

#include "base/Result.h"
#include "model/Track.h"

#include <filesystem>
#include <span>
#include <string_view>

namespace services::store::freeze
{
// The working WAV stays alive through undo, project replacement and atomic bundle saves.
base::Result<model::FreezeAudio> create(std::span<const std::byte> wav);
// open()'s failure when the bundle holds no intact recording of `id` (absent from the bundle's folder, damaged, a link
// or a special file in its place, or an invalid id); any other failure (the bundle out of reach, a read error, no room
// for the working copy) leaves the bundle's recording as it is.
inline constexpr std::string_view kRecordingLost = "Freeze recording missing or damaged";
base::Result<model::FreezeAudio> open(const std::filesystem::path& bundle, const std::string& id);
base::Result<void> stage(const model::FreezeAudio&, const std::filesystem::path& staging);
bool owned(const std::filesystem::path& relative);

// Where the working WAVs are kept: <root>/sp16-freeze-<pid>-<n>/, one folder for this process, locked while it runs
// (base/os FolderLock). The application passes a folder on its data volume: on the unit /tmp is a RAM disk, and
// the sample pool holds the decoded audio already. Empty: the system's temp folder (the default). Later recordings use
// the new root; ones made earlier stay where they are, in a folder that stays held. Removes the folders of earlier
// runs that no process holds (a crash or a power-off leaves them) and returns how many it removed. Any thread.
int setWorkingRoot(const std::filesystem::path& root);
} // namespace services::store::freeze
