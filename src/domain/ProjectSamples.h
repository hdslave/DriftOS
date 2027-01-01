// COPY SAMPLES INTO PROJECT (UTILITY › SYSTEM): a save puts the samples its tracks play into the project's own samples/
// folder, so the folder is the whole project: it can be moved, copied and archived, and it opens on another machine.
//
// A sample is copied from its file, with the tempo file beside it. When the file is gone but the sample is still loaded
// (its stick was taken out), it is written from memory as a WAV: the same values for 16 and 24-bit audio at the engine's
// rate. The copies have the names of their files, so that they can be found on a computer: samples/<name>, the next free
// "<name> 2" when another sample has it. A sample that is in the project already stays as it is.
//
// Another stick can be in, with a file of the same name, or the file was recorded over. So the copy must have the content
// that the sample's id names. If it does not, what is loaded counts: its file when that is still the one it was loaded
// from (the player put a new version there), else the sample in memory.
//
// Only what a SAMPLE or DECK track of any scene plays is copied. The pool also keeps every sample the project ever
// loaded, for undo: those stay where they are.
//
// Nothing here fails a save. A sample that cannot be copied keeps its place, and Collected says so. One that is not
// copied because the player leaves meanwhile is copied by the next save.
#pragma once

#include "model/Project.h"
#include "services/library/Locations.h"
#include "services/library/SamplePool.h"
#include "services/library/TrackSamples.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace domain::projectSamples
{
// A sample as it is loaded.
struct Loaded
{
    services::library::SampleHandle buffer;
    services::library::SidecarTempo tempo;
    std::optional<services::library::FileStamp> file {}; // its file as it was then, if that is known
};

// What a save copies from, taken on the UI thread.
struct Sources
{
    services::library::SampleRoots roots; // but its bundle: that is what the save says
    std::map<std::string, Loaded> loaded; // by sample id (SampleRef::id): only the project's own recordings
    std::set<std::string> verify;         // the ids of those that are missing when their file has another content
    std::set<std::string> elsewhere;      // and of those to mark so (SampleRef::elsewhere) unless they are copied
    bool copy = true;                     // false: they all stay where they are
};

struct Collected
{
    std::vector<model::SampleRef> samples; // the pool as the save has it; empty: as it was
    services::library::SavedPaths paths;   // where the copies are
    std::vector<std::string> missing;      // names: neither the file nor the sample in memory was there
    int noRoom = 0;                        // samples that were not copied, because the disk has no room for them
};

// The ids of the samples that a SAMPLE or DECK track of any scene plays.
std::set<std::string> played(const model::Project&);
// Before a copy, without reading any audio: the names of the samples that it will not find. `bundle`: the project's own.
std::vector<std::string> notFound(const model::Project&, const Sources&, const std::filesystem::path& bundle);

// A worker can check the same references without copying all the patterns and scenes.
std::vector<std::string> notFound(const std::vector<model::SampleRef>& refs, const std::set<std::string>& ids,
                                  const Sources&, const std::filesystem::path& bundle);

// Copies into `staging`, the bundle that a save is building. `kept`: the bundle whose samples/ it carries over ({}: none;
// what is there already is in `staging`). On the thread that saves, at its pace (services/store/Pace.h). Once `stop` is
// true no more is copied, nor the rest of the file at hand.
Collected collect(const model::Project&, const Sources&, const std::filesystem::path& staging,
                  const std::filesystem::path& kept, const std::atomic<bool>* stop = nullptr);
} // namespace domain::projectSamples
